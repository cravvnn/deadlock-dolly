"""Controller side of the replay loop region and the per-demo workspace (B-12).

``DemoWorkspaceMixin`` is mixed into ``Controller``. It owns the open replay's
``demo_workspace.DemoWorkspace`` for both replay engines, saves every user
gesture at once, and routes the effective loop to whichever engine is live:
the Fast Replay Engine's seamless server loop, or, on a classic replay, a
seek back to In driven from the desktop poll (``classic_loop_step``).

A loop is never active while a shot plays, records or exports: ``play()``
holds it for the whole take (``_loop_suspended`` / ``_hold_loop_for_play``),
and the replay server additionally never loops a stepped or export tick.
"""
from __future__ import annotations

from contextlib import contextmanager
import logging
import math
import os
from pathlib import Path
import time

from . import demo_workspace

LOG = logging.getLogger("dolly")

# The classic loop never queues a second jump while the first seek settles.
CLASSIC_COOLDOWN = 1.0
# An observed tick further than this from the previous one (or behind it) is a
# seek, not playback: the loop re-arms from where it landed.
JUMP_TOLERANCE = 256
# A Resume offer expires after this much wall time.
RESUME_OFFER_SECONDS = 30.0
# Player POV and bone-camera takes are bounded like their own duration field.
POV_MIN_SECONDS = 0.1
POV_MAX_SECONDS = 120.0
STAGE_REFUSAL = "A live stage has no replay to loop."
CLASSIC_LOOP_TOOLTIP = ("Classic replay: the loop restarts within about a quarter second of Out. "
                        "Turn on the Fast Replay Engine for a seamless loop.")


def classic_loop_decision(*, tick, in_tick, out_tick, enabled, armed, paused, busy, playing_shot,
                          recording, attach_preview, now, last_jump, prev_tick=None):
    """``(action, armed)`` for one observed classic replay tick.

    ``action`` is ``"jump"`` (seek back to In) or ``"idle"``. ``armed`` is
    re-evaluated as ``tick < out_tick`` whenever the tick is not the monotonic
    continuation of ``prev_tick`` (any seek), so a seek past Out plays on.
    """
    if tick is None or in_tick is None or out_tick is None:
        return "idle", armed
    tick = int(tick)
    if armed is None or prev_tick is None or tick < prev_tick or tick > prev_tick + JUMP_TOLERANCE:
        armed = tick < out_tick
    if not enabled or not armed or tick < out_tick:
        return "idle", armed
    if paused or busy or playing_shot or recording or attach_preview:
        return "idle", armed
    if now - last_jump < CLASSIC_COOLDOWN:
        return "idle", armed
    return "jump", armed


def format_duration(seconds: float) -> str:
    return f"{seconds:.1f} s" if seconds < 60 else demo_workspace.format_time(seconds)


def range_export_window(source, *, in_tick, out_tick, tick_rate, start_tick=None, duration=None,
                        speed_map=None):
    """What "Use In/Out range" records for a camera ``source``.

    ``source`` is ``"pov"`` (Player POV), ``"bone"`` (a single attached camera)
    or ``"path"`` (the shot's camera path). Returns a dict with ``ok`` and
    either ``reason`` or the window: ``start_tick`` / ``seconds`` for POV and
    bone takes, ``t0`` / ``t1`` (shot seconds) for a camera path. A camera
    path with a speed curve (``speed_map``, ``dolly.speed_curve``) also gets
    ``out_seconds``, the window's output length ``out_time(t1) -
    out_time(t0)``; ``seconds`` stays shot (replay) seconds, so the replay
    tick bounds remain ``[in_tick, out_tick]``.
    """
    if in_tick is None or out_tick is None or out_tick - in_tick < demo_workspace.MIN_LOOP_TICKS:
        return {"ok": False, "reason": "Set In ([) and Out (]) first."}
    if not tick_rate or not math.isfinite(float(tick_rate)) or tick_rate <= 0:
        return {"ok": False, "reason": "The replay tick rate is unknown."}
    rate = float(tick_rate)
    if source in ("pov", "bone"):
        seconds = (out_tick - in_tick) / rate
        if not POV_MIN_SECONDS <= seconds <= POV_MAX_SECONDS:
            label = "Player POV" if source == "pov" else "A bone camera"
            return {"ok": False, "reason": f"In/Out is {demo_workspace.format_time(seconds)}. "
                                           f"{label} exports 0.1 to 120 s."}
        return {"ok": True, "start_tick": int(in_tick), "seconds": seconds}
    if start_tick is None or duration is None:
        return {"ok": False, "reason": "The shot is not anchored to this replay."}
    total = float(duration)
    t0 = min(max((in_tick - start_tick) / rate, 0.0), total)
    t1 = min(max((out_tick - start_tick) / rate, 0.0), total)
    if t1 - t0 < POV_MIN_SECONDS:
        return {"ok": False, "reason": "The In/Out range does not overlap this shot."}
    plan = {"ok": True, "t0": t0, "t1": t1, "seconds": t1 - t0}
    if speed_map is not None:
        plan["out_seconds"] = speed_map.out_time(t1) - speed_map.out_time(t0)
    return plan


class DemoWorkspaceMixin:
    """Mixed into ``Controller`` ahead of ``FastReplayMixin``."""

    _ws = None
    _ws_key = ""
    _ws_state = "missing"
    _ws_demo = None
    _ws_save_failed = False
    _loop_hold = 0
    _play_loop_held = False
    _loop_last_jump = 0.0
    _resume_offer = None
    _resume_offer_at = 0.0
    _export_loop_range = False
    _classic_loop_armed = None
    _classic_prev_tick = None
    _classic_jump_resume = False

    # Compatibility: the pre-B-12 attribute name ------------------------------------

    @property
    def _demo_workspace(self):
        return self._ws

    @_demo_workspace.setter
    def _demo_workspace(self, value):
        self._ws = value

    # Session -----------------------------------------------------------------------

    def _ws_message(self, text):
        message = getattr(self, "_message", None)
        if callable(message):
            try:
                message(text)
            except Exception:  # noqa: BLE001 - a status line must never fail an edit
                LOG.debug("Status message failed", exc_info=True)

    def _ws_read_only(self) -> bool:
        return self._ws_state == "newer" or not self._ws_key

    def open_demo_workspace(self, demo, *, sha256=""):
        """Open ``demo``'s workspace (both engines). Re-opening the same replay
        (an F9 handoff, a stream attach) keeps the workspace in memory."""
        if getattr(self, "_stage_map", None) or not demo:
            return
        path = Path(demo)
        same = self._ws is not None and self._ws_demo is not None and \
            os.path.normcase(os.path.abspath(self._ws_demo)) == os.path.normcase(os.path.abspath(path))
        collision = bool(same and sha256 and self._ws.sha256 and self._ws.sha256 != sha256)
        if same and not collision:
            if sha256 and not self._ws.sha256 and not self._ws_read_only():
                self._ws = demo_workspace.with_demo(self._ws, sha256=sha256)
            return
        if collision:
            # Discard the wrongly-loaded workspace without checkpointing Demo B's
            # metadata back into Demo A's <key>.json.
            self._ws, self._ws_key, self._ws_state, self._ws_demo = None, "", "missing", None
            self._reset_loop_session()
        else:
            self.close_demo_workspace()
        try:
            loaded = demo_workspace.load(path, sha256=sha256)
        except (OSError, ValueError) as exc:
            LOG.warning("Replay workspace unavailable for %s: %s", path, exc)
            self._ws = demo_workspace.DemoWorkspace()
            self._ws_key, self._ws_state, self._ws_demo = "", "unavailable", path
            self._ws_message(f"Replay workspace unavailable: {exc}")
            self._reset_loop_session()
            return
        self._ws, self._ws_key, self._ws_state, self._ws_demo = (
            loaded.workspace, loaded.key, loaded.state, path)
        if loaded.state == "newer":
            self._ws_message("This replay's workspace was saved by a newer Dolly; it is read-only here.")
        self._reset_loop_session()
        self._resume_offer = self._ws.last_tick
        self._resume_offer_at = time.monotonic()

    def _reset_loop_session(self):
        self._export_loop_range = False
        self._resume_offer = None
        self._classic_loop_armed = None
        self._classic_prev_tick = None
        self._ws_save_failed = False

    def _current_replay_tick(self):
        fast = getattr(self, "_fast", None)
        if fast is not None and getattr(fast, "attached", False):
            current = getattr(fast, "current", None)
            if callable(current):
                try:
                    info = current() or {}
                except Exception:  # noqa: BLE001 - fall back to bridge/state
                    info = {}
                if info.get("tick") is not None:
                    return int(info["tick"]), info.get("total_ticks") or getattr(fast, "total_ticks", None)
        bridge_getter = getattr(self, "_native_bridge", None)
        bridge = bridge_getter() if callable(bridge_getter) else None
        if bridge is not None:
            try:
                st = bridge.status() or {}
            except Exception:  # noqa: BLE001 - fall back to cached state
                st = {}
            if st.get("tick") is not None:
                lock = getattr(self, "_state_lock", None)
                state = getattr(self, "_state", None) or {}
                total = None
                if lock is not None:
                    with lock:
                        total = state.get("total_ticks")
                else:
                    total = state.get("total_ticks")
                return int(st["tick"]), total
        lock = getattr(self, "_state_lock", None)
        state = getattr(self, "_state", None) or {}
        if lock is not None:
            with lock:
                return state.get("tick"), state.get("total_ticks")
        return state.get("tick"), state.get("total_ticks")

    def _ws_tick_rate(self):
        rate = None
        getter = getattr(self, "replay_tick_rate", None)
        if callable(getter):
            try:
                rate = getter()
            except Exception:  # noqa: BLE001 - the rate is optional metadata
                rate = None
        if not rate and self._ws is not None:
            rate = self._ws.tick_rate
        return float(rate) if rate else None

    def _ws_total_ticks(self):
        fast = getattr(self, "_fast", None)
        total = getattr(fast, "total_ticks", None) if fast is not None else None
        if not total:
            total = self._current_replay_tick()[1]
        if not total and self._ws is not None:
            total = self._ws.total_ticks
        return int(total) if total else None

    def checkpoint_demo_workspace(self):
        """Record the displayed tick as ``last_tick`` and save (an F9 handoff,
        a replay switch, disconnect or app close)."""
        if self._ws is None or self._ws_read_only():
            return
        tick, total = self._current_replay_tick()
        rate = self._ws_tick_rate()
        total = total or self._ws_total_ticks()
        ws = demo_workspace.with_demo(self._ws, total_ticks=total, tick_rate=rate)
        if tick is not None:
            ws = demo_workspace.with_last_tick(ws, tick, total_ticks=total, tick_rate=rate)
        self._ws = ws
        self._save()

    def close_demo_workspace(self):
        """Save ``last_tick`` and forget the workspace."""
        if self._ws is None:
            return
        try:
            self.checkpoint_demo_workspace()
        finally:
            self._ws, self._ws_key, self._ws_state, self._ws_demo = None, "", "missing", None
            self._reset_loop_session()

    def _save(self):
        if self._ws is None or self._ws_read_only():
            return False
        try:
            self._ws = demo_workspace.save(self._ws_key, self._ws)
        except (OSError, ValueError) as exc:
            LOG.warning("Replay workspace could not be saved: %s", exc)
            if not self._ws_save_failed:
                self._ws_message(f"Replay workspace could not be saved: {exc}")
            self._ws_save_failed = True
            return False
        self._ws_save_failed = False
        return True

    def _require_workspace(self):
        if getattr(self, "_stage_map", None):
            raise RuntimeError(STAGE_REFUSAL)
        if self._ws is None:
            raise RuntimeError("Open a replay first.")
        if self._ws_state == "newer":
            raise RuntimeError("This replay's workspace was saved by a newer Dolly; it is read-only here.")
        return self._ws

    def _mutate(self, change):
        ws = self._require_workspace()
        updated = change(ws)
        if updated == ws:
            return ws
        self._ws = updated
        self._save()
        if not self._ws.loop_complete:
            self._export_loop_range = False
        return self._ws

    # Loop region -------------------------------------------------------------------

    def _loop_tick(self, tick):
        if tick is None:
            return None
        if isinstance(tick, bool) or not isinstance(tick, (int, float)) or not math.isfinite(tick) \
                or tick != int(tick) or tick < 0:
            raise ValueError("Choose a whole replay tick.")
        return int(tick)

    def _after_loop_change(self, message=None):
        self._classic_loop_armed = None
        self._apply_loop()
        if message:
            self._ws_message(message)
        return self.demo_workspace_status()

    def set_loop_in(self, tick=None):
        """Set (or, with None, clear) the loop In point."""
        tick = self._loop_tick(tick)
        ws = self._mutate(lambda w: demo_workspace.with_loop(w, in_tick=tick,
                                                             total_ticks=self._ws_total_ticks()))
        return self._after_loop_change("Loop In cleared." if ws.loop_in is None
                                       else f"Loop In at tick {ws.loop_in:,}.")

    def set_loop_out(self, tick=None):
        tick = self._loop_tick(tick)
        ws = self._mutate(lambda w: demo_workspace.with_loop(w, out_tick=tick,
                                                             total_ticks=self._ws_total_ticks()))
        return self._after_loop_change("Loop Out cleared." if ws.loop_out is None
                                       else f"Loop Out at tick {ws.loop_out:,}.")

    def set_loop_range(self, in_tick, out_tick):
        """Both points at once (one bracket-drag commit)."""
        in_tick, out_tick = self._loop_tick(in_tick), self._loop_tick(out_tick)
        ws = self._mutate(lambda w: demo_workspace.with_loop(w, in_tick=in_tick, out_tick=out_tick,
                                                             total_ticks=self._ws_total_ticks()))
        return self._after_loop_change(f"Loop ticks {ws.loop_in:,}–{ws.loop_out:,}."
                                       if ws.loop_complete else None)

    def toggle_loop_region(self, enabled=None):
        ws = self._require_workspace()
        if not ws.loop_complete:
            raise ValueError("Set In ([) and Out (]) first.")
        target = (not ws.loop_enabled) if enabled is None else bool(enabled)
        ws = self._mutate(lambda w: demo_workspace.with_loop(w, enabled=target))
        return self._after_loop_change("Replay loop on." if ws.loop_enabled else "Replay loop off.")

    def clear_loop_region(self):
        self._mutate(lambda w: demo_workspace.with_loop(w, in_tick=None, out_tick=None, enabled=False))
        return self._after_loop_change("Loop region cleared.")

    def _clamped_loop(self):
        """In-memory loop bounds clamped to the open replay's total_ticks
        without rewriting the saved file on disk."""
        ws = self._ws
        if ws is None:
            return None, None, False
        in_t, out_t = ws.loop_in, ws.loop_out
        total = self._ws_total_ticks()
        if total is not None and total > 1:
            last = max(demo_workspace.MIN_LOOP_TICK, int(total) - 1)
            if in_t is not None:
                in_t = min(int(in_t), last)
            if out_t is not None:
                out_t = min(int(out_t), last)
            if in_t is not None and out_t is not None and out_t - in_t < demo_workspace.MIN_LOOP_TICKS:
                return None, None, False
        complete = (in_t is not None and out_t is not None
                    and out_t - in_t >= demo_workspace.MIN_LOOP_TICKS)
        return in_t, out_t, complete

    def _effective_loop(self):
        ws = self._ws
        _in_t, _out_t, complete = self._clamped_loop()
        return bool(ws is not None and ws.loop_enabled and complete and self._loop_hold == 0
                    and not getattr(self, "_stage_map", None))

    def _apply_loop(self):
        """Tell the live engine the effective loop (idempotent)."""
        fast = getattr(self, "_fast", None)
        if fast is None or not getattr(fast, "attached", False):
            return False
        effective = self._effective_loop()
        in_t, out_t, _complete = self._clamped_loop()
        if effective:
            desired = (True, int(in_t), int(out_t))
            if tuple(fast.loop) == desired:
                return False
        else:
            if not fast.loop[0]:
                return False
            desired = (False, int(fast.loop[1]), int(fast.loop[2]))
        from .fast_replay import FastReplayError
        try:
            fast.set_loop(*desired)
        except FastReplayError as exc:
            raise RuntimeError(str(exc)) from exc
        return True

    def _apply_loop_quietly(self):
        try:
            self._apply_loop()
        except Exception:  # noqa: BLE001 - a hold must never fail the take
            LOG.warning("The replay loop could not be updated", exc_info=True)

    @contextmanager
    def _loop_suspended(self):
        """Hold the loop off (nests); ``ws.loop_enabled`` is untouched."""
        self._loop_hold += 1
        self._apply_loop_quietly()
        try:
            yield
        finally:
            self._loop_hold = max(0, self._loop_hold - 1)
            self._apply_loop_quietly()

    def _hold_loop_for_play(self):
        """``play()``'s hold: taken at the start, released when the take ends."""
        self._resume_offer = None
        if self._play_loop_held:
            return
        self._play_loop_held = True
        self._loop_hold += 1
        self._apply_loop_quietly()

    def _release_play_loop_hold(self):
        if not self._play_loop_held:
            return
        self._play_loop_held = False
        self._loop_hold = max(0, self._loop_hold - 1)
        self._apply_loop_quietly()

    # Classic fallback --------------------------------------------------------------

    def classic_loop_step(self, now, status=None, *, busy=False, attach_preview=False):
        """One desktop poll on a classic replay; True when a jump back to In
        should be submitted (``classic_loop_jump``)."""
        in_t, out_t, complete = self._clamped_loop()
        if getattr(self, "_stage_map", None) or self._ws is None or not complete:
            return False
        if not self._ws.loop_enabled or getattr(self, "_demo", None) is None:
            return False
        fast_active = getattr(self, "_fast_active", None)
        if callable(fast_active) and fast_active():
            return False
        if status is None:
            bridge_getter = getattr(self, "_native_bridge", None)
            bridge = bridge_getter() if callable(bridge_getter) else None
            if bridge is None:
                return False
            try:
                status = bridge.status() or {}
            except Exception:  # noqa: BLE001 - a missed poll just waits for the next
                return False
        tick = status.get("tick")
        if tick is None:
            return False
        playing_shot = bool(getattr(self, "_thread", None) is not None
                            and getattr(self._thread, "is_alive", lambda: False)())
        recorder = getattr(self, "_recorder_active", None)
        recording = bool(callable(recorder) and recorder()) or bool(getattr(self, "_recording_pending", False))
        action, armed = classic_loop_decision(
            tick=int(tick), prev_tick=self._classic_prev_tick, in_tick=in_t,
            out_tick=out_t, enabled=self._loop_hold == 0, armed=self._classic_loop_armed,
            paused=bool(status.get("paused")), busy=busy, playing_shot=playing_shot,
            recording=recording, attach_preview=attach_preview, now=now,
            last_jump=self._loop_last_jump)
        self._classic_loop_armed = armed
        self._classic_prev_tick = int(tick)
        if action != "jump":
            return False
        self._loop_last_jump = now
        self._classic_jump_resume = not bool(status.get("paused"))
        return True

    def classic_loop_jump(self):
        """Seek the classic replay back to In (and keep it playing)."""
        with self._op_lock:
            ws = self._ws
            in_t, _out_t, complete = self._clamped_loop()
            fast_active = getattr(self, "_fast_active", None)
            if (ws is None or not complete or not ws.loop_enabled or self._loop_hold != 0
                    or getattr(self, "_stage_map", None)
                    or (callable(fast_active) and fast_active())):
                return None
            resume = self._classic_jump_resume
            result = self.seek_replay_tick(int(in_t))
            if resume:
                self._request("demo_resume")
            self._classic_loop_armed = True
            self._classic_prev_tick = int(in_t)
            return result

    # Bookmarks, notes, shots, filters ---------------------------------------------

    def set_demo_marker(self, tick, label="", color=0):
        tick = self._loop_tick(tick)
        if tick is None:
            raise ValueError("Choose a whole replay tick.")
        ws = self._mutate(lambda w: demo_workspace.with_marker(w, tick, label, int(color)))
        marker = next((m for m in ws.markers if m.tick == tick), None)
        if marker is not None:
            self._ws_message(f"Bookmark “{marker.label}” at tick {tick:,}.")
        return self.demo_workspace_status()

    def remove_demo_marker(self, tick):
        tick = self._loop_tick(tick)
        self._mutate(lambda w: demo_workspace.without_marker(w, tick))
        return self.fast_replay_status()

    def add_demo_marker(self, tick, label=""):
        """The tk panel's bookmark button (pre-B-12 name)."""
        self.set_demo_marker(tick, label)
        return self.fast_replay_status()

    def set_demo_notes(self, text):
        if self._ws is None or self._ws_read_only():
            return self.fast_replay_status()
        self._ws = demo_workspace.with_notes(self._ws, text)
        self._save()
        return self.fast_replay_status()

    def record_demo_linked_shot(self, shot_path):
        """Push a saved shot to the replay's recent shots."""
        if self._ws is None or self._ws_read_only() or not shot_path:
            return
        updated = demo_workspace.with_recent_shot(demo_workspace.without_missing_shots(self._ws), shot_path)
        if updated != self._ws:
            self._ws = updated
            self._save()

    def remember_demo_fx_filter(self, fx):
        """Mirror the shot's saved FX filter (never a solo) into the workspace."""
        if self._ws is None or self._ws_read_only() or getattr(self, "_stage_map", None):
            return False
        try:
            updated = demo_workspace.with_fx_filter(self._ws, fx)
        except ValueError:
            return False
        if updated == self._ws:
            return False
        self._ws = updated
        self._save()
        return True

    def demo_workspace_fx_filter(self):
        return None if self._ws is None else self._ws.fx_filter

    def remember_demo_hide_mask(self, mask):
        if self._ws is None or self._ws_read_only():
            return
        updated = demo_workspace.with_hide_mask(self._ws, int(mask))
        if updated != self._ws:
            self._ws = updated
            self._save()

    # Pre-B-12 entry points (tk panel, gui) -----------------------------------------

    def set_replay_loop(self, enabled, in_tick=0, out_tick=0):
        """The tk panel's Loop row: both points and the toggle at once."""
        in_tick, out_tick = int(in_tick or 0), int(out_tick or 0)
        if in_tick or out_tick:
            if in_tick and out_tick:
                self.set_loop_range(in_tick, out_tick)
            elif in_tick:
                self.set_loop_in(in_tick)
            else:
                self.set_loop_out(out_tick)
        ws = self._require_workspace()
        if ws.loop_complete and bool(enabled) != ws.loop_enabled:
            self.toggle_loop_region(bool(enabled))
        elif enabled and not ws.loop_complete:
            raise ValueError("Set In ([) and Out (]) first.")
        return self.fast_replay_status()

    def _load_demo_workspace(self, fast):
        """Attach: open the workspace with the stream's SHA-256, then apply it."""
        demo = getattr(self, "_demo", None)
        if demo:
            self.open_demo_workspace(demo, sha256=str((getattr(fast, "info", None) or {}).get("sha256") or ""))
        self._apply_workspace_to_stream(fast)

    def _save_demo_workspace(self, ws):
        self._ws = ws
        if self._ws_key:
            self._save()

    def _apply_workspace_to_stream(self, fast):
        from .fast_replay import FastReplayError
        ws = self._ws
        if ws is not None and ws.hide_mask:
            try:
                fast.set_filter(ws.hide_mask)
            except FastReplayError:
                LOG.debug("Could not restore saved replay entity filter", exc_info=True)
        try:
            self._apply_loop()
        except RuntimeError:
            LOG.debug("Could not restore saved replay loop region", exc_info=True)
        fx = getattr(self, "_fx_filter", None)
        if fx is not None and fx.active:
            try:
                fast.set_fx_filter(**fx.server_request())
            except FastReplayError:
                LOG.debug("Could not restore the shot's FX filter", exc_info=True)

    # Range export ------------------------------------------------------------------

    def set_export_loop_range(self, enabled):
        if enabled:
            ws = self._require_workspace()
            if not ws.loop_complete:
                raise ValueError("Set In ([) and Out (]) first.")
        self._export_loop_range = bool(enabled)
        return self.demo_workspace_status()

    def loop_export_window(self):
        """``(in_tick, out_tick)`` while "Use In/Out range" is on, else None."""
        in_t, out_t, complete = self._clamped_loop()
        if not self._export_loop_range or not complete or getattr(self, "_stage_map", None):
            return None
        return int(in_t), int(out_t)

    # Resume offer ------------------------------------------------------------------

    def dismiss_demo_resume(self):
        self._resume_offer = None
        return self.demo_workspace_status()

    def _drop_resume_offer(self):
        self._resume_offer = None

    def _resume_tick(self):
        offer = self._resume_offer
        if offer is None:
            return None
        if time.monotonic() - self._resume_offer_at > RESUME_OFFER_SECONDS:
            self._resume_offer = None
            return None
        return int(offer)

    # Status ------------------------------------------------------------------------

    def demo_workspace_status(self) -> dict:
        """What the Kara transport, the Export drawer and the Library show."""
        ws = self._ws
        stage = bool(getattr(self, "_stage_map", None))
        if ws is None or stage:
            return {"available": False, "stage": stage}
        fast = getattr(self, "_fast", None)
        seamless = bool(fast is not None and getattr(fast, "attached", False))
        total = self._ws_total_ticks()
        in_t, out_t, complete = self._clamped_loop()
        markers = [m.to_dict() for m in ws.markers if total is None or m.tick < total]
        loop_on = bool(ws.loop_enabled and complete)
        return {
            "available": True, "stage": False, "state": self._ws_state,
            "read_only": self._ws_read_only(), "key": self._ws_key,
            "in_tick": in_t, "out_tick": out_t,
            "loop_enabled": loop_on, "loop_complete": complete,
            "loop_held": bool(self._loop_hold) and loop_on,
            "seamless": seamless, "resume_tick": self._resume_tick(),
            "export_range": bool(self._export_loop_range and complete),
            "markers": markers, "notes": ws.notes, "recent_shots": list(ws.recent_shots),
            "summary": demo_workspace.summary(ws), "total_ticks": total,
            "tick_rate": self._ws_tick_rate(),
        }
