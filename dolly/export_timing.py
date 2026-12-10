"""Fixed-step export timing and render-scale control shared by the controller.

Methods moved verbatim out of the controller so the fixed-step export timing and
render-scale snapshot own their own module while remaining on the Controller
instance. No behavior change.
"""
from __future__ import annotations

import logging
import math
import threading

from . import shutter
from .camera_commands import numeric
from .convar_response import read_cvar_value

LOG = logging.getLogger("dolly")


def console_connected(console) -> bool:
    """Whether a console is connected, for a value read once.

    The operations worker may clear ``_console`` while the Tk poll reads it,
    so callers pass ``self._console`` instead of reading it twice.
    """
    return console is not None and bool(getattr(console, "is_connected", False))


_LOCK_GUARD = threading.Lock()
_RLOCK_TYPE = type(threading.RLock())


def timing_lock(controller):
    """The controller's export-timing lock (created on first use).

    The worker changes ``_export_timing`` (suspend / resume) and publishes the
    Stage fixed-step rate under it; the UI publication reads the rate and
    republishes the editor config under it, so a stale read can never
    overwrite the worker's newer rate.
    """
    lock = getattr(controller, "_export_timing_lock", None)
    if not isinstance(lock, _RLOCK_TYPE):
        with _LOCK_GUARD:
            lock = getattr(controller, "_export_timing_lock", None)
            if not isinstance(lock, _RLOCK_TYPE):
                lock = threading.RLock()
                try:
                    controller._export_timing_lock = lock
                except AttributeError:
                    pass
    return lock


def stage_fixed_step_rate(controller) -> int:
    """The fixed-step rate the native Stage clock should run at (0 = real
    time), read as one snapshot of the export timing state."""
    with timing_lock(controller):
        state = getattr(controller, "_export_timing", None)
        if (not isinstance(state, dict) or state.get("suspended")
                or state.get("restore_pending") or state.get("pending")):
            return 0
        try:
            return int(state.get("fps") or 0)
        except (TypeError, ValueError):
            return 0


def _stage_session(controller) -> bool:
    """A Stage session has no replay: no demo_timescale, keep audio unmuted."""
    return bool(getattr(controller, "_stage_map", None))


class ExportTimingMixin:
    def _publish_stage_fixed_step(self, fps, *, required=True):
        """Tell the native stage clock the active fixed-step rate (0 = real time).

        A standalone Players pass records without the native video recorder,
        so the bridge cannot read the rate from it; without this the stage shot
        runs on wall-clock time and a throttled game seals only part of it.
        Replay sessions keep their replay clock and publish nothing.
        """
        if not _stage_session(self):
            return
        getter = getattr(self, "_native_bridge", None)
        bridge = getter() if callable(getter) else None
        if bridge is None:
            return  # No native stage camera exists to drive.
        try:
            bridge.configure_editor(stage_fixed_step_fps=int(fps))
        except Exception as exc:  # noqa: BLE001 - clearing must not block restoration
            if required and fps:
                raise RuntimeError("The native stage camera did not accept the fixed-step "
                                   "export rate. " + str(exc)) from exc
            LOG.info("Stage fixed-step rate was not cleared on the native bridge: %s", exc)

    def set_export_resolution(self):
        """Use a verified full-target depth pass, independent of render scaling.

        Reduced viewport rendering is later overwritten by an unverified upscale
        pass. Keep this snapshot separate from playback: Play calls Stop before
        dispatching the take, and must not undo the recording's resolution.
        """
        if not console_connected(self._console) or not self._alive():
            raise RuntimeError("Connect to the game before depth export.")
        if getattr(self, "_export_resolution", None) is None:
            original = float(read_cvar_value("mat_viewportscale", self._request("mat_viewportscale")))
            if not math.isfinite(original) or original <= 0:
                raise RuntimeError("Could not read the game's render scale before depth export.")
            self._export_resolution = original
        self._request("mat_viewportscale 1")
        if read_cvar_value("mat_viewportscale", self._request("mat_viewportscale")) != 1:
            raise RuntimeError("Depth export needs 100% render scale, but the game did not accept it.")
        self._message("Depth export and its layers use 100% render scale; the previous scale is restored after each take.")

    def clear_export_resolution(self):
        original = getattr(self, "_export_resolution", None)
        if original is None:
            return
        if self._alive():
            if not console_connected(self._console):
                raise RuntimeError("Reconnect and finish the recording to restore the game render scale.")
            self._request("mat_viewportscale " + numeric(original))
            actual = read_cvar_value("mat_viewportscale", self._request("mat_viewportscale"))
            if not math.isclose(actual, original, rel_tol=1e-6):
                raise RuntimeError("Could not restore the game's render scale. Reconnect and finish the recording to retry.")
        self._export_resolution = None

    def set_export_timing(self, fps, speed=1.0, sub_steps=1, *, shutter_plan=None, rate_speed=None):
        """Enter deterministic fixed-step engine timing for an export.

        ``host_framerate`` makes each rendered frame advance a fixed slice of
        engine time (independent of wall-clock), ``r_wait_on_present`` keeps the
        renderer from coalescing frames. The engine ignores ``demo_timescale``
        for this fixed step, so use fps / speed to advance speed / fps replay
        seconds per output frame. :meth:`play` preserves the selected speed.
        Motion blur (B-18) renders ``sub_steps`` engine frames per output frame,
        so the engine runs at fps x sub_steps / speed (``shutter.engine_fps``).
        Previous values are restored by :meth:`clear_export_timing`.
        """
        fps = int(fps)
        if fps not in (30, 60, 120, 300, 600):
            raise ValueError("Fixed-step export requires 30, 60, 120, 300 or 600 FPS.")
        try:
            speed = float(speed)
        except (TypeError, ValueError) as exc:
            raise ValueError("Export speed must be a number between 0.05 and 4.") from exc
        if not math.isfinite(speed) or not .05 <= speed <= 4:
            raise ValueError("Export speed must be between 0.05 and 4.")
        if type(sub_steps) is not int or not 1 <= sub_steps <= 128:
            raise ValueError("Motion blur sub-steps must be an integer between 1 and 128.")
        effective_speed = speed
        if rate_speed is not None:
            try:
                effective_speed = float(rate_speed)
            except (TypeError, ValueError) as exc:
                raise ValueError("The slowest export speed must be a number between 0.05 and 16.") from exc
            if not math.isfinite(effective_speed) or not .05 <= effective_speed <= 16:
                raise ValueError("The slowest export speed must be between 0.05 and 16.")
        engine_fps = shutter.engine_fps(fps, effective_speed, sub_steps)
        if sub_steps > 1 and engine_fps > shutter.MAX_ENGINE_FPS + 1e-6:
            raise ValueError(shutter.RATE_MESSAGE % (round(engine_fps), shutter.MAX_ENGINE_FPS))
        movie_fps = float(fps) * float(sub_steps)
        if sub_steps > 1 and movie_fps > shutter.MAX_MOVIE_FPS + 1e-6:
            raise ValueError(shutter.RATE_MESSAGE % (round(movie_fps), shutter.MAX_MOVIE_FPS))
        previous = getattr(self, "_export_timing", None)
        if previous is not None:
            if previous.get("restore_pending"):
                raise RuntimeError("Restore the previous export timing before starting another export.")
            return
        if not console_connected(self._console) or not self._alive():
            raise RuntimeError("Connect to the game before fixed-step export.")
        stage = _stage_session(self)
        names = ("host_framerate", "r_wait_on_present") + (("snd_mute_losefocus",) if stage else ())
        snapshot = {name: float(read_cvar_value(name, self._request(name))) for name in names}
        with timing_lock(self):
            self._export_timing = {"fps": fps, "speed": speed, "rate_speed": effective_speed,
                                   "sub_steps": sub_steps, "restore": snapshot, "pending": True}
        try:
            # A live stage advances the whole world by speed / fps per frame;
            # there is no replay timescale, and its audio must keep playing
            # while the recorder or another window has focus.
            self._request(
                f"host_framerate {numeric(engine_fps)}; r_wait_on_present 1; "
                + ("snd_mute_losefocus 0" if stage else f"demo_timescale {numeric(speed)}"))
            actual = read_cvar_value("host_framerate", self._request("host_framerate"))
            synchronized = read_cvar_value("r_wait_on_present", self._request("r_wait_on_present"))
            if not math.isclose(actual, engine_fps, rel_tol=1e-6) or synchronized != 1:
                raise RuntimeError("The game did not accept fixed-step export timing. Choose a lower video FPS or a higher export speed.")
            with timing_lock(self):
                self._export_timing["pending"] = False
                self._publish_stage_fixed_step(fps)
        except Exception:
            self.clear_export_timing()
            raise
        if sub_steps > 1:
            blur = (shutter.describe(shutter_plan)
                    if isinstance(shutter_plan, shutter.Plan) and shutter_plan.sub_steps == sub_steps
                    else f"motion blur ({sub_steps} engine frames per video frame)")
            self._message(f"Fixed-step export at {fps} FPS, {numeric(speed)}x, {blur}.")
        else:
            self._message(
                f"Fixed-step export at {fps} FPS, {numeric(speed)}x; each rendered frame is captured.")

    def clear_export_timing(self):
        with timing_lock(self):
            state = getattr(self, "_export_timing", None)
            if state is None:
                return
            if not self._alive():
                self._export_timing = None
                return
            state["restore_pending"] = True
            self._publish_stage_fixed_step(0, required=False)
        if not console_connected(self._console):
            raise RuntimeError("Reconnect and finish the recording to restore export timing.")
        restore = state.get("restore") or {}
        host = restore.get("host_framerate")
        wait = restore.get("r_wait_on_present")
        # Return to the replay speed the user chose, not a hardcoded 1x.
        chosen = self._chosen_replay_speed() if callable(getattr(self, "_chosen_replay_speed", None)) else 1.0
        commands = ["host_framerate " + (numeric(host) if host else "0"),
                    "r_wait_on_present " + (numeric(wait) if wait is not None else "0")]
        if "snd_mute_losefocus" in restore:
            commands.append("snd_mute_losefocus " + numeric(restore["snd_mute_losefocus"]))
        if not _stage_session(self):
            commands.append("demo_timescale " + numeric(chosen))
        self._request("; ".join(commands))
        # Final session cleanup still owns returning a non-1x speed to 1x.
        self._speed_owned = (not _stage_session(self)) and chosen != 1.0
        for name, expected in restore.items():
            actual = read_cvar_value(name, self._request(name))
            if not math.isclose(actual, expected, rel_tol=1e-6):
                raise RuntimeError("Could not restore export timing. Finish the recording again to retry.")
        with timing_lock(self):
            self._export_timing = None

    def suspend_export_timing(self):
        """Restore normal engine pacing for a paused-camera calibration.

        Fixed-step export timing (``host_framerate`` + ``r_wait_on_present``)
        can make a paused camera apply only part of a position command, which
        the position check must reject. Keep the configured export timing and
        re-apply it with :meth:`resume_export_timing` before the shot
        dispatches.
        """
        state = getattr(self, "_export_timing", None)
        if state is None or state.get("suspended"):
            return
        if state.get("restore_pending"):
            raise RuntimeError("Restore the previous export timing before continuing playback.")
        if not console_connected(self._console) or not self._alive():
            return
        # Suspended first, then the real-time rate: a UI publication between
        # the two can only agree with it.
        with timing_lock(self):
            state["suspended"] = True
            self._publish_stage_fixed_step(0, required=False)
        restore = state.get("restore") or {}
        host = restore.get("host_framerate")
        wait = restore.get("r_wait_on_present")
        commands = ["host_framerate " + (numeric(host) if host else "0"),
                    "r_wait_on_present " + (numeric(wait) if wait is not None else "0")]
        if self._demo_speed_changed and not _stage_session(self):
            commands.append("demo_timescale 1")
        try:
            self._request("; ".join(commands))
            for name, expected in restore.items():
                if name == "snd_mute_losefocus":
                    continue  # Stays unmuted for the whole stage take.
                actual = read_cvar_value(name, self._request(name))
                if not math.isclose(actual, expected, rel_tol=1e-6):
                    raise RuntimeError("The game did not suspend export timing. Finish the recording to restore it.")
        except Exception:
            # Not suspended after all: the fixed-step rate stays published so
            # a retry (or the restore) starts from the export's own state.
            with timing_lock(self):
                state["suspended"] = False
                self._publish_stage_fixed_step(state["fps"], required=False)
            raise

    def resume_export_timing(self, *, rate_speed=None):
        state = getattr(self, "_export_timing", None)
        if state is None or not state.get("suspended"):
            return
        if state.get("restore_pending"):
            raise RuntimeError("Restore the previous export timing before continuing playback.")
        if not console_connected(self._console) or not self._alive():
            return
        effective_speed = (float(rate_speed) if rate_speed is not None
                           else float(state.get("rate_speed", state["speed"])))
        engine_fps = shutter.engine_fps(state["fps"], effective_speed, state.get("sub_steps", 1))
        self._request(f"host_framerate {numeric(engine_fps)}; r_wait_on_present 1"
                      + ("" if _stage_session(self) else f"; demo_timescale {numeric(effective_speed)}"))
        actual = read_cvar_value("host_framerate", self._request("host_framerate"))
        synchronized = read_cvar_value("r_wait_on_present", self._request("r_wait_on_present"))
        if not math.isclose(actual, engine_fps, rel_tol=1e-6) or synchronized != 1:
            raise RuntimeError("The game did not resume export timing. Finish the recording to restore it.")
        # Resumed first, then the fixed-step rate, under the publication lock.
        with timing_lock(self):
            state["suspended"] = False
            self._publish_stage_fixed_step(state["fps"])
