"""Replay-only camera controller with console and native view playback.

The camera command backend is experimental until checked on the installed game.
Playback follows acknowledged demo ticks with a bounded one-tick interpolation
window. Console commands are not synchronized with renderer frames.
"""
from __future__ import annotations

from contextlib import contextmanager
from collections import deque
from copy import deepcopy
from dataclasses import asdict
from datetime import datetime, timezone
import json
import logging
import math
import os
from pathlib import Path
import re
import stat
import subprocess
import tempfile
import threading
import time
import zipfile

from . import __version__
from .convar_response import NUMBER, read_cvar_value
from .debug_view import (
    DEBUG_VIEW_DEFAULT,
    VIS_GRID_UNKNOWN_MESSAGE,
    DebugViewState,
    debug_view_label,
)
from .file_ops import _plain_path
from .path import (Project, Keyframe, validate_cvar_name, STANDARD_ASPECT, ASPECT_MIN, ASPECT_MAX,
                   validate_cvar_value, format_cvar_value)
from .camera_commands import (ASPECT_CVAR, DISCRETE, DOF_RANGES, LEGACY_FOV_CONTROLS, frame_commands,
                              motion_clock_info, numeric, parse_camera, parse_camera_readback,
                              _tail_file, tick_rate_advice, tick_rates_match)
from .export_timing import ExportTimingMixin, console_connected
from .layer_modes import LayerModesMixin
from .game_ui_handoff import GameUiHandoffMixin, OWN_HEALTH_HUD
from .paused_flight import PausedFlightMixin, CAMERA_READBACK_INTERVAL
from .console import (ConsoleClient, ConsoleError, ConsoleTimeout, error_text,
                      parse_demo_info, parse_demo_tick, parse_game_build)
from .replays import same_replay_name
from .demo_packets import (packet_index, packet_index as _DEFAULT_PACKET_INDEX,
                           read_demo_file_info, replay_header)
from .playback import ReplayClock
from .smoothing import PhaseSmoother, smoothing_window
from .display import client_aspect_ratio
from .pacing import FrameWait
from .runtime import application_root
from . import launcher
from . import speed_curve
from .native_effects import compile_effects
from .preload import PreloadMonitor
from .replay_camera import ReplayCameraMonitor
from .replay_warmup import ReplayWarmupMixin, seek_game_tick_offset
from .demo_loop import DemoWorkspaceMixin
from .fast_replay_control import FastReplayMixin
from .stage_mode import StageModeMixin

ROOT = application_root(Path(__file__).resolve().parents[1])
LOG = logging.getLogger("dolly")


def _diagnostics_destination(destination):
    """Resolve a writable .zip path without clobbering an existing archive.

    The Export dialog pre-fills ``dolly-diagnostics.zip`` in the user's Downloads
    folder. On Windows an existing name is not overwritten by ``ZipFile(path, "w")``
    when the file is still held open (a browser "keep" prompt, antivirus scan, or
    the user opening the previous archive); that raised a raw
    ``PermissionError [Errno 13]``. Pick a free numbered name instead, and if the
    requested name itself is locked fall back in the same directory.
    """
    destination = Path(destination)
    if destination.suffix.lower() != ".zip":
        destination = destination / ("Dolly_diagnostics_" + time.strftime("%Y%m%d_%H%M%S") + ".zip")
    try:
        destination.parent.mkdir(parents=True, exist_ok=True)
    except OSError:
        pass
    stem, suffix = destination.stem, destination.suffix
    candidate, sequence = destination, 2
    while candidate.exists() or candidate.is_symlink():
        candidate = destination.with_name(f"{stem}_{sequence}{suffix}")
        sequence += 1
    if _writable(candidate):
        return candidate
    for sequence in range(2, 1000):
        alternative = destination.with_name(f"{stem}_{sequence}{suffix}")
        if alternative.exists() or alternative.is_symlink():
            continue
        if _writable(alternative):
            return alternative
    return candidate


def _writable(path):
    try:
        with open(path, "xb"):
            pass
    except FileExistsError:
        return False
    except OSError:
        return False
    try:
        os.unlink(path)
    except OSError:
        pass
    return True


def _diagnostic_file_text(path, limit=2_000_000):
    try:
        if path.name in ("engine_console.log", "console_transcript.log"):
            from .game_logging import diagnostic_log
            return diagnostic_log(path, limit=limit)
        return _tail_file(path, limit)
    except OSError as exc:
        return f"[Dolly could not read {path.name}: {exc}]\n"


CRASH_ZIP_BUDGET_BYTES = int(9.5 * 1024 * 1024)  # 9.5 MiB Discord-ready default cap
_CRASH_ZIP_RESERVE_BYTES = 64 * 1024
_CRASH_ZIP_MAX_PROBE_RAW = 64 * 1024 * 1024


def _compressed_size(data: bytes) -> int:
    import zlib

    comp = zlib.compressobj(9, zlib.DEFLATED, -zlib.MAX_WBITS)
    return len(comp.compress(data) + comp.flush())


def _file_compressed_size(path: Path, limit_bytes: int) -> int | None:
    """Stream-deflate ``path`` at level 9; return compressed bytes if ``<= limit_bytes`` else ``None``."""
    import zlib

    if limit_bytes <= 0:
        return None
    comp = zlib.compressobj(9, zlib.DEFLATED, -zlib.MAX_WBITS)
    total = 0
    try:
        with path.open("rb") as handle:
            while True:
                chunk = handle.read(256 * 1024)
                if not chunk:
                    break
                total += len(comp.compress(chunk))
                if total > limit_bytes:
                    return None
        total += len(comp.flush())
    except OSError:
        return None
    return total if total <= limit_bytes else None


def _write_diagnostics_archive(destination, report, history, session_files, session, dumps,
                               *, max_bytes: int | None = CRASH_ZIP_BUDGET_BYTES):
    """Write the diagnostics ZIP, preferring a free name over a locked one."""
    destination = _diagnostics_destination(destination)
    archive = zipfile.ZipFile(destination, "x", zipfile.ZIP_DEFLATED, compresslevel=9)
    try:
        with archive:
            _fill_diagnostics_archive(archive, report, history, session_files, session, dumps,
                                      max_bytes=max_bytes)
    except BaseException:
        try:
            os.unlink(destination)
        except OSError:
            pass
        raise
    return destination


def _to_archive_bytes(value) -> bytes:
    if isinstance(value, (bytes, bytearray)):
        return bytes(value)
    return str(value).encode("utf-8", errors="replace")


def _fill_diagnostics_archive(archive, report, history, session_files, session, dumps,
                              *, max_bytes: int | None = CRASH_ZIP_BUDGET_BYTES):
    core_entries: list[tuple[str, bytes]] = []
    if history is not None:
        core_entries.append(("logs/recent_console.txt", _to_archive_bytes(history)))
    for path in (ROOT / "logs").glob("*.log"):
        if path.is_file():
            core_entries.append(("logs/" + path.name, _to_archive_bytes(_diagnostic_file_text(path))))
    if session:
        for name in session_files:
            file = session.session_dir / name
            if file.is_file():
                core_entries.append(("session/" + name, _to_archive_bytes(_diagnostic_file_text(file))))
    try:
        from .reshade_setup import reshade_log_path
        from .settings import reshade_config_path
        rs_ini = reshade_config_path()
        rs_log = reshade_log_path(rs_ini)
        if rs_log.is_file():
            core_entries.append(("reshade/ReShade.log", _to_archive_bytes(_diagnostic_file_text(rs_log, 512_000))))
        if rs_ini.is_file():
            core_entries.append(("reshade/ReShade.ini", _to_archive_bytes(_diagnostic_file_text(rs_ini, 256_000))))
    except Exception:
        LOG.debug("Skipping optional ReShade diagnostics files", exc_info=True)

    prev_entries: list[tuple[str, bytes]] = []
    # A successful retry must not hide the previous crashed launch.
    from .game_logging import RETAINED_SESSIONS, newest_sessions
    for folder in newest_sessions(ROOT / "logs")[:RETAINED_SESSIONS]:
        if session and folder.resolve() == session.session_dir.resolve():
            continue
        for name in session_files:
            file = folder / name
            if file.is_file():
                prev_entries.append((
                    "previous_sessions/" + folder.name + "/" + name,
                    _to_archive_bytes(_diagnostic_file_text(file, 512_000)),
                ))

    report_out = dict(report) if isinstance(report, dict) else report
    budget_left: int | None = None
    if max_bytes is not None:
        base_json = json.dumps(report_out, indent=2, ensure_ascii=False).encode("utf-8")
        used = _compressed_size(base_json) + _CRASH_ZIP_RESERVE_BYTES
        kept_core: list[tuple[str, bytes]] = []
        for arcname, payload in core_entries:
            csize = _compressed_size(payload) + 128
            if used + csize <= max_bytes:
                kept_core.append((arcname, payload))
                used += csize
        core_entries = kept_core
        kept_prev: list[tuple[str, bytes]] = []
        for arcname, payload in prev_entries:
            csize = _compressed_size(payload) + 128
            if used + csize <= max_bytes:
                kept_prev.append((arcname, payload))
                used += csize
        prev_entries = kept_prev
        budget_left = max(0, max_bytes - used)

    included_dumps: list[Path] = []
    omitted_dumps: list[dict] = []
    for path in dumps:
        try:
            raw_size = path.stat().st_size
        except OSError:
            continue
        if budget_left is None:
            included_dumps.append(path)
            continue
        if raw_size > _CRASH_ZIP_MAX_PROBE_RAW:
            omitted_dumps.append({"name": path.name, "bytes": raw_size, "reason": "zip_budget"})
            continue
        csize = _file_compressed_size(path, budget_left - 256)
        if csize is None:
            omitted_dumps.append({"name": path.name, "bytes": raw_size, "reason": "zip_budget"})
            continue
        included_dumps.append(path)
        budget_left = max(0, budget_left - csize - 256)

    if omitted_dumps and isinstance(report_out, dict):
        report_out["crash_dumps_omitted"] = omitted_dumps

    archive.writestr("diagnostics.json", json.dumps(report_out, indent=2, ensure_ascii=False))
    for arcname, payload in core_entries:
        archive.writestr(arcname, payload)
    for arcname, payload in prev_entries:
        archive.writestr(arcname, payload)
    for path in included_dumps:
        try:
            archive.write(path, "crashes/" + path.name)
        except OSError:
            continue


def _mount_listing(overlay, limit: int = 60) -> dict:
    try:
        path = Path(overlay)
    except TypeError:
        return {"present": False}
    try:
        if not path.is_dir():
            return {"present": False}
    except OSError:
        return {"present": False}
    names: list[str] = []
    truncated = False
    for root in (path, path / "cvar_unlocker"):
        try:
            if not _plain_path(root):
                continue
            children = sorted(root.iterdir(), key=lambda item: item.name.casefold())
        except OSError:
            continue
        for child in children:
            if len(names) >= limit:
                truncated = True
                break
            try:
                directory = child.is_dir() and _plain_path(child)
            except OSError:
                directory = False
            names.append(child.relative_to(path).as_posix() + ("/" if directory else ""))
        if truncated:
            break
    return {"present": True, "entries": names, "truncated": truncated}


CAMERA_AXES = ("x", "y", "z")
REPLAY_HUD_NAMES = ("citadel_hud_visible", "citadel_hide_replay_hud", "hud_free_cursor")
CAMERA_SETTLE_INTERVAL = .02
CAMERA_SETTLE_SAMPLES = 3
CAMERA_SETTLE_LIMIT = 18
# Replays recorded before this client build can fatal Deadlock during a far seek.
MIN_SAFE_SEEK_REPLAY_BUILD = 6801
# Deadlock's CDemoPlayer::SkipToTick skips its full-packet wait flag when
# goal <= 0, flushing after 1 message on full packet 1 and crashing
# ReadPacketEntities (0xC0000005). Real replays start at tick 1.
MIN_SAFE_SEEK_TICK = 1
CAMERA_POSITION_TOLERANCE = .5
CAMERA_STABILITY_TOLERANCE = .2
CAMERA_MAX_OFFSET = 256.0
CAMERA_HEIGHT_PROBE = 16.0
CAMERA_CORRECTION_LIMIT = 12
SEEK_SETTLE_INTERVAL = .01
SEEK_SETTLE_SAMPLES = 3
SEEK_FORWARD_OVERSHOOT_TICKS = 4
SEEK_REPORTED_FORWARD_OVERSHOOT_TICKS = 6
CAMERA_DRIFT_LIMIT = 64.0
CAMERA_DRIFT_SAMPLES = 3
NATIVE_PAUSE_TIMEOUT = 8.0
# Automatic startup normally advances Deadlock's hideout intro, and finishing
# that intro starts the verified map/shader preload. A session that never runs
# the intro (coherent preload manager, unstarted, intro phase 0) can never pass
# the preload gate, so waiting the full timeout only delays the manual path.
# After this window the controller stops early and offers that manual load.
PRELOAD_INTRO_STALL_SECONDS = 45.0
# A verified preload is not a stopwatch. Deadlock compiles shaders in batches and
# reports the counters only when a batch finishes, so one batch can look like no
# activity at all for well over a minute on a slower machine; a game update
# discards the compiled cache and makes the whole hideout load compile again.
# Elapsed time therefore cannot separate "working" from "wedged". The wait is
# extended while the reviewed preload still holds a live job or reports new work,
# stops after this much silence, and never runs past the absolute ceiling.
PRELOAD_STALL_SECONDS = 120.0
PRELOAD_MAX_SECONDS = 900.0
STAGE_NO_REPLAY_SEEK = "A stage has no replay to seek. Play the shot or move the camera instead."
REPLAY_PRESHOW_TIMESCALE = 10.0
SHOT_REPLAY_RESET_SECONDS = 120.0
SHOT_REPLAY_INACTIVE_SECONDS = 30.0
HEALTHBAR_SWITCH_CVARS = ("citadel_healthbars_enabled", "citadel_unit_status_use_new")
HEALTHBAR_SWITCH_ON = {"citadel_healthbars_enabled": 1.0, "citadel_unit_status_use_new": 1.0}
HEALTHBAR_SCALE_CVARS = ("citadel_unit_status_min_distance_scale", "citadel_unit_status_max_distance_scale")
HEALTHBAR_SCALE_DEFAULTS = {
    "citadel_unit_status_min_distance_scale": 0.2,
    "citadel_unit_status_max_distance_scale": 1.0,
}
HEALTHBAR_ENABLED_CVAR = "citadel_unit_status_enabled"
HEALTHBAR_HIDE_NAMES_CVAR = "citadel_unit_status_hide_names"
HEALTHBAR_NAME_MODE_CVAR = "citadel_unit_status_hero_name_mode"
HEALTHBAR_DRAW_LOCAL_CVAR = "citadel_unit_status_draw_local"
REPLAY_CLEANUP_COMMANDS = (
    "cl_destroy_ragdolls",
    "citadel_clear_all_post_process_effects",
    "r_cleardecals",
    "cl_ent_remove_all citadel_artist_visionblocker",
    "cl_ent_remove_all C_Citadel_Artist_VisionBlocker",
    "cl_ent_remove_all citadel_artist_strokeblocker",
    "cl_ent_remove_all C_Citadel_Artist_StrokeBlocker",
    "cl_ent_remove_all citadel_artist_solidblocker",
    "cl_ent_remove_all C_Citadel_Artist_SolidBlocker",
    "particle_stop_all",
)
NO_POP_IN_CVARS = {
    "sc_fade_distance_scale_override": 100.0,
    "r_size_cull_threshold": 0.0,
    "r_size_cull_threshold_fade": 0.0,
}
# Journaled Auto-Exposure Lock and Exposure Pin CVARs (B-02).
EXPOSURE_LOCK_CVARS = {
    "mat_tonemap_force_rate": 0.0,
}
EXPOSURE_PIN_CVAR = "mat_tonemap_force_scale"
DRAW_PARTICLES_CVAR = "r_drawparticles"
EXPOSURE_PIN_MIN, EXPOSURE_PIN_MAX = 0.1, 4.0


def _reported_forward_seek(output, target):
    reports = re.findall(
        r"Demo Skipping:\s*skipping forward to demo tick (\d+)\s+"
        r"\(game tick (\d+)\)\s+from current (\d+)\s+\((\d+)\)",
        output, re.IGNORECASE)
    if len(reports) != 1:
        return False
    requested, game_target, previous, game_previous = map(int, reports[0])
    return (requested == target and 0 <= previous < requested <= 0x7fffffff
            and 0 <= game_previous <= game_target <= 0x7fffffff
            and game_target - game_previous == requested - previous)


class CameraPositionError(RuntimeError):
    """A measured position response failed, eligible for one paused refresh."""


class StartupTimeout(RuntimeError):
    """A bounded startup wait reached its deadline.

    Callers that own a longer policy (the verified preload, for example) catch
    this to tell a slow machine apart from a wedged one. Every other failure
    inside ``_startup_wait`` keeps its own message and is never extended.
    """


class PreloadUnavailableError(RuntimeError):
    """Deadlock's hideout intro/preload could not be verified.

    Verified automatic startup fails closed in that state; the game session
    stays open so the replay can be loaded through the explicit manual path,
    including that path's unverified load for a machine that is simply slower
    than the reviewed preload window.
    """


class StartupAcknowledgementRequired(PreloadUnavailableError):
    """The intro never began; ask the user to check the game's startup screen."""


class Controller(DemoWorkspaceMixin, FastReplayMixin, StageModeMixin, ReplayWarmupMixin, LayerModesMixin, ExportTimingMixin, PausedFlightMixin, GameUiHandoffMixin):
    def __init__(self, log_callback=None):
        self._log_callback = log_callback
        self._fast = None
        self._session = None
        self._native_active = False
        self._native_manual = False
        self._seek_relief = True
        self._game_ui_visible = False
        self._game_ui_restore = {}
        self._game_hero_restore = None
        self._replay_hud_restore = {}
        self._replay_hud_session = None
        self._show_replay_hud = False
        self._follow_transaction = None
        self._follow_monitor = None
        self._follow_session = None
        self._follow_demo = None
        self._follow_active = False
        self._follow_mode_original = None
        self._follow_mode_session = None
        self._follow_settings = None
        self._participant_follow = None
        self._console_open = None
        self._native_last_status = {}
        self._native_handoff_details = {}
        self._native_pause_intent = None
        self._external_pause_mismatch = None
        self._console = None
        self._replay_camera_monitor = None
        self._replay_camera_session = None
        self._protocol = "netcon"
        self._port = 29090
        self._demo = None
        self._stage_map = None
        self._stage_restore = {}
        self.lens_cvar = ASPECT_CVAR
        self.standard_aspect = STANDARD_ASPECT
        self._aspect_capture = {}
        self._restore = {}
        self._demo_speed_changed = False
        self._chosen_speed = 1.0
        self._speed_owned = False
        self._playback_restore = {}
        self._active_camera_kind = None
        self._active_hud_preset = None
        self._dof_shader_restore = {}
        self._layer_hidden = None
        self._layer_modes_clean_session = None
        self._aov_pass_session = None
        self._near_opacity_restore = {}
        self._no_pop_in_restore = {}
        self._ae_lock_restore = {}
        self._exposure_pin_restore = {}
        self._exposure_pin_value = 0.0
        self._particles_hidden_restore = {}
        self._seasonal_snow_restore = {}
        self._classic_map_no_snow = False
        self._fx_filter = None
        self._healthbar_restore = {}
        self._healthbar_show_restore = {}
        self._healthbar_show_targets = {}
        self._healthbars_hidden = False
        self._overhead_bars_layer_restore = None
        self._look_restore = {}
        self._glow_disabled = False
        self._debug_view = DebugViewState()
        self._playback_details = None
        self._playback_metrics = {}
        self._playback_samples = deque(maxlen=256)
        self._paused_samples = deque(maxlen=256)
        self._recent_camera_targets = deque(maxlen=64)
        self._next_camera_readback = 0.0
        self._camera_drift_samples = 0
        self._last_seek_details = {}
        self._applied_pose = None
        self._camera_offset = dict.fromkeys(CAMERA_AXES, 0.0)
        self._camera_calibration = {}
        self._paused_pose = None
        self._paused_tick = None
        self._paused_details = {}
        self._paused_cancelled = None
        self._probe_result = {}
        self._probe_failure = None
        self._last_output = {}
        self._launch_attempt = None
        self._unlocker_pid = None
        self._startup_evidence = {}
        self._replay_requested = False
        self._replay_recovery_active = False
        self._replay_warmup_active = False
        self._replay_recovery = {}
        self._replay_header = {}
        self._game_build = None
        self._recording_replay = None
        self._recording_warmup = None
        self._recording_pending = False
        self._stop_event = threading.Event()
        self._thread = None
        self._state_lock = threading.RLock()
        self._op_lock = threading.RLock()
        self._state = dict(connected=False, playing=False, shot_finished=False, playback_error=None, recording_generation=0,
                           time=0.0, tick=None, total_ticks=None,
                           paused_camera=False, paused_flight=False, paused_tick=None,
                           startup_stage="not_launched",
                           message="Launch the hideout, connect and initialize the unlocker before loading your replay.")

    _SHADER_LOADING_STAGES = frozenset((
        "preloading",
        "preload_ready",
        "loading_replay",
        "waiting_replay_camera",
        "checking_camera",
        "loading_stage",
        "entering_editor",
    ))

    def _publish_shader_loading(self, loading):
        bridge = self._native_bridge()
        publish = getattr(bridge, "configure_shader_loading", None)
        if callable(publish):
            try:
                try:
                    publish(bool(loading), stage=bool(self._stage_map))
                except TypeError:
                    publish(bool(loading))
            except (RuntimeError, ValueError, OSError):
                LOG.debug("Startup notice unavailable", exc_info=True)

    def _message(self, message, **changes):
        if changes.get("playing"):
            changes.setdefault("shot_finished", False)
        with self._state_lock:
            self._state.update(message=message, **changes)
        if "startup_stage" in changes:
            self._publish_shader_loading(changes["startup_stage"] in self._SHADER_LOADING_STAGES)
        LOG.info(message)
        if self._log_callback:
            self._log_callback(message)

    def status(self):
        with self._state_lock:
            state = dict(self._state)
        alive = self._alive()
        state["connected"] = bool(console_connected(self._console) and alive)
        state["unlocker_ready"] = bool(alive and self._unlocker_pid == self._session.pid)
        state["camera_backend"] = "native" if self._native_bridge() is not None else "console"
        state["native_holding"] = self._native_active and not state.get("playing", False)
        state["native_editor_active"] = self._native_manual
        state["scene_appearance_flags"] = _scene_appearance_flags(self)
        state["exposure_pin"] = float(self._exposure_pin_value) if self._exposure_pin_restore else 0.0
        state["debug_view"] = self._debug_view.current if alive else DEBUG_VIEW_DEFAULT
        state["game_ui_visible"] = self._game_ui_visible
        state["health_panel_restore_pending"] = self._game_ui_restore.get(OWN_HEALTH_HUD) == 0
        state["game_follow_active"] = self._follow_active
        state["hero_take_recording"] = self.hero_take_recording_active()
        state["replay_lift_state"] = int(getattr(self, "_replay_lift_state", 0) or 0)
        participant = self._participant_follow_current() if alive else None
        state["participant_follow_player_id"] = participant['identifier'] if participant is not None else None
        state["game_running"] = alive
        state["stage_map"] = self._stage_map
        if self._last_seek_details:
            state["last_seek"] = {
                "target_tick": self._last_seek_details.get("target_tick"),
                "actual_tick": self._last_seek_details.get("actual_tick", self._last_seek_details.get("target_tick")),
                "verified": bool(self._last_seek_details.get("verified")),
                "elapsed_ms": self._last_seek_details.get("elapsed_ms"),
                "boundary": self._last_seek_details.get("boundary"),
            }
        if self._session and not alive:
            exit_code = self._session.process.poll()
            state.update(playing=False, paused_flight=False, paused_camera=False,
                         native_editor_active=False, native_holding=False,
                         game_follow_active=False, game_ui_visible=False)
            recovered = getattr(self, '_recovered_session', None) is self._session
            state["startup_stage"] = "game_closed" if exit_code == 0 or recovered else "failed"
            if (self._launch_attempt or {}).get("status") != "failed":
                state["message"] = ("Deadlock closed. Launch another editing session to continue."
                                    if exit_code == 0 else
                                    f"Deadlock exited (code {exit_code}). Launch another replay; your shot is still open. "
                                    "Export diagnostics if this was unexpected.")
        return state

    def _alive(self):
        return bool(self._session and self._session.process.poll() is None)

    def game_pid(self):
        return self._session.pid if self._alive() else None

    def deployment_directory(self):
        overlay = getattr(self._session, "overlay_dir", None) if self._session else None
        if overlay is None:
            return None
        return Path(overlay) / "cvar_unlocker" / "bin" / "win64"

    def movie_output_context(self):
        import hashlib
        from .file_ops import _plain_ancestors
        from .movie_audio import MovieOutputContext
        from .session_cleanup import _marker
        with self._op_lock:
            self._require_connection()
            session, demo, console = self._session, self._demo, self._console
            stage = self._stage_map
            pid, directory, overlay = session.pid, session.session_dir, session.overlay_dir
            paths = launcher.validate_game(session.command[0])
            record = launcher._load_record(directory)
            marker = _marker(overlay, paths, directory)
            root = overlay / 'cvar_unlocker' / 'movie'
            mod = root.parent
            if not _plain_ancestors(mod) or not mod.is_dir():
                raise RuntimeError("The owned movie audio MOD directory is unavailable.")
            mod_info = mod.stat()
            mod_identity = (mod_info.st_dev, mod_info.st_ino)
            baseline_path = launcher.EDITING_ROOT / 'gameinfo.gi'
            if not _plain_ancestors(baseline_path) or not 0 < baseline_path.stat().st_size <= 1024 * 1024:
                raise RuntimeError("The movie audio editing baseline is unavailable.")
            before = baseline_path.stat()
            with baseline_path.open('rb') as stream:
                baseline = stream.read(1024 * 1024 + 1)
            after = baseline_path.stat()
            if (len(baseline) != before.st_size or len(baseline) > 1024 * 1024
                    or any(getattr(before, name) != getattr(after, name)
                           for name in ('st_dev', 'st_ino', 'st_size', 'st_mtime_ns', 'st_ctime_ns'))
                    or record.get('configuration_mode') != 'isolated_editing'
                    or hashlib.sha256(baseline).hexdigest() != record.get('editing_gameinfo_sha256')
                    or record.get('pid') != pid or record.get('command') != list(session.command)
                    or Path(record['overlay_dir']) != overlay
                    or (record.get('selected_demo') is not None if stage
                        else demo is None or record.get('selected_demo') != str(demo))):
                raise RuntimeError("The movie audio launch identity could not be verified.")
            editing = baseline.decode('utf-8')
            mounts = record.get('carried_addon_mounts', [])
            if (not isinstance(mounts, list) or any(
                    not isinstance(entry, dict) or not isinstance(entry.get('key'), str)
                    or not isinstance(entry.get('path'), str) for entry in mounts)):
                raise RuntimeError("The movie audio launch mounts could not be verified.")
            if mounts:
                backup = directory / record['backup_name']
                try:
                    if not _plain_ancestors(backup) or not 0 < backup.stat().st_size <= 1024 * 1024:
                        raise ValueError('unavailable original configuration')
                    with backup.open('rb') as stream:
                        original = stream.read(1024 * 1024 + 1)
                    if (len(original) > 1024 * 1024
                            or hashlib.sha256(original).hexdigest() != record['original_sha256']):
                        raise ValueError('changed original configuration')
                    editing = launcher.merge_addon_mounts(
                        original.decode('utf-8'), editing,
                        [(entry['key'], entry['path']) for entry in mounts])
                except (OSError, ValueError) as exc:
                    raise RuntimeError("The movie audio original configuration could not be verified.") from exc
            patched = launcher.make_gameinfo(editing, overlay.name, isolated_settings=True)
            mods = [entry for entry in launcher._search_paths_entries(launcher._parse(patched))
                    if entry.key.value.casefold() == 'mod']
            if (hashlib.sha256(patched.encode('utf-8')).hexdigest() != record['patched_sha256']
                    or not mods or mods[0].value.value != overlay.name + '/cvar_unlocker'):
                raise RuntimeError("The movie audio primary MOD path could not be verified.")
            fields = ('pid', 'command', 'overlay_dir', 'original_sha256', 'patched_sha256',
                      'editing_gameinfo_sha256', 'configuration_mode', 'selected_demo', 'carried_addon_mounts')
            identity = {name: record.get(name) for name in fields}

            def verify_owner(controller):
                with self._op_lock:
                    if (controller is not self or self._session is not session or self._demo != demo
                            or self._stage_map != stage
                            or self._console is not console or session.pid != pid or session.process.pid != pid
                            or session.overlay_dir != overlay or session.session_dir != directory):
                        raise RuntimeError("The movie audio session changed; its files were kept.")
                    self._require_connection()
                    current = launcher._load_record(directory)
                    if ({name: current.get(name) for name in fields} != identity
                            or _marker(overlay, paths, directory) != marker
                            or not _plain_ancestors(mod) or not mod.is_dir()):
                        raise RuntimeError("The movie audio output owner changed; its files were kept.")
                    info = mod.stat()
                    if (info.st_dev, info.st_ino) != mod_identity:
                        raise RuntimeError("The movie audio MOD directory changed; its files were kept.")

            verify_owner(self)
            return MovieOutputContext(root, verify_owner)

    _CRASH_EXIT_WAIT_SECONDS = 0.5

    def _require_connection(self):
        if self._session is not None and self._session.process.poll() is not None:
            # The OS closes the netcon socket when Deadlock crashes. Report the
            # process exit and the likely replay cause instead of a raw socket
            # message or the separate-launch wording.
            raise RuntimeError(self._game_death_message("Dolly was running a console command"))
        if not self._alive():
            raise RuntimeError("Launch the local replay from Dolly first. Connections to separately launched games are disabled.")
        if not console_connected(self._console):
            if self._session is not None:
                wait = getattr(self._session.process, "wait", None)
                if callable(wait):
                    try:
                        wait(timeout=self._CRASH_EXIT_WAIT_SECONDS)
                    except subprocess.TimeoutExpired:
                        pass
                if self._session.process.poll() is not None:
                    raise RuntimeError(self._game_death_message("Dolly was running a console command"))
            raise RuntimeError("The console is disconnected. Use Connect after Deadlock finishes loading.")

    def _game_death_message(self, context):
        """Report a dead game process without inferring replay damage.

        The console socket is closed by the operating system when Deadlock
        crashes, so a raw WinError 10054 hides the real event. Neither that
        socket error, an access violation nor unequal replay/client build
        numbers establishes the cause. Include known identities for diagnosis;
        a current, complete replay can also expose a game UI fault during seek.
        """
        exit_code = self._session.process.poll() if self._session else None
        if exit_code is None:
            reason = "Deadlock stopped responding"
        elif exit_code == 0:
            reason = "Deadlock closed"
        else:
            reason = f"Deadlock crashed (exit code {exit_code}, 0x{exit_code & 0xFFFFFFFF:08X})"
        fatal = None
        steam_failed = False
        directory = getattr(self._session, "session_dir", None)
        if directory:
            from .game_logging import fatal_error, steam_startup_failure
            if exit_code:
                fatal = fatal_error(directory)
            if not fatal and (not self._replay_requested or context in (
                    "waiting for the game console", "waiting for hideout readiness")):
                steam_failed = steam_startup_failure(directory)
        if steam_failed:
            return (f"{reason} while {context}. Deadlock reported 'Steam needs to be running' "
                    "while initializing the game client. Fully exit Steam (Steam > Exit, and end "
                    "any remaining steam.exe in Task Manager), reopen Steam signed in, make sure "
                    "Steam and Dolly run at the same permission level (neither mismatched as "
                    "Administrator), and launch Deadlock once from Steam if needed before retrying."
                    + self._crash_suffix())
        if fatal and "Source2ServerConfig001" in fatal:
            from .game_logging import unlocker_failure_advice, unlocker_load_failure
            overlay = getattr(self._session, "overlay_dir", None)
            failure = unlocker_load_failure(
                getattr(self._session, "session_dir", None),
                Path(overlay) / "cvar_unlocker" / "bin" / "win64" if overlay else None)
            return (f"{reason} while {context}. {unlocker_failure_advice(failure)} "
                    "Your shot remains available." + self._crash_suffix())
        if fatal:
            repair = ("In Steam, right-click Deadlock > Properties > Installed Files > Verify integrity "
                      "of game files, then launch the replay again."
                      if "corrupt" in fatal.lower() or "verify integrity" in fatal.lower()
                      else "Export diagnostics if this keeps happening.")
            return (f"{reason} while {context}. Deadlock reported: {fatal} {repair} "
                    "Your shot remains available." + self._crash_suffix())
        if (not self._replay_requested or
                context in ("waiting for the game console", "waiting for hideout readiness")):
            message = (f"{reason} while {context}. The game exited before the selected replay "
                       "was loaded. Inspect the startup error or game dump before retrying.")
            if self._session is not None and getattr(self._session, "native", None) is not None:
                message += (" If you use an in-game overlay such as U.GG, try fully exiting it "
                            "(including from the system tray) before the next launch. To compare, "
                            "select Console (legacy) as the camera driver before a new "
                            "session; Native camera, in-game editor and layers are unavailable in that mode.")
            return message + self._crash_suffix()
        header = self._replay_header
        recorded_build = header.get("build_num")
        message = (f"{reason} while {context}. This does not establish that the replay is "
                   "damaged or incompatible. Export diagnostics so the game dump and session logs "
                   "can be checked. Your shot remains available.")
        details = ", ".join(str(part) for part in (
            header.get("name"),
            f"recorded on game build {recorded_build}" if recorded_build is not None else None,
            f"map {header['map_name']}" if header.get("map_name") else None) if part)
        if details:
            message += f" Selected replay: {details}."
        if self._game_build is not None:
            message += f" Installed game build: {self._game_build}."
        return message + self._crash_suffix()

    def _session_start_epoch(self):
        try:
            session = self._session
            name = Path(session.session_dir).name if session is not None else ""
            match = re.fullmatch(r"(\d{8}_\d{6})_[0-9a-f]{10}", name, re.IGNORECASE)
            if match is None:
                return None
            return datetime.strptime(match[1], "%Y%m%d_%H%M%S").replace(tzinfo=timezone.utc).timestamp()
        except (AttributeError, OSError, TypeError, ValueError, OverflowError):
            return None

    def _crash_suffix(self):
        try:
            session = self._session
            started = self._session_start_epoch()
            if session is None or not session.command or started is None:
                return ""
            from .crash_dumps import analyse, engine_console_oom_hint, known_crash_hint
            oom_hint = engine_console_oom_hint(Path(session.session_dir) / "engine_console.log")
            executable = Path(session.command[0])
            game = executable.parents[2] if len(executable.parents) > 2 else executable.parent
            candidates = []
            for folder in (game / "bin" / "win64", game / "citadel" / "crash"):
                if folder.is_dir():
                    candidates.extend(path for path in folder.glob("*.mdmp")
                                      if path.is_file() and path.stat().st_mtime >= started)
            if not candidates:
                return f" {oom_hint}" if oom_hint else ""
            newest = max(candidates, key=lambda path: path.stat().st_mtime)
            report = analyse(newest)
            if not report:
                return f" {oom_hint}" if oom_hint else ""
            module = str(report.get("faulting_module") or "unknown module")
            offset = report.get("module_offset")
            access = report.get("access_address")
            access_kind = str(report.get("access") or "access")
            parts = [f"Recent dump {newest.name} (not matched to this process): {module}"
                     + (f"+{offset}" if offset else "")]
            if access:
                parts.append(f"{access_kind} at {access}")
            suffix = " " + ", ".join(parts) + "."
            hint = oom_hint or known_crash_hint(report)
            return suffix + " " + hint if hint else suffix
        except Exception:  # noqa: BLE001 - diagnostics must never mask the crash
            return ""

    def _game_exit_message(self, command, detail):
        cleaned = str(command).strip().splitlines()[0][:80] if str(command).strip() else "a console command"
        return self._game_death_message(f"Dolly was running '{cleaned}'") + f" Console reported: {detail}"

    def _recorded_replay_build(self):
        header = self._replay_header if isinstance(self._replay_header, dict) else {}
        match = re.search(r"citadel_v(\d+)", str(header.get("game_directory") or ""), re.IGNORECASE)
        return int(match.group(1)) if match else None

    def _wait_for_crash_after_console_drop(self, context, *, cancel_event=None, session=None):
        session = self._session if session is None else session
        if session is None or self._session is not session:
            return None
        deadline = time.monotonic() + 3.0
        waiter = cancel_event if cancel_event is not None else threading.Event()
        while True:
            self._check_startup_cancelled(cancel_event)
            if self._session is not session:
                return None
            exit_code = session.process.poll()
            if self._session is not session:
                return None
            if exit_code is not None:
                return self._game_death_message(context)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            waiter.wait(min(0.05, remaining))

    def _can_batch_console(self) -> bool:
        """True when ``ConsoleClient.request_batch`` can run without bypassing overrides."""
        console = self._console
        if console is None or not callable(getattr(console, "request_batch", None)):
            return False
        if "_request" in self.__dict__ or "_console_request" in self.__dict__:
            return False
        if (type(self)._request is not Controller._request
                or type(self)._console_request is not Controller._console_request):
            return False
        return True

    def _request_batch(self, commands, timeout=3.0, allow_error=False, allow_truncated=False):
        cmds = tuple(commands)
        if not cmds:
            return []
        if (len(cmds) == 1 or not self._can_batch_console()
                or (self._fast is not None and any(self._fast_routes(cmd) for cmd in cmds))):
            return [self._request(cmd, timeout=timeout, allow_error=allow_error,
                                  allow_truncated=allow_truncated)
                    for cmd in cmds]
        self._require_connection()
        for cmd in cmds:
            self._silence_interface_cue(cmd)
        extra = {"allow_truncated": True} if allow_truncated else {}
        try:
            outputs = self._console.request_batch(cmds, timeout=timeout, **extra)
        except ConsoleError as exc:
            if not self._alive():
                raise RuntimeError(self._game_exit_message(cmds[0], exc)) from exc
            raise
        for cmd, output in zip(cmds, outputs):
            key = cmd.split(";", 1)[0][:160]
            self._last_output[key] = output[-32000:]
            LOG.debug("%s\n%s", cmd, output)
            if not allow_error:
                error = error_text(output)
                if error:
                    raise RuntimeError(error)
        return outputs

    def _console_commands_available(self, names, timeout=2.0):
        items = tuple(names)
        if not items:
            return {}
        if ("_console_command_available" not in self.__dict__
                and type(self)._console_command_available is Controller._console_command_available
                and self._console is not None
                and callable(getattr(self._console, "supports_batch", None))):
            try:
                return self._console.supports_batch(items, timeout)
            except (ConsoleError, TypeError):
                pass
        return {name: self._console_command_available(name, timeout) for name in items}

    def _request(self, command, timeout=3.0, allow_error=False, completion_patterns=None,
                 allow_truncated=False):
        if self._fast is not None and self._fast_routes(command):
            self._require_connection()
            return self._fast_request(command, timeout=timeout, allow_error=allow_error,
                                      completion_patterns=completion_patterns,
                                      allow_truncated=allow_truncated)
        return self._console_request(command, timeout=timeout, allow_error=allow_error,
                                     completion_patterns=completion_patterns,
                                     allow_truncated=allow_truncated)

    def _console_request(self, command, timeout=3.0, allow_error=False, completion_patterns=None,
                         allow_truncated=False):
        self._require_connection()
        self._silence_interface_cue(command)
        extra = {"allow_truncated": True} if allow_truncated else {}
        try:
            if completion_patterns is None:
                output = self._console.request(command, timeout=timeout, **extra)
            else:
                output = self._console.request(command, timeout=timeout,
                                               completion_patterns=completion_patterns,
                                               **extra)
        except ConsoleError as exc:
            if not self._alive():
                raise RuntimeError(self._game_exit_message(command, exc)) from exc
            raise
        camera_frame = command.startswith("spec_goto ")
        key = "camera_frame" if camera_frame else command.split(";", 1)[0][:160]
        self._last_output[key] = output[-32000:]
        if camera_frame:
            self._last_output["last_camera_command"] = command
        else:
            LOG.debug("%s\n%s", command, output)
        error = error_text(output)
        if error and not allow_error:
            raise RuntimeError(error)
        return output

    def _silence_interface_cue(self, command):
        """Decline the game's interface cue for Dolly's own replay pause/resume.

        Deadlock plays a stock interface ping whenever a replay pauses or resumes,
        and there is no setting that turns it off. Dolly is the one issuing those
        commands, so it arms a short window in the sound bridge first -- and waits
        for that arm to be acknowledged, because the worker picks commands up on
        its own cadence while the pause lands on the game's next frame. Best
        effort by design: a build or a session without the sound hooks simply
        keeps the cue, and nothing here may delay or fail the pause itself.
        """
        if "demo_pause" not in command and "demo_resume" not in command:
            return
        self._trace_interface_voices()
        silence = getattr(self._native_bridge(), "silence_ui", None)
        if not callable(silence):
            return
        armed = bool(silence())
        if getattr(self, "_interface_silence_state", None) != armed:
            self._interface_silence_state = armed
            LOG.info("Interface cue silence %s for the replay pause/resume window.",
                     "armed" if armed else "unavailable; the game's own cue still plays")

    def _trace_interface_voices(self):
        """Development only: write the sound events around one pause to a CSV.

        Enabled with DOLLY_TRACE_UI_VOICES=1. The native hook that Dolly already
        installs for clip audio records every started voice with its soundevent
        name and asset path, so this identifies a cue by name instead of guessing
        it from its path. The file is rewritten for each traced transition.
        """
        if os.environ.get("DOLLY_TRACE_UI_VOICES") != "1":
            return
        bridge = self._native_bridge()
        start = getattr(bridge, "start_source_audio", None)
        stop = getattr(bridge, "stop_source_audio", None)
        if not callable(start) or not callable(stop):
            return
        path = os.path.join(tempfile.gettempdir(), "dolly-ui-voice-trace.csv")
        try:
            for name in (path, path + ".state.csv"):
                if os.path.exists(name):
                    os.remove(name)
            start(path)
        except Exception as exc:
            LOG.info("Interface voice trace could not start: %s", exc)
            return

        def finish():
            try:
                stop()
                LOG.info("Interface voice trace written to %s", path)
            except Exception as exc:
                LOG.info("Interface voice trace could not finish: %s", exc)

        threading.Timer(.6, finish).start()

    def _require_demo(self, require_tick=True, *, timeout=3):
        if self._stage_map:
            return self._require_stage(require_tick, timeout=timeout)
        if self._fast is not None and self._fast.attached:
            return self._fast_demo(require_tick)
        output = self._request("demo_goto", allow_error=True, timeout=timeout)
        return self._resolve_demo(output, require_tick)

    def _resolve_demo(self, output, require_tick=True):
        try:
            current = parse_demo_tick(output)
        except ValueError:
            current = None
        if current is not None and not current.get("playing"):
            raise RuntimeError("A local demo must be playing. Load the selected replay, then check camera support.")
        if current and current.get("name"):
            result = current
        else:
            result = parse_demo_info(self._request("demo_info", allow_error=True))
            if current and result.get("playing"):
                result.update(tick=current["tick"], total_ticks=current.get("total_ticks"))
        if not result.get("playing"):
            raise RuntimeError("A local demo must be playing. Load the selected replay, then reconnect/probe.")
        if not self._demo or not self._same_replay(result.get("name")):
            raise RuntimeError("The open replay is different from the local .dem chosen for this launch. Restart through Dolly with the intended file.")
        with self._state_lock:
            self._state["tick"] = int(result["tick"]) if result.get("tick") is not None else None
            self._state["total_ticks"] = result.get("total_ticks")
        if require_tick and result.get("tick") is None:
            raise RuntimeError("The replay is recognized, but its current tick was not reported. Export diagnostics before normal playback, or explicitly select Frozen preview.")
        return result

    def replay_tick_rate(self):
        if self._demo:
            info = (read_demo_file_info(self._demo)
                    if packet_index is _DEFAULT_PACKET_INDEX
                    else packet_index(self._demo))
            if info is not None and info.tick_rate:
                return float(info.tick_rate)
        if isinstance(self._probe_result, dict):
            demo = self._probe_result.get("demo")
            candidates = (
                self._probe_result.get("replay_tick_rate"),
                demo.get("tick_rate") if isinstance(demo, dict) else None,
            )
            for rate in candidates:
                if (isinstance(rate, (int, float)) and not isinstance(rate, bool)
                        and math.isfinite(rate) and rate > 0):
                    return float(rate)
        return None

    def _replay_tick_rate_warning(self, project):
        detected = self.replay_tick_rate()
        if detected is None or tick_rates_match(detected, project.tick_rate):
            return None
        LOG.warning("Replay tick rate %.3f does not match the shot's %.3f", detected, project.tick_rate)
        return (f"This replay runs at {detected:.3g} ticks/second but the shot uses "
                f"{project.tick_rate:g}; replay-timed camera arrival times will not line up. "
                "Retime the shot to this replay in Shot settings.")

    def _replay_begun(self, minimum_tick=2):
        """Require the replay to apply its first full packet before pausing.

        A freshly loaded replay exposes tick 0 while it is still reconstructing
        its initial full update. Seeking back across that boundary in that state
        is what fataled Deadlock on replays this build could not reconstruct.
        Real playback has started once the demo tick advances past the first
        packet. Returns the demo status, or None while it is still starting.
        """
        try:
            info = self._require_demo()
        except (RuntimeError, ValueError):
            if not self._alive():
                raise
            return None
        tick = info.get("tick")
        if tick is None or int(tick) < int(minimum_tick):
            return None
        return info

    def launch(self, game_path, demo_path, protocol="netcon", *, native=False, launch_options="", graphics_profile="", allow_mod_overrides=False, nvidia_dlss=False, stage=None, skip_game_mods=False, classic_map_no_snow=False, custom_map=None):
        with self._op_lock:
            self._refuse_second_launch()
            self._launch_attempt = {
                "game_path": str(game_path),
                "demo_path": str(demo_path or ""),
                "protocol": str(protocol),
                "status": "requested",
            }
            if launch_options:
                self._launch_attempt["launch_options"] = str(launch_options)
            if graphics_profile:
                self._launch_attempt["graphics_profile"] = str(graphics_profile)
            if native:
                self._launch_attempt["camera_backend"] = "native"
            if allow_mod_overrides:
                self._launch_attempt["allow_mod_overrides"] = True
            if skip_game_mods:
                self._launch_attempt["skip_game_mods"] = True
            if classic_map_no_snow:
                self._launch_attempt["classic_map_no_snow"] = True
            if nvidia_dlss:
                self._launch_attempt["nvidia_dlss"] = True
            if stage is not None:
                self._launch_attempt["stage_map"] = str(stage)
            if custom_map is not None:
                self._launch_attempt["custom_map"] = str(getattr(custom_map, "map_name", custom_map))
            LOG.info("Launch requested: %s", self._launch_attempt)
            try:
                extra_options = {}
                if skip_game_mods:
                    extra_options["skip_game_mods"] = True
                if classic_map_no_snow:
                    extra_options["classic_map_no_snow"] = True
                if custom_map is not None:
                    extra_options["custom_map"] = custom_map
                result = self._launch(game_path, demo_path, protocol, native=native, launch_options=launch_options,
                                      graphics_profile=graphics_profile,
                                      allow_mod_overrides=allow_mod_overrides, nvidia_dlss=nvidia_dlss,
                                      stage=stage, **extra_options)
            except Exception as exc:
                self._launch_attempt.update(status="failed", error=str(exc), error_type=type(exc).__name__)
                LOG.exception("Launch failed")
                self._message("Launch failed: " + str(exc), startup_stage="failed")
                raise
            self._launch_attempt.update(status="started", pid=result["pid"], session_dir=result["session_dir"])
            return result

    def _refuse_second_launch(self):
        if self._alive():
            raise RuntimeError("Close the existing Dolly game session before launching again.")

    def _launch(self, game_path, demo_path, protocol, *, native=False, launch_options="", graphics_profile="", allow_mod_overrides=False, nvidia_dlss=False, stage=None, skip_game_mods=False, classic_map_no_snow=False, custom_map=None):
        with self._op_lock:
            if protocol not in ("vconsole", "netcon"):
                raise ValueError("Unknown console protocol.")
            if stage is not None:
                from .stage_mode import validate_stage_map
                stage = validate_stage_map(stage, allow_custom=custom_map is not None)
                if demo_path:
                    raise ValueError("A Stage session does not open a replay.")
                if not native:
                    raise ValueError("Stage mode needs the Native camera driver.")
                path = None
            else:
                if not demo_path:
                    raise ValueError("Choose a local .dem file before launching.")
                path = Path(demo_path).resolve()
                if not path.is_file() or path.suffix.lower() != ".dem":
                    raise ValueError("Choose an existing, decompressed .dem replay file.")
                if custom_map is None:
                    try:
                        from . import custom_maps, stage_mode as _sm
                        hdr = replay_header(path)
                        demo_map = str((hdr or {}).get("map_name") or "").strip().lower()
                        if demo_map and demo_map not in _sm.STAGE_MAPS:
                            custom_map = custom_maps.find_custom_map_for_name(
                                demo_map, allow_mod_overrides=allow_mod_overrides
                            )
                    except Exception as exc:
                        self._log(f"Custom map auto-discovery skipped for {path.name}: {exc}")
            if self._alive():
                raise RuntimeError("Close the existing Dolly game session before launching again.")
            if self._session and not self._alive():
                self.recover_dead_session()
            self.disconnect()
            options = {"native": True} if native else {}
            if launch_options:
                options["launch_options"] = launch_options
            if allow_mod_overrides:
                options["allow_mod_overrides"] = True
            if skip_game_mods:
                options["skip_game_mods"] = True
            if classic_map_no_snow:
                options["classic_map_no_snow"] = True
            if custom_map is not None:
                options["custom_map"] = custom_map
            if graphics_profile:
                options["graphics_profile"] = graphics_profile
            if nvidia_dlss:
                options["nvidia_dlss"] = True
            self._recording_replay = None
            self._recording_warmup = None
            self._session = launcher.launch(game_path, str(path) if path is not None else None,
                                            port=self._port, protocol=protocol, **options)
            self._native_active = False
            self._native_manual = False
            self._game_ui_visible = False
            self._game_ui_restore.clear()
            self._game_hero_restore = None
            self._near_opacity_restore.clear()
            self._no_pop_in_restore.clear()
            self._ae_lock_restore.clear()
            self._exposure_pin_restore.clear()
            self._exposure_pin_value = 0.0
            self._particles_hidden_restore.clear()
            self._seasonal_snow_restore.clear()
            self._snow_cvar_restore = None
            self._world_shadow_restore = None
            self._world_shadow_cheats_owned = False
            self._classic_map_no_snow = bool(classic_map_no_snow)
            self._healthbar_restore.clear()
            self._healthbar_show_restore.clear()
            self._healthbar_show_targets.clear()
            self._healthbars_hidden = False
            self._overhead_bars_layer_restore = None
            self._look_restore.clear()
            self._debug_view.reset_local()
            self._aov_pass_session = None
            self._console_open = None
            self._native_last_status = {}
            self._native_handoff_details = {}
            self._demo = path
            self._stage_map = stage
            self._stage_restore = {}
            self._stage_particles_hidden_at = None
            self._protocol = protocol
            self._invalidate_probe()
            self._restore.clear()
            self._playback_restore.clear()
            self._active_camera_kind = None
            self._active_hud_preset = None
            self._dof_shader_restore.clear()
            self._playback_details = None
            self._playback_metrics = {}
            self._applied_pose = None
            self._aspect_capture = {}
            self._demo_speed_changed = False
            self._speed_owned = False
            self._last_output.clear()
            self._unlocker_pid = None
            self._startup_evidence = {}
            self._replay_requested = False
            self._replay_header = {}
            self._game_build = None
            with self._state_lock:
                self._state.update(time=0.0, tick=None, total_ticks=None)
            self._message("Deadlock launched with -dev -insecure. Wait until the hideout is fully loaded, then Connect and Initialize unlocker. The replay has not been loaded.", startup_stage="waiting_hideout")
            return {"pid": self._session.pid, "session_dir": str(self._session.session_dir),
                    "camera_backend": "native" if native else "console"}

    def connect(self):
        with self._op_lock:
            if not self._alive():
                raise RuntimeError("Use Launch first. Dolly only connects to its own running development session.")
            try:
                self.stop()
            except Exception as exc:
                if self._console is not None and self._console.is_connected:
                    raise
                # A worker still unwinding would run its playback cleanup
                # through the new connection, outside the operation lock.
                if self._thread is not None and self._thread.is_alive():
                    raise
                LOG.warning("Stop/restore before reconnecting remains pending: %s", exc)
            self._reset_camera_position()
            if self._console:
                self._console.close()
            if not self._session.owns_console_port():
                self._console = None
                raise RuntimeError("The launched Deadlock process does not yet own the console port. Wait for loading to finish and retry. If it persists, export diagnostics and test the other console protocol in a new launch.")
            console_options = {}
            session_dir = getattr(self._session, "session_dir", None)
            if session_dir is not None:
                from .game_logging import CONSOLE_LOG
                console_options["transcript_path"] = Path(session_dir) / CONSOLE_LOG
            console = ConsoleClient(protocol=self._protocol, **console_options)
            try:
                console.connect(host="127.0.0.1", port=self._port, timeout=3)
                self._console = console
                self._request("echo DOLLY_CONNECTION_READY")
                self._capture_game_build()
                self._undo_debug_view_after_reconnect()
            except Exception:
                console.close()
                self._console = None
                raise RuntimeError("Could not establish the game console connection. Wait for loading to finish and retry. If it still fails, export diagnostics; this build's console launch flags need checking.") from None
            bridge = self._native_bridge()
            if bridge is not None:
                try:
                    bridge.configure_editor(enabled=True, owner="disabled")
                except (RuntimeError, ValueError, OSError):
                    LOG.warning("Could not enable in-game editor input before camera setup")
            ready = self._unlocker_pid == self._session.pid
            self._message("Connected. The unlocker was initialized in this game process; load your replay or check camera support." if ready else "Connected. Once you are in the fully loaded hideout, click Initialize unlocker before loading the replay.",
                          connected=True, startup_stage=("loading_replay" if self._replay_requested else "unlocker_ready") if ready else "connected")
            return self.status()

    @staticmethod
    def _check_startup_cancelled(cancel_event):
        if cancel_event is not None and cancel_event.is_set():
            raise RuntimeError("Editing startup cancelled. The launched game remains open; close it before starting again.")

    def _startup_wait(self, check, label, cancel_event, timeout=120, *, poll=.05):
        deadline = time.perf_counter() + timeout
        waiter = cancel_event if cancel_event is not None else threading.Event()
        while True:
            self._check_startup_cancelled(cancel_event)
            if not self._alive():
                exit_code = self._session.process.poll() if self._session else None
                if exit_code not in (None, 0):
                    raise RuntimeError(self._game_death_message(label) + " Export diagnostics to inspect startup.")
                raise RuntimeError("Deadlock closed while " + label + ". Export diagnostics to inspect startup.")
            session = self._session
            try:
                result = check()
            except RuntimeError as exc:
                self._check_startup_cancelled(cancel_event)
                text = str(exc).lower()
                if (self._session is session and
                        (isinstance(exc, ConsoleError) or "console is disconnected" in text
                         or "game closed the console" in text)):
                    message = self._wait_for_crash_after_console_drop(
                        label, cancel_event=cancel_event, session=session)
                    if message:
                        raise RuntimeError(message + " Export diagnostics to inspect startup.") from exc
                raise
            self._check_startup_cancelled(cancel_event)
            if result is not None and result is not False:
                return result
            if time.perf_counter() >= deadline:
                raise StartupTimeout(
                    f"Timed out after {timeout:g}s " + label
                    + ". The replay was not marked ready. Use the manual startup controls, or export "
                      "diagnostics to inspect the last recorded startup stage.")
            waiter.wait(poll)

    def _console_command_available(self, name, timeout=2.0):
        try:
            return self._console.supports(name, timeout)
        except TypeError:
            return self._console.supports(name)

    def _automatic_hideout_check(self, initial_frame):
        self._capture_game_build()
        try:
            output = self._request("demo_info", allow_error=True, allow_truncated=True)
        except ConsoleError:
            return None
        try:
            demo = parse_demo_info(output)
        except ValueError:
            return None
        if demo.get("playing") is True:
            raise RuntimeError("A replay opened before unlocker initialization. Close the game and launch again through Dolly.")
        if demo.get("playing") is not False:
            return None
        bridge = self._native_bridge()
        if bridge is not None:
            native = bridge.status()
            self._native_last_status = native
            if native.get("state") in ("fault", "unsupported"):
                raise RuntimeError("Native startup failed: " + str(native.get("message") or native["state"]))
            if native.get("demo_name"):
                return None
            rendered = int(native.get("frame_count", 0))
            if rendered <= max(0, initial_frame):
                return None
            evidence = {"method": "rendered_pre_replay_scene", "initial_frame": initial_frame,
                        "rendered_frame": rendered, "demo": demo}
        try:
            status = self._request("status", allow_error=True, allow_truncated=True)
        except ConsoleError:
            return None
        self._startup_evidence["console_status"] = str(status or "")[:4000]
        settled = self._console_hideout_evidence(status, demo)
        if settled is None:
            return None
        if bridge is None:
            evidence = settled
        else:
            evidence["settled_status"] = settled
        if bridge is not None and hasattr(bridge, "cvar_unhide_status"):
            try:
                unhide = bridge.cvar_unhide_status()
            except Exception:
                unhide = None
            if isinstance(unhide, dict) and unhide.get("direct_server_mode"):
                if not unhide.get("ready"):
                    return None
                evidence["unlocker_command_registered"] = True
                evidence["native_cvar_unhide"] = unhide
                return evidence
        available = self._console_command_available("cvar_unhide")
        if available is False:
            return None
        evidence["unlocker_command_registered"] = available is True
        return evidence

    @staticmethod
    def _console_hideout_evidence(status, demo):
        text = str(status or "")
        folded = text.casefold()
        loading = ("levelload", "prerequisite", "waiting for isserverrunning",
                   "waiting for startup resource", "waiting for first spawn")
        if any(marker in folded for marker in loading):
            return None
        if not folded.strip():
            return None
        maps = re.findall(r"(?im)^\s*(?:\[[^]\r\n]+\]\s*)*(?:map|mapname)\s*[:=]\s*[\"']?([^\s\"']+)", text)
        hideouts = [name for name in maps if "hideout" in re.split(r"[/\\_.-]", name.casefold())]
        if hideouts:
            return {"method": "named_hideout_status", "map": hideouts[0], "demo": demo}
        return {"method": "settled_status", "demo": demo}

    def _wait_dashboard_preload(self, initial_frame, cancel_event):
        """Verify a started preload, not just an idle counter or elapsed time.

        If Deadlock never shows its hideout intro and never starts the preload,
        automatic startup stops after ``PRELOAD_INTRO_STALL_SECONDS`` instead of
        waiting for a state that cannot change; the game stays open and the
        GUI offers the explicit manual replay load.

        A preload that is genuinely running is not timed out on a stopwatch: the
        reviewed job handle and lifecycle flags (and any new batch) extend the
        wait up to ``PRELOAD_MAX_SECONDS``, because one shader batch can take
        longer than the whole stall window on a slower machine, and a game
        update rebuilds the entire cache. Silence, not elapsed time, ends it.
        """
        monitor = PreloadMonitor(self._session)
        restore_hud = None
        subject = "stage" if self._stage_map else "replay"
        try:
            self._startup_evidence["preload_identity"] = monitor.identity
            self.toggle_console(False)
            hud = read_cvar_value("citadel_hud_visible", self._request("citadel_hud_visible"))
            self._startup_evidence["preload_hud"] = {
                "original": hud, "temporarily_enabled": hud == 0, "restored": hud != 0}
            if hud == 0:
                restore_hud = hud
                self._playback_restore["citadel_hud_visible"] = hud
                self._request("citadel_hud_visible 1")
            consecutive = 0
            last_message = None
            intro_notice_published = False
            observed_at = time.monotonic()
            trace = {"first": None, "changes": [], "dropped_changes": 0,
                     "observed_started": False, "observed_ready": False,
                     "observed_intro": False}
            self._startup_evidence["preload_trace"] = trace
            previous_sample = None

            def observe():
                nonlocal previous_sample
                sample = monitor.sample()
                self._startup_evidence["preload"] = sample
                trace["observed_started"] |= bool(sample.get("coherent") and sample.get("started"))
                trace["observed_ready"] |= bool(sample.get("coherent") and sample.get("ready"))
                trace["observed_intro"] |= bool(sample.get("coherent")
                                                and sample.get("intro_phase") in (1, 2, 3))
                if sample != previous_sample:
                    row = {"elapsed_seconds": round(time.monotonic() - observed_at, 3),
                           "sample": deepcopy(sample)}
                    if trace["first"] is None:
                        trace["first"] = deepcopy(row)
                    trace["changes"].append(row)
                    if len(trace["changes"]) > 64:
                        del trace["changes"][0]
                        trace["dropped_changes"] += 1
                    previous_sample = deepcopy(sample)
                return sample

            def ready():
                nonlocal consecutive, last_message, intro_notice_published
                sample = observe()
                if not sample.get("coherent"):
                    consecutive = 0
                    return None
                if not trace["observed_started"] and not trace["observed_intro"]:
                    elapsed = time.monotonic() - observed_at
                    if elapsed >= PRELOAD_INTRO_STALL_SECONDS:
                        message = (("Deadlock's hideout intro has not started. Dolly continues "
                                    "opening your stage without it.") if self._stage_map else
                                   ("Deadlock's hideout intro has not started. If a development or "
                                    "welcome screen is showing in the game, dismiss it there. Then "
                                    "choose Check startup again in Dolly to repeat the normal checks "
                                    "and open the same selected replay. The game session stays open."))
                        self._startup_evidence["preload_unavailable"] = {
                            "reason": "intro_never_started",
                            "waited_seconds": round(elapsed, 3),
                            "last_sample": deepcopy(sample)}
                        self._message(message, startup_stage="preload_unavailable")
                        raise StartupAcknowledgementRequired(message)
                if not sample["started"]:
                    message = ("waiting_preload_intro", "Check Deadlock for a development or welcome "
                               "screen and dismiss it in the game. Dolly is waiting for the hideout "
                               f"intro and map preload before opening your {subject}.")
                    if sample.get("intro_phase") == 2 and "intro_action" not in self._startup_evidence:
                        if self._automatic_hideout_check(initial_frame):
                            self._check_startup_cancelled(cancel_event)
                            if monitor.advance_intro():
                                self._startup_evidence["intro_action"] = "queued_owned_window_escape"
                else:
                    message = ("preloading", "shaders loading, please wait - "
                               f'{sample["completed"]} of {sample["total"]} in the current batch. '
                               f"Your {subject} will open automatically when ready.")
                if message != last_message:
                    self._message(message[1], startup_stage=message[0])
                    last_message = message
                if (not sample["started"] and not intro_notice_published
                        and (sample.get("intro_phase") == 3
                             or "intro_action" in self._startup_evidence)):
                    intro_notice_published = True
                    self._publish_shader_loading(True)
                consecutive = consecutive + 1 if sample["ready"] else 0
                if consecutive < 3:
                    return None
                settled = self._automatic_hideout_check(initial_frame)
                if not settled:
                    consecutive = 0
                    return None
                final = observe()
                if not final.get("coherent") or not final.get("ready"):
                    consecutive = 0
                    return None
                self._startup_evidence["preload"] = final
                self._startup_evidence["post_preload_hideout"] = settled
                return final

            def last_sample():
                return trace["changes"][-1]["sample"] if trace["changes"] else {}

            def progress_token():
                sample = last_sample()
                if not sample:
                    return None
                return (len(trace["changes"]), trace["dropped_changes"], sample.get("coherent"),
                        sample.get("started"), sample.get("completed"), sample.get("total"),
                        sample.get("intro_phase"), sample.get("scheduled"),
                        sample.get("job_active"), sample.get("resource_complete"))

            def still_working():
                """True while Deadlock still holds a live, reviewed preload job.

                The counters only move when a batch completes, so a long batch is
                indistinguishable from a wedged preload by counters alone. The job
                handle and its scheduled flag are what separate the two.
                """
                sample = last_sample()
                if not sample.get("coherent") or sample.get("ready"):
                    return False
                return bool(sample.get("job_active") or sample.get("scheduled"))

            label = "waiting for verified map and shader preload completion"
            ceiling = time.monotonic() + PRELOAD_MAX_SECONDS
            extensions = 0
            while True:
                window = progress_token()
                try:
                    self._startup_wait(ready, label, cancel_event, timeout=PRELOAD_STALL_SECONDS)
                    break
                except StartupTimeout:
                    sample = last_sample()
                    elapsed = time.monotonic() - observed_at
                    moved = window is not None and progress_token() != window
                    if not (moved or still_working()):
                        raise self._preload_unavailable(sample, elapsed, "no_progress")
                    if time.monotonic() >= ceiling:
                        raise self._preload_unavailable(sample, elapsed, "ceiling")
                    extensions += 1
                    self._startup_evidence["preload_extensions"] = {
                        "count": extensions, "elapsed_seconds": round(elapsed, 3),
                        "last_sample": deepcopy(sample)}
                    LOG.info("Verified preload still running after %.0fs (extension %d: %s of %s "
                             "in the current batch, job active=%s).",
                             elapsed, extensions, sample.get("completed"), sample.get("total"),
                             sample.get("job_active"))
                    self._message(
                        "Deadlock is still preloading its map and shaders after "
                        f"{self._elapsed_text(elapsed)}"
                        + (f" (last batch {sample['completed']} of {sample['total']})"
                           if sample.get("total") is not None else "")
                        + f". Dolly keeps verifying instead of giving up; your {subject} will open "
                          "automatically when it finishes.",
                        startup_stage="preloading")
        finally:
            try:
                if restore_hud is not None:
                    self._request("citadel_hud_visible " + numeric(restore_hud))
                    self._playback_restore.pop("citadel_hud_visible", None)
                    self._startup_evidence["preload_hud"]["restored"] = True
            finally:
                monitor.close()
        self._message("Map and shader preload complete. Opening your stage..." if self._stage_map
                      else "Map and shader preload complete. Opening your selected replay…",
                      startup_stage="preload_ready")

    @staticmethod
    def _elapsed_text(seconds):
        if seconds < 120:
            return f"{seconds:.0f}s"
        return f"{seconds / 60:.0f} min"

    def _preload_unavailable(self, sample, elapsed, reason):
        """Stop automatic startup without claiming the preload was verified.

        The game session stays open. The desktop's existing manual controls load
        the replay without the preload check, which is the documented escape for
        a machine slower than the reviewed window: Deadlock rebuilds its shader
        cache after a game update, so the first hideout load can take minutes.
        """
        blob = (f" (last batch {sample['completed']} of {sample['total']})"
                if sample.get("total") is not None else "")
        if reason == "ceiling":
            head = ("Dolly waited " + self._elapsed_text(elapsed)
                    + " while Deadlock's map and shader preload kept running" + blob)
        else:
            stalled = self._elapsed_text(max(float(elapsed), PRELOAD_STALL_SECONDS))
            head = ("Timed out after " + stalled + " waiting for verified map and shader preload "
                    "completion: Deadlock's preload stopped reporting progress" + blob)
        message = (head + ". A game update rebuilds Deadlock's shader cache, which can take "
                          "several minutes on a slower machine. "
                   + ("Dolly continues opening your stage without preload verification."
                      if self._stage_map else
                      "The game session is still open: load the selected replay from Startup "
                      "controls to continue without preload verification."))
        self._startup_evidence["preload_unavailable"] = {
            "reason": "preload_stalled" if reason == "no_progress" else "preload_ceiling",
            "waited_seconds": round(elapsed, 3), "last_sample": deepcopy(sample)}
        self._message(message, startup_stage="failed")
        return PreloadUnavailableError(message)

    def _replay_camera(self):
        session = self._session
        monitor = self._replay_camera_monitor
        if (monitor is not None and self._replay_camera_session is session
                and getattr(monitor, "memory", None) is not None):
            return monitor
        if monitor is not None:
            try:
                monitor.close()
            except Exception:  # noqa: BLE001 - a stale monitor must never block a fresh one
                LOG.warning("Could not close the previous replay-camera monitor", exc_info=True)
        monitor = ReplayCameraMonitor(session)
        self._replay_camera_monitor = monitor
        self._replay_camera_session = session
        return monitor

    def _release_replay_camera(self):
        monitor, self._replay_camera_monitor = self._replay_camera_monitor, None
        self._replay_camera_session = None
        if monitor is not None:
            try:
                monitor.close()
            except Exception:  # noqa: BLE001 - teardown must not raise
                LOG.warning("Could not close the replay-camera monitor", exc_info=True)

    def _wait_replay_camera(self, bridge, cancel_event):
        monitor = self._replay_camera()
        previous_ready = None
        accelerated = False
        try:
            self._startup_evidence['replay_camera_identity'] = monitor.identity
            self._message("Waiting for the replay intro and HUD to finish…",
                          startup_stage="waiting_replay_camera")
            if REPLAY_PRESHOW_TIMESCALE > 1.0:
                request = getattr(self, "_request", None)
                if callable(request):
                    try:
                        request("demo_timescale " + numeric(REPLAY_PRESHOW_TIMESCALE))
                        accelerated = True
                        self._startup_evidence["preshow_timescale"] = REPLAY_PRESHOW_TIMESCALE
                    except Exception:  # noqa: BLE001 - the accelerator is optional
                        LOG.info("Replay pre-show acceleration was unavailable", exc_info=True)

            def ready():
                nonlocal previous_ready
                info = self._require_demo()
                native = bridge.status() if bridge is not None else None
                if native is not None:
                    self._require_native_demo(native, allow_idle=True)
                sample = monitor.sample_startup()
                self._startup_evidence['replay_camera'] = dict(sample, tick=info.get('tick'))
                progress = int(native['frame_count']) if native is not None else int(info['tick'])
                if sample.get('coherent') and sample.get('ready') and int(info.get('tick') or 0) >= 2:
                    if previous_ready is not None and progress > previous_ready:
                        return sample
                    previous_ready = progress
                else:
                    previous_ready = None
                return None

            self._startup_wait(ready, "waiting for the replay intro and HUD to finish",
                               cancel_event, timeout=90)
        except BaseException:
            # A failed handoff must not leave a half-initialized monitor for the
            # next attempt; a successful wait keeps it for the next shot prep.
            self._release_replay_camera()
            raise
        finally:
            if accelerated:
                try:
                    self._request("demo_timescale 1")
                except Exception:  # noqa: BLE001 - a stopped replay has nothing to reset
                    self._demo_speed_changed = True
                    LOG.info("Could not restore the replay timescale after the pre-show", exc_info=True)

    def start_editing(self, game_path, demo_path, protocol="netcon", native=True,
                      launch_options="", cancel_event=None, graphics_profile="",
                      allow_mod_overrides=False, nvidia_dlss=False, skip_game_mods=False,
                      classic_map_no_snow=False):
        with self._op_lock:
            self._refuse_second_launch()
            try:
                self._check_startup_cancelled(cancel_event)
                profile_options = {"graphics_profile": graphics_profile} if graphics_profile else {}
                if nvidia_dlss:
                    profile_options["nvidia_dlss"] = True
                if skip_game_mods:
                    profile_options["skip_game_mods"] = True
                if classic_map_no_snow:
                    profile_options["classic_map_no_snow"] = True
                self.launch(game_path, demo_path, protocol, native=native, launch_options=launch_options,
                            allow_mod_overrides=allow_mod_overrides, **profile_options)
                self._message("Starting Deadlock. Waiting for its console connection…", startup_stage="waiting_console")

                def connected():
                    if not self._session.owns_console_port():
                        return None
                    try:
                        return self.connect()
                    except (RuntimeError, OSError) as exc:
                        self._startup_evidence["connection_wait"] = str(exc)
                        return None

                self._startup_wait(connected, "waiting for the game console", cancel_event)
                bridge = self._native_bridge() if native else None
                return self._complete_hideout_startup(
                    bridge, cancel_event,
                    wait_msg="Connected. Waiting for the rendered hideout and unlocker command…",
                    wait_label="waiting for hideout readiness",
                    evidence_key="automatic_readiness",
                    init_unlocker=True,
                )
            except Exception as exc:
                failure = self._startup_failed(exc, cancel_event)
                if failure is not exc:
                    raise failure from exc
                raise

    def _complete_hideout_startup(self, bridge, cancel_event, *, wait_msg, wait_label, evidence_key, init_unlocker):
        initial_frame = int(bridge.status().get("frame_count", 0)) if bridge is not None else 0
        self._message(wait_msg, startup_stage="waiting_hideout")
        readiness = self._startup_wait(lambda: self._automatic_hideout_check(initial_frame), wait_label, cancel_event)
        if init_unlocker:
            self._message("Hideout ready. Initializing the camera CVAR unlocker…", startup_stage="initializing_unlocker")
            self._check_startup_cancelled(cancel_event)
            self.initialize_unlocker()
        self._startup_evidence[evidence_key] = readiness
        self._check_startup_cancelled(cancel_event)
        self._wait_dashboard_preload(initial_frame, cancel_event)
        self._check_startup_cancelled(cancel_event)
        return self._finish_replay_startup(bridge, initial_frame, cancel_event)

    def _startup_failed(self, exc, cancel_event):
        cancelled = cancel_event is not None and cancel_event.is_set()
        session = self._session
        if cancelled and session is not None and session.process.poll() is not None:
            cancelled = False
            if not str(exc).startswith("Deadlock "):
                exc = RuntimeError(self._game_death_message("starting the replay editor"))
        if not self._probe_result:
            self._probe_failure = str(exc)
        stage = ("cancelled" if cancelled
                 else "waiting_game_screen" if isinstance(exc, StartupAcknowledgementRequired)
                 else "failed")
        self._message(str(exc), startup_stage=stage)
        return exc

    def resume_startup(self, demo_path, cancel_event=None):
        with self._op_lock:
            self._check_startup_cancelled(cancel_event)
            self._require_unlocker()
            with self._state_lock:
                stage = self._state.get("startup_stage")
            unavailable = self._startup_evidence.get("preload_unavailable", {})
            if (stage != "waiting_game_screen" or self._replay_requested
                    or self._startup_evidence.get("pid") != self._session.pid
                    or unavailable.get("reason") != "intro_never_started"):
                raise RuntimeError("There is no waiting startup screen to recheck in this session.")
            path = launcher._validate_demo(demo_path)
            if path is None or path != launcher._validate_demo(self._demo):
                raise RuntimeError("The selected replay changed. Restore the original selection or close this session before starting another replay.")
            try:
                return self._complete_hideout_startup(
                    self._native_bridge(), cancel_event,
                    wait_msg="Checking the same hideout after the game screen was dismissed…",
                    wait_label="rechecking hideout readiness",
                    evidence_key="resumed_hideout_readiness",
                    init_unlocker=False,
                )
            except Exception as exc:
                failure = self._startup_failed(exc, cancel_event)
                if failure is not exc:
                    raise failure from exc
                raise

    def _finish_replay_startup(self, bridge, initial_frame, cancel_event):
        if bridge is None:
            raise RuntimeError("Fast Replay requires the native camera bridge.")
        self.load_replay()
        self._message("Unlocker confirmed. Loading the selected replay…", startup_stage="loading_replay")

        def selected_replay():
            try:
                info = self._require_demo()
            except (RuntimeError, ValueError):
                return None
            current = bridge.status()
            if current.get("state") in ("fault", "unsupported"):
                raise RuntimeError("Native camera failed while loading: " + str(current.get("message")))
            if self._demo is None or not self._same_replay(current.get("demo_name")):
                return None
            if int(current.get("frame_count", 0)) <= initial_frame:
                return None
            return info

        def loaded():
            self._startup_wait(selected_replay, "waiting for the selected replay", cancel_event)
            self._message("Replay detected. Waiting for it to begin playing before pausing…",
                          startup_stage="loading_replay")
            self._startup_wait(self._replay_begun, "waiting for the replay to begin playing",
                               cancel_event, timeout=45)

        loaded()
        self._attach_fast_replay(cancel_event)
        self._wait_replay_camera(bridge, cancel_event)
        self._request("demo_pause")
        self._message("Replay loaded and paused. Checking camera controls…", startup_stage="checking_camera")
        self.probe()
        self._check_startup_cancelled(cancel_event)
        if self._classic_map_no_snow:
            self._apply_seasonal_snow_disabled(best_effort=True)
        self._apply_default_scene_appearance()
        self._message("Opening the paused camera editor…", startup_stage="entering_editor")
        self.toggle_console(False)
        self.enter_native_flight(cancelled=cancel_event.is_set if cancel_event is not None else None)
        self._message("Replay ready. Move the camera and capture your first view. F7 opens the console.",
                      startup_stage="editing_ready")
        self._record_native_renderer()
        return self.status()

    def _record_native_renderer(self):
        try:
            used = str(self._request("engine_rendersystem_used", allow_error=True) or "").strip()
            initialized = str(self._request("engine_rendersystem_init", allow_error=True) or "").strip()
        except Exception as exc:  # noqa: BLE001 - best-effort diagnostics only
            self._startup_evidence["renderer"] = {"error": str(exc)}
            return None
        self._startup_evidence["renderer"] = {"used": used, "init": initialized}
        combined = (used + " " + initialized).casefold()
        if "dx11" in combined:
            return None
        if not any(token in combined for token in ("vulkan", "d3d12", "dx12", "opengl", "null")):
            return None
        warning = ("This session is not rendering with DirectX 11 ("
                   + (used or initialized or "no renderer answer")
                   + "). The native camera and recorder need DX11; close the game, keep Dolly's graphics "
                     "settings unchanged, and launch again.")
        LOG.warning("Native renderer check found a different renderer: %s", warning)
        self._message(warning)
        return warning

    def initialize_unlocker(self):
        with self._op_lock:
            self._halt()
            self._require_connection()
            if self._unlocker_pid == self._session.pid:
                return dict(self._startup_evidence)
            if self._replay_requested:
                raise RuntimeError("This session already requested a replay. Restart through Dolly and initialize the unlocker in the hideout first.")
            self._startup_evidence = {"initialized": False, "pid": self._session.pid}
            try:
                self._request("version", allow_error=True)
                self._request("status", allow_error=True)
                before = self._request("demo_info", allow_error=True)
                try:
                    info = parse_demo_info(before)
                except ValueError:
                    info = {"playing": None, "note": "demo_info was not recognized; hideout readiness is selected explicitly in the UI."}
                self._startup_evidence["before_unlocker"] = info
                if info.get("playing") is True:
                    raise RuntimeError("A replay is already loaded. Restart through Dolly, stay in the hideout, and initialize the unlocker before loading the replay.")
                native_unhide_done = False
                bridge = self._native_bridge()
                if bridge is not None and hasattr(bridge, "request_cvar_unhide"):
                    try:
                        pre_status = bridge.cvar_unhide_status()
                    except Exception:
                        pre_status = None
                    if (isinstance(pre_status, dict)
                            and (pre_status.get("direct_server_mode")
                                 or (pre_status.get("ready") and not pre_status.get("legacy_unlocker_loaded")))):
                        unhide = bridge.request_cvar_unhide(timeout=5.0)
                        if not unhide.get("ready") or unhide.get("total_cvars", 0) <= 0:
                            raise RuntimeError(
                                "Dolly's built-in native cvar unhide could not verify tier0 ConVar lists. "
                                "Keep the game in the hideout and retry Initialize unlocker.")
                        counts = {
                            "cvars": int(unhide.get("cvars_unhidden", 0)),
                            "concommands": int(unhide.get("concommands_unhidden", 0)),
                            "total_cvars": int(unhide.get("total_cvars", 0)),
                            "total_concommands": int(unhide.get("total_concommands", 0)),
                            "native": True,
                        }
                        self._startup_evidence["confirmation_counts"] = counts
                        native_unhide_done = True
                if not native_unhide_done:
                    output = self._request("cvar_unhide", timeout=12, completion_patterns=(
                        r"Removed hidden flags from \d+ concommands\b",
                        r"Removed hidden flags from \d+ cvars\b"))
                    counts = {kind.lower(): int(count) for count, kind in re.findall(
                        r"Removed hidden flags from (\d+) (concommands|cvars)\b", output, re.I)}
                    self._startup_evidence["confirmation_counts"] = counts
                    if not {"concommands", "cvars"} <= counts.keys():
                        raise RuntimeError("Dolly could not confirm cvar_unhide completion. Keep the game in the hideout and retry Initialize unlocker. Empty console output alone does not prove the DLL failed to load. Export diagnostics if it persists; the replay has not been loaded by Dolly.")
                if isinstance(self._session, launcher.Session):
                    from .editing_session import verify_runtime
                    self._startup_evidence['editing_configuration'] = verify_runtime(
                        self._session.session_dir,
                        lambda command: self._request(command, timeout=3, allow_error=True),
                        pid=self._session.pid)
                after = self._request("demo_info", allow_error=True)
                try:
                    after_info = parse_demo_info(after)
                except ValueError:
                    after_info = {"playing": None}
                self._startup_evidence["after_unlocker"] = after_info
                if after_info.get("playing") is True:
                    raise RuntimeError("The replay opened while the unlocker was initializing. Restart and complete initialization in the hideout before loading it.")
                self._session.restore_gameinfo()
                self._unlocker_pid = self._session.pid
                self._startup_evidence["initialized"] = True
                if self._classic_map_no_snow:
                    self._apply_seasonal_snow_disabled(best_effort=True)
                self._message("Unlocker confirmed in the hideout startup step. Original game configuration restored. You can now Load replay.", startup_stage="unlocker_ready")
                return dict(self._startup_evidence)
            except Exception as exc:
                self._startup_evidence["error"] = str(exc)
                self._message(str(exc), startup_stage="failed")
                raise

    def _require_unlocker(self):
        self._require_connection()
        if self._unlocker_pid != self._session.pid:
            raise RuntimeError("Initialize the unlocker in the hideout before loading a replay or checking camera support.")

    def _remember_replay_header(self, path):
        header = replay_header(path)
        if header:
            self._replay_header = header
            self._startup_evidence["replay_header"] = header
            LOG.info("Replay header: %s", header)
        return header

    def _capture_game_build(self):
        if self._game_build is not None or not self._console:
            return
        try:
            history = self._console.recent_output(limit_bytes=1 << 20)
        except Exception as exc:  # noqa: BLE001 - best-effort support context
            LOG.debug("Could not read console history for the game build: %s", exc)
            return
        build = parse_game_build(history)
        if build is not None:
            self._game_build = build
            self._startup_evidence["game_build"] = build

    def load_replay(self):
        with self._op_lock:
            if self._stage_map:
                raise RuntimeError("A live stage session cannot load a replay. Close this stage and open Replay mode instead.")
            self._require_unlocker()
            self._recording_replay = None
            self._recording_warmup = None
            self.stop()
            if self._fast_active():
                try:
                    self._fast.pause()
                except Exception:  # noqa: BLE001 - teardown still closes the helper
                    LOG.debug("Could not pause Fast Replay Stream before close", exc_info=True)
            self._close_fast_replay()
            path = launcher._validate_demo(self._demo)
            if path is None:
                raise RuntimeError("No replay was selected for this launch.")
            self.open_demo_workspace(path)
            self._capture_game_build()
            self._remember_replay_header(path)
            if (self._debug_view.current != DEBUG_VIEW_DEFAULT
                    or self._debug_view.vis_grid_active
                    or self._debug_view.cheats_owned
                    or self._debug_view.suspended):
                try:
                    self._debug_view.apply(
                        DEBUG_VIEW_DEFAULT,
                        send=lambda cmd, *, allow_error=False: self._request(cmd, allow_error=allow_error),
                        read_cvar=self._console_cvar,
                    )
                except Exception:  # noqa: BLE001 - best-effort undo before playdemo
                    LOG.warning("Could not undo debug view before loading replay", exc_info=True)
            stub = self._start_fast_replay(path)
            command = 'playdemo "' + stub.as_posix() + '"'
            self._invalidate_probe()
            self._replay_requested = True
            self._startup_evidence["replay_requested"] = str(path)
            try:
                self._console.send(command)
                self._debug_view.drop_view()
                self._last_output["playdemo"] = "Sent: " + command + "\nWaiting for Check camera support to verify the loaded replay."
                LOG.info("Replay requested after confirmed unlocker initialization: %s", path)
                self._message("Replay load requested. Wait until it is visible in the game, then Check camera support.", startup_stage="loading_replay", tick=None, total_ticks=None)
                return {"requested": str(path), "confirmed_loaded": False}
            except Exception as exc:
                self._close_fast_replay()
                self._message("Replay load request failed: " + str(exc), startup_stage="failed")
                raise

    def cancel_replay_recovery(self):
        if not (self._replay_recovery_active or self._replay_warmup_active):
            return False
        self._stop_event.set()
        return True

    def mark_recording_pending(self, pending, *, player_layer=False):
        self._player_capture_pending = bool(pending and player_layer)
        was_pending = self._recording_pending
        self._recording_pending = bool(pending)
        if not pending or not player_layer:
            self._player_pacing = None
        elif not was_pending:
            from .player_layer import capture_request_id
            self._player_pacing = None
            try:
                request = capture_request_id(self.deployment_directory())
                self._player_pacing = dict(session=self._session, demo=self._demo,
                    request=request, heartbeat=None, seen_at=0.0, next_read=0.0, report={},
                    progress=None, progress_seen_at=0.0)
            except (OSError, ValueError, RuntimeError, TypeError):
                pass
        if pending and not was_pending:
            # This capture owns only failures from its own playback. A prior
            # failed shot must not abort a new take before its Play request.
            with self._state_lock:
                self._state["recording_generation"] += 1
                self._state["playback_error"] = None
        if was_pending and not pending:
            self._recording_replay = None
            self._recording_warmup = None
            if self._debug_view.suspended:
                self._resume_debug_view()

    def _player_capture_pacing_active(self, now):
        pin = getattr(self, '_player_pacing', None)
        if (not getattr(self, '_player_capture_pending', False) or not pin
                or pin['session'] is not self._session or pin['demo'] != self._demo
                or not self._alive()):
            return False
        if now >= pin['next_read']:
            from .player_layer import capture_pacing
            report = capture_pacing(self.deployment_directory(), pin['request'])
            pin['next_read'] = now + .1
            if (not report or report['pid'] != self.game_pid()
                    or (pin['heartbeat'] is not None and report['heartbeat'] < pin['heartbeat'])
                    or (pin['progress'] is not None and report['progress'] < pin['progress'])):
                pin['report'] = {}
                return False
            if report['heartbeat'] != pin['heartbeat']:
                pin['heartbeat'], pin['seen_at'] = report['heartbeat'], now
            if report['progress'] != pin['progress']:
                pin['progress'], pin['progress_seen_at'] = report['progress'], now
            pin['report'] = report
        report = pin['report']
        return bool(report and now - pin['seen_at'] <= 1.5 and not report['error']
                    and now - pin['progress_seen_at'] < 30
                    and report['stage'] in ('capture', 'storage', 'gpu', 'finishing')
                    and report['heartbeat'] - report['progress_ms'] < 30000)

    def pending_export_restoration(self):
        aov_session = getattr(self, "_aov_pass_session", None)
        aov_pending = bool(aov_session is not None and aov_session.has_pending_state())
        pending = (
            ("capture reservation", self._recording_pending),
            ("native camera", self._native_active),
            ("camera values", self._restore),
            ("playback settings", self._playback_restore),
            ("game UI settings", self._game_ui_restore),
            ("look controls", self._look_restore),
            ("replay HUD", self._replay_hud_restore),
            ("replay speed", self._demo_speed_changed),
            ("matte settings", getattr(self, "_matte_cvar_restore", None)),
            ("snow suppression", getattr(self, "_snow_cvar_restore", None)),
            ("world shadow setting", getattr(self, "_world_shadow_restore", None)
             or getattr(self, "_world_shadow_cheats_owned", False)),
            ("AOV pass settings", aov_pending),
            ("scene classes", getattr(self, "_layer_hidden", None)),
            ("export timing", getattr(self, "_export_timing", None)),
            ("render scale", getattr(self, "_export_resolution", None) is not None),
        )
        return [label for label, retained in pending if retained]

    def _fixed_step_writer_backpressure(self):
        if getattr(self, "_export_timing", None) is None:
            return False
        read = getattr(self._native_bridge(), "video_status", None)
        if not callable(read):
            return False
        try:
            status = read()
        except Exception:
            return False
        return isinstance(status, dict) and status.get("state") == "recording"

    def _recorder_active(self):
        if self._recording_pending:
            return True
        bridge = self._native_bridge()
        read = getattr(bridge, "video_status", None)
        if not callable(read):
            return False
        status = read()
        if not isinstance(status, dict):
            raise RuntimeError("Recorder state is unavailable; replay reload was not attempted.")
        return status.get("state") in ("starting", "recording", "finalizing")

    def _recover_replay_for_shot(self):
        if self._stage_map:
            return None
        """One in-process reset, only on a user's playback/recording request.

        Confirm an inactive replay before the single playdemo command. Old ticks
        from the same file cannot satisfy readiness. A failed attempt invalidates
        probing and never launches a process or retries the load command.
        """
        self._require_unlocker()
        self._require_probe()
        self._require_demo()
        path = launcher._validate_demo(self._demo)
        if path is None:
            raise RuntimeError("No replay was selected for this launch.")
        if self._fast_active():
            self._request("demo_pause")
            return self._require_demo()
        self._remember_replay_header(path)
        self._remember_spectator_hero()
        if self._recorder_active():
            raise RuntimeError("Finish recording before reloading the replay.")
        # A held own-health panel only needs to stay hidden; it must not block an
        # export/recovery reload (mirrors play()). Other pending restorations, and
        # the replay-HUD override, still block recovery as before.
        if (self._playback_restore or self._restore or
                (self._game_ui_restore and not self._health_panel_held(require_full_hud=False)) or
                self._replay_hud_restore or self._demo_speed_changed):
            raise RuntimeError("Use Stop / restore to restore pending settings before replay recovery.")
        if self._console_command_available("disconnect") is False:
            raise RuntimeError("This game does not expose replay disconnect; recovery was not attempted.")
        previous_probe = deepcopy(self._probe_result)
        session = self._session
        self._recording_replay = None
        self._recording_warmup = None
        self._replay_recovery = {"pid": session.pid, "replay": str(path), "stage": "disconnecting"}
        self._replay_recovery_active = True
        self._invalidate_probe()
        reloaded = reasserted = False
        try:
            self._check_position_cancelled()
            self._message("Preparing replay for the shot…", startup_stage="recovering_replay")
            self._request("disconnect", timeout=10)
            def inactive():
                try:
                    info = parse_demo_info(self._request("demo_info", allow_error=True, allow_truncated=True))
                except (ConsoleError, ValueError):
                    return None
                return info if not info["playing"] else None
            stopped = self._startup_wait(inactive, "waiting for the previous replay to stop",
                                         self._stop_event, timeout=SHOT_REPLAY_INACTIVE_SECONDS)
            reloaded = True
            self._debug_view.after_reload()
            self._replay_recovery.update(stage="loading", inactive=stopped)
            self._check_position_cancelled()
            if self._session is not session or not self._alive():
                raise RuntimeError("The game session ended during replay preparation.")
            command = 'playdemo "' + path.as_posix() + '"'
            self._console.send(command)
            self._message("Reloading the replay for this shot. A large replay can take a minute or two to load.",
                          startup_stage="recovering_replay")
            self._replay_requested = True
            self._last_output["playdemo"] = "Sent: " + command
            def begun():
                try:
                    output = self._request("demo_goto", allow_error=True, allow_truncated=True)
                    try:
                        current = parse_demo_tick(output)
                    except ValueError:
                        output = self._request("demo_info", allow_error=True, allow_truncated=True)
                        current = parse_demo_info(output)
                    if not current["playing"]:
                        return None
                    info = self._resolve_demo(output)
                    return info if info["tick"] >= 2 else None
                except (ConsoleError, ValueError):
                    return None
            ready = self._startup_wait(begun, "waiting for the fresh replay's initial update",
                                       self._stop_event, timeout=SHOT_REPLAY_RESET_SECONDS)
            self._check_position_cancelled()
            self._wait_replay_camera(self._native_bridge(), self._stop_event)
            self._replay_recovery["camera_handoff"] = deepcopy(
                self._startup_evidence.get("replay_camera", {}))
            before = self._native_bridge().status()
            self._require_native_demo(before, allow_idle=True)
            self._request("demo_pause")
            paused = self._wait_paused_native_view(self._native_bridge(), before["frame_count"])
            self._check_position_cancelled()
            checked = self._require_demo()
            if self._session is not session or checked["tick"] != paused["tick"]:
                raise RuntimeError("Replay changed while confirming the recovered paused view.")
            self._probe_result = dict(previous_probe, demo=checked, native_camera=paused)
            self._replay_recovery.update(stage="ready", initial_update=ready, paused_tick=checked["tick"])
            if self._near_opacity_restore:
                self._write_look_values(dict.fromkeys(self._near_opacity_restore, 1))
            if self._no_pop_in_restore:
                self._write_look_values({name: NO_POP_IN_CVARS[name] for name in self._no_pop_in_restore})
            if self._classic_map_no_snow:
                self._apply_seasonal_snow_disabled(best_effort=True)
            if self._ae_lock_restore:
                self._write_look_values({name: EXPOSURE_LOCK_CVARS[name] for name in self._ae_lock_restore})
            if self._exposure_pin_restore and self._exposure_pin_value > 0.0:
                self._write_look_values({EXPOSURE_PIN_CVAR: self._exposure_pin_value})
            if self._particles_hidden_restore:
                self._write_look_values({DRAW_PARTICLES_CVAR: 0})
            if self._healthbars_hidden:
                self._write_look_values({name: 0 for name in self._healthbar_restore})
            elif self._healthbar_show_restore and self._healthbar_show_targets:
                self._write_look_values(dict(self._healthbar_show_targets))
            if self._glow_disabled:
                self._apply_citadel_glow()
            self._reapply_debug_view(include_heavy=False)
            reasserted = True
            self._message("Replay prepared. Starting the shot…", startup_stage="replay_ready")
            return checked
        except Exception as exc:
            if not reasserted:
                self._reset_debug_view_after_recovery_failure(reloaded=reloaded)
            self._invalidate_probe(str(exc))
            if self._stop_event.is_set():
                if self._replay_recovery.get("stage") == "disconnecting":
                    message = ("Replay preparation cancelled; the replay is unloaded. "
                               "Load replay, then Check camera support.")
                else:
                    message = ("Replay preparation cancelled while the replay was reloading. "
                               "Let it finish loading, then Check camera support.")
                self._replay_recovery.update(stage="cancelled", error=str(exc))
                self._message(message, startup_stage="cancelled", playing=False)
                raise RuntimeError(message) from exc
            self._replay_recovery.update(stage="failed", error=str(exc))
            message = "Replay preparation stopped: " + str(exc) + " Dolly will not restart the game or retry automatically."
            self._message(message, startup_stage="failed", playing=False)
            raise RuntimeError(message) from exc
        finally:
            self._replay_recovery_active = False

    def open_pov_panel(self):
        with self._op_lock:
            self._require_demo(require_tick=False)
            if self._console_open:
                self.toggle_console(enabled=False)
            self._native_bridge().configure_editor(owner="panel")

    def _follow_context(self):
        if self._session is not self._follow_session:
            raise RuntimeError("Game Follow restoration belongs to a different replay session.")
        restoring = self._follow_transaction is not None and self._follow_transaction.restoring
        if restoring:
            self._require_connection()
        else:
            if self._demo != self._follow_demo:
                raise RuntimeError("Game Follow preview belongs to a different replay.")
            self._require_demo(require_tick=False)
        return self._follow_monitor.sample()

    def _participant_follow_current(self):
        intent = self._participant_follow
        if intent is not None and (self._session is not intent['session'] or self._demo != intent['demo']):
            self._participant_follow = None
            return None
        return intent

    def _check_participant_follow(self, intent):
        if self._participant_follow_current() is not intent:
            raise RuntimeError('Player following changed or was cancelled.')
        self._check_position_cancelled()

    def follow_replay_player(self, identifier, *, _intent=None):
        from .follow_camera import FollowSettings
        from .follow_target import FollowTargetMonitor
        from .replay_player_focus import resolve_participant, ReplayPlayerUnavailable
        if type(identifier) is not int or not 0 < identifier < 0x7fff:
            raise ValueError('Choose a valid replay player.')
        with self._op_lock:
            self._require_quiet_session('following a replay player')
            bridge = self._native_bridge()
            require_capability = getattr(bridge, 'require_capability', None)
            if callable(require_capability):
                require_capability('follow')
            if self._fast_active():
                self._fast.settle_scrub(paused=True)
            before = bridge.status()
            self._require_native_demo(before, allow_idle=True)
            if self._recorder_active():
                raise RuntimeError('Finish recording before selecting a player.')
            if not before.get('paused'):
                if self._fast_active():
                    self._fast.pause()
                else:
                    self._request('demo_pause', timeout=2.0, allow_error=True)
                self._wait_paused_native_view(bridge, int(before.get('frame_count', 0)))
                before = bridge.status()
                self._require_native_demo(before, allow_idle=True)
            if not before.get('paused'):
                raise RuntimeError('Pause the replay and finish recording before selecting a player.')
            held_pose = self._native_pose(before, 'applied_pose' if self._native_active else 'original_pose')
            previous = self._participant_follow_current()
            if _intent is None:
                self._stop_event.clear()
                settings = self._follow_settings if isinstance(self._follow_settings, FollowSettings) else FollowSettings()
                intent = dict(session=self._session, demo=self._demo, identifier=identifier, settings=settings)
                self._participant_follow = intent
            else:
                intent = _intent
                self._check_participant_follow(intent)
                if identifier != intent['identifier']:
                    raise RuntimeError('The requested player differs from the pending Follow target.')
            evidence = dict(player_id=identifier, tick=before.get('tick'), stage='participant_lookup')
            monitor = None
            handed_off = False
            try:
                monitor = FollowTargetMonitor(self._session)
                for attempt in range(6):
                    self._check_participant_follow(intent)
                    current = bridge.status()
                    self._require_native_demo(current, allow_idle=True)
                    if not current.get('paused') or current.get('tick') != before.get('tick') or self._recorder_active():
                        raise RuntimeError('The replay changed while selecting a Follow player.')
                    roster = bridge.editor_roster()
                    try:
                        selected = resolve_participant(monitor, identifier, roster, evidence=evidence)
                        rows = [row for row in (roster or {}).get('players', [])
                                if row.get('handle') == selected['handle']
                                and row.get('entity_index') == selected['entity_index']]
                        if len(rows) > 1:
                            raise ReplayPlayerUnavailable(
                                'This player has more than one hero in the current roster. Camera unchanged.')
                        player = dict(selected)
                        player.setdefault('model', 0)
                        player.setdefault('model_path', '')
                        if len(rows) == 1 and rows[0].get('model_path') and rows[0].get('model'):
                            player.update(rows[0])
                        elif (roster or {}).get('players'):
                            raise ReplayPlayerUnavailable(
                                'This player has no current hero in the roster. Camera unchanged.')
                        break
                    except ReplayPlayerUnavailable:
                        self._check_participant_follow(intent)
                        if attempt == 5:
                            raise
                        self._stop_event.wait(.04)
                self._check_participant_follow(intent)
                if resolve_participant(monitor, identifier, bridge.editor_roster(), evidence=evidence) != selected:
                    raise RuntimeError('The selected player changed before Follow handoff.')
                self._check_participant_follow(intent)
                current = bridge.status()
                self._require_native_demo(current, allow_idle=True)
                if (not current.get('paused') or current.get('tick') != before.get('tick')
                        or self._recorder_active()):
                    raise RuntimeError('The replay changed before Follow handoff.')
                handed_off = True
                self.start_selected_game_follow(intent['settings'], player, _participant=intent)
                self._check_participant_follow(intent)
                self._message('Following the selected player. Seeking keeps this target; Fly camera leaves Follow.')
                LOG.info('Replay participant follow completed: %s', evidence)
            except BaseException as exc:
                LOG.info('Replay participant follow unavailable or rejected: %s', evidence, exc_info=True)
                if handed_off and self._session is intent['session']:
                    try:
                        self.stop_game_follow()
                    except (RuntimeError, ValueError, OSError):
                        LOG.exception('Could not finish restoring the cancelled participant Follow rig')
                if self._participant_follow is intent:
                    if not handed_off and isinstance(exc, ReplayPlayerUnavailable):
                        if _intent is None:
                            self._hold_participant_view(intent, held_pose, str(exc))
                            return self.status()['message']
                    else:
                        self._participant_follow = (previous if not handed_off and self._follow_active
                                                    and previous is not None else None)
                        if self._participant_follow is previous and previous is not None:
                            raise RuntimeError(str(exc) + ' The previous player is still being followed; '
                                               'select another player or choose Fly camera.') from exc
                raise
            finally:
                if monitor is not None:
                    monitor.close()

    def _hold_participant_view(self, intent, pose, reason):
        try:
            self._check_participant_follow(intent)
            self.enter_native_flight(pose=pose, owner='panel', cancelled=self._paused_cancelled,
                                     _participant=intent)
            self._check_participant_follow(intent)
        except BaseException:
            if self._participant_follow is intent:
                self._participant_follow = None
            if self._session is intent['session'] and self._native_active:
                try:
                    self._release_native_camera()
                except (RuntimeError, ValueError, OSError):
                    LOG.exception('Could not release the cancelled participant Follow hold')
            raise
        self._message(reason + ' Follow is waiting for this player; '
                      'seek to an available tick or choose Fly camera.')

    def _resume_participant_follow(self, intent, pose):
        from .replay_player_focus import ReplayPlayerUnavailable
        self._check_participant_follow(intent)
        try:
            self.follow_replay_player(intent['identifier'], _intent=intent)
            return True
        except ReplayPlayerUnavailable as exc:
            self._hold_participant_view(intent, pose, str(exc))
            return False

    def _seek_replay_camera(self, target, pose, *, owner='panel', **seek_options):
        intent = self._participant_follow_current()
        game_follow = intent is None and bool(self._follow_active)
        try:
            if intent is not None:
                self._halt(native_action='release', _preserve_participant=True)
            elif game_follow:
                self._halt(native_action='release', preserve_follow=True)
            else:
                self._halt(native_action='release')
            self._invalidate_paused_camera()
            self._check_paused_cancelled()
            self._stop_event.clear()
            settled = self._seek_tick(target, **seek_options)
            self._check_position_cancelled()
            if intent is None:
                if game_follow:
                    return settled, True, None
                frame = self.enter_native_flight(pose=pose, owner=owner)
                return settled, None, frame
            following = self._resume_participant_follow(intent, pose)
            return settled, following, None
        except BaseException:
            self._participant_follow = None
            raise

    def start_selected_game_follow(self, settings, player, *, _participant=None, _from_panel=False):
        from .preload import PreloadError
        from .follow_target import FollowTargetMonitor, valid_pawn_identity
        from .replay_camera import ReplayCameraMonitor
        from .follow_camera import FollowSettings
        from .replay_player_focus import resolve_participant
        with self._op_lock:
            if not isinstance(settings, FollowSettings):
                raise ValueError('Choose valid Game Follow settings.')
            settings.values()
            self._require_quiet_session('selecting a Game Follow hero')
            self._require_demo(require_tick=False)
            selection_owner = (self._session, self._demo)
            bridge = self._native_bridge()
            require_capability = getattr(bridge, 'require_capability', None)
            if callable(require_capability):
                require_capability('follow')
            if self._recorder_active() or not bridge.status().get('paused'):
                raise RuntimeError('Pause the replay before selecting a Follow hero.')
            def current_player_roster():
                roster = bridge.editor_roster()
                matches = [row for row in (roster or {}).get('players', [])
                           if all(row.get(key) == player.get(key)
                                  for key in ('handle', 'entity_index', 'model', 'model_path'))]
                if (len(matches) != 1
                        or not valid_pawn_identity(player.get('handle'), player.get('entity_index'))):
                    raise RuntimeError('The selected Follow hero is no longer in the current roster.')
            def current_player():
                if _participant is not None:
                    self._check_participant_follow(_participant)
                    state = bridge.status()
                    self._require_native_demo(state, allow_idle=True)
                    if (not state.get('paused') or state.get('tick') != expected_tick
                            or self._recorder_active()):
                        raise RuntimeError('The replay changed while confirming the Follow player.')
                if player.get('model_path') or _participant is None:
                    current_player_roster()
                    return
                again = resolve_participant(monitor, _participant['identifier'],
                                            bridge.editor_roster(), evidence={})
                if (not valid_pawn_identity(again.get('handle'), again.get('entity_index'))
                        or again['handle'] != player.get('handle')
                        or again['entity_index'] != player.get('entity_index')):
                    raise RuntimeError('The selected Follow hero changed while applying Game Follow.')
            expected_tick = bridge.status().get('tick')
            if type(expected_tick) is not int or expected_tick < 0:
                raise RuntimeError('The paused Follow replay tick is unavailable.')
            if player.get('model_path') or _participant is None:
                current_player_roster()
            monitor = FollowTargetMonitor(self._session)
            handed_to_game_ui = False
            try:
                current_player()
                monitor.sample()
                monitor.sample_selection_context()
                if _participant is not None or _from_panel:
                    if _participant is not None:
                        self._check_participant_follow(_participant)
                    self._remember_game_ui_settings()
                    if self._console_open:
                        self.toggle_console(enabled=False)
                    self._halt(native_action="release", _preserve_participant=_participant is not None)
                    self._invalidate_paused_camera()
                    restoration_error = self._restore_playback_settings()
                    if restoration_error:
                        raise RuntimeError(restoration_error)
                    self._restore_spectator_view()
                    self._stop_event.clear()
                    if _participant is not None:
                        self._check_participant_follow(_participant)
                    else:
                        self._check_paused_cancelled()
                    self._game_ui_visible = False
                    configure = getattr(bridge, "configure_editor", None)
                    if callable(configure):
                        configure(owner="panel")
                else:
                    self.toggle_game_ui(True)
                    self._stop_event.clear()
                    self._check_paused_cancelled()
                    handed_to_game_ui = True
                # Programmatic hero selection must not flash the replay UI:
                # release the pose writer, then hide the game HUD/cursor while
                # keeping the stock camera context that Follow needs.
                self._hide_game_ui()
                current_player()
                self._suppress_own_health_hud()
                self._request('spec_target ' + str(player['entity_index']))
                original_mode = read_cvar_value('citadel_spectator_mode', self._request('citadel_spectator_mode'))
                if original_mode not in (0, 1, 2, 3):
                    raise RuntimeError('The game spectator camera mode is unrecognized.')
                self._follow_mode_original = original_mode
                self._follow_mode_session = self._session
                target_mode = settings.mode
                self._request('citadel_spectator_mode ' + numeric(target_mode))
                self._verify_game_ui_values({'citadel_spectator_mode': target_mode})
                self._check_position_cancelled()
                camera = ReplayCameraMonitor.sample(monitor)
                if camera.get('coherent') and camera.get('blending'):
                    def check_transition_owner():
                        self._check_position_cancelled()
                        if (self._session is not selection_owner[0] or self._demo != selection_owner[1]
                                or self._recorder_active()):
                            raise RuntimeError('The replay changed during Follow camera transition.')
                        self._require_demo(require_tick=False)
                        if _participant is not None:
                            self._check_participant_follow(_participant)
                            fresh = resolve_participant(monitor, _participant['identifier'],
                                                        bridge.editor_roster(), evidence={})
                            if any(fresh.get(key) != player.get(key)
                                   for key in ('handle', 'entity_index', 'controller_handle')):
                                raise RuntimeError('The selected player changed during Follow camera transition.')
                        else:
                            current_player_roster()
                    check_transition_owner()
                    transition_deadline = time.monotonic() + 160
                    self._message('Settling the game camera before following the selected player...')
                    try:
                        self._request('demo_resume')
                        while True:
                            check_transition_owner()
                            camera = ReplayCameraMonitor.sample(monitor)
                            self._follow_selection_evidence = dict(camera=camera, stage='settling_stock_blend',
                                                                  expected_handle=player['handle'])
                            if camera.get('ready'):
                                break
                            if time.monotonic() >= transition_deadline:
                                raise RuntimeError('The selected Follow camera transition did not settle.')
                            self._stop_event.wait(.05)
                    finally:
                        if self._session is selection_owner[0] and self._demo == selection_owner[1]:
                            self._require_demo(require_tick=False)
                            self._request('demo_pause')
                self._check_position_cancelled()
                if (self._session is not selection_owner[0] or self._demo != selection_owner[1]
                        or self._recorder_active()):
                    raise RuntimeError('The replay changed during Follow camera handoff.')
                if _participant is not None:
                    self._check_participant_follow(_participant)
                current = bridge.status()
                self._require_native_demo(current, allow_idle=True)
                if not current.get('paused') or current.get('tick') != expected_tick:
                    self._seek_tick(expected_tick)
                if self._session is not selection_owner[0] or self._demo != selection_owner[1]:
                    raise RuntimeError('The replay changed during Follow camera handoff.')
                if _participant is not None:
                    self._check_participant_follow(_participant)
                    refreshed = resolve_participant(monitor, _participant['identifier'],
                                                    bridge.editor_roster(), evidence={})
                    if any(refreshed.get(key) != player.get(key)
                           for key in ('handle', 'entity_index', 'controller_handle')):
                        raise RuntimeError('The selected player changed during Follow camera handoff.')
                deadline = time.monotonic() + 5
                while True:
                    if _participant is not None:
                        self._check_participant_follow(_participant)
                    self._require_demo(require_tick=False)
                    current_player()
                    self._check_position_cancelled()
                    if (self._session is not selection_owner[0] or self._demo != selection_owner[1]
                            or self._recorder_active()):
                        raise RuntimeError('The replay changed during Follow camera handoff.')
                    try:
                        selected = monitor.sample_target(require_chase=False)
                    except PreloadError as exc:
                        if getattr(exc, 'observer_mode', None) != 4:
                            raise
                        selected = {'handle': None, 'mode': 4}
                    mode = read_cvar_value('citadel_spectator_mode', self._request('citadel_spectator_mode'))
                    camera = ReplayCameraMonitor.sample(monitor)
                    self._follow_selection_evidence = dict(selected=selected, console_mode=mode,
                                                          camera=camera, expected_handle=player['handle'])
                    if (selected['handle'] == player['handle'] and mode == target_mode
                            and selected['mode'] in (2, 3) and camera.get('ready')):
                        self._game_hero_restore = ((self._session, self._demo, player['model_path'])
                                                   if player.get('model_path') else None)
                        break
                    if time.monotonic() >= deadline:
                        LOG.warning('Follow selection timed out: %s', self._follow_selection_evidence)
                        raise RuntimeError('The game did not confirm the selected Follow hero camera.')
                    time.sleep(.05)
                if _participant is not None:
                    current_player()
                self.start_game_follow(settings, _from_selection=(_participant is not None or _from_panel))
                try:
                    current_player()
                    if monitor.sample_target()['handle'] != player['handle']:
                        raise RuntimeError('The selected hero changed while applying Game Follow.')
                except BaseException:
                    self.stop_game_follow()
                    raise
            except BaseException:
                try:
                    self.stop_game_follow()
                finally:
                    if handed_to_game_ui and self._game_ui_visible and not self._follow_active:
                        self._return_replay_ui_after_failed_follow()
                raise
            finally:
                monitor.close()

    def _return_replay_ui_after_failed_follow(self):
        try:
            values = {"citadel_hud_visible": 1, "citadel_hide_replay_hud": 1, "hud_free_cursor": 1}
            values, _ = self._safe_health_hud_values(values, keep_hud=True)
            values, _ = self._require_own_health_hud(values, keep_hud=True)
            self._request("; ".join(name + " " + numeric(value) for name, value in values.items()))
            self._verify_game_ui_values(values)
        except Exception as exc:  # noqa: BLE001 - keep the selection error visible
            LOG.warning("Could not show the replay UI after Follow selection failed: %s", exc)
            self._game_ui_visible = False

    def start_game_follow(self, settings, *, _from_selection=False):
        from .follow_camera import FollowSettings, FollowTransaction
        from .follow_capabilities import FollowCapabilityMonitor
        from .replay_camera import ReplayCameraMonitor
        with self._op_lock:
            if not isinstance(settings, FollowSettings):
                raise ValueError("Choose valid Game Follow settings.")
            settings.values()
            self._require_quiet_session("previewing Game Follow")
            bridge = self._native_bridge()
            require_capability = getattr(bridge, 'require_capability', None)
            if callable(require_capability):
                require_capability('follow')
            if self._recorder_active() or bridge is None or not bridge.status().get("paused"):
                raise RuntimeError("Pause the selected replay and finish recording before Game Follow.")
            if ((not self._game_ui_visible and not self._follow_active and not _from_selection)
                    or self._native_active or self._native_manual):
                raise RuntimeError("Select a hero in Follow before starting Player POV.")
            mode = read_cvar_value("citadel_spectator_mode", self._request("citadel_spectator_mode"))
            if mode not in (2, 3):
                raise RuntimeError("Select Hero chase or Player POV in Follow before starting.")
            if self._follow_transaction is not None and not self._follow_active:
                raise RuntimeError("Restore the pending Game Follow settings before starting again.")
            if self._follow_monitor is None:
                monitor = FollowCapabilityMonitor(self._session)
                try:
                    if not ReplayCameraMonitor.sample(monitor).get("ready"):
                        raise RuntimeError("Wait for the selected hero's normal camera before Game Follow.")
                    monitor.sample()
                except BaseException:
                    monitor.close()
                    raise
                self._follow_monitor = monitor
                self._follow_session, self._follow_demo = self._session, self._demo

                def read(name):
                    return self._follow_context()[name]["value"]

                def write(name, value):
                    self._follow_context()
                    self._request(name + " " + numeric(value))

                self._follow_transaction = FollowTransaction(read, write)
            elif not ReplayCameraMonitor.sample(self._follow_monitor).get("ready"):
                raise RuntimeError("Wait for the selected hero's normal camera before updating Game Follow.")
            try:
                self._follow_transaction.apply(settings)
                self._hide_game_ui()
                self._game_ui_visible = False
                self.open_pov_panel()
                self._follow_active = True
                self._follow_settings = settings
                mode_label = "Hero Chase" if settings.mode == 2 else "PlayerView"
                rig_label = "custom offsets" if settings.custom_offsets else "stock hero rig"
                steady_label = " · steady pivot" if (settings.steady_crouch and not settings.custom_offsets) else ""
                self._message(f"Game Follow ({mode_label} · {rig_label}{steady_label}): tracks character movement.")
            except BaseException:
                self.stop_game_follow()
                raise

    def update_game_follow(self, settings):
        from .follow_camera import FollowSettings
        with self._op_lock:
            if not isinstance(settings, FollowSettings):
                raise ValueError("Choose valid Game Follow settings.")
            settings.values()
            self._follow_settings = settings
            intent = self._participant_follow_current()
            if intent is not None:
                intent['settings'] = settings
            if not self._follow_active or self._follow_transaction is None or self._recorder_active():
                return
            self._require_quiet_session("updating Game Follow")
            current_mode = read_cvar_value("citadel_spectator_mode", self._request("citadel_spectator_mode"))
            if current_mode != settings.mode:
                self._suppress_own_health_hud()
                self._request("citadel_spectator_mode " + numeric(settings.mode))
                self._verify_game_ui_values({"citadel_spectator_mode": settings.mode})
            self._follow_transaction.apply(settings)
            mode_label = "Hero Chase" if settings.mode == 2 else "PlayerView"
            rig_label = "custom offsets" if settings.custom_offsets else "stock hero rig"
            steady_label = " · steady pivot" if (settings.steady_crouch and not settings.custom_offsets) else ""
            self._message(f"Game Follow ({mode_label} · {rig_label}{steady_label}).")

    def stop_game_follow(self, *, _preserve_participant=False):
        with self._op_lock:
            if not _preserve_participant:
                self._participant_follow = None
            self._follow_active = False
            transaction = self._follow_transaction
            if transaction is not None:
                transaction.restore()
            if self._follow_mode_original is not None:
                if self._session is not self._follow_mode_session:
                    raise RuntimeError('Game Follow mode restoration belongs to a different session.')
                self._require_connection()
                from .follow_capabilities import FollowCapabilityMonitor
                mode_monitor = FollowCapabilityMonitor(self._session)
                try:
                    mode_monitor.sample()
                    self._suppress_own_health_hud()
                    self._request('citadel_spectator_mode ' + numeric(self._follow_mode_original))
                    self._verify_game_ui_values({'citadel_spectator_mode': self._follow_mode_original})
                finally:
                    mode_monitor.close()
                self._follow_mode_original = self._follow_mode_session = None
            if self._follow_monitor is not None:
                self._follow_monitor.close()
            self._follow_monitor = self._follow_transaction = None
            self._follow_session = self._follow_demo = None

    def _require_recording_bridge(self, missing_msg):
        if self._recorder_active():
            raise RuntimeError("Finish the current recording before preparing another.")
        self._require_probe()
        self._require_demo()
        bridge = self._native_bridge()
        if bridge is None:
            raise RuntimeError(missing_msg)
        return bridge

    def prepare_pov_recording(self, project, *, plate: str = "color"):
        with self._op_lock:
            if self._stage_map:
                raise RuntimeError("Player POV recording requires a replay session.")
            self._recording_warmup = None
            project.validate()
            if project.tracks or project.setup_values or any(k.source != "free" for k in project.all_camera_keys()):
                raise ValueError("POV export requires a segment without camera/effect overrides.")
            bridge = self._require_recording_bridge("POV recording requires the native recorder.")
            b_status = bridge.status()
            if not b_status.get("paused"):
                if self._fast_active():
                    self._fast.pause()
                else:
                    self._request("demo_pause", timeout=2.0, allow_error=True)
                self._wait_paused_native_view(bridge, int(b_status.get("frame_count", 0)))
            following = bool(self._follow_active)
            if not self._game_ui_visible and not following:
                raise RuntimeError("Select a hero in Follow before starting Player POV.")
            if not following:
                self.stop()
            self._stop_event.clear()
            self._game_ui_visible = True
            self._pov_active = True
            self._pov_ui_pending = False
            try:
                self._request("demo_pause")
                current = self._require_demo()
                bridge_before = bridge.status()
                before = bridge_before["frame_count"]
                bridge_tick = bridge_before.get("tick")
                synced = (current["tick"] == project.start_tick
                          and isinstance(bridge_tick, int) and not isinstance(bridge_tick, bool)
                          and bridge_tick == project.start_tick)
                positioned = current if synced else self._seek(project, 0)
                if positioned["tick"] != project.start_tick:
                    raise RuntimeError("The replay did not reach the POV segment's start tick.")
                self._wait_paused_native_view(bridge, before, expected_tick=positioned["tick"])
                self._remember_game_ui_settings()
                self._hide_game_ui()
                from .hud_presets import HudPresets
                hp = getattr(project, "hud_presets", None)
                if isinstance(hp, HudPresets) and hp.follows_camera_kind:
                    self.apply_camera_kind_hud("pov", hp, plate=plate, hero_verified=True)
                self._recording_replay = (self._session, str(self._demo), positioned["tick"])
            except Exception:
                self.finish_pov_recording()
                raise

    def play_pov(self, project, speed=1.0, *, preview_only=False):
        with self._op_lock:
            bridge = self._native_bridge()
            if not getattr(self, "_pov_active", False) or bridge is None:
                raise RuntimeError("Prepare a POV recording before starting the segment.")
            self._native_pause_intent = None
            self._hold_loop_for_play()
            try:
                if not preview_only:
                    self._wait_for_recorder_ready()
                self._prepare_native_shot_replay()
                self._native_active = True
                self._native_manual = False
                if self._fast_active():
                    self._fast.rate = float(speed)
                    if not preview_only and self._recorder_active():
                        self._begin_fast_export(project, 0)
                bridge.prepare(project, 0, speed, False, self._session_name(), pov=True)
                bridge.play()
                self._demo_speed_changed = True
                self._request("demo_timescale " + numeric(speed) + "; demo_resume")
                self._playback_samples.clear()
                self._playback_details = {
                    "project": project.to_dict(),
                    "camera_source": "player_pov",
                    "speed": speed,
                    "pov_preview_only": bool(preview_only),
                }
                self._message("Previewing POV segment." if preview_only else "Playing POV segment.",
                              playing=True, playback_error=None, time=0)
                self._thread = threading.Thread(target=self._run_native,
                    args=(project, 0, speed, 120 if preview_only else 60, False),
                    daemon=True, name="DollyPOVPlayback")
                try:
                    self._thread.start()
                except RuntimeError:
                    self._thread = None
                    raise
            except Exception:
                self._release_play_loop_hold()
                self.finish_pov_recording()
                raise

    def preview_pov(self, project, speed=1.0):
        """Play a Player POV segment (with POV smoothing and Projectile Follow) without recording."""
        self.prepare_pov_recording(project)
        self.play_pov(project, speed=speed, preview_only=True)

    def last_pov_samples(self) -> list[dict]:
        """Snapshot of samples captured during the most recent POV preview or take."""
        with self._state_lock:
            return list(self._playback_samples)

    def finish_pov_recording(self):
        if not getattr(self, "_pov_active", False):
            return
        if not getattr(self, "_pov_ui_pending", False):
            self._end_fast_export()
            following = bool(self._follow_active)
            self._halt(native_action="release", preserve_follow=following)
            if following:
                self._pov_active = False
            self._finish_playback()
            bridge = self._native_bridge()
            if following:
                # A roster-selected Game Follow is the camera the user chose, so
                # finishing a segment must not tear the rig down or reveal the
                # replay UI (and its build-unverifiable health panel). Keep the
                # follow active with the HUD hidden for the next segment.
                self._game_ui_visible = False
                if bridge is not None and self._alive():
                    bridge.configure_editor(owner="panel")
                return
            self._pov_ui_pending = True
        bridge = self._native_bridge()
        error = self._restore_game_ui_settings()
        failed = error and any(name != OWN_HEALTH_HUD for name in self._game_ui_restore)
        if not failed:
            self._pov_active = self._pov_ui_pending = False
            self._game_ui_visible = True
        if bridge is not None and self._alive():
            bridge.configure_editor(owner="panel")
        if error:
            raise RuntimeError(error)

    def prepare_native_recording(self, project=None, *, frozen=False, start_time=0.0):
        with self._op_lock:
            if self._stage_map:
                return self._stage_prepare_recording(project, frozen=frozen)
            self._recording_replay = None
            self._recording_warmup = None
            bridge = self._require_recording_bridge("Recording preparation requires the native camera.")
            if frozen:
                return
            pose = self._native_pose(bridge.status(), "applied_pose" if self._native_active else "original_pose")
            self.stop()
            self._stop_event.clear()
            requested_start = 0.0
            if project is not None:
                project = Project.from_dict(project.to_dict())
                compile_effects(project)
                requested_start = self._shot_time(project, start_time)
                pose = project.evaluate(requested_start)
            self._recover_replay_for_shot()
            warmed = None
            try:
                if project is not None:
                    positioned = self._seek(project, requested_start)
                    start = self._seek_shot_time(project, requested_start, positioned)
                    pose = project.evaluate(start)
                    try:
                        positioned = self._warm_replay_for_shot(project, start, positioned, calibrate=True)
                    except Exception:
                        self.stop()
                        raise
                    if positioned["replay_warmup"].get("performed"):
                        warmed = {"project": project.to_dict(), "start": requested_start, "positioned": positioned}
                self.enter_native_flight(pose=pose)
                info = self._require_demo()
            except Exception:
                if self._debug_view.suspended:
                    self._resume_debug_view()
                raise
            if project is None:
                self._resume_debug_view()
            self._recording_replay = (self._session, str(self._demo), info["tick"])
            self._recording_warmup = warmed
            self._message("Replay prepared for recording. Play the shot once, then finish recording.")

    def _wait_for_recorder_ready(self, timeout=10.0):
        if getattr(self, "_player_capture_pending", False):
            return {"state": "recording"}
        bridge = self._native_bridge()
        read = getattr(bridge, "video_status", None)
        if not callable(read):
            raise RuntimeError("Recorder status is unavailable; the shot was not started.")
        deadline = time.perf_counter() + max(0.0, float(timeout))
        while True:
            status = read()
            if not isinstance(status, dict):
                raise RuntimeError("Recorder status is unavailable; the shot was not started.")
            state = str(status.get("state", "idle"))
            if state == "recording":
                return status
            if state == "failed":
                raise RuntimeError(str(status.get("error") or "The recorder failed before the shot began."))
            if state != "starting":
                raise RuntimeError("The recording is no longer starting. Finish or discard it and start a new recording.")
            if self._stop_event.is_set():
                raise RuntimeError("Recording preparation was cancelled before the shot began.")
            if time.perf_counter() >= deadline:
                raise RuntimeError("The recorder did not start in time. Finish recording and start a new recording before playing the shot.")
            self._stop_event.wait(.05)

    def _prepare_native_shot_replay(self, project=None, start=0):
        if self._stage_map:
            return self._stage_prepare_shot()
        if self._recorder_active():
            prepared, self._recording_replay = self._recording_replay, None
            warmed, self._recording_warmup = self._recording_warmup, None
            info = self._require_demo()
            native = self._native_bridge().status()
            if (prepared is None or (prepared[0] is not self._session or prepared[1:] != (str(self._demo), info["tick"]))
                    or not native.get("paused") or native.get("tick") != info["tick"]):
                raise RuntimeError("This recording has no unused prepared shot. Finish recording and start a new recording before playing again.")
            if warmed is not None and (project is None or warmed["project"] != project.to_dict()
                                       or abs(float(warmed.get("start", 0.0)) - float(start)) > 1e-6):
                raise RuntimeError("The camera path changed after effect settling. Finish recording and prepare it again.")
            self._wait_for_recorder_ready()
            return warmed
        self._recording_replay = None
        self._recording_warmup = None
        self._recover_replay_for_shot()

    def probe(self):
        with self._op_lock:
            try:
                result = self._probe()
            except Exception as exc:
                self._invalidate_probe(str(exc))
                self._message(str(exc), startup_stage="failed")
                raise
            self._probe_failure = None
            if isinstance(self._session, launcher.Session):
                from .graphics_profiles import audit_runtime
                try:
                    graphics = audit_runtime(
                        self._session.session_dir,
                        lambda command: self._request(command, timeout=3, allow_error=True),
                        query_batch=(
                            (lambda commands: self._request_batch(commands, timeout=3, allow_error=True))
                            if self._can_batch_console() else None
                        ),
                    )
                except (OSError, ValueError, RuntimeError) as exc:
                    graphics = {"warning": "Graphics profile runtime check unavailable: " + str(exc)}
                if graphics is not None:
                    self._startup_evidence["graphics_profile"] = graphics
                    result["graphics_profile"] = graphics
                    if graphics.get("warning"):
                        LOG.warning(graphics["warning"])
            return result

    def _probe(self):
        with self._op_lock:
            if self._stage_map:
                return self._stage_probe()
            self.stop()
            self._require_unlocker()
            if self._fast is not None and not self._fast.attached:
                self._attach_fast_replay()
            self._request("version", allow_error=True)
            info = self._require_demo(require_tick=False)
            names = ["spec_goto", "spec_pos", "cl_citadel_forceangles", "demo_info", "demo_pause", "demo_resume", "demo_gototick", "demo_timescale", ASPECT_CVAR,
                     "r_citadel_depthoffield_enable", "r_citadel_depthoffield_aperture_diameter", "r_citadel_depthoffield_focus_distance", "r_depth_of_field"]
            capabilities = {}
            cvar_names = [name for name in names if name.startswith("r_")]
            cmd_names = [name for name in names if not name.startswith("r_")]
            cvar_outputs = self._request_batch(cvar_names, allow_error=True)
            for name, response in zip(cvar_names, cvar_outputs):
                try:
                    read_cvar_value(name, response)
                    capabilities[name] = True
                except ValueError:
                    capabilities[name] = False
            cmd_avail = self._console_commands_available(cmd_names)
            for name in cmd_names:
                capabilities[name] = cmd_avail.get(name) is not False
            self._probe_result = {"version": __version__, "capabilities": capabilities, "demo": info,
                                  "live_tick_available": info.get("tick") is not None,
                                  "camera_effect_verified": False,
                                  "note": "Command availability only. Visual rotation, framing and DOF must be tested in the installed game."}
            rate = self.replay_tick_rate()
            if rate is None and capabilities.get("demo_info"):
                try:
                    meta = parse_demo_info(self._request("demo_info", allow_error=True))
                except (ConsoleError, ValueError, RuntimeError):
                    meta = None
                if (isinstance(meta, dict) and meta.get("playing")
                        and self._demo and self._same_replay(meta.get("name"))):
                    meta_rate = meta.get("tick_rate")
                    if (isinstance(meta_rate, (int, float)) and not isinstance(meta_rate, bool)
                            and math.isfinite(meta_rate) and meta_rate > 0):
                        info = dict(info, tick_rate=float(meta_rate))
                        if meta.get("playback_time") is not None:
                            info["playback_time"] = meta["playback_time"]
                        self._probe_result["demo"] = info
                        rate = float(meta_rate)
            self._probe_result["replay_tick_rate"] = rate
            native = self._native_bridge()
            if native is not None:
                native_status = native.status()
                self._native_last_status = native_status
                self._probe_result["native_camera"] = native_status
                if native_status.get("state") in ("starting", "fault", "unsupported"):
                    raise RuntimeError("Native camera is not ready: " + str(native_status.get("message") or native_status.get("state")))
                if int(native_status.get("frame_count", 0)) <= 0:
                    raise RuntimeError("Native camera has not seen a rendered replay view. Enter freecam and check camera support again.")
            needed = ("spec_goto", "spec_pos", "cl_citadel_forceangles", "demo_info", "demo_pause", "demo_resume", "demo_gototick", "demo_timescale", self.lens_cvar)
            missing = [name for name in needed if not capabilities.get(name)]
            if missing:
                raise RuntimeError("Required controls were not confirmed: " + ", ".join(missing) + ". Export diagnostics.")
            message = "Camera/replay commands found. Start a path from your current freecam view, move to another view, and Add camera here."
            if info.get("tick") is None:
                message += " Current replay tick is unavailable; export diagnostics or select Frozen preview explicitly."
            self._message(message, startup_stage="replay_ready")
            return self._probe_result

    def _invalidate_probe(self, reason=None):
        self._probe_result = {}
        self._probe_failure = reason

    def _require_probe(self):
        capabilities = self._probe_result.get("capabilities", {})
        for name in ("spec_goto", "cl_citadel_forceangles", self.lens_cvar):
            if not capabilities.get(name):
                reason = (" Last readiness failure: " + self._probe_failure
                          if self._probe_failure else "")
                raise RuntimeError(
                    "Camera support is not verified for this replay." + reason
                    + " In Dolly's desktop window, open Settings > Troubleshooting & recovery > "
                    "Startup controls... and click Check camera support once the replay has "
                    "finished loading. Then return to the editor.")

    def _capture_aspect_ratio(self):
        raw = read_cvar_value(ASPECT_CVAR, self._request(ASPECT_CVAR))
        if raw == 0:
            native = client_aspect_ratio(self.game_pid())
            aspect = native if native is not None else float(self.standard_aspect)
            source = "game_client_area" if native is not None else "shot_standard"
        else:
            aspect, source = raw, "r_aspectratio"
        if not math.isfinite(aspect) or not ASPECT_MIN <= aspect <= ASPECT_MAX:
            raise ValueError(f"Captured aspect ratio {aspect:g} is outside the editor range {ASPECT_MIN:g}–{ASPECT_MAX:g}. Check the framing standard or game override.")
        self._aspect_capture = {"raw": raw, "resolved": aspect, "source": source}
        return aspect

    def capture(self, shot_time):
        with self._op_lock:
            native = self._native_bridge()
            if native is not None and hasattr(native, "start_flight"):
                snapshot = self._sample_paused_native_view()
                frame, _ = self._record_native_capture(snapshot, shot_time, pause=False)
                return frame
            self._halt()
            paused_tick = self._paused_tick
            self._require_demo(require_tick=False)
            self._request("demo_pause")
            info = self._require_demo(require_tick=False)
            capture_tick = info.get("tick")
            if paused_tick is not None and capture_tick != paused_tick:
                self._invalidate_paused_camera()
                self._reset_camera_position()
                paused_tick = None
            if paused_tick is not None:
                self._check_paused_tick()
            aspect = self._capture_aspect_ratio()
            roll = self._applied_pose["roll"] if self._applied_pose else 0.0
            frame = parse_camera(self._request("spec_pos"), roll=roll, aspect_ratio=aspect)
            frame.time = float(shot_time)
            if not math.isfinite(frame.time) or frame.time < 0:
                raise ValueError("Shot time must be a finite, nonnegative number.")
            if capture_tick is not None and self._require_demo().get("tick") != capture_tick:
                self._invalidate_paused_camera()
                self._reset_camera_position()
                raise RuntimeError("The replay moved during Capture. Pause it and capture again.")
            if paused_tick is not None:
                self._check_paused_tick()
                refreshed = dict(self._paused_pose)
                refreshed.update(asdict(frame))
                self._set_paused_pose(refreshed, paused_tick)
            self._message("Captured the current freecam view and aspect ratio; replay paused. Roll keeps Dolly's last applied value, or zero; edit Bank if needed.")
            return frame

    def _wait_paused_native_view(self, bridge, after_frame, *, timeout=None, expected_tick=None, tick_tolerance=0):
        deadline = time.perf_counter() + (NATIVE_PAUSE_TIMEOUT if timeout is None else timeout)
        previous_tick = None
        previous_frame = int(after_frame)
        while True:
            self._require_connection()
            self._check_paused_cancelled()
            if self._replay_recovery_active:
                self._check_position_cancelled()
            current = bridge.status()
            self._require_native_demo(current, allow_idle=True)
            frame = int(current.get("frame_count", 0))
            if frame > previous_frame:
                tick = int(current["tick"])
                at_expected = (expected_tick is None
                               or int(expected_tick) <= tick <= int(expected_tick) + tick_tolerance)
                if current.get("paused") and tick >= 0 and at_expected:
                    if previous_tick == tick:
                        return current
                    previous_tick = tick
                else:
                    previous_tick = None
                previous_frame = frame
            remaining = deadline - time.perf_counter()
            if remaining <= 0:
                raise RuntimeError("The pause command was sent, but Deadlock has not rendered a stable paused view. Wait for the game to respond before editing or capturing a camera.")
            time.sleep(min(.01, remaining))

    def _sample_paused_native_view(self):
        if not self._native_manual:
            self._halt(native_action="native_hold", preserve_follow=(
                self._follow_active and self._participant_follow_current() is not None))
        self._require_demo(require_tick=False)
        bridge = self._native_bridge()
        before = bridge.status()
        self._require_native_demo(before, allow_idle=True)
        if self._stage_map:
            current = before
            field = "applied_pose" if self._native_active else "original_pose"
            return {"pose": list(current[field]), "tick": 0, "paused": True,
                    "horizontal_fov": current.get("applied_fov" if self._native_active else "original_fov")}
        self._request("demo_pause")
        current = self._wait_paused_native_view(bridge, before["frame_count"])
        field = "applied_pose" if self._native_active else "original_pose"
        return {"pose": list(current[field]), "tick": int(current["tick"]), "paused": True,
                "horizontal_fov": current.get("applied_fov" if self._native_active else "original_fov")}

    def capture_native_snapshot(self, snapshot, time=0.0, *, pause=False):
        if type(pause) is not bool:
            raise ValueError("Pause after capture must be a boolean.")
        return self._record_native_capture(snapshot, time, pause=pause)

    def _record_native_capture(self, snapshot, time=0.0, *, pause=True):
        with self._op_lock:
            if not isinstance(snapshot, dict):
                raise ValueError("Native capture requires a camera snapshot.")
            pose = self._native_pose({"applied_pose": snapshot.get("pose")})
            tick = snapshot.get("tick")
            if isinstance(tick, bool) or not isinstance(tick, int) or tick < 0:
                raise ValueError("Native capture has no valid replay tick.")
            if not isinstance(snapshot.get("paused"), bool):
                raise ValueError("Native capture has no valid replay pause state.")
            shot_time = float(time)
            if not math.isfinite(shot_time) or shot_time < 0:
                raise ValueError("Shot time must be a finite, nonnegative number.")
            if not ASPECT_MIN <= pose["aspect_ratio"] <= ASPECT_MAX:
                raise ValueError("Native camera framing is outside the supported aspect range.")
            horizontal_fov = snapshot.get("horizontal_fov")
            if horizontal_fov is not None:
                if (isinstance(horizontal_fov, bool) or not isinstance(horizontal_fov, (float, int))
                        or not math.isfinite(horizontal_fov) or not 1 < horizontal_fov < 179):
                    raise ValueError("Native camera capture has an invalid rendered lens.")
            bridge = self._native_bridge()
            if bridge is None:
                raise RuntimeError("The native camera session is no longer available.")
            self._require_demo()
            current = bridge.status()
            self._require_native_demo(current, allow_idle=True)
            stage_active = bool(self._stage_map)
            if not stage_active:
                if snapshot["paused"] and int(current["tick"]) != tick:
                    raise RuntimeError("The replay moved after this camera capture. Capture the current view again.")
                if not snapshot["paused"] and int(current["tick"]) < tick:
                    raise RuntimeError("The replay rewound after this camera capture. Capture the current view again.")
            # Taking a key must not turn off native flight. The pose belongs
            # to the input event; later render updates cannot mutate this key.
            # An authored path still stops before becoming an editing capture.
            if not self._native_manual and pause:
                self._halt(native_action="native_hold", preserve_follow=(
                    self._follow_active and self._participant_follow_current() is not None))
            if not stage_active:
                if pause:
                    self._request("demo_pause")
                    current = self._wait_paused_native_view(bridge, current["frame_count"])
                if (pause or snapshot["paused"]) and not current.get("paused"):
                    raise RuntimeError("The replay resumed during Capture. Capture the current view again.")
                if (snapshot["paused"] and int(current["tick"]) != tick) or int(current["tick"]) < tick:
                    raise RuntimeError("The replay moved after this camera capture. Capture the current view again.")
            frame = Keyframe(time=shot_time, **pose)
            if horizontal_fov is not None:
                frame.lens_scale = math.tan(math.radians(horizontal_fov / 2)) / frame.aspect_ratio
            if self._native_manual and (current.get("paused") or stage_active):
                if not self.status().get("paused_flight"):
                    owner = "panel"
                    if callable(getattr(bridge, "editor_status", None)):
                        editor = bridge.editor_status()
                        owner = editor.get("owner", editor.get("input_mode", "panel"))
                        if owner not in ("panel", "flight", "console", "game_ui"):
                            owner = "panel"
                    armed = bridge.start_flight(self._session_name())
                    self._detach_spectator_view()
                    bridge.configure_editor(owner=owner)
                    self._require_native_demo(armed)
                    if not stage_active and (not armed.get("paused") or int(armed["tick"]) != int(current["tick"])):
                        self._release_native_camera()
                        raise RuntimeError("The replay moved while returning to paused camera movement. Capture again.")
                    paused_pose = self._native_pose(armed)
                    paused_pose.update(time=float(armed.get("phase", 0)), cvars={})
                    self._set_paused_pose(paused_pose, int(armed["tick"]))
                    with self._state_lock:
                        self._state["paused_flight"] = True
                else:
                    paused_pose = self._native_pose(current)
                    paused_pose.update(time=float(current.get("phase", 0)), cvars={})
                    self._set_paused_pose(paused_pose, int(current["tick"]))
            if stage_active:
                self._message("Captured the rendered camera view on the live stage.",
                              tick=0, captured_tick=0, replay_paused=False)
            else:
                self._message("Captured the rendered camera view. " +
                              ("Replay remains paused." if current.get("paused") else "Replay keeps playing."),
                              tick=int(current["tick"]), captured_tick=tick, replay_paused=bool(current.get("paused")))
            return frame, (0 if stage_active else tick)

    def current_tick(self):
        with self._op_lock:
            return int(self._require_demo()["tick"])

    def capture_at_replay(self, start_tick, tick_rate):
        with self._op_lock:
            tick_rate = float(tick_rate)
            if not math.isfinite(tick_rate) or tick_rate <= 0:
                raise ValueError("Replay tick rate must be a positive finite number.")
            if start_tick is not None:
                start_tick = float(start_tick)
                if not math.isfinite(start_tick) or start_tick < 0 or not start_tick.is_integer():
                    raise ValueError("Shot start tick must be a nonnegative integer.")
            detected = self.replay_tick_rate()
            if detected is not None and not tick_rates_match(detected, tick_rate):
                raise RuntimeError(tick_rate_advice(detected, tick_rate))
            if self._supports_native_flight():
                snapshot = self._sample_paused_native_view()
                tick = snapshot["tick"]
                shot_time = 0.0 if start_tick is None else (tick - start_tick) / tick_rate
                if shot_time < 0:
                    raise ValueError("Replay is before this shot's start. Start a new path here or choose Timed shot.")
                frame, _ = self._record_native_capture(snapshot, shot_time, pause=False)
                return frame
            if not self._native_manual:
                self._halt()
            self._require_demo()
            self._request("demo_pause")
            info = self._require_demo()
            tick = int(info["tick"])
            shot_time = 0.0 if start_tick is None else (tick - start_tick) / tick_rate
            if shot_time < 0:
                raise ValueError("Replay is before this shot's start. Start a new path here or choose Timed shot.")
            frame = self.capture(shot_time)
            if int(self._require_demo()["tick"]) != tick:
                raise RuntimeError("The replay moved while capturing. Pause it and capture again.")
            with self._state_lock:
                self._state["tick"] = tick
            return frame

    def _validate_project(self, project):
        project.validate()
        if any(k.lens_scale is not None for k in project.all_camera_keys()) and self._native_bridge() is None:
            raise ValueError("This shot contains a captured lens and requires the Native camera backend.")
        if not (project.keyframes or project.camera_cuts and project.all_camera_keys()):
            raise ValueError("Add at least one camera keyframe.")
        for key in project.all_camera_keys():
            frame_commands(project.evaluate(key.time), self.lens_cvar)
        names = set(project.setup_values)
        for track in project.tracks:
            names.add(track.name)
            if track.name in DISCRETE and track.interpolation != "step":
                raise ValueError(f"Use Step interpolation for {track.name}.")
            for key in track.keys:
                frame_commands(project.evaluate(key.time), self.lens_cvar)
            if track.restore_value is not None:
                restore_frame = project.evaluate(project.all_camera_keys()[0].time)
                restore_frame["cvars"] = {track.name: track.restore_value}
                frame_commands(restore_frame, self.lens_cvar)
        if names.intersection(LEGACY_FOV_CONTROLS | {ASPECT_CVAR}):
            raise ValueError("Use the Framing curve for aspect ratio. Legacy FOV and duplicate aspect tracks are disabled.")
        return names | {self.lens_cvar}

    def _snapshot(self, project):
        names = self._validate_project(project)
        self.standard_aspect = project.standard_aspect
        overrides = {track.name: track.restore_value for track in project.tracks if track.restore_value is not None}
        for name in sorted(names):
            if name not in self._restore:
                current = read_cvar_value(name, self._request(name))
                self._restore[name] = current if name not in overrides else overrides[name]

    def _suppress_overhead_bars_for_aux_plate(self):
        """Hide floating overhead health bars/names during non-Color export plates."""
        if getattr(self, "_healthbars_hidden", False):
            return
        for name in (HEALTHBAR_ENABLED_CVAR, *HEALTHBAR_SCALE_CVARS):
            try:
                cur_val = read_cvar_value(name, self._request(name))
            except (ValueError, RuntimeError, KeyError):
                continue
            if cur_val != 0.0:
                if name not in self._game_ui_restore and name not in self._replay_hud_restore:
                    self._playback_restore.setdefault(name, cur_val)
                self._request(name + " 0")

    def _prepare_playback_settings(self, hide_hud, *, hud_presets=None, camera_kind="path",
                                   plate="color", hero_verified=False):
        from .hud_presets import NON_COLOR_PLATES, HudPresets
        is_aux_plate = str(plate or "color").lower() in NON_COLOR_PLATES
        if (isinstance(hud_presets, HudPresets) and hud_presets.follows_camera_kind
                and (hide_hud or not hud_presets.is_default())):
            # H1: When per-camera-kind HUD presets are enabled, apply the resolved
            # preset directly (non-Color auxiliary plates still force "clean").
            self.apply_camera_kind_hud(camera_kind, hud_presets, plate=plate,
                                       hero_verified=hero_verified)
        elif hide_hud:
            read_cvar_value("citadel_hud_visible", self._request("citadel_hud_visible"))
            self._playback_restore["citadel_hud_visible"] = 1.0
            self._request("citadel_hud_visible 0")
            self._temporary_playback_value("citadel_hide_replay_hud", 1.0)
            self._suppress_own_health_hud()
            if is_aux_plate:
                self._suppress_overhead_bars_for_aux_plate()
        self._temporary_playback_value("engine_no_focus_sleep", 0.0)

    def apply_camera_kind_hud(self, kind: str, presets=None, *, plate: str = "color",
                              hero_verified: bool = False) -> str | None:
        """Apply per-camera-kind HUD preset while upholding HudOwnership.tla invariants.

        Never overwrites an existing `_playback_restore` original, refuses to
        override while Game UI owns the HUD, forces ``clean`` on non-Color
        auxiliary export plates, and guards ``citadel_hud_hide_own_health = 0``
        behind ``hero_verified`` + `_safe_health_hud_values`.
        """
        from .hud_presets import HUD_PRESETS_DEFAULT, NON_COLOR_PLATES, HudPresets, preset_cvar_targets
        if getattr(self, "_game_ui_visible", False) and not getattr(self, "_pov_active", False):
            return None
        cfg = presets if isinstance(presets, HudPresets) else HUD_PRESETS_DEFAULT
        if not cfg.follows_camera_kind:
            return None
        is_aux_plate = str(plate or "color").lower() in NON_COLOR_PLATES
        target_preset = cfg.resolve(kind, plate=plate)
        allow_own = bool(hero_verified and kind == "pov" and target_preset == "pov_full")
        targets = preset_cvar_targets(target_preset, allow_own_health=allow_own)
        # Keep citadel_hud_visible when Broadcast or POV Full is requested while
        # still forcing citadel_hud_hide_own_health=1 whenever hero context is
        # unverified (upholds HudOwnership.tla PovOwnHealthGuarded).
        if self._own_health_hud_value() is None:
            targets[OWN_HEALTH_HUD] = 1.0
            safe_targets = dict(targets)
        else:
            safe_targets, _ = self._safe_health_hud_values(targets, keep_hud=True)
            safe_targets, _ = self._require_own_health_hud(safe_targets, keep_hud=True)
        for name, target_val in sorted(safe_targets.items()):
            try:
                cur_val = read_cvar_value(name, self._request(name))
            except (ValueError, RuntimeError) as exc:
                LOG.info("Optional HUD preset cvar %s unavailable: %s", name, exc)
                continue
            if cur_val != target_val:
                # Never overwrite an already-saved user original (NoDollyOriginal),
                # and never re-journal a key already owned by _game_ui_restore or
                # _replay_hud_restore.
                if name not in self._game_ui_restore and name not in self._replay_hud_restore:
                    self._playback_restore.setdefault(name, cur_val)
                self._request(name + " " + numeric(target_val))
        if is_aux_plate:
            # Auxiliary non-Color export plates (world/players/effects/sky/depth)
            # must never bake floating overhead health bars or player names even
            # when the user toggled them on for Color views.
            self._suppress_overhead_bars_for_aux_plate()
        self._active_camera_kind = kind
        self._active_hud_preset = target_preset
        return target_preset

    def sync_live_hud_preset(self, kind: str, presets=None, *,
                             hero_verified: bool = False) -> str | None:
        """Apply or release per-camera-kind HUD presets live outside shot playback."""
        from .hud_presets import HUD_PRESETS_DEFAULT, HudPresets
        with self._op_lock:
            if (self._stage_map or self._game_ui_visible or self._recorder_active()
                    or (self._thread is not None and self._thread.is_alive())
                    or not self._alive() or self._session is None or self._demo is None):
                return None
            cfg = presets if isinstance(presets, HudPresets) else HUD_PRESETS_DEFAULT
            if not cfg.follows_camera_kind:
                had_preset = self._active_hud_preset is not None or bool(self._playback_restore)
                self._active_camera_kind = None
                self._active_hud_preset = None
                if self._playback_restore:
                    err = self._restore_playback_settings()
                    if err:
                        LOG.warning("HUD preset release warning: %s", err)
                if had_preset and self._follow_active:
                    want_hud = 1.0 if self._show_replay_hud else 0.0
                    try:
                        cur = read_cvar_value("citadel_hud_visible", self._request("citadel_hud_visible"))
                        if cur != want_hud:
                            self._request("citadel_hud_visible " + numeric(want_hud))
                    except (ValueError, RuntimeError) as exc:
                        LOG.info("Follow HUD reset skipped: %s", exc)
                return None
            if self._replay_hud_restore:
                self._restore_replay_hud()
            return self.apply_camera_kind_hud(kind, cfg, plate="color",
                                              hero_verified=hero_verified)

    def _temporary_playback_value(self, name, target, *, force_journal=False):
        try:
            value = read_cvar_value(name, self._request(name))
        except (ValueError, RuntimeError) as exc:
            LOG.info("Optional playback setting %s unavailable: %s", name, exc)
            return
        if force_journal:
            self._playback_restore.setdefault(name, value)
        if value != target:
            self._playback_restore.setdefault(name, value)
            self._request(name + " " + numeric(target))

    def _restore_playback_settings(self):
        if not self._playback_restore:
            return None
        try:
            self._require_connection()
            if OWN_HEALTH_HUD in self._playback_restore:
                self._game_ui_restore.setdefault(OWN_HEALTH_HUD, self._playback_restore.pop(OWN_HEALTH_HUD))
            if not self._playback_restore:
                return None
            requested = dict(self._playback_restore)
            if (not self._stage_map
                    and callable(getattr(self, "_fast_active", None))
                    and self._fast_active()
                    and "citadel_hide_replay_hud" in requested):
                requested["citadel_hide_replay_hud"] = 1.0
            values, pending = self._safe_health_hud_values(requested)
            values, deferred = self._require_own_health_hud(values)
            pending = pending or deferred
            if pending:
                for name, value in requested.items():
                    if values.get(name) != value:
                        self._game_ui_restore.setdefault(name, value)
            self._request("; ".join(name + " " + numeric(value)
                                    for name, value in sorted(values.items())))
            if pending:
                self._verify_game_ui_values(values)
            self._playback_restore.clear()
            self._active_camera_kind = None
            self._active_hud_preset = None
        except Exception as exc:
            LOG.warning("Playback setting restoration remains pending: %s", exc)
            return "HUD/background settings could not be restored; reconnect and use Stop / restore. " + str(exc)
        return None

    def _reset_camera_position(self):
        self._camera_offset = dict.fromkeys(CAMERA_AXES, 0.0)
        self._camera_calibration = {}

    def _position_commands(self, frame):
        command_frame = dict(frame)
        for axis in CAMERA_AXES:
            command_frame[axis] -= self._camera_offset[axis]
        return frame_commands(command_frame, self.lens_cvar)

    def _check_position_cancelled(self):
        self._check_paused_cancelled()
        if self._stop_event.is_set():
            raise RuntimeError("Camera position check cancelled.")

    def _settled_camera(self, frame):
        samples = self._camera_calibration["attempts"][-1]["samples"]
        if self._stop_event.wait(2 * CAMERA_SETTLE_INTERVAL):
            self._check_position_cancelled()
        for _ in range(CAMERA_SETTLE_LIMIT):
            self._check_position_cancelled()
            pose = parse_camera(self._request("spec_pos", timeout=1), roll=frame["roll"], aspect_ratio=frame["aspect_ratio"])
            samples.append({axis: getattr(pose, axis) for axis in CAMERA_AXES})
            recent = samples[-CAMERA_SETTLE_SAMPLES:]
            if len(recent) == CAMERA_SETTLE_SAMPLES and all(
                max(p[axis] for p in recent) - min(p[axis] for p in recent)
                <= CAMERA_STABILITY_TOLERANCE + 1e-8 for axis in CAMERA_AXES
            ):
                return samples[-1]
            if self._stop_event.wait(CAMERA_SETTLE_INTERVAL):
                self._check_position_cancelled()
        raise RuntimeError("Camera position did not settle. Release movement keys and enter replay freecam, then retry. Export diagnostics if it persists.")

    def _measure_position(self, frame, stage, position_only=False):
        self._check_position_cancelled()
        attempt = {"stage": stage, "requested": {a: frame[a] for a in CAMERA_AXES},
                   "commanded": {a: frame[a] - self._camera_offset[a] for a in CAMERA_AXES},
                   "offset": dict(self._camera_offset), "samples": []}
        self._camera_calibration["attempts"].append(attempt)
        command = self._position_commands(frame)
        self._request(command.split(";", 1)[0] if position_only else command)
        observed = self._settled_camera(frame)
        attempt["observed"] = observed
        residual = {a: observed[a] - frame[a] for a in CAMERA_AXES}
        attempt["residual"] = residual
        return residual

    @staticmethod
    def _position_matches(residual):
        return all(abs(value) <= CAMERA_POSITION_TOLERANCE for value in residual.values())

    def _converge_position(self, frame, stage):
        previous_error = None
        stalled = 0
        for _ in range(CAMERA_CORRECTION_LIMIT):
            residual = self._measure_position(frame, stage)
            if self._position_matches(residual):
                residual = self._measure_position(frame, stage + "_hold")
                if self._position_matches(residual):
                    return residual
            error = max(abs(v) for v in residual.values())
            stalled = stalled + 1 if previous_error is not None and error >= previous_error - .05 else 0
            if stalled >= 3:
                raise CameraPositionError("Camera position stopped converging. The current camera mode or collision may be limiting movement. Export diagnostics if it persists.")
            previous_error = error
            offset = {a: self._camera_offset[a] + residual[a] for a in CAMERA_AXES}
            if math.sqrt(sum(value * value for value in offset.values())) > CAMERA_MAX_OFFSET:
                raise CameraPositionError("Camera position correction exceeded its measurement limit. Enter replay freecam and retry; export diagnostics if it persists.")
            self._camera_offset = offset
            self._camera_calibration["offset"] = dict(offset)
        raise CameraPositionError("Camera position was still outside tolerance after the correction limit. Export diagnostics so the remaining response can be checked.")

    def _position_frame(self, frame, *, direct=False):
        previous_offset = dict(self._camera_offset)
        self._camera_calibration = {"verified": False, "height_response_verified": False,
                                    "offset": dict(self._camera_offset), "attempts": [],
                                    "frame": dict(frame),
                                    "position_tolerance": CAMERA_POSITION_TOLERANCE,
                                    "correction_limit": CAMERA_CORRECTION_LIMIT}
        self._message("Checking camera position and height while paused. Release movement keys.")
        try:
            self._check_position_cancelled()
            self._request(frame_commands(frame, self.lens_cvar).split("; ", 1)[1])
            aspect = read_cvar_value(ASPECT_CVAR, self._request(ASPECT_CVAR))
            self._camera_calibration["lens"] = {"control": ASPECT_CVAR,
                "requested": frame["aspect_ratio"], "observed": aspect,
                "verified": abs(aspect - frame["aspect_ratio"]) <= .001}
            if not self._camera_calibration["lens"]["verified"]:
                raise RuntimeError(f"The game reported aspect ratio {aspect:g} after requesting {frame['aspect_ratio']:g}. Export diagnostics; the framing override may be limited in this mode.")
            target_residual = self._converge_position(frame, "target")

            probe = dict(frame, **{a: frame[a] + CAMERA_HEIGHT_PROBE
                                    for a in (CAMERA_AXES if direct else ("z",))})
            try:
                probe_residual = self._measure_position(probe, "translation_probe" if direct else "height_probe")
            except Exception:
                if not self._stop_event.is_set():
                    try:
                        self._require_demo(require_tick=False)
                        self._measure_position(frame, "return_after_probe_error", position_only=True)
                    except Exception as exc:
                        self._camera_calibration["return_error"] = str(exc)
                raise
            response = {a: probe[a] + probe_residual[a] - frame[a] - target_residual[a]
                        for a in CAMERA_AXES}
            self._camera_calibration["height_response"] = {
                "commanded_delta_z": CAMERA_HEIGHT_PROBE, "observed_delta": response,
                "gain_z": response["z"] / CAMERA_HEIGHT_PROBE}
            if direct:
                returned = self._measure_position(frame, "translation_return")
                gains = {a: response[a] / CAMERA_HEIGHT_PROBE for a in CAMERA_AXES}
                self._camera_calibration["translation_response"] = {
                    "commanded_delta": dict.fromkeys(CAMERA_AXES, CAMERA_HEIGHT_PROBE),
                    "observed_delta": response, "gain": gains, "return_residual": returned}
                if not all(.9 <= gain <= 1.1 for gain in gains.values()) or not self._position_matches(returned):
                    raise CameraPositionError("The paused camera still applies only part of a position change. Camera movement was not started because native Resume could jump to a hidden position. Enter replay freecam, release movement keys and retry; export diagnostics if it persists.")
                self._camera_calibration["direct_response_verified"] = True
            else:
                self._converge_position(frame, "final")
                if (not .1 * CAMERA_HEIGHT_PROBE <= response["z"] <= 4 * CAMERA_HEIGHT_PROBE or
                    any(abs(response[a]) > .1 * CAMERA_HEIGHT_PROBE for a in ("x", "y"))):
                    raise RuntimeError("Camera height did not follow the position command consistently. Enter replay freecam and retry; export diagnostics if it persists.")
            self._camera_calibration["height_response_verified"] = True
            self._check_position_cancelled()
            self._camera_calibration["verified"] = True
            self._camera_calibration["offset"] = dict(self._camera_offset)
            self._applied_pose = frame
            LOG.info("Camera position verified; measured spec_goto offset: %s", self._camera_offset)
        except Exception as exc:
            self._camera_calibration["error"] = str(exc)
            # Failed measurements must not replace the previous starting
            # estimate. Every retry still runs fresh verification before use.
            self._camera_offset = previous_offset
            self._camera_calibration["restored_offset"] = dict(previous_offset)
            self._message("Camera position check failed: " + str(exc), playing=False)
            raise

    def _position_direct_frame(self, frame, tick=None, *, refresh=False):
        """Verify a usable camera origin, rather than a local paused fit.

        Some paused spectator states expose only a fraction of spec_goto's
        displacement. Fitting an additive offset in that state can place the
        hidden origin far away; native Resume then reveals it. Refreshing the
        exact same tick can be a no-op. A bounded adjacent-tick round trip is
        a recovery attempt, not an assumption about the engine. The final
        tick and a direct XYZ displacement and return must still pass.
        """
        refresh_details = None
        failed_calibration = None
        self._reset_camera_position()
        try:
            if refresh:
                if tick is None:
                    raise RuntimeError("A readable replay tick is needed to refresh the paused camera.")
                refresh_details = self._refresh_camera_tick(tick)
            try:
                self._position_frame(frame, direct=True)
            except CameraPositionError:
                if refresh or tick is None:
                    raise
                failed_calibration = deepcopy(self._camera_calibration)
                self._check_position_cancelled()
                refresh_details = self._refresh_camera_tick(tick)
                self._reset_camera_position()
                self._position_frame(frame, direct=True)
            if tick is not None and int(self._require_demo()["tick"]) != int(tick):
                raise RuntimeError("The replay moved during the camera position check. Keep it paused and retry.")
            self._check_position_cancelled()
        except Exception as exc:
            self._camera_calibration["verified"] = False
            self._camera_calibration["error"] = str(exc)
            self._message("Camera position check failed: " + str(exc), playing=False)
            raise
        finally:
            self._camera_calibration["same_tick_refresh"] = False
            self._camera_calibration["refresh"] = refresh_details or self._camera_calibration.get("refresh")
            if failed_calibration is not None:
                self._camera_calibration["before_refresh"] = failed_calibration
            self._camera_calibration["prepared_tick"] = tick

    def _refresh_camera_tick(self, tick):
        tick = int(tick)
        self._check_position_cancelled()
        info = self._require_demo()
        if int(info["tick"]) != tick:
            raise RuntimeError("The replay moved before camera refresh. Pause it and retry.")
        neighbour = tick - 1 if tick > 0 else 1
        total = info.get("total_ticks")
        if tick < 0 or (tick == 0 and (total is None or int(total) <= neighbour)):
            raise RuntimeError("A neighbouring replay tick is unavailable for camera refresh. Seek slightly into the replay and retry.")
        details = {"method": "adjacent_tick_round_trip", "target_tick": tick,
                   "neighbour_tick": neighbour, "verified": False, "seeks": []}
        self._camera_calibration["refresh"] = details
        self._message("Refreshing the paused camera, then returning to this replay tick. Release movement keys.")
        try:
            expected_tick = tick
            for target in (neighbour, tick):
                self._check_position_cancelled()
                if int(self._require_demo()["tick"]) != expected_tick:
                    raise RuntimeError("The replay moved during camera refresh. Pause it and retry.")
                try:
                    self._seek_tick(target)
                finally:
                    details["seeks"].append(deepcopy(self._last_seek_details))
                expected_tick = target
            details["verified"] = True
            return details
        except Exception as exc:
            details["error"] = str(exc)
            raise

    def _reset_motion_observations(self, frame):
        self._recent_camera_targets.clear()
        self._recent_camera_targets.append((time.perf_counter(), dict(frame)))
        self._next_camera_readback = 0.0
        self._camera_drift_samples = 0

    @staticmethod
    def _segment_distance(point, start, end):
        delta = [end[a] - start[a] for a in CAMERA_AXES]
        squared = sum(v * v for v in delta)
        fraction = (sum((point[a] - start[a]) * delta[i]
                        for i, a in enumerate(CAMERA_AXES)) / squared) if squared else 0
        fraction = max(0.0, min(1.0, fraction))
        return math.sqrt(sum((point[a] - start[a] - fraction * delta[i]) ** 2
                             for i, a in enumerate(CAMERA_AXES)))

    def _observe_motion_frame(self, frame, output, sent_at, received_at, tick, *, sampled, manual=False):
        """Keep bounded numeric traces and stop sustained visible drift.

        A console reply can precede rendering, so compare readbacks with the
        last 120 ms of commanded segments, not just this batch's endpoint.
        Readbacks never train the additive camera offset during movement.
        """
        recent = [pose for stamp, pose in self._recent_camera_targets if stamp >= sent_at - .12]
        if not recent and self._recent_camera_targets:
            recent = [self._recent_camera_targets[-1][1]]
        recent.append(frame)
        self._recent_camera_targets.append((sent_at, dict(frame)))
        sample = {"sent_at": sent_at, "received_at": received_at, "tick": tick,
                  "time": frame.get("time"),
                  "pose": {a: frame[a] for a in (*CAMERA_AXES, "pitch", "yaw", "roll")},
                  "aspect_ratio": frame["aspect_ratio"]}
        failure = None
        if sampled:
            observed = asdict(parse_camera_readback(output, roll=frame["roll"], aspect_ratio=frame["aspect_ratio"]))
            sample["observed_pose"] = {a: observed[a] for a in (*CAMERA_AXES, "pitch", "yaw")}
            pairs = list(zip(recent, recent[1:])) or [(frame, frame)]
            distance = min(self._segment_distance(observed, first, last) for first, last in pairs)
            sample["visible_distance_from_recent_path"] = distance
            self._camera_drift_samples = self._camera_drift_samples + 1 if distance > CAMERA_DRIFT_LIMIT else 0
            sample["consecutive_large_drift"] = self._camera_drift_samples
            if self._camera_drift_samples >= CAMERA_DRIFT_SAMPLES:
                measured = dict(frame)
                measured.update({a: observed[a] for a in (*CAMERA_AXES, "pitch", "yaw")})
                self._applied_pose = measured
                if manual:
                    self._paused_details["last_visible_pose"] = deepcopy(measured)
                failure = "The visible camera stopped following its commands. Movement stopped before further camera writes. Start Paused camera controls again to refresh the current view, or retry Play shot; export diagnostics if it persists."
        with self._state_lock:
            (self._paused_samples if manual else self._playback_samples).append(sample)
        if failure:
            raise RuntimeError(failure)

    def _invalidate_paused_camera(self):
        self._paused_pose = None
        self._paused_tick = None
        with self._state_lock:
            self._state.update(paused_camera=False, paused_flight=False, paused_tick=None)

    def _set_paused_pose(self, frame, tick):
        self._paused_pose = deepcopy(frame)
        self._paused_tick = int(tick)
        self._applied_pose = deepcopy(frame)
        with self._state_lock:
            self._state.update(paused_camera=True, paused_tick=int(tick), tick=int(tick))
            self._paused_details.update(tick=int(tick), pose=deepcopy(frame))

    def _check_paused_tick(self, output=None):
        if self._paused_pose is None or self._paused_tick is None:
            raise RuntimeError("Start Paused camera controls before moving the camera.")
        try:
            info = self._require_demo() if output is None else self._resolve_demo(output)
            if int(info["tick"]) != self._paused_tick:
                raise RuntimeError("The replay moved while Paused camera was active. Camera controls stopped; pause the replay and start controls again.")
        except Exception:
            self._invalidate_paused_camera()
            raise
        return info

    def _prepare_paused_camera(self):
        self._halt()
        self._check_paused_cancelled()
        self._invalidate_paused_camera()
        self._stop_event.clear()
        self._require_probe()
        self._require_demo()
        restoration_error = self._restore_playback_settings()
        if restoration_error:
            raise RuntimeError(restoration_error)
        self._request("demo_pause")
        return int(self._require_demo()["tick"])

    def _check_paused_cancelled(self):
        if self._paused_cancelled is not None and self._paused_cancelled():
            raise RuntimeError("Paused camera operation cancelled.")

    @contextmanager
    def _paused_preparation(self, cancelled):
        if cancelled is not None and not callable(cancelled):
            raise ValueError("Paused camera cancellation must be callable.")
        previous = self._paused_cancelled
        self._paused_cancelled = cancelled
        try:
            self._check_paused_cancelled()
            yield
        finally:
            self._paused_cancelled = previous

    def _verify_paused_camera(self, frame, tick, source):
        self._paused_details = {"source": source, "tick": tick, "updates": 0,
                                "elapsed_seconds": 0, "runtime_verified_in_Deadlock": False}
        self._paused_samples.clear()
        try:
            self._check_position_cancelled()
            if int(self._require_demo()["tick"]) != tick:
                raise RuntimeError("The replay moved before the camera check. Pause it and start Paused camera again.")
            self._position_direct_frame(frame, tick)
            if int(self._require_demo()["tick"]) != tick:
                raise RuntimeError("The replay moved during the camera check. Pause it and start Paused camera again.")
            self._check_position_cancelled()
            self._set_paused_pose(frame, tick)
            self._paused_details["startup_calibration"] = deepcopy(self._camera_calibration)
            self._reset_motion_observations(frame)
        except Exception as exc:
            self._paused_details["error"] = str(exc)
            self._invalidate_paused_camera()
            raise
        return deepcopy(frame)

    def begin_paused_camera(self, *, cancelled=None):
        if self._supports_native_flight():
            return self.enter_native_flight(cancelled=cancelled)
        with self._op_lock, self._paused_preparation(cancelled):
            tick = self._prepare_paused_camera()
            aspect = self._capture_aspect_ratio()
            self._restore.setdefault(ASPECT_CVAR, self._aspect_capture["raw"])
            roll = self._applied_pose["roll"] if self._applied_pose else 0.0
            key = parse_camera(self._request("spec_pos"), roll=roll, aspect_ratio=aspect)
            frame = asdict(key)
            frame["cvars"] = {}
            result = self._verify_paused_camera(frame, tick, "current_freecam")
            self._message("Paused camera ready. Move or switch saved views without advancing the replay.")
            return result

    def select_paused_camera(self, project, shot_time, *, cancelled=None):
        if self._supports_native_flight():
            with self._op_lock, self._paused_preparation(cancelled):
                self._validate_project(project)
                shot_time = self._shot_time(project, shot_time)
                self._halt(native_action="native_hold")
                self._require_probe()
                self._require_demo()
                was_stage_play = bool(self._stage_map and self._game_ui_visible)
                if self._stage_map:
                    self._stage_enter_camera_view()
                else:
                    self._request("demo_pause")
                self._snapshot(project)
                bridge = self._native_bridge()
                bridge.prepare(project, shot_time, 1.0, True, self._session_name())
                self._native_active = True
                self._native_manual = True
                if was_stage_play:
                    bridge.configure_editor(owner="panel")
                self._detach_spectator_view()
                status = bridge.status()
                self._require_native_demo(status)
                frame = self._native_pose(status)
                cvars_fn = getattr(project, "evaluate_cvars", None)
                frame.update(time=shot_time, cvars=dict(cvars_fn(shot_time) if callable(cvars_fn) else project.evaluate(shot_time)["cvars"]))
                self._set_paused_pose(frame, int(status["tick"]))
                message = ("Saved camera applied on the live stage." if self._stage_map
                           else "Saved camera applied at the current paused replay moment.")
                self._message(message, time=shot_time, paused_flight=False)
                return deepcopy(frame)
        with self._op_lock, self._paused_preparation(cancelled):
            tick = self._prepare_paused_camera()
            self._snapshot(project)
            shot_time = self._shot_time(project, shot_time)
            frame = dict(project.evaluate(shot_time), time=shot_time)
            result = self._verify_paused_camera(frame, tick, "saved_camera")
            self._message("Saved camera applied at the current paused replay moment.", time=shot_time)
            return result

    def focus_paused_camera(self, project, shot_time, pose, *, cancelled=None):
        if not isinstance(pose, dict):
            raise ValueError("Camera focus needs a pose")
        values = []
        for name in ("x", "y", "z", "pitch", "yaw", "roll"):
            value = pose.get(name)
            if isinstance(value, bool) or not isinstance(value, (int, float)) \
                    or not math.isfinite(value):
                raise ValueError("Camera focus pose is invalid")
            values.append(float(value))
        shot_time = self._shot_time(project, shot_time)
        view = deepcopy(project)
        keys = list(getattr(project, "keyframes", None) or ())
        template = (min(keys, key=lambda key: abs(key.time - shot_time)) if keys
                    else Keyframe(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0))
        template = deepcopy(template)
        template.time = shot_time
        template.x, template.y, template.z = values[0], values[1], values[2]
        template.pitch, template.yaw, template.roll = values[3], values[4], values[5]
        template.source = "free"
        template.attach = None
        template.source_blend = 0.0
        template.curve_pitch = template.curve_yaw = template.curve_roll = None
        template.tangents = {}
        view.keyframes = [template]
        view.cameras, view.camera_cuts, view.active_camera_id = [], [], 0
        view.tracks = []
        view.objects = []
        from .cinema import CINEMA_DEFAULT
        view.cinema = CINEMA_DEFAULT
        view.validate()
        if self._supports_native_flight():
            return self._focus_native_manual(view, shot_time, values, cancelled=cancelled)
        return self.select_paused_camera(view, shot_time, cancelled=cancelled)

    def _focus_native_manual(self, view, shot_time, values, *, cancelled=None):
        with self._op_lock, self._paused_preparation(cancelled):
            self._halt(native_action="native_hold")
            self._require_probe()
            self._require_demo()
            stage = bool(self._stage_map)
            if stage:
                self._stage_enter_camera_view()
            else:
                self._request("demo_pause")
            self._snapshot(view)
            bridge = self._native_bridge()
            prepared = False
            armed = None
            try:
                bridge.prepare(view, shot_time, 1.0, True, self._session_name())
                prepared = True
                aspect = getattr(view.keyframes[0], "aspect_ratio", None)
                if (isinstance(aspect, bool) or not isinstance(aspect, (int, float))
                        or not math.isfinite(aspect) or not 0.25 <= aspect <= 8):
                    aspect = self._native_pose(bridge.status())["aspect_ratio"]
                pose = tuple(values) + (float(aspect),)
                armed = bridge.start_flight(self._session_name(), pose=pose, cancelled=cancelled,
                                            owner="panel", playback=None if stage else False)
                self._native_active = self._native_manual = True
                self._detach_spectator_view()
                status = bridge.status()
                self._require_native_demo(status)
            except Exception:
                if prepared or armed is not None:
                    self._release_native_camera()
                self._native_active = self._native_manual = False
                self._invalidate_paused_camera()
                raise
            frame = self._native_pose(status)
            cvars_fn = getattr(view, "evaluate_cvars", None)
            frame.update(time=shot_time, cvars=dict(cvars_fn(shot_time) if callable(cvars_fn) else view.evaluate(shot_time)["cvars"]))
            self._set_paused_pose(frame, int(status["tick"]))
            self._message("Camera moved to the focus view. Orbit, pan and Flight stay live.",
                          time=shot_time, paused_flight=False)
            return deepcopy(frame)

    def sync_optical_dof_suppression(self, enabled):
        """Suppress Deadlock's native/Citadel DOF ConVars while W3-2 Optical DOF is active.

        Journals original values into ``_dof_shader_restore`` so Stop, disconnect, and
        turning Optical DOF off restore the exact prior ConVar values cleanly.
        """
        from .optical_dof import SUPPRESS_ENGINE_DOF_CVARS

        lock = getattr(self, "_op_lock", None)
        acquired = False
        if lock is not None:
            acquired = lock.acquire(timeout=0.05)
            if not acquired:
                return False
        try:
            if not console_connected(self._console) or not self._alive():
                return False
            changed = False
            if enabled:
                for name in SUPPRESS_ENGINE_DOF_CVARS:
                    try:
                        current = read_cvar_value(name, self._request(name, allow_error=True))
                    except (RuntimeError, ValueError, OSError):
                        continue
                    if current is None:
                        continue
                    if math.isclose(current, 0.0, rel_tol=1e-6, abs_tol=1e-6):
                        continue
                    self._dof_shader_restore.setdefault(name, current)
                    try:
                        self._request(name + " 0")
                        changed = True
                    except (RuntimeError, ValueError, OSError):
                        continue
                return changed
            for name in SUPPRESS_ENGINE_DOF_CVARS:
                if name not in self._dof_shader_restore:
                    continue
                original = self._dof_shader_restore[name]
                try:
                    self._request(name + " " + numeric(original))
                    actual = read_cvar_value(name, self._request(name, allow_error=True))
                except (RuntimeError, ValueError, OSError):
                    continue
                if actual is not None and math.isclose(actual, original, rel_tol=1e-6, abs_tol=1e-6):
                    self._dof_shader_restore.pop(name, None)
                    changed = True
            return changed
        finally:
            if acquired:
                lock.release()

    def _restore_dof_shader_settings(self):
        if not self._dof_shader_restore:
            return None
        if not console_connected(self._console) or not self._alive():
            return ("Native DOF changed the game's shader setting for this session; "
                    "reconnect and use Stop / restore to put it back.")
        error = None
        for name, value in list(self._dof_shader_restore.items()):
            try:
                self._request(name + " " + numeric(value))
                actual = read_cvar_value(name, self._request(name, allow_error=True))
            except (RuntimeError, ValueError, OSError) as exc:
                error = "Could not restore the game's " + name + " setting: " + str(exc)
                continue
            if actual is not None and math.isclose(actual, value, rel_tol=1e-6, abs_tol=1e-6):
                self._dof_shader_restore.pop(name, None)
            else:
                error = "Could not restore the game's " + name + " setting."
        return error

    def preview_native_effects(self, project, shot_time):
        with self._op_lock:
            self._validate_project(project)
            bridge = self._native_bridge()
            if bridge is None or self.status().get("playing"):
                raise RuntimeError("Pause native camera playback before editing DOF.")
            self._require_probe()
            self._require_demo()
            current = bridge.status()
            editor = bridge.editor_status()
            stage_active = bool(self._stage_map)
            if (not stage_active and not current.get("paused")) or not editor.get("ready") or editor.get("input_mode") != "panel":
                raise RuntimeError("Open the in-game Editor on a paused replay before editing DOF.")
            if current.get("state") in ("stopped", "probe") and not self._game_ui_visible:
                self._require_native_demo(current, allow_idle=True)
                self.enter_native_flight(owner="panel")
                current = bridge.status()
            self._require_native_demo(current)
            shot_time = self._shot_time(project, shot_time)
            pose = self._native_pose(current)
            preview = deepcopy(project)
            preview.keyframes = [Keyframe(time=shot_time, **pose)]
            preview.cameras, preview.camera_cuts, preview.active_camera_id = [], [], 0
            if current.get("applied_fov") is not None:
                preview.keyframes[0].lens_scale = math.tan(math.radians(current["applied_fov"] / 2)) / pose["aspect_ratio"]
            self._snapshot(project)
            try:
                bridge.prepare(preview, shot_time, 1.0, True, self._session_name())
                result = bridge.start_flight(self._session_name(), owner="panel")
                self._detach_spectator_view()
                self._require_native_demo(result)
                if not stage_active and (not result.get("paused") or int(result["tick"]) != int(current["tick"])):
                    raise RuntimeError("The replay moved while applying DOF. Pause it and retry.")
            except Exception as exc:
                try:
                    names = sorted(set(getattr(preview, "setup_values", {}) or {})
                                   | {track.name for track in (getattr(preview, "tracks", None) or ())
                                      if getattr(track, "keys", None)})
                except (AttributeError, TypeError):
                    names = []
                LOG.error("Native DOF preview failed (%s: %s); submitted effect tracks: %s",
                          type(exc).__name__, exc, ", ".join(names) or "none")
                self._release_native_camera()
                self._invalidate_paused_camera()
                raise
            self._native_active = self._native_manual = True
            cvars_fn = getattr(project, "evaluate_cvars", None)
            frame = dict(pose, time=shot_time, cvars=(cvars_fn(shot_time) if callable(cvars_fn) else project.evaluate(shot_time)["cvars"]))
            self._set_paused_pose(frame, int(result["tick"]))
            self._message("Native DOF updated at the current camera.", time=shot_time, paused_flight=True)
            return deepcopy(frame)

    def set_native_particles(self, enabled, spawn_height, despawn_on_ground, preset, intensity):
        return _call_bridge(self, "set_particles", enabled, spawn_height, despawn_on_ground, preset, intensity)

    def set_native_weather(self, settings, start_tick=None):
        if getattr(self, "_stage_map", None):
            start_tick = 0
        return _call_bridge(self, "set_weather", settings, start_tick)

    def set_native_scene_sandbox(self, objects, *, active=False, selected=-1, cache_dir="",
                                 prewarmed=False, anim=None, anim_playhead=0.0,
                                 anim_playhead_epoch=0, anim_autokey=False,
                                 cameras=None, skip_unchanged=True):
        return _call_bridge(
            self, "configure_scene_sandbox", objects, active=active, selected=selected,
            cache_dir=cache_dir, prewarmed=prewarmed, anim=anim, anim_playhead=anim_playhead,
            anim_playhead_epoch=anim_playhead_epoch, anim_autokey=anim_autokey,
            cameras=cameras, skip_unchanged=skip_unchanged,
        )

    def set_native_confetti(self, enabled, spawn_height, despawn_on_ground):
        return _call_bridge(self, "set_confetti", enabled, spawn_height, despawn_on_ground)

    def _supports_native_flight(self):
        bridge = self._native_bridge()
        return bridge is not None and callable(getattr(bridge, "start_flight", None))

    def enter_native_flight(self, pose=None, *, cancelled=None, owner="flight", _participant=None):
        with self._op_lock, self._paused_preparation(cancelled):
            if not self._supports_native_flight():
                raise RuntimeError("Native free camera requires the matching native editor build.")
            self._require_probe()
            if _participant is not None:
                self._check_participant_follow(_participant)
                self._halt(native_action="native_hold", _preserve_participant=True)
                self._check_paused_cancelled()
                self._stop_event.clear()
                self._check_participant_follow(_participant)
            else:
                self._halt(native_action="native_hold")
            self._require_demo()
            restoration_error = self._restore_playback_settings()
            if restoration_error:
                raise RuntimeError(restoration_error)
            self._remember_game_ui_settings()
            if self._console_open:
                self.toggle_console(enabled=False)
            self._check_paused_cancelled()
            self._hide_game_ui()
            self._game_ui_visible = False
            bridge = self._native_bridge()
            if isinstance(pose, dict):
                pose = tuple(pose[name] for name in ("x", "y", "z", "pitch", "yaw", "roll", "aspect_ratio"))
            options = {"owner": owner} if owner != "flight" else {}
            armed = None
            try:
                self._check_paused_cancelled()
                armed = bridge.start_flight(self._session_name(), pose=pose, cancelled=cancelled,
                                            playback=None, **options)
                self._native_active = self._native_manual = True
                if _participant is not None:
                    self._check_participant_follow(_participant)
                self._detach_spectator_view()
                playback = not bool(armed.get("paused"))
                current = bridge.status()
                self._require_native_demo(current)
                if not playback:
                    if not armed.get("paused") or not current.get("paused") or int(current["tick"]) != int(armed["tick"]):
                        raise RuntimeError("The replay moved while opening the paused camera. Pause it and try again.")
                frame = self._native_pose(current)
            except Exception:
                if armed is not None:
                    # A failed spectator switch must not leave the successfully
                    # armed native camera hidden behind the recovered game UI.
                    self._release_native_camera()
                self._native_active = self._native_manual = False
                self._invalidate_paused_camera()
                try:
                    self.toggle_game_ui(enabled=True, _allow_during_recording=True)
                except (RuntimeError, ValueError, OSError):
                    LOG.exception("Could not restore replay UI after camera setup failed")
                raise
            frame.update(time=float(current.get("phase", 0)), cvars={})
            self._set_paused_pose(frame, int(current["tick"]))
            self._paused_details.update(source="native_render_input", runtime_verified_in_Deadlock=False)
            self._stop_event.clear()
            if _participant is not None:
                self._check_participant_follow(_participant)
            self._game_ui_visible = False
            self._message("Free camera ready. Use the in-game movement controls; F7 opens the console." if playback
                          else "Paused camera ready. Use the in-game movement controls; F7 opens the console.",
                          playing=False, paused_flight=owner == "flight", replay_paused=not playback)
            return deepcopy(frame)

    def toggle_console(self, enabled=None):
        with self._op_lock:
            self._require_connection()
            if enabled is not None and not isinstance(enabled, bool):
                raise ValueError("Console visibility must be a boolean.")
            if enabled is None:
                enabled = not self._console_open if self._console_open is not None else True
            bridge = self._native_bridge()
            editor_configure = getattr(bridge, "configure_editor", None)
            return_owner = ("game_ui" if self._game_ui_visible else
                            "panel" if self._probe_result else "disabled")
            if callable(editor_configure):
                editor_configure(owner="console")
            command = "showconsole" if enabled else "hideconsole"
            available = self._console_command_available(command)
            if available is False:
                if self._console_open == enabled:
                    if not enabled and callable(editor_configure):
                        editor_configure(owner=return_owner)
                    return self.status()
                if self._console_open is not None and self._console_command_available("toggleconsole"):
                    self._request("toggleconsole")
                else:
                    raise RuntimeError("This game build does not support " + command
                                       + "; the console's current visibility is unknown. Console access was not changed.")
            else:
                # Confirmed, or the flood/stall hid the confirmation: issue the
                # explicit command. Unknown availability is not a rejection. A
                # -dev preload stall can delay the echo well past a normal
                # window, and this visibility command is cosmetic (the editor
                # already suspends input), so a delayed acknowledgement must not
                # abort startup; visibility is re-checked before the editor.
                try:
                    self._request(command, timeout=8, allow_error=True)
                except ConsoleTimeout:
                    LOG.warning("Console command %r was not acknowledged within the "
                                "window; console visibility will be re-checked before "
                                "the editor opens.", command)
            self._console_open = enabled
            if not enabled and callable(editor_configure):
                editor_configure(owner=return_owner)
            self._message("Console open. Editor movement is suspended while typing." if enabled else "Console closed. Return to the editor to continue.")
            return self.status()

    def destroy_ragdolls(self):
        """Clear client-side leftovers that stay visible after a replay seek.

        The name is retained for the native action ABI; the cleanup now covers
        ragdolls, decals, screen post-processing and Violet's ink constructs.
        A paused demo cannot age these effects out, so they otherwise persist
        when the editor changes frames. The replay, camera and speed are left
        untouched, and an unavailable command is skipped rather than failing
        the whole cleanup.
        """
        with self._op_lock:
            if self.status().get("playing") or getattr(self, "_export_timing", None):
                raise RuntimeError("Stop shot playback or recording before clearing replay effects.")
            self._require_probe()
            self._require_demo()
            sent = []
            failed = []
            for command in REPLAY_CLEANUP_COMMANDS:
                try:
                    output = self._request(command, allow_error=True)
                    rejection = error_text(output)
                    LOG.debug("Replay cleanup %r: %s", command, str(output)[:500])
                    if rejection:
                        failed.append(f"{command} ({rejection})")
                        continue
                    sent.append(command)
                except (RuntimeError, ValueError, OSError) as exc:
                    LOG.warning("Replay cleanup command %r failed: %s", command, exc)
                    failed.append(command)
            if not sent:
                raise RuntimeError("This Deadlock build did not accept the replay-effect cleanup commands.")
            if failed:
                LOG.info("Replay cleanup could not send: %s", ", ".join(failed))
            LOG.info("Replay cleanup sent: %s", ", ".join(sent))
            self._message("Replay effects cleared. Ragdolls, decals, screen post-processing "
                          "and Violet ink leftovers are removed.")

    def _console_cvar(self, name):
        try:
            return read_cvar_value(name, self._request(name, allow_error=True))
        except (RuntimeError, ValueError, OSError):
            return None

    def _console_cvars(self, names):
        items = tuple(names)
        if not items:
            return {}
        if (len(items) == 1
                or "_console_cvar" in self.__dict__
                or type(self)._console_cvar is not Controller._console_cvar
                or not self._can_batch_console()):
            return {name: self._console_cvar(name) for name in items}
        try:
            outputs = self._request_batch(items, allow_error=True)
        except (RuntimeError, ValueError, OSError):
            return {name: self._console_cvar(name) for name in items}
        values = {}
        for name, output in zip(items, outputs):
            try:
                values[name] = read_cvar_value(name, output)
            except (RuntimeError, ValueError, OSError):
                values[name] = None
        return values

    def _require_quiet_session(self, label):
        if self.status().get("playing") or getattr(self, "_export_timing", None):
            raise RuntimeError(f"Stop shot playback or recording before {label}.")
        self._require_probe()
        self._require_demo()

    def _write_look_values(self, values):
        original = self._console_cvars(values)
        if any(value is None for value in original.values()):
            raise RuntimeError("This Deadlock build does not expose all required Look controls. "
                               "No settings were changed.")
        try:
            self._request_batch([f"{name} {numeric(value)}" for name, value in values.items()])
            observed = self._console_cvars(values)
            if any(observed.get(name) != value for name, value in values.items()):
                raise RuntimeError("Deadlock did not accept the requested Look settings.")
        except Exception:
            for name, value in original.items():
                try:
                    self._request(f"{name} {numeric(value)}", allow_error=True)
                    if self._console_cvar(name) == value:
                        continue
                except Exception:
                    LOG.exception("Could not restore Look control %s", name)
                self._look_restore.setdefault(name, value)
            raise

    def _restore_look_values(self):
        pending = list(self._look_restore.items())
        if not pending:
            return None
        if len(pending) > 1 and self._can_batch_console():
            try:
                self._request_batch(
                    [f"{name} {numeric(value)}" for name, value in pending],
                    allow_error=True,
                )
                observed = self._console_cvars([name for name, _ in pending])
                for name, value in pending:
                    if observed.get(name) == value:
                        self._look_restore.pop(name, None)
            except Exception:
                LOG.exception("Batched Look control restore failed; retrying individually")
        for name, value in list(self._look_restore.items()):
            try:
                self._request(f"{name} {numeric(value)}", allow_error=True)
                if self._console_cvar(name) == value:
                    del self._look_restore[name]
            except Exception:
                LOG.exception("Could not restore Look control %s", name)
        if self._look_restore:
            return "Some Look settings could not be restored; use Stop / restore to retry."
        return None

    def _apply_citadel_glow(self, disabled=None):
        state = int(self._glow_disabled if disabled is None else disabled)
        values = {name: state for name in ("citadel_boss_glow_disabled", "citadel_player_glow_disabled",
                                           "citadel_trooper_glow_disabled")}
        if self._console_cvar("citadel_trooper_friendly_glow_disabled") is not None:
            values["citadel_trooper_friendly_glow_disabled"] = state
        values["r_citadel_glow_health_bars"] = 1 - state
        self._write_look_values(values)

    def toggle_citadel_glow(self):
        with self._op_lock:
            self._require_quiet_session("toggling glow")
            disabled = not self._glow_disabled
            self._apply_citadel_glow(disabled)
            self._glow_disabled = disabled
            self._message("Citadel glow disabled." if self._glow_disabled
                          else "Citadel glow enabled.")

    def _restore_cvar_journal(self, journal, error):
        values = dict(journal)
        self._request_batch(
            [f"{name} {numeric(value)}" for name, value in values.items()],
            allow_error=True,
        )
        observed = self._console_cvars(values)
        for name, expected in values.items():
            if observed.get(name) != expected:
                raise RuntimeError(error.format(name=name))
        journal.clear()

    def _restore_look_journal(self, attr):
        error, _label, reset_attr, reset_val = _LOOK_JOURNALS[attr]
        self._restore_cvar_journal(getattr(self, attr), error)
        if reset_attr is not None:
            setattr(self, reset_attr, reset_val)

    def _restore_near_player_opacity(self):
        self._restore_look_journal("_near_opacity_restore")

    def _ensure_overhead_bars_and_names_visible(self):
        """Ensure overhead health bars & player names render independently of Game HUD.

        Deadlock renders overhead health bars and player names through world-space
        ``CUnitStatusOverlayV2`` panels, independent of ``citadel_hud_visible``.
        Enabling them solely therefore keeps Valve's main HUD hidden while
        guaranteeing ``citadel_unit_status_enabled 1``, positive distance scales,
        visible player names (``hero_name_mode != 2``, ``hide_names = 0``), and
        in Stage mode temporarily clearing ``citadel_photomode_enabled`` (which
        otherwise blocks every unit-status overlay) while keeping the hidden
        local hero's own bar off. Every override is journaled in
        ``_healthbar_show_restore`` for exact restoration on hide/stop/disconnect.
        """
        from .stage_mode import STAGE_PHOTOMODE
        probe_names = [
            HEALTHBAR_ENABLED_CVAR,
            *HEALTHBAR_SCALE_CVARS,
            HEALTHBAR_HIDE_NAMES_CVAR,
            HEALTHBAR_NAME_MODE_CVAR,
        ]
        if self._stage_map:
            probe_names.extend((STAGE_PHOTOMODE, HEALTHBAR_DRAW_LOCAL_CVAR))
        queried = self._console_cvars(probe_names)
        originals = {}
        targets = {}

        def want(name, target):
            cur = queried.get(name)
            if cur is not None and cur != target:
                originals[name] = cur
                targets[name] = target

        want(HEALTHBAR_ENABLED_CVAR, 1.0)
        for scale_name, default_val in HEALTHBAR_SCALE_DEFAULTS.items():
            cur = queried.get(scale_name)
            if cur is not None and cur <= 0.0:
                originals[scale_name] = cur
                targets[scale_name] = default_val
        want(HEALTHBAR_HIDE_NAMES_CVAR, 0.0)
        if queried.get(HEALTHBAR_NAME_MODE_CVAR) == 2.0:
            originals[HEALTHBAR_NAME_MODE_CVAR] = 2.0
            targets[HEALTHBAR_NAME_MODE_CVAR] = 0.0
        if self._stage_map:
            want(STAGE_PHOTOMODE, 0.0)
            want(HEALTHBAR_DRAW_LOCAL_CVAR, 0.0)

        if not any(queried.get(n) is not None for n in (HEALTHBAR_ENABLED_CVAR, *HEALTHBAR_SCALE_CVARS)):
            legacy = self._console_cvars(HEALTHBAR_SWITCH_CVARS)
            for name, cur in legacy.items():
                if cur is not None and cur <= 0.0:
                    originals[name] = cur
                    targets[name] = HEALTHBAR_SWITCH_ON[name]

        if targets:
            self._write_look_values(targets)
            self._healthbar_show_restore.update(originals)
            self._healthbar_show_targets.update(targets)

    def toggle_healthbars(self):
        with self._op_lock:
            self._require_quiet_session("toggling health bars")
            if self._healthbar_restore:
                self._restore_look_journal("_healthbar_restore")
                self._ensure_overhead_bars_and_names_visible()
                self._message("Overhead health bars and player names shown.")
                return
            if self._healthbar_show_restore:
                self._restore_look_journal("_healthbar_show_restore")
                self._healthbar_show_targets.clear()
            scales = self._console_cvars(HEALTHBAR_SCALE_CVARS)
            unit_enabled = self._console_cvar(HEALTHBAR_ENABLED_CVAR)
            has_scales = all(value is not None and value >= 0 for value in scales.values())
            if has_scales or unit_enabled is not None:
                originals = dict(scales) if has_scales else {}
                if unit_enabled is not None:
                    originals[HEALTHBAR_ENABLED_CVAR] = unit_enabled
                self._write_look_values({name: 0 for name in originals})
                self._healthbar_restore = originals
                self._healthbars_hidden = True
                self._message("Overhead health bars and player names hidden.")
                return
            snapshot = self._console_cvars(HEALTHBAR_SWITCH_CVARS)
            if any(value is None for value in snapshot.values()):
                raise RuntimeError(
                    "This Deadlock build does not expose the supported health-bar switches. "
                    "The health-bar toggle is unavailable; no settings were changed.")
            self._healthbar_restore = snapshot
            self._request_batch([f"{name} 0" for name in HEALTHBAR_SWITCH_CVARS], allow_error=True)
            observed = self._console_cvars(HEALTHBAR_SWITCH_CVARS)
            applied = [name for name in HEALTHBAR_SWITCH_CVARS if observed.get(name) == 0.0]
            if len(applied) != len(HEALTHBAR_SWITCH_CVARS):
                raise RuntimeError(
                    "This game build did not accept the health-bar switches. "
                    "Press again to restore the saved settings.")
            self._healthbars_hidden = True
            self._message("Overhead health bars and player names hidden.")

    def near_player_opacity_fix(self):
        with self._op_lock:
            self._require_quiet_session("toggling near-player opacity")
            if self._near_opacity_restore:
                self._restore_near_player_opacity()
                self._message("Near-player fade opacity restored.")
                return
            queried = self._console_cvars((
                "citadel_camera_fade_viewed_near_opacity",
                "citadel_camera_fade_other_near_opacity",
                "r_citadel_clip_sphere_min_opacity",
            ))
            values = {
                "citadel_camera_fade_viewed_near_opacity": queried["citadel_camera_fade_viewed_near_opacity"],
                "citadel_camera_fade_other_near_opacity": queried["citadel_camera_fade_other_near_opacity"],
            }
            if any(value is None for value in values.values()):
                raise RuntimeError("This Deadlock build does not expose the near-player opacity controls. "
                                   "No settings were changed.")
            if queried["r_citadel_clip_sphere_min_opacity"] is not None:
                values["r_citadel_clip_sphere_min_opacity"] = queried["r_citadel_clip_sphere_min_opacity"]
            self._write_look_values(dict.fromkeys(values, 1))
            self._near_opacity_restore = values
            self._message("Near-player opacity fix enabled.")

    def _toggle_cvar_map(self, op_desc, attr, cvar_map, missing_err, off_msg, on_msg):
        with self._op_lock:
            self._require_quiet_session(op_desc)
            if getattr(self, attr):
                self._restore_look_journal(attr)
                self._message(off_msg)
                return
            queried = self._console_cvars(cvar_map)
            originals = {name: val for name, val in queried.items() if val is not None}
            if not originals:
                raise RuntimeError(missing_err)
            self._write_look_values({name: cvar_map[name] for name in originals})
            setattr(self, attr, originals)
            self._message(on_msg)

    def toggle_no_pop_in(self):
        self._toggle_cvar_map(
            "toggling no pop-in", "_no_pop_in_restore", NO_POP_IN_CVARS,
            "This Deadlock build does not expose draw-distance fade controls. No settings were changed.",
            "Draw-distance culling restored.", "No pop-in draw distance enabled.",
        )

    def toggle_auto_exposure_lock(self):
        self._toggle_cvar_map(
            "toggling auto-exposure lock", "_ae_lock_restore", EXPOSURE_LOCK_CVARS,
            "This Deadlock build does not expose auto-exposure rate controls. No settings were changed.",
            "Auto-exposure unlocked.", "Auto-exposure locked.",
        )

    def _apply_default_scene_appearance(self):
        for active, toggle in (
            (lambda: self._glow_disabled, self.toggle_citadel_glow),
            (lambda: self._healthbars_hidden, self.toggle_healthbars),
            (lambda: bool(self._near_opacity_restore), self.near_player_opacity_fix),
        ):
            if not active():
                try:
                    toggle()
                except Exception:  # noqa: BLE001 - startup defaults never fail launch
                    LOG.info("Default scene appearance toggle %s skipped", toggle.__name__, exc_info=True)

    def _reassert_session_look_cvars(self, *, include_heavy=False, best_effort=True):
        def _run(action):
            if not best_effort:
                return action()
            try:
                return action()
            except Exception:  # noqa: BLE001 - reload visual re-assertion is best-effort
                LOG.debug("Session look ConVar re-assertion skipped", exc_info=True)
                return None

        reasserts = (
            (getattr(self, "_near_opacity_restore", None), lambda j: self._write_look_values(dict.fromkeys(j, 1))),
            (getattr(self, "_no_pop_in_restore", None), lambda j: self._write_look_values({k: NO_POP_IN_CVARS[k] for k in j if k in NO_POP_IN_CVARS})),
            (getattr(self, "_classic_map_no_snow", False), lambda _: self._apply_seasonal_snow_disabled(best_effort=True)),
            (getattr(self, "_ae_lock_restore", None), lambda j: self._write_look_values({k: EXPOSURE_LOCK_CVARS[k] for k in j if k in EXPOSURE_LOCK_CVARS})),
            (getattr(self, "_exposure_pin_restore", None) and getattr(self, "_exposure_pin_value", 0.0) > 0.0,
             lambda _: self._write_look_values({EXPOSURE_PIN_CVAR: self._exposure_pin_value})),
            (getattr(self, "_particles_hidden_restore", None), lambda _: self._write_look_values({DRAW_PARTICLES_CVAR: 0})),
            (getattr(self, "_healthbar_restore", None) if getattr(self, "_healthbars_hidden", False) else None,
             lambda j: self._write_look_values(dict.fromkeys(j, 0))),
            (getattr(self, "_healthbar_show_targets", None)
             if (not getattr(self, "_healthbars_hidden", False)
                 and getattr(self, "_healthbar_show_restore", None)) else None,
             lambda t: self._write_look_values(dict(t))),
            (getattr(self, "_glow_disabled", False), lambda _: self._apply_citadel_glow()),
        )
        for cond, fn in reasserts:
            if cond:
                _run(lambda f=fn, c=cond: f(c))
        debug_view = getattr(self, "_debug_view", None)
        if debug_view is not None and debug_view.current != DEBUG_VIEW_DEFAULT:
            _run(lambda: self._reapply_debug_view(include_heavy=include_heavy))

    def _apply_seasonal_snow_disabled(self, *, best_effort=False):
        from . import seasonal_map
        try:
            queried = self._console_cvars(seasonal_map.SNOW_DEFAULT_CVARS)
            originals = {name: val for name, val in queried.items() if val is not None}
            if not originals:
                return
            self._write_look_values({name: seasonal_map.SNOW_DISABLE_CVARS[name] for name in originals})
            if not self._seasonal_snow_restore:
                self._seasonal_snow_restore = originals
        except Exception:
            if not best_effort:
                raise
            LOG.warning("Could not disable seasonal snow ConVars", exc_info=True)

    def set_seasonal_snow_disabled(self, disabled: bool):
        with self._op_lock:
            self._classic_map_no_snow = bool(disabled)
            if not (_console_live(self) and self._unlocker_pid == self._session.pid):
                return False
            if disabled:
                self._apply_seasonal_snow_disabled(best_effort=False)
            elif self._seasonal_snow_restore:
                self._restore_look_journal("_seasonal_snow_restore")
            return True

    def apply_project_environment(self, project) -> None:
        """Apply saved project setup CVars, session look/HUD toggles, and Frontier D2 wire state."""
        if not self._alive():
            return
        bridge = self._native_bridge() if callable(getattr(self, "_native_bridge", None)) else None
        if bridge is not None:
            from . import actor_look_wire, dxr_sun_wire, optical_dof
            for attr, method, cls_type, default_val in (
                ("actor_look", "configure_actor_look", actor_look_wire.ActorLookConfig, actor_look_wire.ACTOR_LOOK_DEFAULT),
                ("dxr_sun", "configure_dxr_sun", dxr_sun_wire.DxrSunConfig, dxr_sun_wire.DXR_SUN_DEFAULT),
                ("optical_dof", "configure_optical_dof", optical_dof.OpticalDof, optical_dof.OPTICAL_DOF_DEFAULT),
            ):
                fn = getattr(bridge, method, None)
                if callable(fn):
                    val = getattr(project, attr, default_val)
                    if not isinstance(val, cls_type):
                        val = default_val
                    try:
                        fn(val)
                    except Exception:
                        LOG.debug("Applying saved %s to native bridge failed", attr, exc_info=True)
        if self._console is None:
            return
        setup = getattr(project, "setup_values", None)
        if isinstance(setup, dict) and setup:
            try:
                with self._op_lock:
                    if self._alive() and self._console is not None:
                        self._write_look_values(dict(setup))
            except Exception:
                LOG.debug("Applying project setup_values on load failed", exc_info=True)
        pin = float(getattr(project, "exposure_pin", 0.0) or 0.0)
        if pin != float(getattr(self, "_exposure_pin_value", 0.0) or 0.0):
            try:
                self.set_exposure_pin(pin)
            except Exception:
                LOG.debug("Applying saved exposure_pin failed", exc_info=True)
        if getattr(self, "_stage_map", None):
            paused = bool(getattr(project, "stage_map_events_paused", False))
            if paused != bool(getattr(self, "_stage_events_paused", False)):
                try:
                    self.set_stage_map_events(paused)
                except Exception:
                    LOG.debug("Applying saved stage_map_events_paused failed", exc_info=True)
        else:
            want_hud = bool(getattr(project, "replay_hud_visible", False))
            if want_hud != bool(getattr(self, "_show_replay_hud", False)):
                try:
                    self.set_replay_hud(want_hud)
                except Exception:
                    LOG.debug("Applying saved replay_hud_visible failed", exc_info=True)
            kf = getattr(project, "killfeed", None)
            if kf is not None and callable(getattr(self, "set_ally_enemy_team_colors", None)):
                try:
                    self.set_ally_enemy_team_colors(bool(getattr(kf, "ally_enemy_minimap", False)))
                except Exception:
                    LOG.debug("Applying saved ally_enemy_minimap failed", exc_info=True)

    def set_exposure_pin(self, value):
        if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
            raise ValueError("Exposure pin must be a finite number.")
        scale = float(value)
        if scale != 0.0 and not EXPOSURE_PIN_MIN <= scale <= EXPOSURE_PIN_MAX:
            raise ValueError(f"Exposure pin must be 0 (auto) or between {EXPOSURE_PIN_MIN:g} and {EXPOSURE_PIN_MAX:g}.")
        with self._op_lock:
            self._require_quiet_session("changing exposure pin")
            if scale == 0.0:
                if self._exposure_pin_restore:
                    self._restore_look_journal("_exposure_pin_restore")
                self._exposure_pin_value = 0.0
                self._message("Exposure pin cleared (auto).")
                return
            original = None
            if not self._exposure_pin_restore:
                original = self._console_cvar(EXPOSURE_PIN_CVAR)
                if original is None:
                    raise RuntimeError("This Deadlock build does not expose exposure pin controls. "
                                       "No settings were changed.")
            # Journal the original only once the write landed so a failed write cannot stick the pin bit on.
            self._write_look_values({EXPOSURE_PIN_CVAR: scale})
            if not self._exposure_pin_restore:
                self._exposure_pin_restore = {EXPOSURE_PIN_CVAR: original}
            self._exposure_pin_value = scale
            self._message(f"Exposure pinned to {scale:.2f}x.")

    def set_particles_hidden(self, hidden):
        if type(hidden) is not bool:
            raise ValueError("Hide all particles must be on or off.")
        with self._op_lock:
            if not hidden:
                if self._particles_hidden_restore:
                    self._restore_look_journal("_particles_hidden_restore")
                return False
            if self._particles_hidden_restore:
                return True
            original = self._console_cvar(DRAW_PARTICLES_CVAR)
            if original is None:
                raise RuntimeError("This Deadlock build does not expose r_drawparticles. "
                                   "No settings were changed.")
            self._write_look_values({DRAW_PARTICLES_CVAR: 0})
            self._particles_hidden_restore = {DRAW_PARTICLES_CVAR: original}
            return True

    def apply_fx_filter(self, fx):
        from .fx_filter import FxFilter
        if not isinstance(fx, FxFilter):
            raise ValueError("FX filter is invalid.")
        fx = fx.validate()
        self._fx_filter = fx
        fast = getattr(self, "_fast", None)
        if fast is not None and getattr(fast, "attached", False):
            self.set_replay_fx_filter(fx)
        if _console_live(self):
            self.set_particles_hidden(fx.hide_all)
        return fx

    def set_debug_view(self, option):
        with self._op_lock:
            self._require_quiet_session("changing the debug view")
            try:
                applied = self._debug_view.apply(option, send=_console_sender(self), read_cvar=self._console_cvar)
            except Exception:
                if self._debug_view.vis_grid_uncertain:
                    self._message(VIS_GRID_UNKNOWN_MESSAGE)
                raise
            self._message(f"Debug view set to {debug_view_label(applied)}.")
            return applied

    def _undo_debug_view_after_reconnect(self):
        state = self._debug_view
        if (state.current == DEBUG_VIEW_DEFAULT and not state.vis_grid_active
                and not state.cheats_owned and not state.suspended):
            return
        try:
            state.reset_best_effort(send=_console_sender(self))
        except Exception:  # noqa: BLE001 - reconnecting must not fail on a viewing aid
            LOG.warning("Could not undo the debug view after reconnecting", exc_info=True)

    def _fallback_debug_view_to_normal(self, send, exc, *, context):
        uncertain = self._debug_view.vis_grid_uncertain
        self._debug_view.suspended = False
        if _console_live(self):
            try:
                self._debug_view.apply(DEBUG_VIEW_DEFAULT, send=send, read_cvar=self._console_cvar)
            except Exception:  # noqa: BLE001
                self._debug_view.current = DEBUG_VIEW_DEFAULT
                self._debug_view.suspended = False
        else:
            self._debug_view.current = DEBUG_VIEW_DEFAULT
            self._debug_view.suspended = False
        if uncertain or self._debug_view.vis_grid_uncertain:
            self._message(VIS_GRID_UNKNOWN_MESSAGE)
        else:
            self._message(f"Debug view could not be {context} ({exc}); continuing in Normal.")

    def _reapply_debug_view(self, *, include_heavy=True):
        if self._debug_view.current == DEBUG_VIEW_DEFAULT:
            return
        if not include_heavy and self._debug_view.is_heavy():
            self._debug_view.defer_heavy()
            return
        send = _console_sender(self)
        try:
            self._debug_view.reapply(send=send, read_cvar=self._console_cvar)
        except Exception as exc:  # noqa: BLE001 - a viewing aid must not fail a take
            LOG.warning("Could not re-apply the debug view after the replay reload", exc_info=True)
            self._fallback_debug_view_to_normal(send, exc, context="re-applied")

    def _resume_debug_view(self):
        if not self._debug_view.suspended:
            return
        send = _console_sender(self)
        if not _console_live(self):
            self._fallback_debug_view_to_normal(send, RuntimeError("game console is not connected"), context="resumed")
            return
        try:
            self._debug_view.resume(send=send, read_cvar=self._console_cvar)
        except Exception as exc:  # noqa: BLE001 - a viewing aid must not fail positioning/takes
            LOG.warning("Could not resume the debug view after positioning", exc_info=True)
            self._fallback_debug_view_to_normal(send, exc, context="resumed")

    def _reset_debug_view_after_recovery_failure(self, *, reloaded: bool) -> None:
        state = self._debug_view
        has_state = (state.current != DEBUG_VIEW_DEFAULT or state.vis_grid_active
                     or state.cheats_owned or state.suspended)
        if has_state and _console_live(self):
            try:
                state.apply(DEBUG_VIEW_DEFAULT, send=_console_sender(self), read_cvar=self._console_cvar)
            except Exception:  # noqa: BLE001 - recovery is already failing
                LOG.warning("Could not reset debug view after replay recovery failure", exc_info=True)
                if state.vis_grid_uncertain and not reloaded:
                    self._message(VIS_GRID_UNKNOWN_MESSAGE)
        if reloaded:
            state.drop_view()
        elif not self._alive():
            state.reset_local()

    @contextmanager
    def _debug_view_suspended(self):
        did_suspend = False
        if not self._debug_view.suspended and self._debug_view.is_heavy():
            try:
                did_suspend = self._debug_view.suspend(send=_console_sender(self))
            except Exception:  # noqa: BLE001 - a viewing aid must not block positioning
                LOG.warning("Could not suspend heavy debug view before positioning", exc_info=True)
                if self._debug_view.vis_grid_uncertain:
                    self._debug_view.current = DEBUG_VIEW_DEFAULT
                    self._debug_view.suspended = False
                    self._message(VIS_GRID_UNKNOWN_MESSAGE)
                elif self._debug_view.suspended:
                    did_suspend = True
        try:
            yield
        finally:
            if did_suspend and self._debug_view.suspended:
                self._resume_debug_view()

    def set_playback_speed(self, speed):
        with self._op_lock:
            if isinstance(speed, bool) or not isinstance(speed, (int, float)):
                raise ValueError("Playback speed must be a number between 0.05 and 4.")
            speed = float(speed)
            if not math.isfinite(speed) or not .05 <= speed <= 4:
                raise ValueError("Playback speed must be between 0.05 and 4.")
            if getattr(self, "_export_timing", None) is not None:
                raise RuntimeError("Stop the fixed-step export before changing playback speed.")
            details = self._playback_details
            playing = self._thread is not None and self._thread.is_alive()
            if playing and details is not None and details.get("camera_backend") == "console":
                raise RuntimeError(
                    "Live speed changes require the native camera. Stop the shot and choose a speed before playing.")
            self._chosen_speed = speed
            if self._demo is None and getattr(self, "_stage_map", None):
                message = f"Stage timescale set to {numeric(speed)}x."
                if playing and details is not None and details.get("stage"):
                    message += " The playing shot keeps its speed until it plays again."
                self._message(message)
                return self.status()
            if self._demo is None:
                self._message(f"Replay speed set to {numeric(speed)}x for the next replay.")
                return self.status()
            self._require_demo(require_tick=False)
            self._request("demo_timescale " + numeric(speed))
            self._demo_speed_changed = True
            if details is not None:
                details["speed"] = speed
            self._message(f"Replay speed set to {numeric(speed)}x.")
            return self.status()

    def _restore_replay_hud(self):
        if not self._replay_hud_restore:
            return
        if self._session is not self._replay_hud_session:
            process = getattr(self._replay_hud_session, "process", None)
            if process is None or process.poll() is not None:
                self._replay_hud_restore = {}
                self._replay_hud_session = None
                return
            raise RuntimeError('Replay HUD restoration belongs to a different session.')
        self._require_connection()
        requested = dict(self._replay_hud_restore)
        if (not self._stage_map
                and callable(getattr(self, "_fast_active", None))
                and self._fast_active()
                and "citadel_hide_replay_hud" in requested):
            requested["citadel_hide_replay_hud"] = 1
        values, _ = self._safe_health_hud_values(requested)
        self._require_own_health_hud(values)
        self._request('; '.join(name + ' ' + numeric(value) for name, value in values.items()))
        self._verify_game_ui_values(values)
        self._replay_hud_restore = {}
        self._replay_hud_session = None

    def _apply_replay_hud(self):
        names = REPLAY_HUD_NAMES
        own_health = self._own_health_hud_value()
        if own_health is not None:
            names += (OWN_HEALTH_HUD,)
            self._game_ui_restore.setdefault(OWN_HEALTH_HUD, own_health)
        if not self._replay_hud_restore:
            output = self._request('; '.join(names))
            self._replay_hud_restore = {name: read_cvar_value(name, output) for name in names}
            self._replay_hud_session = self._session
        elif self._session is not self._replay_hud_session:
            raise RuntimeError('Replay HUD settings belong to a different session.')
        try:
            values = dict(zip(names[:3], (1, 1, 0) if self._show_replay_hud else (0, 1, 0)))
            if OWN_HEALTH_HUD in self._replay_hud_restore:
                values[OWN_HEALTH_HUD] = (self._game_ui_restore.get(
                    OWN_HEALTH_HUD, self._replay_hud_restore[OWN_HEALTH_HUD])
                    if self._show_replay_hud else 1)
            values, _ = self._safe_health_hud_values(values)
            self._require_own_health_hud(values)
            self._request('; '.join(name + ' ' + numeric(value) for name, value in values.items()))
            self._verify_game_ui_values(values)
        except BaseException:
            self._restore_replay_hud()
            raise

    def set_replay_hud(self, enabled):
        if type(enabled) is not bool:
            raise ValueError('Replay HUD visibility must be a boolean.')
        with self._op_lock:
            self._require_demo(require_tick=False)
            if self._recorder_active() or self.status().get('playing'):
                raise RuntimeError('Finish shot playback or recording before changing the replay HUD.')
            previous = self._show_replay_hud
            self._show_replay_hud = enabled
            try:
                if not self._native_bridge().status().get('paused'):
                    self._apply_replay_hud()
            except BaseException:
                self._show_replay_hud = previous
                raise
            self._message('Game HUD shown during replay.' if enabled else 'Game HUD hidden during replay.')

    def sync_external_replay_pause(self, editor_status=None, *, debounce_seconds=0.15, clock=time.monotonic):
        """Mirror a Deadlock console ``demo_resume`` / ``demo_pause`` onto Fast Replay.

        While the user is in F9 Heroes UI or the F7 console, typing ``demo_resume``
        resumes ``engine2.dll`` directly without going through Dolly's console shim,
        which would stall after ~1 s while ``DollyReplayServer`` remains paused.
        When raw ``engine_paused`` differs from ``fast.paused`` steadily for
        ``debounce_seconds``, bring the stream server into sync without touching
        Deadlock's HUD or camera ownership.
        """
        if not self._fast_active() or self._stage_map:
            self._external_pause_mismatch = None
            return False
        fast = self._fast
        if (fast is None or fast.scrub_resumed or self._recording_replay is not None
                or (self._thread is not None and self._thread.is_alive())):
            self._external_pause_mismatch = None
            return False
        if not self._op_lock.acquire(blocking=False):
            return False
        try:
            if not self._fast_active() or self._stage_map or fast is not self._fast:
                self._external_pause_mismatch = None
                return False
            if editor_status is None:
                bridge = self._native_bridge()
                if bridge is None or not callable(getattr(bridge, "editor_status", None)):
                    self._external_pause_mismatch = None
                    return False
                try:
                    editor_status = bridge.editor_status()
                except (NativeBridgeError, OSError, RuntimeError, ValueError):
                    return False
            in_game_control = bool(
                self._game_ui_visible or self._console_open
                or editor_status.get("game_ui") or editor_status.get("console_open")
            )
            engine_paused = editor_status.get("engine_paused")
            if not in_game_control or not isinstance(engine_paused, bool):
                self._external_pause_mismatch = None
                return False
            stream_paused = bool(fast.paused)
            if engine_paused == stream_paused:
                self._external_pause_mismatch = None
                return False
            now = float(clock())
            prior = self._external_pause_mismatch
            if prior is None or prior[0] != engine_paused:
                self._external_pause_mismatch = (engine_paused, now)
                if debounce_seconds > 0:
                    return False
            elif now - prior[1] < debounce_seconds:
                return False
            try:
                fast.sync_external_pause(engine_paused)
            except FastReplayError as exc:
                LOG.debug("Could not sync external replay pause state: %s", exc)
                self._external_pause_mismatch = None
                return False
            self._external_pause_mismatch = None
            self._message(
                "Replay paused (synced from game console)." if engine_paused
                else "Replay playing (synced from game console).",
                replay_paused=engine_paused,
            )
            return True
        finally:
            self._op_lock.release()

    def _toggle_replay_time(self, paused):
        try:
            self._request('demo_resume' if paused else 'demo_pause')
        except BaseException:
            if paused:
                self._restore_replay_hud()
            raise

    def _follow_replay_hud(self, hud, resumed):
        if hud is None:
            return
        try:
            hud()
        except BaseException:
            if resumed:
                try:
                    self._request('demo_pause')
                except Exception:  # noqa: BLE001 - the HUD failure is the one reported
                    LOG.warning("Could not pause the replay again after the replay HUD failed", exc_info=True)
            raise

    def _check_native_pause_owner(self, intent):
        with self._state_lock:
            valid = (self._native_pause_intent is intent
                     and self._session is intent["session"] and self._demo == intent["demo"]
                     and self._playback_details is intent["playback"] and self._thread is intent["thread"])
            if not valid and self._native_pause_intent is intent:
                self._native_pause_intent = None
        if not valid:
            raise RuntimeError("Native pause ownership changed. Pause was not confirmed for this shot.")
        self._require_connection()

    def _confirm_native_pause(self, bridge, intent):
        last_frame = intent["frame_count"]
        last_phase = intent["phase"]
        previous_tick = None
        stable = 0
        reads = 0
        while time.perf_counter() < intent["deadline"]:
            if self._stop_event.is_set():
                with self._state_lock:
                    if self._native_pause_intent is intent:
                        self._native_pause_intent = None
                return None
            self._check_native_pause_owner(intent)
            view = bridge.status()
            if self._stop_event.is_set():
                continue
            self._require_native_demo(view)
            phase = float(view["phase"])
            frame = int(view["frame_count"])
            if (not math.isfinite(phase) or phase < last_phase - 1e-5
                    or phase > intent["duration"] + 1e-5):
                raise RuntimeError("Native camera time changed unexpectedly during replay pause.")
            if frame < last_frame:
                raise RuntimeError("The native view callback restarted during replay pause.")
            if view.get("paused") is True and frame > last_frame:
                self._check_native_pause_owner(intent)
                remaining = intent["deadline"] - time.perf_counter()
                if remaining <= 0:
                    break
                tick = int(self._require_demo(timeout=min(.5, remaining))["tick"])
                if self._stop_event.is_set():
                    continue
                elapsed = max(0, time.perf_counter() - intent["began"])
                allowed = max(128, intent["tick_rate"] * 2,
                              elapsed * intent["tick_rate"] * intent["speed"] * 2 + 4)
                intent["post_pause_ticks"].append(tick)
                intent["post_pause_frames"].append(frame)
                del intent["post_pause_ticks"][:-8]
                del intent["post_pause_frames"][:-8]
                intent["allowed_ticks"] = allowed
                if not intent["before_tick"] <= tick <= intent["before_tick"] + allowed:
                    raise RuntimeError("The replay jumped during the native shot. Camera playback stopped.")
                reads += 1
                if reads > 1:
                    stable = stable + 1 if tick == previous_tick else 1
                    previous_tick = tick
                if stable >= 2:
                    self._check_native_pause_owner(intent)
                    if self._stop_event.is_set():
                        continue
                    with self._state_lock:
                        intent.update(state="confirmed", tick=tick, confirmed_frame=frame,
                                      allowed_ticks=allowed)
                    return intent
            last_frame, last_phase = frame, phase
            self._stop_event.wait(min(.01, max(0, intent["deadline"] - time.perf_counter())))
        raise RuntimeError("The replay pause was not confirmed by fresh views and a stable selected-replay clock.")

    def _owned_native_pause_clock(self):
        """Read-only monitor wait; never hold operation/state locks while waiting."""
        with self._state_lock:
            intent = self._native_pause_intent
        if intent is None:
            return None
        while True:
            if self._stop_event.is_set():
                with self._state_lock:
                    if self._native_pause_intent is intent:
                        self._native_pause_intent = None
                return None
            self._check_native_pause_owner(intent)
            remaining = intent["deadline"] - time.perf_counter()
            if remaining <= 0:
                with self._state_lock:
                    if self._native_pause_intent is intent:
                        self._native_pause_intent = None
                raise RuntimeError("The owned replay pause did not finish before its confirmation deadline.")
            with self._state_lock:
                state = intent["state"]
                if state == "confirmed":
                    intent["state"] = "consumed"
                    self._native_pause_intent = None
                    return intent
                error = intent.get("error")
            if state == "failed":
                raise RuntimeError(error or "The owned replay pause failed.")
            self._stop_event.wait(min(.01, remaining))

    def toggle_replay(self):
        with self._op_lock:
            if self._stage_map:
                raise RuntimeError("A live stage has no replay clock to pause or resume.")
            replay = self._require_demo()
            bridge = self._native_bridge()
            if bridge is None:
                raise RuntimeError("In-game replay controls require the native editor.")
            current = bridge.status()
            self._require_native_demo(current, allow_idle=True)
            paused = bool(current["paused"])
            if self._fast_active() and callable(getattr(bridge, "editor_status", None)):
                try:
                    eng_paused = bridge.editor_status().get("engine_paused")
                except (NativeBridgeError, OSError, RuntimeError, ValueError):
                    eng_paused = None
                if isinstance(eng_paused, bool):
                    self._fast.set_observed_player_paused(eng_paused)
            if self._thread and self._thread.is_alive() and (self._playback_details or {}).get("frozen"):
                raise RuntimeError("Stop the frozen preview before resuming replay time.")
            if paused:
                with self._state_lock:
                    self._native_pause_intent = None
            preset_owns_hud = bool(getattr(self, "_active_hud_preset", None))
            shot_owns_hud = (preset_owns_hud
                             or (self._thread is not None and self._thread.is_alive()
                                 and any(name in self._playback_restore for name in REPLAY_HUD_NAMES)))
            hud = None
            if not shot_owns_hud and not self._game_ui_visible:
                hud = self._apply_replay_hud if paused else self._restore_replay_hud
            if self._native_manual:
                if paused:
                    self._toggle_replay_time(True)
                    self._follow_replay_hud(hud, True)
                    self._message("Replay playing. Free camera movement stays active.",
                                  playing=False, paused_flight=True, replay_paused=False)
                else:
                    self._toggle_replay_time(False)
                    self._follow_replay_hud(hud, False)
                    current = self._wait_paused_native_view(bridge, current["frame_count"])
                    frame = self._native_pose(current)
                    frame.update(time=float(current.get("phase", 0)), cvars={})
                    self._set_paused_pose(frame, int(current["tick"]))
                    self._message("Replay paused. Free camera movement stays active.",
                                  playing=False, paused_flight=True, replay_paused=True)
                return self.status()
            intent = None
            if (not paused and self._native_active and self._thread and self._thread.is_alive()
                    and current.get("state") == "playing"):
                details = self._playback_details or {}
                project = details.get("project") or {}
                began = time.perf_counter()
                replay = self._require_demo()
                intent = dict(session=self._session, demo=self._demo, playback=self._playback_details,
                              thread=self._thread, before_tick=int(replay["tick"]),
                              frame_count=int(current["frame_count"]), phase=float(current["phase"]),
                              tick_rate=float(project.get("tick_rate", 64)), speed=float(details.get("speed", 1)),
                              duration=float(project.get("keyframes", [{}])[-1].get("time", current["phase"])),
                              began=began, deadline=began + 3, state="pending",
                              post_pause_ticks=[], post_pause_frames=[])
                with self._state_lock:
                    self._native_pause_intent = intent
            confirmed = True
            try:
                if intent is not None:
                    if self._stop_event.is_set():
                        with self._state_lock:
                            self._native_pause_intent = None
                        self._follow_replay_hud(hud, False)
                        return self.status()
                    self._check_native_pause_owner(intent)
                    if time.perf_counter() >= intent["deadline"]:
                        raise RuntimeError("The owned replay pause expired before its command could be sent.")
                self._toggle_replay_time(paused)
                if intent is not None and self._confirm_native_pause(bridge, intent) is None:
                    confirmed = False
            except BaseException as exc:
                with self._state_lock:
                    if intent is not None and self._native_pause_intent is intent:
                        intent.update(state="failed", error=str(exc))
                    if intent is not None and self._playback_details is intent["playback"]:
                        checks = self._playback_details.setdefault("pause_clock_checks", [])
                        checks.append(dict(source="owned_pause", before_replay_tick=intent["before_tick"],
                            before_frame=intent["frame_count"], post_pause_ticks=list(intent["post_pause_ticks"]),
                            post_pause_frames=list(intent["post_pause_frames"]),
                            allowed_ticks=intent.get("allowed_ticks"),
                            accepted=False, error=str(exc)))
                        del checks[:-8]
                raise
            self._follow_replay_hud(hud, paused)
            if not confirmed:
                return self.status()
            self._message("Replay playing." if paused else "Replay paused.", replay_paused=not paused)
            return self.status()

    def step_replay_ticks(self, ticks):
        self._drop_resume_offer()
        if isinstance(ticks, bool) or not isinstance(ticks, (int, float)) or ticks not in (-25, -10, -5, -2, -1, 1, 2, 5, 10, 25):
            raise ValueError("Choose a tick step of 1, 2, 5, 10 or 25 in either direction.")
        with self._op_lock:
            self._refuse_replay_seek()
            if self.status().get("playing"):
                raise RuntimeError("Pause shot playback before stepping the replay.")
            if self._fast_active():
                return self._fast_step(int(ticks))
            bridge = self._native_bridge()
            if not self._supports_native_flight():
                raise RuntimeError("Tick stepping requires the native editor.")
            self._stop_event.clear()
            self._require_probe()
            self._require_demo()
            before = bridge.status()
            self._require_native_demo(before, allow_idle=True)
            self._request("demo_pause")
            with self._paused_preparation(self._stop_event.is_set):
                view = self._wait_paused_native_view(bridge, before["frame_count"])
            info = self._require_demo()
            current = int(view["tick"])
            if int(info["tick"]) != current:
                raise RuntimeError("The replay moved before the tick step. Pause and retry.")
            pose = self._native_pose(view, "applied_pose" if self._native_active else "original_pose")
            target = max(MIN_SAFE_SEEK_TICK, current + int(ticks))
            if info.get("total_ticks") is not None:
                target = min(target, max(MIN_SAFE_SEEK_TICK, int(info["total_ticks"]) - 1))
            requested = target
            index = packet_index(self._demo, check_cancelled=self._check_position_cancelled)
            if index is not None:
                if info.get("total_ticks") not in (None, index.total_ticks):
                    raise RuntimeError("The replay file differs from the loaded replay. Reopen it through Dolly.")
                recorded = index.following(target) if ticks > 0 else index.preceding(target)
                if recorded is not None:
                    target = recorded
                elif ticks > 0 and index.ticks and target > index.ticks[-1]:
                    target = max(current, int(index.ticks[-1]))
            self._check_position_cancelled()
            if target != current:
                settled, following, _frame = self._seek_replay_camera(target, pose, allow_start_boundary=True)
                target = int(settled["tick"])
            else:
                following = True if self._participant_follow_current() is not None and self._follow_active else None
            bridge.configure_editor(owner="panel")
            moved = target - current
            detail = " (nearest recorded tick)" if target != requested else ""
            if following is not False:
                camera = 'Following the selected player.' if following else 'Camera held fixed.'
                self._message(f"Replay tick {target}: moved {moved:+d} ticks{detail}. " + camera)
            return {"tick": target, "requested_tick": requested, "moved_ticks": moved}

    def _recorded_replay_target(self, target, info):
        self._check_position_cancelled()
        if target < MIN_SAFE_SEEK_TICK:
            target = MIN_SAFE_SEEK_TICK
        index = packet_index(self._demo, check_cancelled=self._check_position_cancelled)
        if index is None:
            return target
        if info.get("total_ticks") not in (None, index.total_ticks):
            raise RuntimeError("The replay file differs from the loaded replay. Reopen it through Dolly.")
        current = int(info["tick"])
        if target == current:
            return target
        recorded = index.following(target) if target > current else index.preceding(target)
        self._check_position_cancelled()
        return target if recorded is None else recorded

    def _refuse_replay_seek(self):
        if self._stage_map:
            raise RuntimeError(STAGE_NO_REPLAY_SEEK)

    def seek_replay_tick(self, target):
        self._refuse_replay_seek()
        self._drop_resume_offer()
        if isinstance(target, bool) or not isinstance(target, (int, float)) or not math.isfinite(target) or target != int(target) or not 0 <= target <= 2147483647:
            raise ValueError("Choose a valid replay tick.")
        with self._op_lock:
            if self.status().get("playing"):
                raise RuntimeError("Stop shot playback before seeking the replay.")
            self._stop_event.clear()
            info = self._require_demo()
            if info.get("total_ticks") is not None and target >= int(info["total_ticks"]):
                raise ValueError("The requested tick is beyond the replay.")
            if self._fast_active():
                return self._fast_seek_replay(int(target))
            bridge = self._native_bridge()
            if bridge is None or not self._supports_native_flight():
                raise RuntimeError("Replay tick seeking requires the native editor.")
            view = bridge.status()
            self._require_native_demo(view, allow_idle=True)
            pose = self._native_pose(view, "applied_pose" if self._native_active else "original_pose")
            requested = int(target)
            target = self._recorded_replay_target(requested, info)
            settled, following, _frame = self._seek_replay_camera(target, pose, allow_start_boundary=True)
            detail = ""
            if target != requested:
                self._last_seek_details.update(requested_tick=requested, commanded_tick=target)
                detail = f" (requested {requested}; nearest recorded tick)"
            bridge.configure_editor(owner="panel")
            if following is not False:
                self._message(f"Replay tick {settled['tick']}{detail}. " +
                              ('Following the selected player.' if following else 'Camera held fixed.'))
            return settled

    def seek_relative(self, seconds, tick_rate=None):
        self._refuse_replay_seek()
        self._drop_resume_offer()
        with self._op_lock:
            seconds = float(seconds)
            if not math.isfinite(seconds) or abs(seconds) > 3600:
                raise ValueError("Replay seek must be a finite number of seconds within one hour.")
            if self.status().get("playing"):
                raise RuntimeError("Stop shot playback before seeking the replay.")
            self._stop_event.clear()
            info = self._require_demo()
            if self._fast_active():
                rate = tick_rate if tick_rate is not None else info.get("tick_rate")
                if isinstance(rate, bool) or not isinstance(rate, (int, float)) or not math.isfinite(rate) or rate <= 0:
                    raise RuntimeError("Replay tick rate is unavailable. Set the shot's ticks/second before using relative seek.")
                target = max(MIN_SAFE_SEEK_TICK, int(round(int(info["tick"]) + seconds * rate)))
                if info.get("total_ticks") is not None:
                    target = min(target, max(MIN_SAFE_SEEK_TICK, int(info["total_ticks"]) - 1))
                target_owner = "game_ui" if self._game_ui_visible else "flight"
                self._fast_seek_replay(target, owner=target_owner)
                return self.status()
            bridge = self._native_bridge()
            if bridge is None:
                raise RuntimeError("In-game replay seeking requires the native editor.")
            status = bridge.status()
            self._require_native_demo(status, allow_idle=True)
            pose = self._native_pose(status, "applied_pose" if self._native_active else "original_pose")
            if tick_rate is None:
                metadata = parse_demo_info(self._request("demo_info"))
                tick_rate = metadata.get("tick_rate")
            if tick_rate is None:
                tick_rate = (self._probe_result.get("demo") or {}).get("tick_rate")
            if isinstance(tick_rate, bool) or not isinstance(tick_rate, (int, float)) or not math.isfinite(tick_rate) or tick_rate <= 0:
                raise RuntimeError("Replay tick rate is unavailable. Set the shot's ticks/second before using relative seek.")
            target = max(MIN_SAFE_SEEK_TICK, int(round(int(info["tick"]) + seconds * tick_rate)))
            if info.get("total_ticks") is not None:
                target = min(target, max(MIN_SAFE_SEEK_TICK, int(info["total_ticks"]) - 1))
            requested = target
            target = self._recorded_replay_target(target, info)
            _settled, _following, frame = self._seek_replay_camera(target, pose, owner='flight')
            if target != requested:
                self._last_seek_details.update(requested_tick=requested, commanded_tick=target)
            result = frame if frame is not None else self.status()
            if self._participant_follow_current() is None:
                detail = (f" at tick {_settled['tick']} (requested {requested}; nearest recorded tick)"
                          if target != requested else " at the new time")
                self._message("Replay paused" + detail + "; camera position retained.")
            return result

    def apply(self, project, shot_time):
        if self._supports_native_flight():
            return self.select_paused_camera(project, shot_time)
        with self._op_lock:
            self.stop()
            self._stop_event.clear()
            self._require_probe()
            self._require_demo(require_tick=False)
            self._snapshot(project)
            shot_time = self._shot_time(project, shot_time)
            frame = project.evaluate(shot_time)
            self._request("demo_pause")
            tick = self._require_demo(require_tick=False).get("tick")
            self._position_direct_frame(frame, tick)
            self._message("Camera position verified and lens settings applied. Replay paused at this view.", time=float(shot_time))

    @staticmethod
    def _shot_time(project, value):
        value = float(value)
        if not math.isfinite(value):
            raise ValueError("Shot time must be finite.")
        return max(0.0, min(project.duration, value))

    def _seek(self, project, shot_time, *, paused=False):
        target = int(round(project.start_tick + shot_time * project.tick_rate))
        if target > 0 and self._native_bridge() is not None:
            index = packet_index(self._demo, check_cancelled=self._check_position_cancelled)
            actual = index.following(target) if index is not None else None
            if actual is not None and actual != target:
                self._check_position_cancelled()
                live = self._require_demo()
                if live.get("total_ticks") not in (None, index.total_ticks):
                    return self._seek_tick(target, allow_start_boundary=True)
                if not paused and (actual - project.start_tick) / project.tick_rate > project.duration:
                    raise RuntimeError(f"The next recorded replay packet is tick {actual}, after this shot ends. "
                                       "Extend the shot or preview its camera without seeking.")
                self._check_position_cancelled()
                info = self._seek_tick(actual)
                self._last_seek_details.update(target_tick=target, commanded_tick=actual,
                    actual_tick=actual, boundary="recorded_packet",
                    boundary_delta_ticks=actual - target)
                return dict(info, seek_boundary={"requested_tick": target,
                    "actual_tick": actual, "reason": "recorded_packet"})
        return self._seek_tick(target, allow_start_boundary=True)

    def _seek_shot_time(self, project, shot_time, info, *, paused=False):
        if not info.get("seek_boundary"):
            return shot_time
        actual_time = (info["tick"] - project.start_tick) / project.tick_rate
        boundary = info["seek_boundary"]
        if paused and actual_time > project.duration:
            return project.duration
        if boundary.get("reason") == "recorded_packet":
            if actual_time > project.duration:
                raise RuntimeError(f"The next recorded replay packet is tick {info['tick']}, after this shot ends. "
                                   "Extend the shot or preview its camera without seeking.")
            if actual_time < 0:
                self._message(f"The replay does not include a reconstructible packet at tick "
                              f"{boundary['requested_tick']}; starting one frame earlier at tick "
                              f"{info['tick']} with the first camera held for that instant.")
                return 0.0
            skipped = (info["tick"] - boundary["requested_tick"]) / project.tick_rate
            self._message(f"Replay tick {boundary['requested_tick']} falls between recorded packets. "
                          f"Starting at tick {info['tick']}; skipping the first {skipped:.6f} shot seconds of this playback. "
                          "Saved camera and effect times are unchanged.")
            return actual_time
        if actual_time > project.duration:
            raise RuntimeError("This replay's first seekable tick is 1, after this shot ends. "
                               "Extend the shot past that tick or preview the camera without seeking.")
        self._message("Replay tick 0 precedes its first seekable packet. "
                      f"Starting at tick 1 ({actual_time:.6f} shot seconds); saved camera times are unchanged.")
        return actual_time

    def _seek_tick(self, target, *, allow_start_boundary=False):
        if self._fast_active():
            return self._fast_seek_tick(target)
        recorded = self._recorded_replay_build()
        if (recorded is not None and recorded < MIN_SAFE_SEEK_REPLAY_BUILD
                and int(target) > 1):
            raise RuntimeError(
                f"This replay was recorded on Deadlock build {recorded}, which is older than build "
                f"{MIN_SAFE_SEEK_REPLAY_BUILD}. Deadlock crashes when seeking replays recorded before "
                f"{MIN_SAFE_SEEK_REPLAY_BUILD} (a Valve bug), so Dolly stopped before sending the seek. "
                "Load a replay recorded on 6812 or 6813, or play this replay from the start without seeking.")
        with self._debug_view_suspended():
            fast_original = None
            try:
                fast_original = read_cvar_value("demo_usefastgoto",
                                                self._request("demo_usefastgoto"))
            except (ValueError, RuntimeError):
                fast_original = None
            if fast_original is not None and not fast_original:
                try:
                    self._request("demo_usefastgoto 1")
                except (RuntimeError, OSError):
                    pass
            try:
                return self._seek_tick_run(target, allow_start_boundary=allow_start_boundary)
            except RuntimeError as exc:
                text = str(exc).lower()
                if "console is disconnected" in text or "game closed the console" in text:
                    message = self._wait_for_crash_after_console_drop("seeking a replay tick")
                    if message:
                        raise RuntimeError(message) from exc
                raise
            finally:
                if fast_original is not None and not fast_original:
                    try:
                        self._request("demo_usefastgoto 0")
                    except (RuntimeError, OSError):
                        pass

    def _seek_tick_run(self, target, *, allow_start_boundary=False):
        self._recording_replay = None
        self._recording_warmup = None
        requested = int(target)
        target = max(MIN_SAFE_SEEK_TICK, requested)
        clamped_start = requested < MIN_SAFE_SEEK_TICK
        self._check_position_cancelled()
        self._request("demo_pause")
        self._check_position_cancelled()
        seek_output = self._request(f"demo_gototick {target} 0 1", timeout=6)
        forward_skip_reported = _reported_forward_seek(seek_output, target)
        correction_limit = (SEEK_REPORTED_FORWARD_OVERSHOOT_TICKS
                            if forward_skip_reported
                            else SEEK_FORWARD_OVERSHOOT_TICKS)
        boundary_pattern = (r"Demo Skipping:\s*skipping to demo tick 0\s+"
                            r"\(game tick \d+\)\s+from full packet 1\s+\(")
        boundary_reported = bool(allow_start_boundary and target == 0 and
                                 re.search(boundary_pattern, seek_output, re.IGNORECASE))
        packet_floor_reported = bool(re.search(r"Demo Skipping:[^\n]*from full packet\s+\d+",
                                               seek_output, re.IGNORECASE))
        boundary_samples = 0
        boundary_pause_confirmed = False
        self._check_position_cancelled()
        end = time.perf_counter() + 15
        samples = deque(maxlen=32)
        native = self._native_bridge() if self._supports_native_flight() else None
        wait_for_view = native is not None
        stable = 0
        overshoot_tick = None
        overshoot_samples = 0
        undershoot_tick = None
        undershoot_samples = 0
        undershoot_nudged = False
        renderer_error = None
        pause_confirmed = False
        corrections = []
        seek_started_at = time.perf_counter()
        self._last_seek_details = {"target_tick": target, "verified": False,
                                   "corrections": corrections}
        clock_offset = seek_game_tick_offset(seek_output, target)
        if clock_offset is not None:
            self._last_seek_details["game_tick_offset"] = clock_offset
        def _finish_seek(info_out, *, actual_tick=None):
            self._last_seek_details["elapsed_ms"] = round((time.perf_counter() - seek_started_at) * 1000.0, 1)
            if actual_tick is not None:
                self._last_seek_details["actual_tick"] = actual_tick
            elif "actual_tick" not in self._last_seek_details:
                self._last_seek_details["actual_tick"] = int(info_out.get("tick", target))
            return info_out
        while time.perf_counter() < end:
            self._check_position_cancelled()
            if wait_for_view:
                with self._paused_preparation(self._stop_event.is_set):
                    try:
                        self._wait_paused_native_view(
                            native, native.status()["frame_count"],
                            timeout=min(NATIVE_PAUSE_TIMEOUT,
                                        max(.001, end - time.perf_counter())),
                            expected_tick=None)
                    except RuntimeError as exc:
                        renderer_error = str(exc)
                wait_for_view = False
                self._check_position_cancelled()
            try:
                info = self._require_demo(timeout=max(.001, end - time.perf_counter()))
            except ConsoleError:
                if time.perf_counter() >= end:
                    raise
                if self._stop_event.wait(SEEK_SETTLE_INTERVAL):
                    raise RuntimeError("Seek cancelled.")
                continue
            self._check_position_cancelled()
            observed = int(info["tick"])
            samples.append({"at": time.perf_counter(), "tick": observed})
            self._last_seek_details["samples"] = list(samples)
            if boundary_reported and corrections and observed == 1:
                boundary_samples += 1
                if boundary_samples >= SEEK_SETTLE_SAMPLES:
                    if boundary_pause_confirmed:
                        self._last_seek_details.update(verified=True,
                            actual_tick=1, boundary="first_full_packet",
                            boundary_delta_ticks=1)
                        return _finish_seek(dict(info, seek_boundary={"requested_tick": 0,
                            "actual_tick": 1, "reason": "first_full_packet"}), actual_tick=1)
                    self._request("demo_pause")
                    boundary_pause_confirmed = True
                    boundary_samples = 0
            else:
                boundary_samples = 0
                boundary_pause_confirmed = False
            stable = stable + 1 if observed == target else 0
            native_paused_at_target = False
            if pause_confirmed and stable == 1 and native is not None:
                try:
                    ns = native.status()
                    native_paused_at_target = bool(ns.get("paused") and int(ns.get("tick", -1)) == target)
                except Exception:
                    native_paused_at_target = False
            if stable >= SEEK_SETTLE_SAMPLES or (pause_confirmed and native_paused_at_target):
                if pause_confirmed:
                    if clamped_start:
                        self._last_seek_details.update(verified=True, target_tick=requested,
                            commanded_tick=target, actual_tick=target,
                            boundary="first_full_packet",
                            boundary_delta_ticks=target - requested)
                        if allow_start_boundary:
                            return _finish_seek(dict(info, seek_boundary={"requested_tick": requested,
                                "actual_tick": target, "reason": "first_full_packet"}), actual_tick=target)
                        return _finish_seek(info, actual_tick=target)
                    self._last_seek_details["verified"] = True
                    return _finish_seek(info, actual_tick=target)
                self._request("demo_pause")
                pause_confirmed = True
                stable = 0
            if target < observed <= target + correction_limit:
                overshoot_samples = overshoot_samples + 1 if observed == overshoot_tick else 1
                overshoot_tick = observed
            else:
                overshoot_tick = None
                overshoot_samples = 0
            if target - 2 <= observed < target:
                undershoot_samples = undershoot_samples + 1 if observed == undershoot_tick else 1
                undershoot_tick = observed
            else:
                undershoot_tick = None
                undershoot_samples = 0
            if undershoot_tick == target - 1 and undershoot_samples >= SEEK_SETTLE_SAMPLES \
                    and (packet_floor_reported or forward_skip_reported):
                if not undershoot_nudged and time.perf_counter() < end:
                    undershoot_nudged = True
                    undershoot_samples = 0
                    self._last_seek_details.setdefault("undershoot_nudges", []).append(
                        {"from_tick": undershoot_tick, "target_tick": target,
                         "packet_floor_reported": packet_floor_reported,
                         "forward_skip_reported": forward_skip_reported,
                         "at": time.perf_counter()})
                    self._check_position_cancelled()
                    self._request("demo_resume", allow_error=True)
                    self._stop_event.wait(min(.05, max(.001, end - time.perf_counter())))
                    self._check_position_cancelled()
                    self._request("demo_pause")
                    stable = 0
                    pause_confirmed = False
                    wait_for_view = False
                    continue
                if packet_floor_reported:
                    self._last_seek_details.update(verified=True, actual_tick=undershoot_tick,
                                                   boundary="recorded_packet",
                                                   boundary_delta_ticks=undershoot_tick - target)
                    return _finish_seek(dict(self._require_demo(require_tick=False),
                                seek_boundary={"requested_tick": target,
                                               "actual_tick": undershoot_tick,
                                               "reason": "recorded_packet"}), actual_tick=undershoot_tick)
            if overshoot_samples >= SEEK_SETTLE_SAMPLES and not corrections:
                self._check_position_cancelled()
                self._request("demo_pause")
                self._check_position_cancelled()
                confirmed = int(self._require_demo(timeout=max(.001, end - time.perf_counter()))["tick"])
                self._check_position_cancelled()
                if confirmed != observed:
                    if confirmed != target:
                        raise RuntimeError("The replay moved during seek correction. Pause it and retry.")
                    stable = 0
                    overshoot_tick = None
                    overshoot_samples = 0
                    pause_confirmed = False
                elif time.perf_counter() < end:
                    corrections.append({"from_tick": confirmed, "target_tick": target,
                                        "at": time.perf_counter(),
                                        "samples_before": list(samples)})
                    wait_for_view = native is not None
                    correction_output = self._request(f"demo_gototick {target} 0 1", timeout=6)
                    boundary_reported = bool(boundary_reported and
                        re.search(boundary_pattern, correction_output, re.IGNORECASE))
                    packet_floor_reported = bool(re.search(
                        r"Demo Skipping:[^\n]*from full packet\s+\d+", correction_output,
                        re.IGNORECASE))
                    forward_skip_reported = _reported_forward_seek(correction_output, target)
                    self._check_position_cancelled()
                    stable = 0
                    overshoot_tick = None
                    overshoot_samples = 0
                    pause_confirmed = False
            if self._stop_event.wait(SEEK_SETTLE_INTERVAL):
                raise RuntimeError("Seek cancelled.")
        last_tick = samples[-1]["tick"] if samples else None
        if renderer_error and last_tick is not None and last_tick != target:
            raise RuntimeError(
                f"The replay stayed at tick {last_tick} while seeking to {target}; the engine may "
                "not be able to reconstruct that tick. Try a start time a moment later, or restart "
                "the replay. Renderer detail: " + renderer_error)
        if renderer_error:
            raise RuntimeError(renderer_error)
        raise RuntimeError(f"Replay did not reach tick {target}. Export diagnostics; the demo may have ended or seeking may differ in this build.")

    def seek(self, project, shot_time):
        with self._op_lock:
            if self._fast_keeps_game_view():
                self.stop(_native_action="native_hold", _keep_game_ui=True)
            else:
                self.stop()
            self._stop_event.clear()
            self._require_probe()
            self._require_demo()
            self._snapshot(project)
            shot_time = self._shot_time(project, shot_time)
            bridge = self._native_bridge() if self._supports_native_flight() else None
            if self._stage_map:
                if bridge is None:
                    raise RuntimeError("Stage mode requires the native camera bridge.")
                self._stage_enter_camera_view()
                bridge.prepare(project, shot_time, 1.0, True, self._session_name())
                self._native_active = self._native_manual = True
                status = bridge.status()
                self._require_native_demo(status)
                frame = self._native_pose(status)
                cvars_fn = getattr(project, "evaluate_cvars", None)
                frame.update(time=shot_time, cvars=dict(cvars_fn(shot_time) if callable(cvars_fn) else project.evaluate(shot_time)["cvars"]))
                self._set_paused_pose(frame, int(status["tick"]))
                bridge.configure_editor(owner="panel")
                self._message("Stage camera positioned at the requested path time.", time=shot_time)
                return
            before_frame = int(bridge.status().get("frame_count", 0)) if bridge else 0
            positioned_demo = self._seek(project, shot_time, paused=True)
            shot_time = self._seek_shot_time(project, shot_time, positioned_demo, paused=True)
            if bridge is None:
                self._position_direct_frame(project.evaluate(shot_time), positioned_demo["tick"])
            else:
                self._wait_paused_native_view(bridge, before_frame,
                                              expected_tick=positioned_demo["tick"])
                self._check_position_cancelled()
                bridge.prepare(project, shot_time, 1.0, True, self._session_name())
                self._native_active = self._native_manual = True
                self._detach_spectator_view()
                status = bridge.status()
                self._require_native_demo(status)
                if not status.get("paused") or int(status["tick"]) != int(positioned_demo["tick"]):
                    self._release_native_camera()
                    raise RuntimeError("The replay moved while applying the shot view. Pause it and retry.")
                frame = self._native_pose(status)
                cvars_fn = getattr(project, "evaluate_cvars", None)
                frame.update(time=shot_time, cvars=dict(cvars_fn(shot_time) if callable(cvars_fn) else project.evaluate(shot_time)["cvars"]))
                self._set_paused_pose(frame, int(status["tick"]))
                bridge.configure_editor(owner="panel")
            boundary = positioned_demo.get("seek_boundary")
            elapsed_ms = self._last_seek_details.get("elapsed_ms")
            timing_note = f" ({elapsed_ms:.0f} ms)" if isinstance(elapsed_ms, (int, float)) else ""
            if boundary:
                endpoint = ((positioned_demo["tick"] - project.start_tick) / project.tick_rate
                            > project.duration)
                held = "Final camera held at the saved shot end. " if endpoint else ""
                self._message(f"Replay paused at recorded tick {positioned_demo['tick']}{timing_note} "
                              f"({shot_time:.6f} shot seconds); requested tick {boundary['requested_tick']}. "
                              f"{held}Saved camera and effect times are unchanged.", time=shot_time)
            else:
                self._message(f"Replay paused at tick {positioned_demo['tick']}{timing_note}.", time=shot_time)

    def retry_last_seek(self, project):
        target = self._last_seek_details.get("target_tick")
        if target is None:
            raise RuntimeError("No previous replay seek to retry.")
        shot_time = max(0.0, (int(target) - int(project.start_tick)) / float(project.tick_rate))
        return self.seek(project, shot_time)

    def _stop_before_new_shot(self, *, preserve_layers=False, keep_game_ui=False):
        intent = self._game_hero_restore
        self.stop(preserve_layers=preserve_layers, _keep_game_ui=keep_game_ui)
        if (intent is not None and self._game_hero_restore is None
                and intent[0] is self._session and intent[1] == self._demo):
            self._game_hero_restore = intent

    def play(self, project, time=0, speed=1, rate=60, frozen=False, hide_hud=True, smoothing="off",
             end=None):
        if end is not None:
            end = float(end)
            if not math.isfinite(end) or end <= 0:
                raise ValueError("The range export end is invalid.")
        if self._stage_map:
            smoothing_window(smoothing)
            return self._stage_play(project, time, speed, rate, frozen, hide_hud)
        window = smoothing_window(smoothing)
        if self._native_bridge() is not None:
            compile_effects(project)
        with self._op_lock:
            resume_free_camera = self._native_manual
            return_to_panel = self._note_playback_origin()
            keep_game_ui = self._fast_keeps_game_view()
            if self._recorder_active():
                self._stop_before_new_shot(preserve_layers=True, keep_game_ui=keep_game_ui)
            else:
                self._stop_before_new_shot(keep_game_ui=keep_game_ui)
            # The replay loop is held for the whole take (preview, recording and
            # lock-step export on both engines); _end_fast_export releases it.
            self._hold_loop_for_play()
            try:
                return self._play_held(project, time, speed, rate, frozen, hide_hud, smoothing, end,
                                       resume_free_camera, keep_game_ui, window, return_to_panel)
            except BaseException:
                if not (self._thread is not None and self._thread.is_alive()):
                    self._release_play_loop_hold()
                raise

    def _play_held(self, project, time, speed, rate, frozen, hide_hud, smoothing, end,
                   resume_free_camera, keep_game_ui, window, return_to_panel=False):
        with self._op_lock:
            self._native_pause_intent = None
            # A suppressed health container may intentionally span repeated
            # shots when the original game view has no safe HUD player. Playback
            # only needs the panel hidden, so it does not require the full-HUD
            # hide that a guarded replay reload needs. Other failed restorations
            # still block playback as before.
            health_held = self._health_panel_held(require_full_hud=False)
            ui_pending = bool(self._game_ui_restore) and not health_held and not keep_game_ui
            if self._playback_restore or self._restore or ui_pending or self._demo_speed_changed:
                raise RuntimeError("Previous settings still need restoration. Reconnect and use Stop / restore before playing again.")
            self._stop_event.clear()
            self._require_probe()
            self._require_demo(require_tick=not frozen)
            project = Project.from_dict(project.to_dict())
            speed, rate = float(speed), float(rate)
            if not math.isfinite(speed) or not .05 <= speed <= 4:
                raise ValueError("Playback speed must be between 0.05 and 4.")
            export = getattr(self, "_export_timing", None)
            if export and export.get("speed"):
                speed = float(export["speed"])
            self.suspend_export_timing()
            if rate not in (30, 60, 120):
                raise ValueError("Choose a command rate of 30, 60, or 120.")
            if hide_hud and ("citadel_hud_visible" in project.setup_values or
                             any(track.name == "citadel_hud_visible" for track in project.tracks)):
                raise ValueError("Remove the citadel_hud_visible track/fixed value or turn off Hide HUD during playback.")
            start = self._shot_time(project, time)
            if end is not None and end <= start:
                raise ValueError("The range export ends before it starts.")
            warmed = None
            if self._native_bridge() is not None and not frozen:
                warmed = self._prepare_native_shot_replay(project, start)
            try:
                self._snapshot(project)
            except Exception:
                if self._debug_view.suspended:
                    self._resume_debug_view()
                raise
            tick_rate_warning = self._replay_tick_rate_warning(project)
            self._playback_details = {"project": project.to_dict(), "start_time": start,
                                      "resume_free_camera": resume_free_camera,
                                      "return_to_panel": bool(return_to_panel),
                                      "speed": speed, "rate": rate, "frozen": bool(frozen),
                                      "hide_hud": bool(hide_hud),
                                      "smoothing": {"mode": smoothing, "window_seconds": window,
                                                    "nominal_delay_seconds": window / 2,
                                                    "kind": "shared_phase_finite_window"},
                                      "clock_max_lead_ticks": 0 if frozen else 1}
            if tick_rate_warning:
                self._playback_details["tick_rate_warning"] = tick_rate_warning
            if end is not None:
                self._playback_details["end_time"] = min(float(end), float(project.duration))
            speed_map = None
            if project.speed_keys:
                speed_map = speed_curve.compile_map(project.speed_keys, project.duration, speed)
                self._playback_details["speed_curve"] = {
                    "keys": len(project.speed_keys), "out_duration": speed_map.out_duration}
            native = self._native_bridge()
            self._playback_details["camera_backend"] = "native" if native is not None else "console"
            self._playback_details["replay_recovery"] = deepcopy(self._replay_recovery) if native is not None and not frozen else None
            setter = getattr(native, "set_seek_relief", None)
            if setter is not None:
                setter(self._seek_relief)
            if native is not None:
                self._playback_details["smoothing"] = {"mode": "off", "requested_mode": smoothing,
                    "kind": "native_view_time", "window_seconds": 0, "nominal_delay_seconds": 0}
                self._playback_details["camera_rate"] = "main view callbacks"
                self._playback_details["cvar_timing"] = "Verified DOF curves apply at native main-view phase, with typed setter readback."
            self._playback_metrics = {"updates": 0, "requested_updates_per_second": rate,
                                      "mean_round_trip_ms": 0, "max_round_trip_ms": 0,
                                      "max_update_interval_ms": 0, "elapsed_seconds": 0,
                                      "achieved_updates_per_second": 0}
            self._playback_samples.clear()
            try:
                shot_kind = (
                    "follow" if any(k.attach is not None for k in project.all_camera_keys()) else "path"
                )
                active_plate = "world" if getattr(self, "_layer_hidden", None) else "color"
                self._prepare_playback_settings(
                    hide_hud,
                    hud_presets=getattr(project, "hud_presets", None),
                    camera_kind=shot_kind,
                    plate=active_plate,
                    hero_verified=False,
                )
                if not frozen:
                    view_before = int(native.status().get("frame_count", 0)) if native is not None else 0
                    direct_warmed = None
                    if (warmed is None and native is not None and not self._fast_active()
                            and not self._recorder_active()):
                        direct_warmed = self._seek_and_warm_forward(project, start)
                    positioned_demo = (warmed["positioned"] if warmed is not None
                                       else direct_warmed if direct_warmed is not None
                                       else self._seek(project, start))
                    actual_start = self._seek_shot_time(project, start, positioned_demo)
                    if (native is not None and positioned_demo.get("tick") is not None
                            and direct_warmed is None):
                        self._wait_paused_native_view(native, view_before,
                                                      expected_tick=positioned_demo["tick"])
                    if positioned_demo.get("seek_boundary"):
                        self._playback_details.update(requested_start_time=start,
                            start_time=actual_start,
                            seek_boundary=deepcopy(positioned_demo["seek_boundary"]))
                        start = actual_start
                elif native is not None:
                    before = native.status()
                    self._require_native_demo(before, allow_idle=True)
                    self._request("demo_pause")
                    paused_view = self._wait_paused_native_view(native, before["frame_count"])
                    positioned_demo = dict(self._require_demo(require_tick=False),
                                           tick=int(paused_view["tick"]))
                else:
                    self._request("demo_pause")
                    positioned_demo = self._require_demo(require_tick=False)
                    if positioned_demo.get("tick") is not None:
                        positioned_demo = self._seek_tick(positioned_demo["tick"])
                frame = project.evaluate(start)
                if native is not None:
                    frame["cvars"] = {}
                if native is not None and warmed is not None:
                    self._playback_details["startup_calibration"] = deepcopy(
                        positioned_demo["replay_warmup"]["calibration"])
                    prepared_offset = self._playback_details["startup_calibration"].get("offset")
                    if prepared_offset is not None:
                        self._camera_offset = dict(prepared_offset)
                    self._playback_details["startup_seek"] = deepcopy(self._last_seek_details)
                elif native is not None and frozen:
                    self._playback_details["startup_calibration"] = {
                        "method": "native_frozen_view", "prepared_tick": positioned_demo["tick"],
                        "console_calibration_required": False}
                    self._playback_details["startup_seek"] = None
                elif native is not None and keep_game_ui:
                    self._reset_camera_position()
                    self._playback_details["startup_calibration"] = {
                        "method": "native_fast_stream",
                        "prepared_tick": positioned_demo.get("tick"),
                        "console_calibration_required": False}
                    self._playback_details["startup_seek"] = (deepcopy(self._last_seek_details)
                        if positioned_demo.get("tick") is not None else None)
                else:
                    if keep_game_ui:
                        self._fast_freecam_for_positioning()
                    try:
                        self._position_direct_frame(frame, positioned_demo.get("tick"))
                    finally:
                        self._playback_details["startup_calibration"] = deepcopy(self._camera_calibration)
                        self._playback_details["startup_seek"] = (deepcopy(self._last_seek_details)
                            if positioned_demo.get("tick") is not None else None)
                if (native is not None and not frozen and warmed is None
                        and not self._recorder_active()
                        and not (positioned_demo.get("replay_warmup") or {}).get("performed")):
                    positioned_demo = self._warm_replay_for_shot(project, start, positioned_demo)
                if positioned_demo.get("replay_warmup"):
                    self._playback_details["replay_warmup"] = deepcopy(positioned_demo["replay_warmup"])
                self._reset_motion_observations(frame)
                checked_demo = self._require_demo(require_tick=not frozen)
                if (positioned_demo.get("tick") is not None and
                    checked_demo.get("tick") != positioned_demo["tick"]):
                    raise RuntimeError("The replay moved during the camera position check. Keep it paused until Dolly starts the shot, then retry.")
                self._check_position_cancelled()
                if speed_map is not None:
                    self.resume_export_timing(rate_speed=round(speed_map.speed_at(start), 4))
                else:
                    self.resume_export_timing()
                command = self._position_commands(frame)
                if native is not None:
                    # The whole shot is published once. HOLD must be acknowledged
                    # while paused, then PLAY is armed before demo_resume.
                    if not frozen:
                        self._request(command)
                    self._native_active = True
                    native.prepare(project, start, speed, bool(frozen), self._session_name())
                    self._detach_spectator_view()
                    self._native_last_status = native.status()
                    self._require_native_demo(self._native_last_status)
                    if positioned_demo.get("replay_warmup", {}).get("performed"):
                        self._check_warmed_native_view(self._native_last_status, frame, positioned_demo["tick"],
                            attached=any(key.source != "free" for key in project.all_camera_keys()),
                            project=project, start=start)
                    if frozen and (not self._native_last_status.get("paused") or
                                   int(self._native_last_status["tick"]) != positioned_demo["tick"]):
                        raise RuntimeError("The replay moved while preparing frozen native preview. Pause it and retry.")
                    self._check_position_cancelled()
                    self._resume_debug_view()
                    if not frozen and self._fast_active() and self._recorder_active():
                        self._begin_fast_export(project, start, end)
                    native.play()
                    if not frozen:
                        self._demo_speed_changed = True
                        initial = (round(speed_map.speed_at(start), 4) if speed_map is not None
                                   else speed)
                        self._request("demo_timescale " + numeric(initial) + "; demo_resume")
                    self._playback_details["initial_tick"] = positioned_demo.get("tick")
                    self._applied_pose = frame
                    message = ("Playing native frozen preview." if frozen
                               else "Playing native camera path at render time.")
                    if tick_rate_warning:
                        message += " WARNING: " + tick_rate_warning
                    self._message(message, playing=True, playback_error=None, time=start)
                    self._thread = threading.Thread(target=self._run_native,
                        args=(project, start, speed, rate, bool(frozen)), daemon=True, name="DollyNativePlayback")
                    try:
                        self._thread.start()
                    except RuntimeError:
                        self._thread = None
                        raise
                    return
                if not frozen:
                    self._demo_speed_changed = True
                    command += "; demo_timescale " + numeric(speed) + "; demo_resume"
                self._resume_debug_view()
                self._playback_details["initial_tick"] = positioned_demo.get("tick")
                self._playback_details["camera_prepared_at"] = self._recent_camera_targets[-1][0]
                self._request(command)
                self._applied_pose = frame
                message = ("Playing frozen preview." if frozen else "Playing shot with the replay.")
                if speed_map is not None:
                    message += (" Speed curve needs the Native camera; playing at "
                                f"{numeric(speed)}x.")
                if tick_rate_warning:
                    message += " WARNING: " + tick_rate_warning
                self._message(message, playing=True, playback_error=None, time=start)
                self._thread = threading.Thread(target=self._run, args=(project, start, speed, rate, frozen, smoothing),
                                                daemon=True, name="DollyPlayback")
                try:
                    self._thread.start()
                except RuntimeError:
                    self._thread = None
                    raise
            except Exception as exc:
                if self._debug_view.suspended:
                    self._resume_debug_view()
                self._playback_details["error"] = str(exc)
                if native is not None:
                    cleanup = self._finish_native_playback()
                    if cleanup:
                        LOG.warning("Native startup cleanup: %s", cleanup)
                else:
                    self._finish_playback()
                raise

    def _native_bridge(self):
        bridge = getattr(self._session, "native", None) if self._session is not None else None
        header = self._replay_header if isinstance(self._replay_header, dict) else {}
        stage_map = getattr(self, "_stage_map", None)
        map_name = stage_map if isinstance(stage_map, str) and stage_map else header.get("map_name")
        setter = getattr(bridge, "set_weather_map", None)
        if callable(setter) and isinstance(map_name, str):
            try:
                setter(map_name)
            except Exception:
                LOG.debug("Weather map update skipped", exc_info=True)
        return bridge

    def set_seek_relief(self, enabled):
        self._seek_relief = bool(enabled)
        setter = getattr(self._native_bridge(), "set_seek_relief", None)
        if setter is not None:
            setter(self._seek_relief)

    def _require_native_demo(self, status, *, allow_idle=False):
        if self._stage_map:
            return self._require_native_stage(status, allow_idle=allow_idle)
        if self._demo is None or not self._same_replay(status.get("demo_name")):
            raise RuntimeError("Native camera replay identity changed. Camera playback stopped; restart the intended replay through Dolly.")
        disallowed = ("fault", "unsupported", "starting") if allow_idle else ("fault", "unsupported", "starting", "probe", "stopped")
        if status.get("state") in disallowed:
            raise RuntimeError("Native camera is unavailable: " + str(status.get("message") or status.get("state")))

    @staticmethod
    def _native_pose(status, field="applied_pose"):
        pose = status.get(field)
        if not isinstance(pose, (tuple, list)) or len(pose) != 7:
            raise RuntimeError("Native camera telemetry has no valid view pose.")
        values = [float(value) for value in pose]
        if not all(math.isfinite(value) for value in values):
            raise RuntimeError("Native camera telemetry contains a non-finite view pose.")
        return dict(zip(("x", "y", "z", "pitch", "yaw", "roll", "aspect_ratio"), values))

    def _handoff_native_camera(self, *, allow_hold=False):
        if self._stage_map:
            return self._stage_handoff()
        bridge = self._native_bridge()
        if bridge is None or not self._native_active:
            return
        if not self._alive():
            self._native_active = False
            return
        status = bridge.status()
        self._native_last_status = status
        try:
            self._require_native_demo(status)
            self._require_demo(require_tick=False)
        except Exception:
            bridge.release()
            self._native_active = False
            return
        if status.get("state") == "playing":
            bridge.hold()
            status = bridge.status()
        if status.get("effect_count", 0):
            self._native_handoff_details = {"verified": False, "pending": True,
                "reason": "Final native camera and DOF held until Play or Stop"}
            if allow_hold:
                return
            raise RuntimeError("Native camera and DOF are held together. Use Stop / restore before manual camera controls, or Play shot to restart.")
        self._request("demo_pause")
        target = self._native_pose(status)
        target["cvars"] = {}
        target["time"] = float(status["phase"])
        self._native_handoff_details = {"verified": False, "target": dict(target), "samples": []}
        deadline = time.perf_counter() + 2.0
        previous_frame = int(status["frame_count"])
        stable = 0
        tick = None
        paused_tick = None
        waiter = threading.Event()
        while time.perf_counter() < deadline:
            waiter.wait(.04)
            current = bridge.status()
            self._native_last_status = current
            try:
                self._require_native_demo(current)
            except Exception:
                bridge.release()
                self._native_active = False
                raise
            frame_count = int(current["frame_count"])
            if frame_count == previous_frame:
                continue
            previous_frame = frame_count
            current_tick = int(current["tick"])
            if tick is None:
                if current["paused"] and current_tick >= 0:
                    if paused_tick == current_tick:
                        tick = current_tick
                        self._native_handoff_details["paused_tick"] = tick
                        self._request(self._position_commands(target))
                        deadline = time.perf_counter() + 2.0
                    paused_tick = current_tick
                else:
                    paused_tick = None
                continue
            if current_tick != tick or not current["paused"]:
                raise RuntimeError("The replay moved during native camera handoff. The view remains held; pause the replay and use Stop / restore.")
            original = self._native_pose(current, "original_pose")
            position_error = math.dist([original[k] for k in CAMERA_AXES], [target[k] for k in CAMERA_AXES])
            angle_error = max(abs((original[k] - target[k] + 180) % 360 - 180)
                              for k in ("pitch", "yaw", "roll"))
            self._native_handoff_details["samples"].append({"frame_count": frame_count,
                "position_error": position_error, "angle_error": angle_error})
            stable = stable + 1 if position_error <= CAMERA_POSITION_TOLERANCE and angle_error <= .2 else 0
            if stable >= 3:
                bridge.release()
                self._native_active = False
                self._native_handoff_details["verified"] = True
                self._applied_pose = target
                return
        self._native_handoff_details["pending"] = True
        if tick is None:
            self._native_handoff_details["reason"] = "Waiting for rendered pause acknowledgement"
            if allow_hold:
                return
            raise RuntimeError("The renderer has not confirmed a paused replay for camera handoff. The view remains held; use Stop / restore or retry after the game responds.")
        if allow_hold:
            return
        raise RuntimeError("Native camera is holding the final view because the underlying free camera did not settle. Use Play shot to restart, or Stop / restore to return control to the game before using paused movement.")

    def _release_native_camera(self):
        bridge = self._native_bridge()
        if not self._native_active:
            self._native_manual = False
            return
        if self._alive():
            if bridge is None:
                raise RuntimeError("Cannot release native camera: its bridge is unavailable.")
            # release waits for acknowledgement. Keep ownership on failure so
            # a new camera writer cannot race an override that is still active.
            bridge.release()
        self._native_active = False
        self._native_manual = False
        self._reset_camera_position()
        if self._native_handoff_details is not None:
            self._native_handoff_details.update(pending=False, released=True,
                release_reason="explicit_stop")


    def _editor_owner_now(self):
        bridge = self._native_bridge()
        read = getattr(bridge, "editor_status", None)
        if not callable(read):
            return None
        try:
            editor = read()
        except Exception:  # noqa: BLE001 - an unreadable editor never blocks Play
            return None
        if not isinstance(editor, dict):
            return None
        owner = editor.get("owner", editor.get("input_mode"))
        return owner if isinstance(owner, str) else None

    def _exporting_take(self):
        if getattr(self, "_recording_pending", False) \
                or getattr(self, "_export_timing", None) is not None:
            return True
        if getattr(self, "_pov_active", False) or getattr(self, "_player_capture_pending", False):
            return True
        try:
            return bool(self._recorder_active())
        except Exception:  # noqa: BLE001 - unknown recorder state: never flash the UI
            return True

    def _playback_return_to_panel(self, details):
        details = details or {}
        return bool(details.get("return_to_panel")) and not self._exporting_take()

    def _note_playback_origin(self):
        if self._exporting_take():
            return False
        return self._editor_owner_now() == "panel"

    def _finish_native_playback(self, *, return_to_flight=False, return_to_panel=False):
        self._end_fast_export()
        if getattr(self, "_player_capture_pending", False):
            bridge = self._native_bridge()
            if bridge is not None:
                try:
                    endpoint = bridge.status()
                    self._require_native_demo(endpoint)
                except (RuntimeError, ValueError, OSError):
                    endpoint = {}
                if endpoint.get("state") == "completed":
                    self._native_handoff_details = {
                        "verified": False, "pending": True,
                        "reason": "Waiting for Players capture to finish"}
                    with self._state_lock:
                        self._state["playing"] = False
                    return None
        if getattr(self, "_pov_active", False):
            try:
                self._request("demo_pause")
            except Exception as exc:
                return str(exc)
            with self._state_lock:
                self._state["playing"] = False
            return None
        errors = []
        bridge = self._native_bridge()
        if bridge is not None and self._native_active:
            try:
                status = bridge.status()
                if status.get("state") == "playing":
                    bridge.hold()
            except Exception as exc:
                errors.append("Could not hold native camera: " + str(exc))
        restoration = self._finish_playback()
        if restoration:
            errors.append(restoration)
        try:
            if return_to_flight and bridge is not None and self._native_active:
                endpoint = bridge.status()
                self._require_native_demo(endpoint, allow_idle=True)
                owner = "flight"
                if return_to_panel:
                    owner = "panel"
                elif callable(getattr(bridge, "editor_status", None)):
                    editor = bridge.editor_status()
                    owner = editor.get("owner", editor.get("input_mode", "flight"))
                    if owner not in ("flight", "panel"):
                        owner = "panel"
                pose = self._native_pose(endpoint)
                armed = bridge.start_flight(self._session_name(), pose=tuple(pose.values()), owner=owner,
                                           playback=None, phase=float(endpoint.get("phase", 0)))
                self._require_native_demo(armed)
                self._native_manual = True
                frame = self._native_pose(armed)
                frame.update(time=float(endpoint.get("phase", 0)), cvars={})
                self._set_paused_pose(frame, int(armed["tick"]))
                with self._state_lock:
                    self._state.update(paused_flight=True, replay_paused=bool(armed["paused"]))
                self._native_handoff_details = {"verified": True, "pending": False,
                                               "method": "lite_manual_endpoint"}
            else:
                self._handoff_native_camera(allow_hold=True)
                if return_to_panel and bridge is not None:
                    bridge.configure_editor(owner="panel")
        except Exception as exc:
            errors.append(str(exc))
            if (return_to_flight or return_to_panel) and bridge is not None:
                try:
                    bridge.configure_editor(owner="panel")
                except Exception as editor_exc:
                    LOG.warning("Could not reopen the editor panel after playback", exc_info=True)
                    errors.append("Could not reopen the editor panel: " + str(editor_exc))
        return " ".join(errors) or None

    def _run_native(self, project, start, speed, rate, frozen):
        bridge = self._native_bridge()
        began = time.perf_counter()
        last_fresh = began
        next_identity = began
        previous_frame = None
        first_frame = None
        previous_tick = None
        previous_paused = None
        paused_clock = None
        previous_phase = start
        previous_poll = began
        from .native_effects import expected_native_effect_count
        expected_effects = expected_native_effect_count(project, start)
        updates = 0
        finished = False
        failure = None
        identity_misses = 0
        waiter = FrameWait()
        end_time = (self._playback_details or {}).get("end_time")
        # A speed curve drives demo_timescale along speed(phase) (the camera
        # stays locked to replay time); a fixed-step export is paced by the
        # native host_framerate writer instead.
        curve = curve_gain = curve_sent = None
        if project.speed_keys and not frozen:
            curve_gain = speed
            curve = speed_curve.compile_map(project.speed_keys, project.duration, speed)
            curve_sent = round(curve.speed_at(start), 4)
        try:
            if bridge is None:
                raise RuntimeError("This session has no native camera bridge. Relaunch with the Native camera driver.")
            evaluator = (project.compile_evaluator()
                         if callable(getattr(project, "compile_evaluator", None))
                         and (getattr(project, "keyframes", None) or getattr(project, "camera_cuts", None))
                         else None)
            while not self._stop_event.is_set():
                self._require_connection()
                now = time.perf_counter()
                status = bridge.status()
                if self._stop_event.is_set():
                    break
                self._native_last_status = status
                self._require_native_demo(status)
                if status.get("state") not in ("playing", "completed"):
                    raise RuntimeError("Native playback was interrupted. The camera remains held for a verified handoff.")
                phase = float(status["phase"])
                if not math.isfinite(phase) or phase < previous_phase - 1e-5 or phase > project.duration + 1e-5:
                    raise RuntimeError("Native camera time changed unexpectedly. Playback stopped before following that seek.")
                tick = int(status["tick"])
                frame_count = int(status["frame_count"])
                if end_time is not None and phase >= end_time - 1e-5 and status.get("state") == "playing":
                    try:
                        self._request("demo_pause")
                    except Exception:  # noqa: BLE001 - the finish path restores the replay
                        LOG.debug("Range end pause failed", exc_info=True)
                    finished = True
                    break
                if previous_frame is not None and frame_count < previous_frame:
                    raise RuntimeError("The native view callback restarted unexpectedly. Relaunch the editing session.")
                if frame_count != previous_frame:
                    last_fresh = now
                    if first_frame is None:
                        first_frame = frame_count
                paced = self._player_capture_pacing_active(now)
                if paced:
                    last_fresh = now
                if now - last_fresh > (15 if getattr(self, "_export_timing", None) is not None else 3):
                    raise RuntimeError("The native camera stopped receiving rendered views. Restore the game window and export diagnostics.")
                if now >= next_identity and not paced:
                    try:
                        observed_demo = self._require_demo(require_tick=not frozen)
                    except ConsoleTimeout:
                        # A busy game (a 4K encode, a shader hitch) can miss one
                        # three-second console deadline while still rendering.
                        # Keep the previous identity result and try again on the
                        # next window; a real hang still fails the frame and
                        # replay-time guards above.
                        # Backpressure can begin after the pre-query check.
                        # Re-read owned, fresh progress after the blocked query;
                        # only unpaced misses consume the identity failure budget.
                        # A fixed-step take whose native recorder is still
                        # recording is waiting on its own writer (a slow disk
                        # or encoder); the 15 s rendered-view guard above stays
                        # the hang limit for that case.
                        if (not self._player_capture_pacing_active(time.perf_counter())
                                and not self._fixed_step_writer_backpressure()):
                            identity_misses += 1
                            if identity_misses > 1:
                                raise
                        observed_demo = None
                    else:
                        identity_misses = 0
                    if (observed_demo is not None
                            and paused_clock is not None and status.get("paused") is True
                            and int(observed_demo["tick"]) != paused_clock[1]):
                        raise RuntimeError("The replay jumped during the native shot. Camera playback stopped.")
                    next_identity = time.perf_counter() + .5
                if curve is not None and status.get("state") == "playing":
                    gain = (self._playback_details or {}).get("speed", curve_gain)
                    if (isinstance(gain, (int, float)) and math.isfinite(gain)
                            and .05 <= gain <= 4 and gain != curve_gain):
                        curve_gain = float(gain)
                        curve = speed_curve.compile_map(project.speed_keys, project.duration,
                                                        curve_gain)
                        curve_sent = None
                    curve_sent = self._drive_curve_timescale(curve, phase, curve_sent)
                eval_t = min(project.duration, max(0, phase))
                cvars_fn = getattr(project, "evaluate_cvars", None)
                evaluated_cvars = (evaluator.evaluate_cvars(eval_t) if evaluator is not None
                                   else (cvars_fn(eval_t) if callable(cvars_fn) else project.evaluate(eval_t)["cvars"]))
                if status.get("effect_count", 0) != expected_effects:
                    raise RuntimeError("Native effect count does not match the shot. Rebuild the complete Windows package.")
                if expected_effects and (status.get("effect_error", 0) or
                        abs(float(status.get("effect_phase", -1)) - phase) > 1e-9):
                    raise RuntimeError("Native effects did not acknowledge the camera phase. Playback stopped.")
                owned_pause = None
                if (not frozen and status.get("paused") is True
                        and self._native_pause_intent is not None):
                    owned_pause = self._owned_native_pause_clock()
                    if self._stop_event.is_set():
                        break
                    if owned_pause is not None:
                        paused_clock = (tick, owned_pause["tick"])
                        tick = paused_clock[1]
                        if self._playback_details is not None:
                            checks = self._playback_details.setdefault("pause_clock_checks", [])
                            checks.append(dict(source="owned_pause", previous_tick=previous_tick,
                                native_tick=int(status["tick"]), replay_tick=tick,
                                before_replay_tick=owned_pause["before_tick"], phase=phase,
                                before_frame=owned_pause["frame_count"],
                                confirmed_frame=owned_pause["confirmed_frame"],
                                previous_phase=previous_phase, allowed_ticks=owned_pause["allowed_ticks"],
                                post_pause_ticks=list(owned_pause["post_pause_ticks"]),
                                post_pause_frames=list(owned_pause["post_pause_frames"]), accepted=True))
                            del checks[:-8]
                if previous_tick is not None:
                    live_speed = speed
                    details = self._playback_details
                    if details:
                        candidate = details.get("speed", speed)
                        if (isinstance(candidate, (int, float)) and math.isfinite(candidate)
                                and .05 <= candidate <= 4):
                            live_speed = float(candidate)
                    if curve is not None:
                        live_speed = max(live_speed, curve.max_speed)
                    allowed = max(128, project.tick_rate * 2,
                                  max(0, now - previous_poll) * project.tick_rate * live_speed * 2 + 4)
                    if status.get("paused") is not True:
                        paused_clock = None
                    elif owned_pause is not None:
                        pass
                    elif not frozen and previous_paused is False:
                        replay_tick = int(self._require_demo()["tick"])
                        continuous_pause = previous_tick <= replay_tick <= previous_tick + allowed
                        check = dict(previous_tick=previous_tick, native_tick=tick,
                                     replay_tick=replay_tick, phase=phase,
                                     previous_phase=previous_phase, allowed_ticks=allowed,
                                     accepted=continuous_pause)
                        if self._playback_details is not None:
                            checks = self._playback_details.setdefault("pause_clock_checks", [])
                            checks.append(check)
                            del checks[:-8]
                        if not continuous_pause:
                            raise RuntimeError("The replay jumped during the native shot. Camera playback stopped.")
                        paused_clock = (tick, replay_tick)
                        tick = replay_tick
                    elif paused_clock is not None:
                        if tick != paused_clock[0]:
                            replay_tick = int(self._require_demo()["tick"])
                            if replay_tick != paused_clock[1]:
                                raise RuntimeError("The replay jumped during the native shot. Camera playback stopped.")
                            paused_clock = (tick, replay_tick)
                        tick = paused_clock[1]
                    if owned_pause is None and (tick < previous_tick or tick - previous_tick > allowed):
                        raise RuntimeError("The replay jumped during the native shot. Camera playback stopped.")
                    if frozen and tick != previous_tick:
                        raise RuntimeError("The scene resumed during native Frozen preview. Camera playback stopped.")
                pose = self._native_pose(status)
                pose.update(time=phase, cvars=dict(evaluated_cvars))
                self._applied_pose = pose
                updates += 1
                elapsed = max(0, time.perf_counter() - began)
                with self._state_lock:
                    self._state.update(time=phase, tick=tick)
                    self._playback_samples.append(dict(status, time=phase, monitor_tick=tick,
                                                       camera_backend="native"))
                    self._playback_metrics = {"camera_backend": "native", "updates": updates,
                        "monitor_updates_per_second": rate, "elapsed_seconds": elapsed,
                        "rendered_view_updates": frame_count - first_frame,
                        "rendered_views_per_second": (frame_count - first_frame) / elapsed if elapsed else 0,
                        "effect_frames": status.get("effect_frames", 0),
                        "effect_phase": status.get("effect_phase"),
                        "native_frame_interval_ms": status.get("frame_interval_ms"),
                        "native_max_frame_interval_ms": status.get("max_frame_interval_ms")}
                if status.get("state") == "completed":
                    if abs(phase - project.duration) > 1e-5:
                        raise RuntimeError("Native completion did not reach the authored endpoint.")
                    finished = True
                    break
                previous_frame, previous_tick, previous_phase, previous_poll = frame_count, tick, phase, now
                previous_paused = bool(status.get("paused"))
                waiter.wait(max(0, 1 / rate - (time.perf_counter() - now)), self._stop_event)
        except Exception as exc:
            LOG.exception("Native camera playback stopped")
            failure = str(exc)
            if self._playback_details is not None:
                self._playback_details["error"] = failure
        finally:
            waiter.close()
            if curve_sent is not None:
                try:
                    self._request("demo_timescale " + numeric(self._chosen_replay_speed()))
                except Exception:  # noqa: BLE001 - the finish path still restores
                    LOG.debug("Speed curve timescale restore failed", exc_info=True)
            details = self._playback_details or {}
            if details.get("pov_preview_only"):
                try:
                    self.finish_pov_recording()
                except Exception as pov_exc:  # noqa: BLE001 - report restore warning cleanly
                    restoration = str(pov_exc)
                else:
                    restoration = None
                if self._demo_speed_changed:
                    try:
                        chosen = self._chosen_replay_speed()
                        if self._fast_active():
                            self._fast.rate = float(chosen)
                        self._request("demo_timescale " + numeric(chosen), allow_error=True)
                        self._demo_speed_changed = False
                    except Exception:  # noqa: BLE001 - finish path already ran
                        LOG.debug("POV preview speed restore skipped", exc_info=True)
                if failure or restoration:
                    self._message(" ".join(part for part in (failure, restoration) if part),
                                  playing=False, playback_error=failure or restoration)
                elif finished:
                    self._message("POV preview finished. Back in the Dolly UI.",
                                  playing=False, shot_finished=True)
                return
            return_to_panel = ((finished or failure is not None)
                               and self._playback_return_to_panel(details))
            return_to_flight = (finished and bool(details.get("resume_free_camera"))
                                and not frozen and not self._recorder_active())
            restoration = self._finish_native_playback(return_to_flight=return_to_flight,
                                                       return_to_panel=return_to_panel)
            if failure or restoration:
                self._message(" ".join(part for part in (failure, restoration) if part),
                              playing=False, playback_error=failure or restoration)
            elif finished and return_to_panel:
                self._message("Native shot finished. Back in the Dolly UI.",
                              playing=False, shot_finished=True,
                              paused_flight=bool(return_to_flight and self._native_manual))
            elif finished and return_to_flight and self._native_manual:
                self._message("Cinematic finished. Free camera controls are ready; pause/resume stays available.",
                              playing=False, paused_flight=True)
            elif finished and getattr(self, "_player_capture_pending", False):
                self._message("Native shot finished. Finishing Players capture before restoring replay settings.",
                              playing=False, shot_finished=True)
            elif finished:
                self._message("Native shot finished. POV segment paused; finishing recording." if getattr(self, "_pov_active", False)
                              else ("Native shot finished. Replay paused and final camera held. Play shot restarts; Stop / restore returns the game view and HUD." if self._native_active
                                    else "Native shot finished. Replay paused at the final camera. Stop / restore returns the game view and HUD."),
                              playing=False, shot_finished=True)

    def _drive_curve_timescale(self, curve, phase, sent):
        timing = getattr(self, "_export_timing", None)
        if timing is not None and not timing.get("suspended"):
            return sent
        target = round(curve.speed_at(phase), 4)
        if sent is None or abs(target - sent) > 0.01 * sent:
            self._request("demo_timescale " + numeric(target))
            self._demo_speed_changed = True
            return target
        return sent

    def _try_restore_replay_hud(self):
        try:
            self._restore_replay_hud()
            return None
        except Exception as exc:
            LOG.warning("Replay HUD restoration remains pending: %s", exc)
            return "Replay HUD settings could not be restored; use Stop / restore to retry. " + str(exc)

    def _finish_playback(self):
        try:
            if not self._stage_map:
                self._require_demo(require_tick=False)
                self._request("demo_pause")
        except Exception as exc:
            LOG.info("Could not pause replay during playback cleanup: %s", exc)
        hud_error = self._try_restore_replay_hud()
        restoration_error = " ".join(part for part in (hud_error, self._restore_playback_settings()) if part) or None
        with self._state_lock:
            self._state["playing"] = False
            self._state["paused_flight"] = False
        self._release_play_loop_hold()
        return restoration_error

    def _run(self, project, start, speed, rate, frozen, smoothing="off"):
        began = time.perf_counter()
        next_frame = began
        idle_since = began
        finished = False
        failure = None
        updates = 0
        total_round_trip = 0.0
        max_round_trip = 0.0
        max_interval = 0.0
        previous_update = None
        last_observed_at = began
        endpoint_started_at = None
        endpoint_settle_limit = 2.0
        waiter = FrameWait()
        limit = float(project.duration)
        end_time = (self._playback_details or {}).get("end_time")
        if end_time is not None:
            limit = min(limit, float(end_time))
        try:
            evaluator = (project.compile_evaluator()
                         if callable(getattr(project, "compile_evaluator", None)) else None)
            window = smoothing_window(smoothing)
            phase = PhaseSmoother(window, began, start) if window else None
            if self._playback_details is not None:
                self._playback_details["smoothing"] = {
                    "mode": smoothing, "window_seconds": window,
                    "nominal_delay_seconds": window / 2,
                    "kind": "shared_phase_finite_window"}
            info = self._require_demo(require_tick=not frozen)
            tick = int(info["tick"]) if info.get("tick") is not None else None
            frozen_tick = tick
            prepared = self._playback_details or {}
            initial_tick = prepared.get("initial_tick")
            if frozen and initial_tick is not None:
                frozen_tick = initial_tick
            if not frozen and initial_tick is not None:
                elapsed = max(0.0, time.perf_counter() - prepared.get("camera_prepared_at", began))
                allowed = max(128.0, project.tick_rate * 2, elapsed * project.tick_rate * speed * 2 + 4)
                if tick - initial_tick > allowed:
                    raise RuntimeError("The replay jumped forward before camera playback started. Use Play shot to restart.")
            clock = ReplayClock(project.tick_rate, speed) if not frozen else None
            if clock:
                endpoint_settle_limit = max(.25, 2 / max(1.0, project.tick_rate * speed)) + window
                clock.observe(tick, time.perf_counter())
            elif phase:
                endpoint_settle_limit = .25 + window
            while not self._stop_event.is_set():
                self._require_connection()
                now = time.perf_counter()
                if frozen:
                    if frozen_tick is not None and tick is not None and tick != frozen_tick:
                        raise RuntimeError("The scene resumed during Frozen preview. Camera playback stopped.")
                    raw_time = start + (now - began) * speed
                    source_at_end = raw_time >= limit
                else:
                    acknowledged_time = (tick - project.start_tick) / project.tick_rate
                    if acknowledged_time < 0:
                        raise RuntimeError("Replay moved before this path's start tick. Use Play shot to restart.")
                    raw_time = (clock.position(now) - project.start_tick) / project.tick_rate
                    source_at_end = acknowledged_time >= limit
                    if now - idle_since > 1.0:
                        if self.status().get("message") != "Replay is paused or waiting; the path is holding its camera.":
                            self._message("Replay is paused or waiting; the path is holding its camera.", playing=True)
                bounded_time = min(limit, max(0.0, raw_time))
                shot_time = phase.update(now, bounded_time) if phase else raw_time
                reached_end = source_at_end and shot_time >= limit
                if source_at_end and endpoint_started_at is None and (not frozen or phase):
                    endpoint_started_at = now
                    if self._playback_details is not None:
                        self._playback_details["endpoint_settle"] = {
                            "started_at": now, "budget_seconds": endpoint_settle_limit,
                            "initial_lag_ticks": max(0.0, (limit - shot_time) * project.tick_rate),
                            "elapsed_seconds": 0.0, "verified": False}
                if endpoint_started_at is not None:
                    settling = max(0.0, now - endpoint_started_at)
                    if self._playback_details is not None:
                        self._playback_details["endpoint_settle"].update(
                            elapsed_seconds=settling, clock_ready=raw_time >= limit,
                            filter_ready=shot_time >= limit)
                    if not reached_end and settling >= endpoint_settle_limit:
                        raise RuntimeError("The camera clock did not settle at the shot endpoint. Playback stopped without jumping to the final view. Use Play shot to restart; export diagnostics if it persists.")
                # Keep the same fractional camera clock through the final pan.
                # An integer end-tick acknowledgement must not snap a lagging
                # camera ahead. Once both have arrived, send the exact last key.
                if reached_end:
                    shot_time = limit
                eval_t = min(limit, shot_time)
                frame = dict(evaluator.evaluate(eval_t) if evaluator is not None
                             else project.evaluate(eval_t), time=shot_time)
                command = self._position_commands(frame)
                if frozen and tick is None:
                    command += "; demo_pause"
                sent_at = time.perf_counter()
                sampled = sent_at >= self._next_camera_readback
                if sampled:
                    command += "; spec_pos"
                command += "; demo_goto"
                output = self._request(command)
                received_at = time.perf_counter()
                next_info = self._resolve_demo(output, require_tick=not frozen)
                next_tick = int(next_info["tick"]) if next_info.get("tick") is not None else None
                if not frozen:
                    expected = max(0.0, received_at - last_observed_at) * project.tick_rate * speed
                    allowed_jump = max(128.0, project.tick_rate * 2, expected * 2 + 4)
                    if next_tick - tick > allowed_jump:
                        raise RuntimeError("The replay jumped forward during the shot. Camera playback stopped before following that seek. Use Play shot to restart.")
                last_observed_at = received_at
                if sampled:
                    self._next_camera_readback = received_at + CAMERA_READBACK_INTERVAL
                self._observe_motion_frame(frame, output, sent_at, received_at, next_tick, sampled=sampled)
                with self._state_lock:
                    self._playback_samples[-1].update(
                        raw_time=bounded_time, smoothing_mode=smoothing,
                        smoothing_delay_shot_seconds=max(0.0, bounded_time - shot_time),
                        smoothing_delay_ms=1000 * max(0.0, bounded_time - shot_time) / speed)
                if clock:
                    clock.observe(next_tick, received_at)
                    with self._state_lock:
                        self._playback_samples[-1].update(
                            clock_estimate_tick=raw_time * project.tick_rate + project.start_tick,
                            camera_estimate_tick=shot_time * project.tick_rate + project.start_tick,
                            clock_lag_ticks=clock.lag_ticks,
                            clock_phase_error_ticks=clock.phase_error_ticks)
                self._applied_pose = frame
                updates += 1
                round_trip = received_at - sent_at
                total_round_trip += round_trip
                max_round_trip = max(max_round_trip, round_trip)
                if previous_update is not None:
                    max_interval = max(max_interval, received_at - previous_update)
                previous_update = received_at
                elapsed = max(0.0, received_at - began)
                with self._state_lock:
                    self._state["time"] = max(0.0, min(limit, shot_time))
                    self._playback_metrics = {
                        "updates": updates, "requested_updates_per_second": rate,
                        "elapsed_seconds": elapsed,
                        "achieved_updates_per_second": updates / elapsed if elapsed else 0,
                        "mean_round_trip_ms": total_round_trip * 1000 / updates,
                        "max_round_trip_ms": max_round_trip * 1000,
                        "max_update_interval_ms": max_interval * 1000}
                if reached_end:
                    if (not frozen or phase) and self._playback_details is not None:
                        self._playback_details["endpoint_settle"].update(
                            verified=True, camera_completed_at=received_at)
                    finished = True
                    break
                if next_tick != tick:
                    idle_since = received_at
                    if not frozen and self.status().get("message") == "Replay is paused or waiting; the path is holding its camera.":
                        self._message("Playing shot with the replay.", playing=True)
                tick = next_tick
                next_frame += 1 / rate
                now = time.perf_counter()
                if next_frame < now:
                    next_frame = now
                waiter.wait(max(0, next_frame - now), self._stop_event)
        except Exception as exc:
            LOG.exception("Camera playback stopped")
            failure = str(exc)
        finally:
            with self._state_lock:
                self._playback_metrics.update(frame_wait_backend=waiter.backend,
                                               frame_wait_error=waiter.error)
            waiter.close()
            restoration_error = self._finish_playback()
            if failure or restoration_error:
                self._message(" ".join(part for part in (failure, restoration_error) if part),
                              playing=False, playback_error=failure or restoration_error)
            elif finished:
                self._message("Shot finished. Replay paused and playback settings restored; Stop restores lens/cvar values.", playing=False)

    def _halt(self, *, native_action="handoff", preserve_follow=False, _preserve_participant=False):
        if not preserve_follow:
            self.stop_game_follow(_preserve_participant=_preserve_participant)
        self._stop_event.set()
        with self._state_lock:
            self._native_pause_intent = None
        worker = self._thread
        if worker and worker is not threading.current_thread():
            worker.join(timeout=10)
            if worker.is_alive():
                raise RuntimeError("Playback is still waiting for the game console. Wait a moment before retrying.")
        self._thread = None
        hud_error = self._try_restore_replay_hud()
        if native_action == "release":
            self._release_native_camera()
        elif self._native_active and (self._native_manual or native_action == "native_hold"):
            bridge = self._native_bridge()
            if bridge is None:
                raise RuntimeError("The native camera bridge is unavailable; camera ownership could not be changed.")
            if self._alive():
                status = bridge.status()
                if status.get("state") in ("stopped", "probe", "fault"):
                    bridge.release()
                    self._native_active = self._native_manual = False
                    self._invalidate_paused_camera()
                    with self._state_lock:
                        self._state["playing"] = False
                        self._state["paused_flight"] = False
                    return hud_error
                bridge.hold()
                status = bridge.status()
                self._native_last_status = status
                self._require_native_demo(status)
                frame = self._native_pose(status)
                frame.update(time=float(status.get("phase", 0)), cvars={})
                self._set_paused_pose(frame, int(status["tick"]))
            else:
                self._native_active = self._native_manual = False
        else:
            self._handoff_native_camera(allow_hold=native_action == "hold")
        with self._state_lock:
            self._state["playing"] = False
            self._state["paused_flight"] = False
        return hud_error

    def pause(self):
        hud_error = self._halt(native_action="hold")
        restoration_error = " ".join(part for part in (hud_error, self._restore_playback_settings()) if part) or None
        if console_connected(self._console) and self._alive():
            self._require_demo(require_tick=False)
            self._request("demo_pause")
        self._message(restoration_error or "Paused. The current camera and lens values are held.", playing=False)

    def _chosen_replay_speed(self):
        speed = getattr(self, "_chosen_speed", 1.0)
        if isinstance(speed, bool) or not isinstance(speed, (int, float)) or not math.isfinite(speed)                 or not .05 <= speed <= 4:
            return 1.0
        return float(speed)

    def stop(self, *, preserve_layers=False, preserve_speed=False, reset_speed=False,
             _native_action="release", _keep_game_ui=False):
        self._end_fast_export()
        resume_movers = getattr(self, "_stage_pause_map_movers", None)
        if callable(resume_movers) and getattr(self, "_stage_movers_paused", False):
            resume_movers(False)
        hud_error = self._halt(native_action=_native_action)
        if not preserve_layers:
            self._recording_warmup = None
        bridge = self._native_bridge()
        if bridge is not None and callable(getattr(bridge, "editor_status", None)) and self._alive():
            try:
                editor = bridge.editor_status()
                if editor.get("enabled"):
                    owner = ("console" if editor.get("console_open") else
                             "game_ui" if self._stage_map and self._game_ui_visible else
                             "panel" if self._probe_result else "disabled")
                    bridge.configure_editor(owner=owner)
            except (RuntimeError, ValueError, OSError):
                LOG.exception("Could not open the editor panel after Stop")
        self._invalidate_paused_camera()
        restoration_error = self._restore_playback_settings()
        ui_error = None if _keep_game_ui else self._restore_game_ui_settings()
        look_error = self._restore_look_values() if self._look_restore else None
        restoration_error = " ".join(part for part in (hud_error, restoration_error, ui_error, look_error) if part) or None
        restore_speed = not self._stage_map and not preserve_speed and (
            self._demo_speed_changed or (reset_speed and getattr(self, "_speed_owned", False)))
        speed_target = 1.0 if reset_speed else self._chosen_replay_speed()
        if (self._restore or restore_speed) and console_connected(self._console) and self._alive():
            try:
                self._require_demo(require_tick=False)
                commands = []
                for name, value in sorted(self._restore.items()):
                    validate_cvar_name(name)
                    commands.append(name + " " + format_cvar_value(validate_cvar_value(name, value)))
                if restore_speed:
                    commands.append("demo_timescale " + numeric(speed_target))
                self._request("; ".join(commands))
                self._restore.clear()
                if restore_speed:
                    self._demo_speed_changed = False
                    self._speed_owned = speed_target != 1.0
            except Exception as exc:
                restoration_error = " ".join(part for part in (
                    restoration_error, "Could not restore all cvars: " + str(exc)) if part)
        with self._state_lock:
            self._state["playing"] = False
        if not preserve_layers and console_connected(self._console) and self._alive():
            try:
                self.end_matte_layer()
            except (RuntimeError, ValueError, OSError) as exc:
                LOG.warning("Could not restore matte settings: %s", exc)
                restoration_error = ((restoration_error or "")
                                     + " Matte settings could not be restored; use Stop / restore to retry. "
                                     + str(exc))
            try:
                self.reset_layer_modes()
            except (RuntimeError, ValueError, OSError) as exc:
                LOG.warning("Could not restore scene classes: %s", exc)
                restoration_error = ((restoration_error or "")
                                     + " Scene classes could not be restored; use Stop / restore to retry. "
                                     + str(exc))
            aov_session = getattr(self, "_aov_pass_session", None)
            if aov_session is not None:
                try:
                    aov_session.restore_all(release_render_scale=True)
                except (RuntimeError, ValueError, OSError) as exc:
                    LOG.warning("Could not restore AOV pass settings: %s", exc)
                    restoration_error = ((restoration_error or "")
                                         + " AOV pass settings could not be restored; use Stop / restore to retry. "
                                         + str(exc))
        if restoration_error:
            self._message(restoration_error, playing=False)

    def disconnect(self):
        """Tear the session down; never let a closed game block the disconnect."""
        self._participant_follow = None
        self._recording_replay = None
        self._recording_warmup = None
        self._recording_pending = False
        self._release_replay_camera()
        _best_effort(self.close_demo_workspace, "Replay workspace could not be closed")
        self._close_fast_replay()
        close_media = getattr(self._native_bridge(), "_close_media", None)
        if callable(close_media):
            _best_effort(close_media, "Could not close native media during disconnect")
        if _console_live(self):
            for attr, (_err, label, _ra, _rv) in _LOOK_JOURNALS.items():
                if getattr(self, attr):
                    _best_effort(lambda a=attr: self._restore_look_journal(a),
                                 f"Could not restore {label} during disconnect")
            _best_effort(lambda: self._debug_view.reset_best_effort(send=_console_sender(self)),
                         "Could not reset debug view during disconnect")
        elif not self._alive():
            self._debug_view.reset_local()
            self._aov_pass_session = None
        try:
            self.stop(reset_speed=True)
        except Exception as exc:  # noqa: BLE001 - a closed game must not block disconnect
            LOG.warning("Stop/restore during disconnect remains pending: %s", exc)
        export_errors = []
        for fn, msg in (
            (self.clear_export_timing, "Export timing restoration remains pending: %s"),
            (self.clear_export_resolution, "Export render scale restoration remains pending: %s"),
        ):
            try:
                fn()
            except Exception as exc:  # noqa: BLE001 - the console must still close
                LOG.warning(msg, exc)
                export_errors.append(str(exc))
        dof_error = " ".join(part for part in (
            *export_errors, self._restore_dof_shader_settings(), self._restore_stage_settings(),
        ) if part)
        if self._console:
            self._console.close()
        self._console = None
        self._invalidate_probe()
        self._reset_camera_position()
        self._message("Disconnected." if not dof_error else "Disconnected. " + dof_error,
                      connected=False, playing=False)

    def recover_dead_session(self):
        with self._op_lock:
            session = self._session
            if (session is None or session.process.poll() is None
                    or getattr(self, '_recovered_session', None) is session):
                return False
            self._stop_event.set()
            if self._console is not None:
                try:
                    self._console.close()
                except Exception:
                    LOG.warning('Could not close the crashed session console',exc_info=True)
                self._console = None
            worker = self._thread
            if worker is not None and worker is not threading.current_thread():
                worker.join(timeout=10)
                if worker.is_alive():
                    raise RuntimeError('The previous camera worker is still stopping. Wait a moment and retry.')
            self._thread = None
            self._release_replay_camera()
            self._close_fast_replay()
            if self._follow_monitor is not None:
                try:
                    self._follow_monitor.close()
                except Exception:
                    LOG.warning('Could not close the crashed session Follow monitor',exc_info=True)
            self._follow_monitor = self._follow_transaction = None
            self._follow_session = self._follow_demo = None
            self._follow_mode_original = self._follow_mode_session = None
            self._follow_active = self._native_active = self._native_manual = False
            self._participant_follow = None
            self._game_ui_visible = self._pov_active = self._pov_ui_pending = False
            self._recording_replay = None
            self._recording_warmup = None
            self._recording_pending = False
            for journal in ('_game_ui_restore','_playback_restore','_replay_hud_restore',
                            '_healthbar_restore','_healthbar_show_restore','_healthbar_show_targets',
                            '_near_opacity_restore','_no_pop_in_restore',
                            '_ae_lock_restore','_exposure_pin_restore','_particles_hidden_restore',
                            '_seasonal_snow_restore','_look_restore',
                            '_dof_shader_restore','_stage_restore','_restore'):
                getattr(self,journal,{}).clear()
            self._exposure_pin_value = 0.0
            self._stage_particles_hidden_at = None
            # The dead game's Stage map is gone with it: a later replay launch
            # must not be treated as a Stage session.
            self._stage_map = None
            self._game_hero_restore = None
            self._replay_hud_session = None
            self._layer_hidden = self._matte_cvar_restore = None
            self._snow_cvar_restore = self._world_shadow_restore = None
            self._overhead_bars_layer_restore = None
            self._world_shadow_cheats_owned = False
            self._layer_modes_clean_session = None
            self._export_timing = self._export_resolution = None
            self._healthbars_hidden = self._glow_disabled = False
            self._debug_view.reset_local()
            self._aov_pass_session = None
            self._invalidate_probe()
            self._invalidate_paused_camera()
            self._reset_camera_position()
            try:
                session.close()
            except Exception:
                LOG.warning('Dead-session file cleanup remains pending',exc_info=True)
            self._recovered_session = session
            self._message('Deadlock closed. Your shot is still open; launch another replay to continue.',
                          connected=False,playing=False,paused_flight=False,startup_stage='game_closed')
            return True

    def _crash_dumps(self, limit: int = 3, game_path=None) -> list:
        """Newest Deadlock breakpad minidumps, newest first. Never raises.

        Breakpad writes the dump beside the game executable (its ``.\\`` is the
        executable folder, not the launcher's working directory), so the
        executable folder is searched as well as the game folder used by
        older/side-by-side launches. ``game_path`` is the saved game location:
        after a crash people reopen Dolly and export before launching again,
        when there is no launch attempt to take the folder from.
        """
        roots = []
        game_paths = []
        for value in ((self._launch_attempt or {}).get("game_path"), game_path):
            value = str(value or "").strip()
            if value and value not in game_paths:
                game_paths.append(value)
        for value in game_paths:
            base = Path(value)
            try:
                paths = launcher.validate_game(base)
            except (launcher.LaunchError, OSError):
                roots.append(base if base.name.lower() == "game" else base / "game")
                if base.suffix.casefold() == ".exe":
                    roots.append(base.parent)
                elif base.name.casefold() == "win64" and base.parent.name.casefold() == "bin":
                    roots.append(base)
                else:
                    roots.append(roots[-1] / "bin" / "win64")
            else:
                roots.append(paths.game_dir)
                roots.append(paths.executable.parent)
        roots.append(ROOT)
        if self._session:
            roots.append(self._session.session_dir)
        found = {}
        for root in roots:
            try:
                for path in root.glob("deadlock_*.mdmp"):
                    try:
                        info = path.stat()
                    except OSError:
                        continue
                    if stat.S_ISREG(info.st_mode):
                        found[path.resolve()] = (info.st_mtime, path)
            except OSError:
                continue
        newest = sorted(found.values(), key=lambda item: item[0], reverse=True)[:limit]
        return [path for _mtime, path in newest]

    def export_diagnostics(self, destination, game_path=None, *,
                           max_bytes: int | None = CRASH_ZIP_BUDGET_BYTES):
        from .player_layer import DIAGNOSTIC_NAMES, preserve_diagnostics
        if self._session:
            deployment = self.deployment_directory()
            if deployment is not None:
                preserve_diagnostics(deployment, self._session.session_dir)
        from .game_logging import SESSION_LOGS
        session_files = SESSION_LOGS + ("session.json", "launch.log", "game_stdout.log",
                         "native_diagnostics.json", "graphics-session.json", "graphics-runtime.json",
                         "editing-session.json") + DIAGNOSTIC_NAMES
        destination = Path(destination)
        report = {"version": __version__, "state": self.status(), "protocol": self._protocol,
                  "motion_clock": motion_clock_info(),
                  "launch_attempt": self._launch_attempt,
                  "startup_evidence": self._startup_evidence,
                  "console_transcript_error": getattr(self._console, "transcript_error", None),
                  "replay_recovery": deepcopy(self._replay_recovery),
                  "game_exit_code": self._session.process.poll() if self._session else None,
                  "lens_control": self.lens_cvar, "standard_aspect": self.standard_aspect,
                  "aspect_capture": dict(self._aspect_capture), "probe": self._probe_result,
                  "probe_failure": self._probe_failure,
                  "recent_console_responses": self._last_output,
                  "pending_cvar_restoration": self._restore,
                  "pending_look_restoration": dict(self._look_restore),
                  "healthbar_originals": dict(self._healthbar_restore),
                  "healthbar_show_originals": dict(self._healthbar_show_restore),
                  "floating_healthbars_hidden": self._healthbars_hidden,
                  "scene_appearance_flags": _scene_appearance_flags(self),
                  "pending_particles_restoration": dict(self._particles_hidden_restore),
                  "exposure_pin": float(self._exposure_pin_value) if self._exposure_pin_restore else 0.0,
                  "debug_view": self._debug_view.current,
                  "pending_playback_restoration": dict(self._playback_restore),
                  "pending_dof_shader_restoration": dict(self._dof_shader_restore),
                  "pending_game_ui_restoration": dict(self._game_ui_restore),
                  "pending_matte_restoration": dict(getattr(self, "_matte_cvar_restore", None) or {}),
                  "pending_snow_restoration": dict(getattr(self, "_snow_cvar_restore", None) or {}),
                  "pending_world_shadow_restoration": dict(getattr(self, "_world_shadow_restore", None) or {}),
                  "pending_layer_restoration": sorted(self._layer_hidden or ()),
                  "last_playback": self._playback_details,
                  "native_camera": deepcopy(self._native_last_status),
                  "native_handoff": deepcopy(self._native_handoff_details),
                  "follow_selection": deepcopy(getattr(self, '_follow_selection_evidence', None)),
                  "freecam_player": deepcopy(getattr(self, '_freecam_player_evidence', None)),
                  "playback_metrics": dict(self._playback_metrics),
                  "playback_frame_samples": list(self._playback_samples),
                  "paused_camera_samples": list(self._paused_samples),
                  "last_seek": deepcopy(self._last_seek_details),
                  "camera_position_offset": dict(self._camera_offset),
                  "camera_calibration": self._camera_calibration,
                  "paused_camera": deepcopy(self._paused_details),
                  "local_demo_name": self._demo.name if self._demo else None,
                  "replay_header": dict(self._replay_header),
                  "game_build": self._game_build,
                  "replay_tick_rate": self.replay_tick_rate(),
                  "runtime_verified_in_Deadlock": False}
        bridge = self._native_bridge()
        if bridge is not None and callable(getattr(bridge, "diagnostics", None)):
            report["native_editor_runtime"] = bridge.diagnostics()
        history = None
        if self._console and hasattr(self._console, "recent_output"):
            try:
                history = self._console.recent_output()
            except Exception as exc:
                report["console_history_error"] = str(exc)
        dumps = []
        sizes = []
        for path in self._crash_dumps(game_path=game_path):
            try:
                size = path.stat().st_size
            except OSError:
                continue
            if size <= 256 * 1024 * 1024:
                dumps.append(path)
                sizes.append(size)
        # Reuse the size read above; a dump removed since then must not fail the export.
        report["crash_dumps"] = [{"name": path.name, "bytes": size} for path, size in zip(dumps, sizes)]
        crash_reports = []
        started = self._session_start_epoch()
        for path in dumps:
            age = {}
            try:
                from .crash_dumps import analyse, known_crash_hint
                modified = path.stat().st_mtime
                age = {"modified_utc": datetime.fromtimestamp(modified, timezone.utc).isoformat(),
                       "after_session_start": modified >= started if started is not None else None}
                analysed = {"name": path.name, **age, **analyse(path)}
                hint = known_crash_hint(analysed)
                if hint:
                    analysed["known_hint"] = hint
                crash_reports.append(analysed)
            except (OSError, OverflowError, ValueError) as exc:
                crash_reports.append({"name": path.name, **age, "error": str(exc)})
        report["crash_analysis"] = crash_reports
        try:
            report["temporary_mount"] = (_mount_listing(self._session.overlay_dir)
                                         if self._session else None)
        except Exception as exc:  # noqa: BLE001 - diagnostics must never fail the export
            report["temporary_mount_error"] = str(exc)
        destination = _write_diagnostics_archive(destination, report, history, session_files,
                                                 self._session, dumps, max_bytes=max_bytes)
        self._message("Diagnostics exported to " + str(destination))
        return destination

    def freeze_replay_moment_to_stage(
        self,
        *,
        destination=None,
        base_root=None,
        save=True,
        project_name=None,
        stage_map=None,
        include_dead=False,
        hold_duration_s=5.0,
        status=None,
        roster=None,
    ):
        from . import replay_to_stage

        if status is None:
            bridge = self._native_bridge()
            if bridge is None:
                raise RuntimeError(
                    "Freeze Moment to Stage requires an active Native replay session."
                )
            status = bridge.status()
            if roster is None:
                try:
                    roster = bridge.editor_roster()
                except Exception:  # noqa: BLE001 - roster may be unavailable before match start
                    roster = None

        demo_path = str(self._demo) if getattr(self, "_demo", None) else ""
        snapshot = replay_to_stage.snapshot_from_bridge_status(
            status,
            roster=roster,
            demo_path=demo_path,
            include_dead=include_dead,
        )
        staged_custom = getattr(getattr(self, "_session", None), "custom_map", None) or {}
        staged_map_name = staged_custom.get("map_name") if isinstance(staged_custom, dict) else None
        allow_custom = bool(
            staged_map_name and (stage_map == staged_map_name or (stage_map is None and snapshot.map_name == staged_map_name))
        )
        project = replay_to_stage.build_stage_project_from_moment(
            snapshot,
            project_name=project_name,
            stage_map=stage_map,
            include_dead=include_dead,
            hold_duration_s=hold_duration_s,
            allow_custom=allow_custom,
        )
        return project, _save_stage_project(project, destination, save, base_root)

    def lift_replay_span_to_stage(
        self,
        *,
        filter_mode="near_camera",
        start_tick=None,
        end_tick=None,
        selected_handle=0,
        sample_hz=15,
        destination=None,
        base_root=None,
        save=True,
        project_name=None,
        stage_map=None,
        timeout_s=22.0,
        camera_source="live_f9",
        replay_keyframes=None,
        include_scene_entities=True,
        include_ragdolls=True,
        include_fx=True,
        max_scene_entities=None,
        scene_radius=None,
        cancel_event=None,
    ):
        import contextlib
        from . import replay_lift, replay_to_stage
        from .native_bridge import NativeBridgeError, NativeStatusBusy

        def _session_alive() -> bool:
            if (hasattr(self, "_session")
                    or type(self)._alive is not Controller._alive
                    or "_alive" in getattr(self, "__dict__", {})):
                return bool(self._alive())
            return True

        def _check_live_or_cancelled() -> None:
            if cancel_event is not None and cancel_event.is_set():
                raise RuntimeError("Replay span lift cancelled.")
            if not _session_alive():
                raise RuntimeError("Deadlock closed while lifting replay span.")

        with (self._op_lock if hasattr(self, "_op_lock") else contextlib.nullcontext()):
            _check_live_or_cancelled()
            bridge = self._native_bridge()
            if bridge is None:
                raise RuntimeError(
                    "Lift Replay Span to Stage requires an active Native replay session."
                )
            if getattr(self, "_stage_map", None) is not None:
                raise RuntimeError(
                    "Lift Replay Span to Stage is available only in Replay sessions."
                )

            status = bridge.status() or {}
            used_fast = callable(getattr(self, "_fast_active", None)) and self._fast_active()
            cur_tick = int(status.get("tick", 0) or 0)
            if used_fast:
                try:
                    fast_cur = self._fast.current()
                    if isinstance(fast_cur, dict) and fast_cur.get("tick") is not None:
                        cur_tick = int(fast_cur["tick"])
                except Exception:
                    LOG.debug("replay lift: failed to read fast replay current tick", exc_info=True)
            tick_rate = float(status.get("tick_rate", 64.0) or 64.0)
            if tick_rate <= 1.0:
                tick_rate = 64.0

            loop_in = loop_out = None
            ws = getattr(self, "_demo_workspace", None)
            if ws is not None:
                loop_in = getattr(ws, "loop_in", None)
                loop_out = getattr(ws, "loop_out", None)

            if start_tick and end_tick and int(end_tick) > int(start_tick):
                s_tick, e_tick = int(start_tick), int(end_tick)
            else:
                s_tick, e_tick, _ = replay_lift.resolve_lift_span(
                    cur_tick,
                    tick_rate,
                    loop_in=loop_in,
                    loop_out=loop_out,
                )
            span_ticks = max(1, e_tick - s_tick)
            span_s = span_ticks / max(1.0, tick_rate)
            effective_timeout_s = max(float(timeout_s), span_s * 3.0 + 14.0)

            fields = None
            try:
                from . import attach_camera
                fields = attach_camera.query_field_offsets(self)
                if fields and hasattr(bridge, "configure_editor_attach"):
                    bridge.configure_editor_attach(dict(fields), None)
            except Exception:  # noqa: BLE001 - may already be configured by the desktop editor
                pass

            _check_live_or_cancelled()
            seek_target = max(0, s_tick - 8)
            native_start_tick = s_tick
            native_end_tick = e_tick
            if used_fast:
                try:
                    self._fast.settle_scrub(paused=True)
                    self._fast.seek(seek_target, wait=True)
                except Exception:
                    LOG.warning("replay lift: fast seek to %s failed", seek_target, exc_info=True)
                post_status = bridge.status() or {}
                engine_tick = int(post_status.get("tick", 0) or 0)
                native_start_tick = max(0, engine_tick)
                native_end_tick = native_start_tick + span_ticks + 8
            else:
                if abs(cur_tick - s_tick) > 32 or cur_tick > s_tick:
                    try:
                        self._request(f"demo_gototick {seek_target}", timeout=5.0, allow_error=True)
                    except Exception:
                        LOG.warning("replay lift: demo_gototick %s failed", seek_target, exc_info=True)

            # Query 1:1 stock .vpcf particles (145) + bullet tracers (450) from Fast Replay
            # using logical demo ticks (not synthetic stream ticks).
            fx_span = None
            if used_fast and include_fx and callable(getattr(self._fast, "lift_fx_span", None)):
                try:
                    fx_span = self._fast.lift_fx_span(s_tick, e_tick)
                except Exception:  # noqa: BLE001 - non-fatal; bones/NPCs still lift
                    LOG.warning("replay lift: lift_fx_span(%s, %s) failed", s_tick, e_tick, exc_info=True)
                    fx_span = None

            _check_live_or_cancelled()
            target_pid = int(getattr(bridge, "game_pid", 0) or status.get("game_pid", 0) or 0)
            if not target_pid and hasattr(self, "_session") and callable(getattr(self, "game_pid", None)):
                try:
                    target_pid = int(self.game_pid() or 0)
                except Exception:
                    target_pid = 0

            req_id, req_path, out_file = replay_lift.write_lift_request(
                start_tick=native_start_tick,
                end_tick=native_end_tick,
                sample_hz=sample_hz,
                filter_mode=filter_mode,
                selected_handle=selected_handle,
                offsets=fields,
                include_scene_entities=bool(include_scene_entities),
                include_ragdolls=bool(include_ragdolls),
                max_scene_entities=max_scene_entities,
                scene_radius=scene_radius,
                target_pid=target_pid or None,
            )

            if used_fast:
                self._fast.play(rate=1.0)
            else:
                self._request("demo_resume", timeout=2.0, allow_error=True)

            deadline = time.monotonic() + max(5.0, effective_timeout_s)
            try:
                while time.monotonic() < deadline:
                    _check_live_or_cancelled()
                    touch_hb = getattr(bridge, "touch_heartbeat", None)
                    if callable(touch_hb):
                        try:
                            touch_hb()
                        except NativeBridgeError as exc:
                            raise RuntimeError(
                                f"Native bridge disconnected while lifting replay span: {exc}"
                            ) from exc
                        except Exception:
                            pass
                    status_fn = getattr(bridge, "status", None)
                    if callable(status_fn):
                        try:
                            live_status = status_fn() or {}
                        except NativeStatusBusy:
                            live_status = None
                        except NativeBridgeError as exc:
                            raise RuntimeError(
                                f"Native bridge became unavailable while lifting replay span: {exc}"
                            ) from exc
                        except Exception:
                            live_status = None
                        if isinstance(live_status, dict) and live_status.get("state") in ("fault", "unsupported"):
                            raise RuntimeError(
                                "Native bridge faulted while lifting replay span: "
                                + str(live_status.get("message") or live_status.get("state"))
                            )
                    if out_file.exists() and out_file.stat().st_size > 20:
                        break
                    if cancel_event is not None:
                        if cancel_event.wait(0.15):
                            raise RuntimeError("Replay span lift cancelled.")
                    else:
                        time.sleep(0.15)
            finally:
                try:
                    if req_path.exists():
                        req_path.unlink()
                except OSError:
                    pass
                if _session_alive():
                    if used_fast and self._fast_active():
                        try:
                            self._fast.pause()
                        except Exception:  # noqa: BLE001
                            pass
                    elif not used_fast:
                        try:
                            self._request("demo_pause", timeout=2.0, allow_error=True)
                        except Exception:  # noqa: BLE001
                            pass

            if not out_file.exists():
                raise RuntimeError(
                    f"Replay span lift timed out waiting for native capture (id={req_id})."
                )

            payload = replay_lift.load_lift_file(out_file)
            if payload.get("error"):
                raise RuntimeError(str(payload["error"]))

            staged_custom = getattr(getattr(self, "_session", None), "custom_map", None) or {}
            staged_map_name = staged_custom.get("map_name") if isinstance(staged_custom, dict) else None
            allow_custom = bool(staged_map_name and stage_map == staged_map_name)
            project = replay_lift.build_stage_project_from_lift(
                payload,
                name=project_name or "",
                filter_mode=filter_mode,
                selected_handle=selected_handle,
                stage_map=stage_map,
                camera_source=camera_source,
                replay_keyframes=replay_keyframes,
                include_scene_entities=bool(include_scene_entities),
                include_ragdolls=bool(include_ragdolls),
                include_fx=bool(include_fx),
                fx_span=fx_span,
                allow_custom=allow_custom,
                max_scene_entities=max_scene_entities,
                scene_radius=scene_radius,
            )
            return project, _save_stage_project(project, destination, save, base_root)

    def _reset_world_wire_overlays(self, bridge):
        """Unconditionally reset every overlay/environment/Wave-D1/cut SHM wire block."""
        from . import (
            actor_look_wire,
            cinema,
            dxr_sun_wire,
            editor_dof,
            follow_camera,
            fx_filter,
            killfeed_wire,
            map_edits,
            native_bridge as nb,
            optical_dof,
            phys_shake_wire,
            post_fx,
            pov_smooth_wire,
            proj_follow_wire,
            replay_events,
            weather,
        )

        # Clear cached camera cuts BEFORE configure_scene_sandbox so stale cuts from the
        # previous shot never re-publish into the next world.
        if hasattr(bridge, "_last_camera_cuts"):
            bridge._last_camera_cuts = None
        clear_cuts_fn = getattr(bridge, "clear_camera_cuts", None)
        if callable(clear_cuts_fn):
            _best_effort(clear_cuts_fn)

        sandbox_fn = getattr(bridge, "configure_scene_sandbox", None)
        if callable(sandbox_fn):
            _best_effort(lambda: sandbox_fn([], active=False))

        for fn_name, args in (
            ("configure_stage_fx", ((),)),
            ("configure_stage_constraints", ((),)),
            ("configure_anim_layers", ((),)),
            ("configure_dense_anim", ((),)),
            ("configure_map_edits", (map_edits.MAP_EDITS_DEFAULT,)),
            ("configure_post_fx", (post_fx.POST_FX_DEFAULT,)),
            ("set_post_fx", (post_fx.POST_FX_DEFAULT,)),
            ("configure_optical_dof", (optical_dof.OPTICAL_DOF_DEFAULT,)),
            ("configure_wave2_post_fx", ({},)),
            ("configure_wave2_camera", ({},)),
            ("configure_wave2_shader_curves", ((),)),
            ("configure_wave2_cut_attach", ({},)),
            ("configure_killfeed", (killfeed_wire.KILLFEED_DEFAULT,)),
            ("configure_kill_feed", (killfeed_wire.KILLFEED_DEFAULT,)),
            ("configure_phys_shake", (phys_shake_wire.PHYSICAL_SHAKE_DEFAULT,)),
            ("configure_physical_shake", (phys_shake_wire.PHYSICAL_SHAKE_DEFAULT,)),
            ("configure_pov_smooth", (pov_smooth_wire.POV_SMOOTH_DEFAULT,)),
            ("configure_proj_follow_v2", (proj_follow_wire.PROJ_FOLLOW_V2_DEFAULT,)),
            ("configure_projectile_follow_v2", (proj_follow_wire.PROJ_FOLLOW_V2_DEFAULT,)),
            ("configure_actor_look", (actor_look_wire.ActorLookConfig(),)),
            ("configure_dxr_sun", (dxr_sun_wire.DxrSunConfig(),)),
            ("configure_custom_mesh", ((),)),
            ("configure_camera_cuts", (None,)),
            ("configure_cinema", (cinema.CINEMA_DEFAULT,)),
            ("configure_anim_audio", ({},)),
            ("set_hero_trails", ("", 0.0, 0.0, "")),
        ):
            fn = getattr(bridge, fn_name, None)
            if callable(fn):
                _best_effort(lambda f=fn, a=args: f(*a))

        obj_picker_fn = getattr(bridge, "configure_object_picker", None)
        if callable(obj_picker_fn):
            _best_effort(lambda: obj_picker_fn([], active=False, preview=False, selected=-1))

        weather_fn = getattr(bridge, "set_weather", None)
        if callable(weather_fn):
            _best_effort(lambda: weather_fn(weather.WEATHER_OFF, start_tick=0))
        weather_map_fn = getattr(bridge, "set_weather_map", None)
        if callable(weather_map_fn):
            _best_effort(lambda: weather_map_fn(""))

        particles_fn = getattr(bridge, "set_particles", None)
        confetti_fn = getattr(bridge, "set_confetti", None)
        if callable(particles_fn):
            _best_effort(lambda: particles_fn(
                False,
                nb.CONFETTI_SPAWN_HEIGHT_DEFAULT,
                False,
                nb.PARTICLE_DEFAULT,
                nb.PARTICLE_INTENSITY_DEFAULT,
            ))
        elif callable(confetti_fn):
            _best_effort(lambda: confetti_fn(False))

        fx_filter_fn = getattr(bridge, "configure_fx_filter", None)
        if callable(fx_filter_fn):
            _best_effort(lambda: fx_filter_fn(
                (), fx_filter.FX_FILTER_DEFAULT, available=False, stage=False
            ))

        demo_ws_fn = getattr(bridge, "configure_demo_workspace", None)
        if callable(demo_ws_fn):
            _best_effort(demo_ws_fn)

        debug_view_fn = getattr(bridge, "configure_editor_debug_view", None)
        if callable(debug_view_fn):
            _best_effort(lambda: debug_view_fn(0, available=False, exposure_pin=0.0))

        replay_events_fn = getattr(bridge, "configure_replay_events", None)
        if callable(replay_events_fn):
            _best_effort(lambda: replay_events_fn(replay_events.KillIndex()))

        editor_follow_fn = getattr(bridge, "configure_editor_follow", None)
        if callable(editor_follow_fn):
            _best_effort(lambda: editor_follow_fn(
                follow_camera.FollowSettings(),
                available=False,
                active=False,
                pending=False,
                show_hud=False,
            ))

        editor_dof_fn = getattr(bridge, "configure_editor_dof", None)
        if callable(editor_dof_fn):
            _best_effort(lambda: editor_dof_fn((0.0,) * 11, enabled=False))

        citadel_dof_fn = getattr(bridge, "configure_editor_citadel_dof", None)
        if callable(citadel_dof_fn):
            _best_effort(lambda: citadel_dof_fn(
                editor_dof.CITADEL_SENSOR_DEFAULT,
                editor_dof.CITADEL_FOCUS_DEFAULT,
                available=False,
                enabled=False,
            ))

    def _stop_active_world_for_switch(self, bridge, *, target_is_stage, cancel_event=None):
        """Release camera, tear down active Replay/Stage state, flush journals, and stop world.

        Follows FilmHotSwitch.tla: BridgeRelease -> TeardownActive -> CleanJournals -> StopWorld.
        """
        was_stage = self._stage_map is not None
        release_fn = getattr(bridge, "release", None)
        if callable(release_fn):
            _best_effort(release_fn)
        self._native_active = self._native_manual = False

        # TeardownActive: close Fast Replay stream, release replay camera, and unconditionally
        # reset all overlay/environment/Wave-D1/camera-cut wire blocks across all 4 transitions.
        if callable(getattr(self, "_fast_active", None)) and self._fast_active():
            fast = getattr(self, "_fast", None)
            if fast is not None and callable(getattr(fast, "pause", None)):
                _best_effort(fast.pause)
            _best_effort(self._close_fast_replay)
        if not was_stage:
            rel_cam = getattr(self, "_release_replay_camera", None)
            if callable(rel_cam):
                _best_effort(rel_cam)
        self._reset_world_wire_overlays(bridge)

        # CleanJournals BEFORE switching _stage_map / _demo.
        if was_stage:
            restore_stage = getattr(self, "_restore_stage_settings", None)
            if callable(restore_stage):
                _best_effort(restore_stage)
            self._stage_restore = {}
            self._stage_particles_hidden_at = None
        else:
            if getattr(self, "_game_ui_restore", None) or getattr(self, "_game_hero_restore", None) is not None:
                restore_ui = getattr(self, "_restore_game_ui_settings", None)
                if callable(restore_ui):
                    _best_effort(restore_ui)
            for journal_name in ("_game_ui_restore", "_playback_restore", "_replay_hud_restore", "_restore"):
                journal = getattr(self, journal_name, None)
                if isinstance(journal, dict):
                    journal.clear()
            self._game_hero_restore = None
            self._participant_follow = None

        if cancel_event is not None and cancel_event.is_set():
            raise RuntimeError("Session switch cancelled.")

        # StopWorld: stop active replay/map cleanly and assert sv_cheats when targeting Stage.
        def _send_stop():
            if not was_stage:
                self._request("demo_stop", timeout=4.0, allow_error=True)
            self._request("disconnect", timeout=6.0, allow_error=True)
            if target_is_stage:
                self._request("sv_cheats 1", timeout=4.0, allow_error=True)

        _best_effort(_send_stop)
        if not was_stage:
            stop_started = time.monotonic()
            stop_deadline = stop_started + 15.0
            retried_stop = False
            stopped_cleanly = False
            while time.monotonic() < stop_deadline:
                if cancel_event is not None and cancel_event.is_set():
                    raise RuntimeError("Session switch cancelled.")
                if not self._alive():
                    raise RuntimeError("Deadlock closed while stopping the active replay.")
                try:
                    info_out = self._request("demo_info", timeout=3.0, allow_error=True)
                except Exception:  # noqa: BLE001 - console can pause briefly during disconnect
                    time.sleep(0.25)
                    continue
                if not isinstance(info_out, str):
                    stopped_cleanly = True
                    break
                try:
                    parsed_info = parse_demo_info(info_out)
                except ValueError:
                    parsed_info = {"playing": None}
                if parsed_info.get("playing") is not True:
                    stopped_cleanly = True
                    break
                if not retried_stop and time.monotonic() - stop_started >= 1.5:
                    retried_stop = True
                    try:
                        self._request("disconnect", timeout=4.0, allow_error=True)
                    except Exception:  # noqa: BLE001 - best-effort retry
                        pass
                time.sleep(0.25)
            if not stopped_cleanly:
                raise RuntimeError("Timed out waiting for Deadlock to stop the active replay.")
        else:
            # Brief settle for Stage map disconnect before loading next map or demo.
            deadline = time.monotonic() + 0.35
            while time.monotonic() < deadline:
                if cancel_event is not None and cancel_event.is_set():
                    raise RuntimeError("Session switch cancelled.")
                time.sleep(0.05)

    def _resolve_target_stage_map(self, stage_map):
        from . import stage_mode
        target = stage_map or stage_mode.MIDTOWN_MAP
        staged_custom = getattr(getattr(self, "_session", None), "custom_map", None) or {}
        staged_map_name = staged_custom.get("map_name") if isinstance(staged_custom, dict) else None
        allow_custom = bool(staged_map_name and str(target).strip().lower() == str(staged_map_name).strip().lower())
        try:
            return stage_mode.validate_stage_map(target, allow_custom=allow_custom)
        except ValueError as exc:
            if target and str(target).strip().lower() not in stage_mode.STAGE_MAPS:
                raise ValueError(
                    f"Shot requires custom Stage map '{target}', which is not mounted in this session. "
                    "Relaunch Deadlock with that custom map selected."
                ) from exc
            raise

    def _wait_hideout_ready(self, bridge, cancel_event=None):
        """After disconnecting into Hideout, wait for the console + world to settle."""
        from . import stage_mode
        if self._stage_map != stage_mode.HIDEOUT_MAP:
            return
        deadline = time.monotonic() + 20.0
        while time.monotonic() < deadline:
            if cancel_event is not None and cancel_event.is_set():
                raise RuntimeError("Session switch cancelled.")
            if not self._alive():
                raise RuntimeError("Deadlock closed while returning to Hideout.")
            sandbox = bridge.scene_sandbox_status() if callable(getattr(bridge, "scene_sandbox_status", None)) else {}
            world_ok = not isinstance(sandbox, dict) or ("world_ready" not in sandbox) or bool(sandbox.get("world_ready"))
            if world_ok:
                try:
                    self._request("echo DOLLY_STAGE_READY", timeout=3.0)
                    return
                except Exception:  # noqa: BLE001 - Hideout console can still be reloading
                    pass
            time.sleep(0.15)
        raise RuntimeError("Timed out waiting for Hideout to settle after switching sessions.")

    def transition_replay_to_stage_in_place(self, stage_map="dl_midtown", cancel_event=None):
        """Switch the already-running Deadlock Replay session into Stage mode in-place.

        Supports Fast Replay stream sessions (closes the local stream server cleanly
        first), classic demos, both Midtown/Hideout maps, and Classic map (no snow)
        seasonal ConVars.
        """
        import contextlib

        with (self._op_lock if hasattr(self, "_op_lock") else contextlib.nullcontext()):
            bridge = self._native_bridge()
            if bridge is None or not self._alive():
                raise RuntimeError("Open in Stage requires an active Deadlock session.")
            resolved_map = self._resolve_target_stage_map(stage_map)
            stopped = False
            try:
                self._stop_active_world_for_switch(bridge, target_is_stage=True, cancel_event=cancel_event)
                stopped = True
                self._demo = None
                self._stage_map = resolved_map
                self._wait_hideout_ready(bridge, cancel_event)
                self._enter_stage_map(bridge, cancel_event)
                self._reassert_session_look_cvars(include_heavy=False, best_effort=True)
                self._publish_stage_weather_map(bridge)
                self._native_active = self._native_manual = False
                self._game_ui_visible = True
                bridge.configure_editor(enabled=True, stage=True, owner="panel")
                self.probe()
                if hasattr(self, "_state_lock") and callable(getattr(self, "_message", None)):
                    self._message("Stage ready.", startup_stage="editing_ready")
                return self.status()
            except Exception:
                if stopped:
                    self._demo = None
                    self._stage_map = None
                self._native_active = self._native_manual = False
                release_fn = getattr(bridge, "release", None)
                if callable(release_fn):
                    _best_effort(release_fn)
                raise

    def transition_stage_to_replay_in_place(self, demo_path, cancel_event=None):
        """Switch the already-running Deadlock Stage session into Replay mode in-place."""
        import contextlib

        validated = launcher._validate_demo(demo_path)
        if validated is None:
            raise ValueError(f"Replay file not found or invalid: {demo_path!r}")
        with (self._op_lock if hasattr(self, "_op_lock") else contextlib.nullcontext()):
            bridge = self._native_bridge()
            if bridge is None or not self._alive():
                raise RuntimeError("Switch to Replay requires an active Deadlock session.")
            initial_frame = int((bridge.status() or {}).get("frame_count", 0) or 0)
            stopped = False
            try:
                self._stop_active_world_for_switch(bridge, target_is_stage=False, cancel_event=cancel_event)
                stopped = True
                self._stage_map = None
                self._demo = Path(validated)
                self._native_active = self._native_manual = False
                self._game_ui_visible = True
                bridge.configure_editor(enabled=True, stage=False, owner="panel")
                self._finish_replay_startup(bridge, initial_frame, cancel_event)
                self._reassert_session_look_cvars(include_heavy=False, best_effort=True)
                self.probe()
                return self.status()
            except Exception:
                if stopped:
                    self._demo = None
                    self._stage_map = None
                self._native_active = self._native_manual = False
                release_fn = getattr(bridge, "release", None)
                if callable(release_fn):
                    _best_effort(release_fn)
                raise

    def switch_replay_demo_in_place(self, demo_path, cancel_event=None):
        """Switch to another .dem replay in-place (or fast-path reuse if already loaded)."""
        import contextlib

        validated = launcher._validate_demo(demo_path)
        if validated is None:
            raise ValueError(f"Replay file not found or invalid: {demo_path!r}")
        target = Path(validated)
        with (self._op_lock if hasattr(self, "_op_lock") else contextlib.nullcontext()):
            bridge = self._native_bridge()
            if bridge is None or not self._alive():
                raise RuntimeError("Switch Replay requires an active Deadlock session.")
            cur_demo = launcher._validate_demo(self._demo) if self._demo is not None else None
            if self._stage_map is None and cur_demo is not None and Path(cur_demo).resolve() == target.resolve():
                if hasattr(bridge, "_last_camera_cuts"):
                    bridge._last_camera_cuts = None
                clear_cuts_fn = getattr(bridge, "clear_camera_cuts", None)
                if callable(clear_cuts_fn):
                    _best_effort(clear_cuts_fn)
                release_fn = getattr(bridge, "release", None)
                if callable(release_fn):
                    _best_effort(release_fn)
                self._native_active = self._native_manual = False
                return self.status()
            initial_frame = int((bridge.status() or {}).get("frame_count", 0) or 0)
            stopped = False
            try:
                self._stop_active_world_for_switch(bridge, target_is_stage=False, cancel_event=cancel_event)
                stopped = True
                self._stage_map = None
                self._demo = target
                self._native_active = self._native_manual = False
                self._game_ui_visible = True
                bridge.configure_editor(enabled=True, stage=False, owner="panel")
                self._finish_replay_startup(bridge, initial_frame, cancel_event)
                self._reassert_session_look_cvars(include_heavy=False, best_effort=True)
                self.probe()
                return self.status()
            except Exception:
                if stopped:
                    self._demo = None
                    self._stage_map = None
                self._native_active = self._native_manual = False
                release_fn = getattr(bridge, "release", None)
                if callable(release_fn):
                    _best_effort(release_fn)
                raise

    def switch_stage_map_in_place(self, stage_map="dl_midtown", cancel_event=None):
        """Switch to another Stage map in-place (or fast-path reuse if already loaded)."""
        import contextlib

        with (self._op_lock if hasattr(self, "_op_lock") else contextlib.nullcontext()):
            bridge = self._native_bridge()
            if bridge is None or not self._alive():
                raise RuntimeError("Switch Stage requires an active Deadlock session.")
            resolved_map = self._resolve_target_stage_map(stage_map)
            if self._stage_map == resolved_map:
                if hasattr(bridge, "_last_camera_cuts"):
                    bridge._last_camera_cuts = None
                clear_cuts_fn = getattr(bridge, "clear_camera_cuts", None)
                if callable(clear_cuts_fn):
                    _best_effort(clear_cuts_fn)
                release_fn = getattr(bridge, "release", None)
                if callable(release_fn):
                    _best_effort(release_fn)
                self._native_active = self._native_manual = False
                return self.status()
            stopped = False
            try:
                self._stop_active_world_for_switch(bridge, target_is_stage=True, cancel_event=cancel_event)
                stopped = True
                self._demo = None
                self._stage_map = resolved_map
                self._wait_hideout_ready(bridge, cancel_event)
                self._enter_stage_map(bridge, cancel_event)
                self._reassert_session_look_cvars(include_heavy=False, best_effort=True)
                self._publish_stage_weather_map(bridge)
                self._native_active = self._native_manual = False
                self._game_ui_visible = True
                bridge.configure_editor(enabled=True, stage=True, owner="panel")
                self.probe()
                if hasattr(self, "_state_lock") and callable(getattr(self, "_message", None)):
                    self._message("Stage ready.", startup_stage="editing_ready")
                return self.status()
            except Exception:
                if stopped:
                    self._demo = None
                    self._stage_map = None
                self._native_active = self._native_manual = False
                release_fn = getattr(bridge, "release", None)
                if callable(release_fn):
                    _best_effort(release_fn)
                raise

    def switch_session_for_shot(
        self,
        target_mode,
        *,
        demo_path=None,
        stage_map="dl_midtown",
        cancel_event=None,
    ):
        """4-way in-place hot switcher (Replay<->Replay, Stage<->Stage, Replay<->Stage)."""
        mode = str(target_mode or "replay").strip().casefold()
        if mode not in ("replay", "stage"):
            raise ValueError(f"Unsupported target session mode: {target_mode!r}")
        currently_stage = self._stage_map is not None
        if mode == "stage":
            if currently_stage:
                return self.switch_stage_map_in_place(stage_map=stage_map, cancel_event=cancel_event)
            return self.transition_replay_to_stage_in_place(stage_map=stage_map, cancel_event=cancel_event)
        if not demo_path:
            if not currently_stage and self._demo is not None:
                demo_path = self._demo
            else:
                raise ValueError("Switching to a Replay shot requires a demo_path.")
        if currently_stage:
            return self.transition_stage_to_replay_in_place(demo_path, cancel_event=cancel_event)
        return self.switch_replay_demo_in_place(demo_path, cancel_event=cancel_event)

    def close(self):
        try:
            self.disconnect()
        finally:
            if self._session:
                try:
                    self._session.restore_gameinfo()
                finally:
                    self._session.handoff_cleanup()


_LOOK_JOURNALS = {
    "_near_opacity_restore": ("Near-player opacity restoration remains pending; retry the toggle.", "near-player opacity", None, None),
    "_no_pop_in_restore": ("Draw-distance restoration remains pending; retry the toggle.", "no pop-in settings", None, None),
    "_ae_lock_restore": ("Auto-exposure restoration remains pending; retry the toggle.", "auto-exposure lock", None, None),
    "_exposure_pin_restore": ("Exposure pin restoration remains pending; retry clearing it.", "exposure pin", "_exposure_pin_value", 0.0),
    "_particles_hidden_restore": ("The game did not restore {name}. Particles stay hidden until a retry restores it.", "r_drawparticles", None, None),
    "_seasonal_snow_restore": ("Seasonal snow restoration remains pending.", "seasonal snow ConVars", None, None),
    "_healthbar_restore": ("The game did not restore {name}. Saved health-bar settings remain pending; retry.", "healthbar values", "_healthbars_hidden", False),
    "_healthbar_show_restore": ("The game did not restore {name}. Saved overhead health-bar settings remain pending; retry.", "overhead healthbar overrides", None, None),
}


def _scene_appearance_flags(ctrl):
    return (int(ctrl._glow_disabled)
            | int(ctrl._healthbars_hidden) << 1
            | int(bool(ctrl._near_opacity_restore)) << 2
            | int(ctrl.stage_map_events_paused()) << 3
            | int(bool(ctrl._no_pop_in_restore)) << 4
            | int(bool(ctrl._ae_lock_restore)) << 5
            | int(bool(ctrl._exposure_pin_restore)) << 6)


def _console_live(ctrl):
    return console_connected(ctrl._console) and ctrl._alive()


def _console_sender(ctrl):
    return lambda command, *, allow_error=False: ctrl._request(command, allow_error=allow_error)


def _call_bridge(ctrl, method, *args, **kwargs):
    fn = getattr(ctrl._native_bridge(), method, None)
    if callable(fn):
        fn(*args, **kwargs)
        return True
    return False


def _best_effort(fn, log_msg=None):
    try:
        fn()
    except Exception:  # noqa: BLE001 - teardown/disarm steps must not abort disconnect
        if log_msg:
            LOG.warning(log_msg, exc_info=True)


def _save_stage_project(project, destination, save, base_root):
    if destination is not None:
        saved_path = Path(destination)
        project.save(saved_path)
        return saved_path
    if save:
        from . import replay_to_stage
        return replay_to_stage.save_stage_moment_project(project, base_root=base_root)
    return None

