"""Tk-free synchronous take executor and live queue runner (Drop 3: C4-3).

Extracts the recording/take orchestration loop from Tkinter callbacks so both
the desktop Export Render Queue and headless ``dolly-render --live`` share one
crash-safe execution engine with zero GUI widget dependency.
"""
from __future__ import annotations

from collections.abc import Callable
import copy
import logging
from pathlib import Path
import threading
import time
from typing import Any

from . import render_history
from .path import Project
from .render_queue import QueueItemSpec, RenderQueueEngine
from .ui.layer_pipeline import recover_export_failure
from .video_export import ACTIVE_STATES, TERMINAL_STATES, VideoExport, VideoOptions

LOG = logging.getLogger("dolly")


def _extract_passes(spec: QueueItemSpec) -> tuple[bool, bool, tuple[str, ...], bool, bool]:
    pset = {str(p).lower() for p in spec.passes}
    depth_exr = "depth_exr" in pset
    depth = depth_exr or ("depth" in pset)
    layers = tuple(name for name in ("world", "players", "npcs", "effects", "sky") if name in pset)
    audio = "audio" in pset
    cam_track = "camera_track" in pset
    return depth, depth_exr, layers, audio, cam_track


def build_video_options_for_spec(
    spec: QueueItemSpec,
    *,
    ffmpeg_path: str | Path | None = None,
    completed_passes: set[str] | None = None,
) -> VideoOptions:
    done = completed_passes or set()
    depth, depth_exr, layers, audio, cam_track = _extract_passes(spec)
    remaining_layers = tuple(l for l in layers if l not in done)
    ov = spec.overrides or {}
    bitrate = int(ov.get("bitrate", 20_000_000))
    speed = float(ov.get("speed", 1.0))
    fixed_step = bool(ov.get("fixed_step", True))
    game_audio = bool(getattr(spec, "game_audio", False) or ov.get("game_audio", False))
    reconstructed_audio = bool(
        getattr(spec, "reconstructed_audio", False) or ov.get("reconstructed_audio", False)
    )
    shutter_samples = int(spec.shutter_samples or 1) if fixed_step else 1
    container = str(ov.get("container", spec.output_path.suffix.lstrip(".") or "mp4")).lower()
    if container not in ("mp4", "mkv", "mov"):
        container = "mp4"
    return VideoOptions(
        path=spec.output_path,
        fps=int(spec.fps),
        bitrate=bitrate,
        codec=str(spec.codec or "auto"),
        ffmpeg_path=str(ffmpeg_path) if ffmpeg_path else None,
        fixed_step=fixed_step,
        speed=speed,
        depth=depth and ("depth" not in done and "depth_exr" not in done),
        depth_exr=depth_exr and ("depth_exr" not in done),
        layers=remaining_layers,
        camera_track=cam_track and ("camera_track" not in done),
        bundle_audio=(audio or game_audio or reconstructed_audio) and ("audio" not in done),
        container=container,
        shutter_samples=shutter_samples,
        shutter_angle=int(spec.shutter_angle or 180),
        write_timing_sidecar=bool(ov.get("write_timing_sidecar", False)),
        save_project_copy=bool(ov.get("save_project_copy", False)),
    ).validated()


class RecordingSession:
    """Tk-free synchronous take driver over Controller + VideoExport."""

    def __init__(
        self,
        controller,
        video_export: VideoExport,
        *,
        ffmpeg_path: str | Path | None = None,
        game_path: str | Path | None = None,
        poll_interval_s: float = 0.05,
        take_timeout_s: float = 7200.0,
    ) -> None:
        self.controller = controller
        self.video_export = video_export
        self.ffmpeg_path = ffmpeg_path
        self.game_path = Path(game_path) if game_path else None
        self.poll_interval_s = max(0.01, float(poll_interval_s))
        self.take_timeout_s = max(5.0, float(take_timeout_s))

    def _resolve_game_executable(self, spec: QueueItemSpec) -> Path | None:
        raw = self.game_path or (spec.overrides or {}).get("game_path")
        if not raw:
            raw = getattr(self.controller, "_game", None)
        if not raw:
            session = getattr(self.controller, "_session", None)
            raw = getattr(session, "executable", None) if session is not None else None
        if not raw:
            return None
        candidate = Path(raw)
        if candidate.is_file():
            return candidate
        try:
            from .install import validate_game
            return validate_game(candidate).executable
        except Exception:
            return candidate

    def _create_audio_capture(
        self,
        spec: QueueItemSpec,
        options: VideoOptions,
        project: Project,
        *,
        game_audio: bool,
        reconstructed: bool,
    ):
        if not (game_audio or reconstructed):
            return None
        bridge_fn = getattr(self.controller, "_native_bridge", None)
        bridge = bridge_fn() if callable(bridge_fn) else None
        if bridge is None:
            return None
        game_exe = self._resolve_game_executable(spec)
        if game_exe is None:
            return None
        pid_fn = getattr(self.controller, "game_pid", None)
        game_pid = int(pid_fn() or 0) if callable(pid_fn) else 0
        if not options.fixed_step and game_pid <= 0:
            return None
        from .clip_audio import ClipAudioCapture
        use_folder = bool(
            options.depth or options.layers or options.bundle_audio
            or (options.aov_profile.any_enabled() and not options.aov_pass)
        )
        color_video = (
            options.path.with_suffix("") / options.path.name
            if use_folder else options.path
        )
        take_start = float(spec.trim_in_s) if spec.trim_in_s is not None else 0.0
        start_engine_seconds = (
            float(project.start_tick) / float(project.tick_rate) + take_start
            if getattr(project, "tick_rate", 0) else None
        )
        shutter_plan = options.shutter_plan
        return ClipAudioCapture(
            color_video,
            game_audio=game_audio,
            reconstructed=reconstructed,
            bridge=bridge,
            game=game_exe,
            game_pid=game_pid,
            controller=self.controller,
            movie_fps=options.fps * shutter_plan.sub_steps,
            fixed_step=options.fixed_step,
            speed=options.speed if options.fixed_step else 1.0,
            start_engine_seconds=start_engine_seconds,
        )

    def _execute_film_stitch(
        self,
        spec: QueueItemSpec,
        *,
        on_progress: Callable[[str, int, float], None] | None = None,
        on_pass_done: Callable[[str], None] | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict[str, Any]:
        from . import film as film_mod
        from . import film_export

        ov = spec.overrides or {}
        payload = ov.get("film_stitch")
        if not isinstance(payload, dict):
            raise ValueError(f"Queue item '{spec.item_id}' missing overrides['film_stitch'] payload.")
        clips = payload.get("clips")
        if not isinstance(clips, list) or not clips:
            raise ValueError(f"Queue item '{spec.item_id}' has no clips to stitch.")

        film_obj = None
        film_dict = payload.get("film_dict")
        if isinstance(film_dict, dict):
            try:
                film_obj = film_mod.Film.from_dict(film_dict)
            except Exception as exc:
                LOG.warning("Film stitch metadata parse skipped: %s", exc)

        def _heartbeat(frac: float) -> None:
            if on_progress is not None:
                on_progress("stitch", 0, max(0.0, min(1.0, float(frac))))

        result = film_export.stitch_film_outputs(
            clips,
            spec.output_path,
            fps=int(payload.get("fps", spec.fps) or spec.fps),
            codec=str(payload.get("codec", spec.codec) or spec.codec),
            resolution=str(payload.get("resolution", spec.resolution) or spec.resolution),
            ffmpeg_path=self.ffmpeg_path,
            export_otio=bool(payload.get("export_otio", True)),
            export_edl=bool(payload.get("export_edl", True)),
            film=film_obj,
            on_progress=_heartbeat,
            cancel_event=cancel_event,
        )
        if isinstance(result, dict) and result.get("state") == "completed":
            if on_pass_done is not None:
                on_pass_done("stitch")
        return result

    def execute_item(
        self,
        spec: QueueItemSpec,
        *,
        completed_passes: set[str] | None = None,
        on_progress: Callable[[str, int, float], None] | None = None,
        on_pass_done: Callable[[str], None] | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict[str, Any]:
        """Run one validated queue item synchronously without mutating its .dolly.json."""
        if spec.kind == "film_stitch":
            return self._execute_film_stitch(
                spec,
                on_progress=on_progress,
                on_pass_done=on_pass_done,
                cancel_event=cancel_event,
            )

        if spec.shot_path is None:
            raise ValueError(f"Queue item '{spec.item_id}' has no shot_path.")
        project = copy.deepcopy(Project.load(spec.shot_path))
        spec.output_path.parent.mkdir(parents=True, exist_ok=True)
        options = build_video_options_for_spec(
            spec, ffmpeg_path=self.ffmpeg_path, completed_passes=completed_passes
        )
        done_passes = set(completed_passes or ())
        if "color" in done_passes and spec.output_path.is_file() and not options.layers:
            return {"state": "completed", "output_path": str(spec.output_path), "resumed_skip": True}

        # Multi-shot film items hot-switch the live game session across Replay/Stage before recording.
        if spec.kind == "film_shot":
            switch_fn = getattr(self.controller, "switch_session_for_shot", None)
            if callable(switch_fn):
                if on_progress is not None:
                    on_progress("switching", 0, 0.0)
                raw_stage_map = (spec.overrides or {}).get("stage_map")
                stage_map = raw_stage_map if raw_stage_map else ("dl_midtown" if spec.mode == "stage" else None)
                switch_fn(
                    target_mode=spec.mode,
                    demo_path=spec.demo_path,
                    stage_map=stage_map,
                    cancel_event=cancel_event,
                )
                if cancel_event is not None and cancel_event.is_set():
                    return {"state": "cancelled", "output_path": str(spec.output_path)}
                if spec.mode == "stage":
                    bridge_fn = getattr(self.controller, "_native_bridge", None)
                    bridge = bridge_fn() if callable(bridge_fn) else None
                    if bridge is not None:
                        sb_fn = getattr(bridge, "configure_scene_sandbox", None)
                        if callable(sb_fn) and getattr(project, "objects", None):
                            try:
                                sb_fn(project.objects, active=True, selected=-1, cache_dir="")
                            except Exception:
                                pass
                        fx_fn = getattr(bridge, "configure_stage_fx", None)
                        fx_cues = (getattr(project, "anim_timeline", None) or {}).get("fx") or ()
                        if callable(fx_fn) and fx_cues:
                            try:
                                fx_fn(fx_cues)
                            except Exception:
                                pass

        # Guard resolution mismatch when explicitly requested on a live client.
        if spec.resolution:
            status = self.controller.status() or {}
            cw, ch = status.get("width"), status.get("height")
            if cw and ch and f"{cw}x{ch}".lower() != spec.resolution.strip().lower():
                raise ValueError(
                    f"Item '{spec.item_id}' requests {spec.resolution}, but active game client is {cw}x{ch}."
                )

        started = time.monotonic()
        audio_capture = None
        ov = spec.overrides or {}
        want_game_audio = bool(getattr(spec, "game_audio", False) or ov.get("game_audio", False))
        want_reconstructed = bool(
            getattr(spec, "reconstructed_audio", False) or ov.get("reconstructed_audio", False)
        )
        if getattr(self.controller, "_stage_map", None):
            want_reconstructed = False
        if (want_game_audio or want_reconstructed) and "audio" not in done_passes:
            audio_capture = self._create_audio_capture(
                spec, options, project,
                game_audio=want_game_audio,
                reconstructed=want_reconstructed,
            )
        def _stop_video_and_audio() -> None:
            nonlocal audio_capture
            try:
                self.video_export.stop(cancel=True)
            finally:
                if audio_capture is not None:
                    ac, audio_capture = audio_capture, None
                    try:
                        ac.cancel()
                    except Exception as exc:
                        LOG.warning("Queue audio cancel skipped: %s", exc)

        try:
            if audio_capture is not None:
                audio_capture.start()
            start_kwargs: dict[str, Any] = {"project": project, "frozen": False}
            if audio_capture is not None:
                start_kwargs["before_record"] = audio_capture.start_movie
            try:
                self.video_export.start(options, **start_kwargs)
            except TypeError:
                start_kwargs.pop("before_record", None)
                self.video_export.start(options, **start_kwargs)
            play_window = None
            if spec.trim_in_s is not None and spec.trim_out_s is not None:
                play_window = (float(spec.trim_in_s), float(spec.trim_out_s))
            play_fn = getattr(self.controller, "play", None)
            if callable(play_fn):
                try:
                    play_fn(project, window=play_window)
                except TypeError:
                    play_fn(project)

            deadline = started + self.take_timeout_s
            saw_ctrl_playing = False
            saw_frames = False
            while True:
                if cancel_event is not None and cancel_event.is_set():
                    recover_export_failure(
                        _stop_video_and_audio,
                        self.controller.stop,
                        lambda: getattr(self.controller, "reset_layer_modes", lambda: None)(),
                    )
                    return {"state": "cancelled", "output_path": str(spec.output_path)}

                st = self.video_export.status() or {}
                state = str(st.get("state", "idle"))
                frames = int(st.get("frames_written", 0) or 0)
                ctrl_st = self.controller.status() if callable(getattr(self.controller, "status", None)) else {}
                playing_now = bool((ctrl_st or {}).get("playing", False))
                shot_finished = bool((ctrl_st or {}).get("shot_finished", False))
                if playing_now:
                    saw_ctrl_playing = True
                if frames > 0:
                    saw_frames = True
                total_est = max(1, int(round(project.duration * options.fps / max(options.speed, 1e-3))))
                frac = min(0.99, frames / total_est)
                if on_progress is not None:
                    on_progress("color", frames, frac)

                playback_ended = (
                    (saw_ctrl_playing and not playing_now)
                    or (shot_finished and saw_frames and not playing_now)
                )
                if state == "completed" or (playback_ended and state != "starting"):
                    final = self.video_export.stop(cancel=False) or st
                    if str(final.get("state") or "") in ("failed", "cancelled"):
                        raise RuntimeError(str(final.get("error") or f"Take ended with state={final.get('state')}"))
                    if audio_capture is not None:
                        folder = audio_capture.finish(final)
                        finished_video = getattr(audio_capture, "video", None)
                        audio_capture = None
                        if folder:
                            final = {**final, "reconstructed_folder": str(folder)}
                        mux_bundled = getattr(self.video_export, "mux_bundled_anim_audio", None)
                        if callable(mux_bundled):
                            final = mux_bundled(final, finished_video)
                        if on_pass_done is not None:
                            on_pass_done("audio")
                    try:
                        from .video_export import finalize_take_sidecar
                        take_folder = getattr(self.video_export, "_layer_folder", None)
                        if take_folder is None:
                            cand_folder = spec.output_path.with_suffix("")
                            if cand_folder.is_dir():
                                take_folder = cand_folder
                        finalize_take_sidecar(
                            spec.output_path,
                            folder=take_folder,
                            keep_timing_sidecar=bool(options.write_timing_sidecar),
                            project=project,
                            save_project_copy=bool(options.save_project_copy),
                        )
                    except Exception as exc:
                        LOG.warning("Queue sidecar finalize skipped: %s", exc)
                    if on_pass_done is not None:
                        on_pass_done("color")
                    break
                if state in ("failed", "cancelled"):
                    raise RuntimeError(str(st.get("error") or f"Take ended with state={state}"))
                if time.monotonic() > deadline:
                    raise TimeoutError(f"Render take timed out after {self.take_timeout_s:.0f}s.")
                time.sleep(self.poll_interval_s)

            # Persist completed take to render history if controller supports it.
            recorder_hist = getattr(self.controller, "record_demo_render_take", None)
            if callable(recorder_hist):
                entry = render_history.sanitize_entry({
                    "codec": options.codec,
                    "passes": list(spec.passes),
                    "fps": options.fps,
                    "shutter_samples": options.shutter_samples,
                    "shutter_angle": options.shutter_angle,
                    "resolution": spec.resolution,
                    "output_path": str(spec.output_path),
                    "shot_name": spec.shot_name,
                })
                try:
                    recorder_hist(entry)
                except Exception as exc:
                    LOG.warning("Queue history record skipped: %s", exc)

            return {
                "state": "completed",
                "output_path": str(spec.output_path),
                "duration_s": round(time.monotonic() - started, 3),
            }
        except Exception:
            recover_export_failure(
                _stop_video_and_audio,
                self.controller.stop,
                lambda: getattr(self.controller, "reset_layer_modes", lambda: None)(),
            )
            raise


class ControllerQueueRunner:
    """Drives a RenderQueueEngine end-to-end using a pluggable item executor."""

    def __init__(
        self,
        engine: RenderQueueEngine,
        executor: Callable[..., dict[str, Any]],
        *,
        on_state_change: Callable[[RenderQueueEngine], None] | None = None,
        stop_on_error: bool = False,
    ) -> None:
        self.engine = engine
        self.executor = executor
        self.on_state_change = on_state_change
        self.stop_on_error = stop_on_error
        self._cancel_event = threading.Event()

    def _notify(self) -> None:
        if self.on_state_change is not None:
            try:
                self.on_state_change(self.engine)
            except Exception as exc:
                LOG.warning("Render queue state listener error: %s", exc)

    def cancel(self) -> None:
        self._cancel_event.set()
        self.engine.cancel_all()
        self._notify()

    def run_all(self) -> int:
        """Execute all runnable items respecting Pause, Skip, Retry, and DAG deps.

        Returns 0 when no items failed, 4 on runtime failure, 130 on cancel.
        """
        self._cancel_event.clear()
        if self.engine.status == "paused_after_crash":
            # Never auto-resume after a crash without explicit engine.resume().
            self._notify()
            return 0

        failed_any = False
        while True:
            if self._cancel_event.is_set() or self.engine.status in ("paused", "pausing", "cancelled"):
                break
            nxt = self.engine.next_runnable_item_id()
            if nxt is None:
                break
            spec = self.engine.specs[nxt]
            st = self.engine.mark_preparing(nxt)
            self._notify()
            done_passes = set(st.checkpoint.completed_passes)
            self.engine.mark_running(nxt, output_dir=str(spec.output_path.with_suffix("")))
            self._notify()

            def _on_prog(phase: str, frame: int, frac: float, _iid: str = nxt) -> None:
                self.engine.update_progress(_iid, phase=phase, frame=frame, fraction=frac)
                self._notify()

            def _on_pass(pname: str, _iid: str = nxt) -> None:
                self.engine.update_progress(_iid, completed_pass=pname, force_persist=True)
                self._notify()

            try:
                res = self.executor(
                    spec,
                    completed_passes=done_passes,
                    on_progress=_on_prog,
                    on_pass_done=_on_pass,
                    cancel_event=self._cancel_event,
                )
            except KeyboardInterrupt:
                self.engine.cancel_all()
                self._notify()
                return 130
            except Exception as exc:
                failed_any = True
                self.engine.mark_failed(nxt, str(exc) or exc.__class__.__name__)
                self._notify()
                if self.stop_on_error:
                    break
                continue

            if isinstance(res, dict) and res.get("state") == "cancelled":
                self.engine.cancel_all()
                self._notify()
                return 130
            if isinstance(res, dict) and res.get("state") == "failed":
                failed_any = True
                self.engine.mark_failed(nxt, str(res.get("error") or "Render failed"))
                self._notify()
                if self.stop_on_error:
                    break
                continue

            cur_st = self.engine.items.get(nxt)
            if cur_st is not None and cur_st.status in ("skipped", "cancelled"):
                self._notify()
                continue
            out_final = str((res or {}).get("output_path") or spec.output_path)
            self.engine.mark_completed(nxt, output_final=out_final)
            self._notify()

        self._notify()
        if self.engine.status == "cancelled":
            return 130
        if failed_any or any(self.engine.items[i].status == "failed" for i in self.engine.order):
            return 4
        return 0


__all__ = (
    "ControllerQueueRunner",
    "RecordingSession",
    "build_video_options_for_spec",
)
