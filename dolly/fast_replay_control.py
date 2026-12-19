"""Controller side of Dolly's live replay stream engine.

Every replay opens through ``FastReplay``: ``_start_fast_replay`` creates a stream
session and stub demo, ``_attach_fast_replay`` swaps the live stream in once the stub
is ready, and demo console commands, seeks, steps, scrubs, loops, entity filters and
lock-step export all run through the stream server. Pause and resume also reach the
game's own demo player through the real console ``demo_pause`` / ``demo_resume`` given
to ``FastReplay.attach``, so a paused stream freezes particles and cloth. Unreviewed
builds or attach failures fail closed rather than falling back to classic demo playback.
"""
from __future__ import annotations

import logging
import math
import time

from .convar_response import read_cvar_value
from .demo_packets import packet_index
from .fast_replay import (FILTER_MASK, FastReplay, FastReplayError, citadel_dir,
                          clean_stale_stubs, split_commands, stream_cache_dir,
                          unavailable_reason)
from .replays import same_replay_name

LOG = logging.getLogger("dolly")

# Ticks stepped past the shot's last tick during a lock-step export, so the last frames
# never wait on a record the shot does not reach.
EXPORT_MARGIN_TICKS = 128


class FastReplayMixin:
    """Mixed into ``Controller``; every method runs with the controller's own state."""

    _fast = None

    # Session ---------------------------------------------------------------------------

    def _fast_active(self) -> bool:
        fast = self._fast
        return fast is not None and fast.attached

    def _fast_keeps_game_view(self) -> bool:
        """Shot seeks and plays on the stream keep Dolly's camera and game UI journal."""
        return self._fast_active() and not self._stage_map and self._supports_native_flight()

    def _fast_freecam_for_positioning(self):
        """Put the replay camera in freecam (citadel_spectator_mode 1) for spec_goto.

        A kept game UI journal can leave the stock spectator mode on a hero, where the
        console position commands only move a fraction of the way. The original mode stays
        journaled for Stop / restore.
        """
        name = "citadel_spectator_mode"
        current = read_cvar_value(name, self._request(name))
        if current not in (0, 1, 2, 3):
            raise RuntimeError("The game's spectator mode is unrecognized; camera handoff stopped.")
        if current == 1:
            return
        self._suppress_own_health_hud()
        self._game_ui_restore.setdefault(name, current)
        self._request(name + " 1")
        self._verify_game_ui_values({name: 1})

    def _same_replay(self, name) -> bool:
        """The opened replay, or (while the stream session runs) its stub demo."""
        if self._demo is not None and same_replay_name(self._demo, name):
            return True
        fast = self._fast
        return fast is not None and fast.matches(name)

    def _game_path(self):
        return (getattr(self, "_launch_attempt", None) or {}).get("game_path") or None

    def _fast_note(self, **values):
        evidence = self._startup_evidence.setdefault("fast_replay", {})
        evidence.update(values)

    def _start_fast_replay(self, path):
        """Start the stream for ``path`` and return its stub demo for ``playdemo``.

        Fails closed when the native bridge is missing, the game build is unreviewed
        for Fast Replay, or ``DollyReplayServer`` cannot start.
        """
        self._close_fast_replay()
        if self._stage_map:
            return None
        if self._session is None or self._native_bridge() is None:
            reason = "The native camera bridge is not running."
            self._fast_note(enabled=True, used=False, reason=reason)
            raise RuntimeError(f"Fast Replay is unavailable ({reason}).")
        game_path = self._game_path()
        reason = unavailable_reason(game_path)
        if reason:
            LOG.warning("Fast Replay unavailable: %s", reason)
            self._fast_note(enabled=True, used=False, reason=reason)
            raise RuntimeError(f"Fast Replay is unavailable ({reason}). Update Dolly for this Deadlock build to open replays.")
        index = packet_index(path)
        names = None
        try:
            # The stock VPK's effect list names particle systems in the FX filter.
            from . import fx_filter
            names = fx_filter.ensure_names_file(citadel_dir(game_path) / "pak01_dir.vpk",
                                                stream_cache_dir(game_path))
        except Exception:  # noqa: BLE001 - unnamed systems still list as fx_<id>.vpcf
            LOG.debug("FX filter names unavailable", exc_info=True)
        fast = FastReplay(path, game_pid=self._session.pid, stub_dir=stream_cache_dir(game_path),
                          total_ticks=index.total_ticks if index is not None else None,
                          fx_names=names)
        started = time.perf_counter()
        try:
            stub = fast.start()
        except (FastReplayError, OSError) as exc:
            fast.close()
            LOG.warning("Fast Replay could not start: %s", exc)
            self._fast_note(enabled=True, used=False, reason=str(exc))
            raise RuntimeError(f"Fast Replay could not start: {exc}") from exc
        self._fast = fast
        self._fast_note(enabled=True, used=True, stub=str(stub),
                        index_ms=fast.info.get("index_ms"),
                        start_ms=round((time.perf_counter() - started) * 1000.0, 1))
        return stub

    def _close_fast_replay(self):
        fast, self._fast = self._fast, None
        if fast is None:
            return
        try:
            fast.close()
        except Exception:  # noqa: BLE001 - teardown must finish
            LOG.warning("Fast Replay Engine teardown failed", exc_info=True)

    def clean_fast_replay_cache(self, game_path=None):
        """Remove stub demos left by games that have exited."""
        game_path = game_path or self._game_path()
        if not game_path:
            return []
        try:
            return clean_stale_stubs(stream_cache_dir(game_path))
        except (OSError, ValueError):
            return []

    def _attach_fast_replay(self, cancel_event=None) -> bool:
        """Swap the live stream in under the loaded stub; fails closed on error."""
        fast = self._fast
        if fast is None:
            raise RuntimeError("Fast Replay was not started for this replay.")
        self._message("Starting replay stream…", startup_stage="loading_replay")
        started = time.perf_counter()
        try:
            fast.attach(pause=lambda: self._console_request("demo_pause"),
                        resume=lambda: self._console_request("demo_resume"),
                        cancelled=cancel_event.is_set if cancel_event is not None else None)
        except FastReplayError as exc:
            self._close_fast_replay()
            if cancel_event is not None and cancel_event.is_set():
                raise RuntimeError("Replay loading was cancelled.") from exc
            LOG.warning("Fast Replay did not attach: %s", exc)
            self._fast_note(used=False, reason=str(exc))
            raise RuntimeError(f"Fast Replay did not attach: {exc}") from exc
        self._fast_note(attached=True, attach_ms=round((time.perf_counter() - started) * 1000.0, 1))
        self._load_demo_workspace(fast)
        return True

    # Console and status ----------------------------------------------------------------

    def _fast_routes(self, command) -> bool:
        fast = self._fast
        return (fast is not None and any(FastReplay.handles(piece) for piece in split_commands(command))
                and fast.attached)

    def _fast_request(self, command, **options):
        """Run a console line whose demo commands go to the stream, in order."""
        fast = self._fast
        outputs, pending = [], []

        def flush():
            if pending:
                outputs.append(self._console_request("; ".join(pending), **options))
                pending.clear()

        for piece in split_commands(command):
            if FastReplay.handles(piece):
                flush()
                try:
                    outputs.append(fast.run(piece))
                except FastReplayError as exc:
                    if not options.get("allow_error"):
                        raise RuntimeError(str(exc)) from exc
                    outputs.append(str(exc))
            else:
                pending.append(piece)
        flush()
        output = "".join(outputs)
        self._last_output[command.split(";", 1)[0][:160]] = output[-32000:]
        return output

    def _fast_demo(self, require_tick=True):
        """``_require_demo`` from the stream: the real replay's name, tick and length."""
        try:
            result = self._fast.current()
        except FastReplayError as exc:
            raise RuntimeError(str(exc)) from exc
        with self._state_lock:
            self._state["tick"] = int(result["tick"])
            self._state["total_ticks"] = result.get("total_ticks")
        return result

    def fast_replay_status(self) -> dict:
        """What the replay controls show: whether the stream runs and its live settings."""
        fast = self._fast
        if fast is None:
            evidence = (self._startup_evidence or {}).get("fast_replay") or {}
            status = {"active": False, "enabled": True,
                      "reason": evidence.get("reason"),
                      "replay_mode": "inactive"}
            status.update(self._workspace_panel_status())
            return status
        active = fast.attached
        status = {"active": active, "enabled": True, "hide_mask": fast.hide_mask,
                  "exporting": fast.exporting, "total_ticks": fast.total_ticks,
                  "replay_mode": "fast_stream"}
        status.update(self._workspace_panel_status())
        if active:
            try:
                status.update(tick=fast.current()["tick"], paused=fast.paused)
            except FastReplayError:
                pass
        return status

    def _workspace_panel_status(self) -> dict:
        """The loop, bookmarks, notes and shots of the open replay workspace;
        an unset loop point is None."""
        ws = getattr(self, "_ws", None)
        if ws is None or self._stage_map:
            return {"workspace": False, "loop_enabled": False, "loop_in": None, "loop_out": None,
                    "markers": [], "notes": "", "linked_shots": []}
        return {"workspace": True, "loop_enabled": bool(ws.loop_enabled), "loop_in": ws.loop_in,
                "loop_out": ws.loop_out, "loop_held": bool(getattr(self, "_loop_hold", 0)),
                "markers": [m.to_dict() for m in ws.markers], "notes": ws.notes,
                "linked_shots": list(ws.recent_shots)}

    def _require_fast(self):
        if self._stage_map:
            raise RuntimeError("A live stage has no replay to control.")
        fast = self._fast
        if fast is None or not fast.attached:
            raise RuntimeError("Live replay controls are not active for this replay.")
        return fast

    # Replay controls -------------------------------------------------------------------

    def scrub_replay_tick(self, tick):
        """Live scrub: send the newest tick to the stream without waiting for it.

        When a replay participant is actively followed, route through ``seek_replay_tick``
        so the post-seek camera re-resolves and follows that player instead of stranding
        the spectator view on a stale pre-seek pawn.
        """
        self._drop_resume_offer()
        if isinstance(tick, bool) or not isinstance(tick, (int, float)) or not math.isfinite(tick):
            raise ValueError("Choose a valid replay tick.")
        if self._participant_follow_current() is not None or self._follow_active:
            return self.seek_replay_tick(int(tick))
        fast = self._require_fast()
        try:
            fast.scrub(int(tick))
        except FastReplayError as exc:
            raise RuntimeError(str(exc)) from exc
        return {"tick": int(tick), "queued": True}

    def _fast_camera_before_move(self, *, owner="panel"):
        """The camera a replay control keeps across a stream seek or step.

        Returns the followed participant, whether a stock Game Follow rig or F9
        Heroes UI is active, the native bridge (None without native flight) and
        the displayed pose.
        """
        if owner == "game_ui" and self._game_ui_visible and not self._native_active:
            return None, True, None, None
        intent = self._participant_follow_current()
        game_follow = intent is None and bool(self._follow_active)
        bridge = self._native_bridge() if self._supports_native_flight() else None
        pose = None
        if bridge is not None and not game_follow:
            view = bridge.status()
            self._require_native_demo(view, allow_idle=True)
            pose = self._native_pose(view, "applied_pose" if self._native_active else "original_pose")
        elif bridge is None:
            intent = None
        if intent is not None:
            # As a classic seek does: the old rig stops before the replay moves, and the
            # participant is found again at the new tick.
            self._halt(native_action="release", _preserve_participant=True)
            self._invalidate_paused_camera()
            self._stop_event.clear()
        return intent, game_follow, bridge, pose

    def _fast_frame_count(self, bridge):
        return int(bridge.status().get("frame_count", 0)) if bridge is not None else 0

    def _fast_camera_after_move(self, camera, tick, before_frame, *, owner="panel"):
        """Re-apply the camera kept by ``_fast_camera_before_move`` at ``tick``.

        True: following a player; False: the participant is unavailable here (the
        camera holds its pose and Follow waits); None: the free camera holds its pose.
        """
        intent, game_follow, bridge, pose = camera
        if bridge is None:
            return True if game_follow else None
        if intent is not None:
            # The seek is executed in client.dll by now; wait for a rendered paused view of
            # it so the participant lookup reads post-seek entity positions.
            self._wait_paused_native_view(bridge, before_frame, expected_tick=tick)
            return self._resume_participant_follow(intent, pose)
        if game_follow:
            # The stock rig stays on the selected hero; no pose writer takes it back.
            return True
        if not self._native_active:
            self.enter_native_flight(pose=pose, owner=owner)
            return None
        # The stream never reloads the replay, so the held native view keeps its pose;
        # only the paused camera's tick moves.
        if self._fast.paused:
            view = self._wait_paused_native_view(bridge, before_frame, expected_tick=tick)
            if self._paused_pose is not None or self._native_manual:
                frame = self._native_pose(view)
                frame.update(time=float(view.get("phase", 0)), cvars={})
                self._set_paused_pose(frame, int(view["tick"]))
        bridge.configure_editor(owner=owner)
        return None

    @staticmethod
    def _fast_camera_note(following):
        if following is False:
            return ""  # the Follow hold reported why
        return " Following the selected player." if following else " Camera held fixed."

    def _fast_seek_replay(self, target, *, owner="panel"):
        """Seek the stream from the replay controls, keeping the camera as a classic seek
        does: a followed participant is found again, a stock Game Follow rig stays on its
        hero and a free camera keeps its pose."""
        fast = self._fast
        camera = self._fast_camera_before_move(owner=owner)
        intent = camera[0]
        try:
            before_frame = self._fast_frame_count(camera[2])
            started = time.perf_counter()
            try:
                if intent is not None:
                    fast.pause()  # a followed seek settles paused, like the classic one
                actual = fast.seek(int(target))
            except FastReplayError as exc:
                raise RuntimeError(str(exc)) from exc
            elapsed = round((time.perf_counter() - started) * 1000.0, 1)
            self._last_seek_details = {"target_tick": int(target), "actual_tick": actual, "verified": True,
                                       "elapsed_ms": elapsed, "engine": "fast_replay", "corrections": []}
            following = self._fast_camera_after_move(camera, actual, before_frame, owner=owner)
        except BaseException:
            if intent is not None:
                self._participant_follow = None
            raise
        if following is not False:
            self._message(f"Replay tick {actual} ({elapsed:.0f} ms)."
                          + self._fast_camera_note(following))
        return dict(self._fast_demo(), tick=actual)

    def _fast_step(self, ticks):
        fast = self._fast
        camera = self._fast_camera_before_move()
        intent = camera[0]
        try:
            before_frame = self._fast_frame_count(camera[2])
            try:
                before = fast.current()["tick"]
                if not fast.paused:
                    fast.pause()
                    before = fast.current()["tick"]
                tick = fast.step(int(ticks))
            except FastReplayError as exc:
                raise RuntimeError(str(exc)) from exc
            following = self._fast_camera_after_move(camera, tick, before_frame)
        except BaseException:
            if intent is not None:
                self._participant_follow = None
            raise
        moved = tick - before
        if following is not False:
            self._message(f"Replay tick {tick}: moved {moved:+d} ticks." + self._fast_camera_note(following))
        return {"tick": tick, "requested_tick": before + int(ticks), "moved_ticks": moved}

    def _fast_seek_tick(self, target):
        """``_seek_tick`` on the stream: pause, seek and report it verified."""
        fast = self._fast
        self._recording_replay = None
        self._recording_warmup = None
        self._check_position_cancelled()
        started = time.perf_counter()
        try:
            fast.pause()
            actual = fast.seek(int(target))
        except FastReplayError as exc:
            raise RuntimeError(str(exc)) from exc
        self._last_seek_details = {"target_tick": int(target), "actual_tick": actual, "verified": True,
                                   "elapsed_ms": round((time.perf_counter() - started) * 1000.0, 1),
                                   "engine": "fast_replay", "corrections": []}
        return dict(self._fast_demo(), tick=actual)

    def set_replay_filter(self, mask):
        """Hide trooper, neutral and soul orb entities live (a mask of fast_replay.FILTERS)."""
        if isinstance(mask, bool) or not isinstance(mask, int) or mask & ~FILTER_MASK:
            raise ValueError("Unknown entity filter.")
        fast = self._require_fast()
        try:
            fast.set_filter(mask)
        except FastReplayError as exc:
            raise RuntimeError(str(exc)) from exc
        self.remember_demo_hide_mask(int(mask))
        return self.fast_replay_status()

    def set_replay_fx_filter(self, fx):
        """Send the live FX filter to the stream (a no-op without one)."""
        fast = self._fast
        if fast is None or not fast.attached:
            return None
        request = fx.server_request()
        if fast.fx_request == request:
            return None
        try:
            return fast.set_fx_filter(**request)
        except FastReplayError as exc:
            raise RuntimeError(str(exc)) from exc

    def replay_fx_list(self):
        """The stream's particle systems around the handed tick (None without a stream)."""
        fast = self._fast
        if fast is None or not fast.attached:
            return None
        try:
            return fast.fx_list()
        except FastReplayError:
            return None

    def _begin_fast_export(self, project, start, end=None):
        """Lock-step export of the shot from ``start`` (to ``end`` when a range
        export stops early): one replay record per rendered tick."""
        fast = self._fast
        stop = float(project.duration) if end is None else min(float(project.duration), float(end))
        ticks = int(math.ceil(max(0.0, stop - float(start)) * float(project.tick_rate)))
        try:
            fast.begin_export(ticks + EXPORT_MARGIN_TICKS)
        except FastReplayError as exc:
            raise RuntimeError(str(exc)) from exc
        if isinstance(self._playback_details, dict):
            self._playback_details["fast_replay_export"] = {"ticks": ticks, "margin": EXPORT_MARGIN_TICKS}

    def _end_fast_export(self):
        fast = self._fast
        try:
            if fast is None or not fast.exporting:
                return
            try:
                fast.end_export()
            except FastReplayError:
                LOG.warning("Fast Replay Engine export mode could not be turned off", exc_info=True)
        finally:
            # The take is over: the loop held by play() comes back.
            release = getattr(self, "_release_play_loop_hold", None)
            if callable(release):
                release()
