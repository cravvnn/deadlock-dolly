"""Desktop GUI glue connecting ExportPage's RenderQueueCard to RenderQueueEngine and DLYQUE01."""
from __future__ import annotations

from pathlib import Path
import secrets
import threading
from tkinter import filedialog

from . import cli_render, editor_publication, shutter
from .recording_session import ControllerQueueRunner, RecordingSession
from .render_queue import QueueItemSpec, RenderQueueEngine, default_desktop_queue_dir
from .ui.render_queue_ui import RenderQueueUiActions
from .video_export import (
    CODEC_BY_KEY,
    CODEC_LABEL_TO_KEY,
    DEFAULT_CODEC_KEY,
    bundled_ffmpeg_path,
    resolve_container,
    resolve_ffmpeg,
    safe_stem,
)


def _desktop_manifest_path() -> Path:
    return default_desktop_queue_dir() / "desktop_queue.json"


def _spec_from_cli_item(item) -> QueueItemSpec:
    ov = dict(item.overrides or {})
    return QueueItemSpec(
        item_id=item.item_id,
        shot_path=item.shot_path,
        output_path=item.output_path,
        shot_name=item.shot_name,
        kind=item.kind,
        demo_path=item.demo_path,
        codec=item.codec,
        fps=item.fps,
        shutter_samples=item.shutter_samples,
        shutter_angle=item.shutter_angle,
        resolution=item.resolution,
        passes=tuple(item.passes),
        depends_on=tuple(item.depends_on),
        priority_group=item.priority_group,
        max_retries=item.max_retries,
        trim_in_s=item.trim_in_s,
        trim_out_s=item.trim_out_s,
        overrides=ov,
        enabled=item.enabled,
        film_path=item.film_path,
        game_audio=bool(ov.get("game_audio", False)),
        reconstructed_audio=bool(ov.get("reconstructed_audio", False)),
    )


def _persist_desktop_specs(engine: RenderQueueEngine) -> None:
    try:
        cli_render.save_queue_manifest(
            _desktop_manifest_path(),
            [engine.specs[i] for i in engine.order if i in engine.specs],
        )
    except Exception:
        pass


def _ensure_engine(app) -> RenderQueueEngine:
    engine = getattr(app, "render_queue_engine", None)
    if engine is None:
        qdir = default_desktop_queue_dir()
        manifest_path = _desktop_manifest_path()
        specs: list[QueueItemSpec] = []
        if manifest_path.is_file():
            try:
                loaded = cli_render.load_queue_manifest(manifest_path)
                specs = [_spec_from_cli_item(it) for it in loaded.items]
            except Exception:
                specs = []
        engine = RenderQueueEngine(specs, state_path=qdir / "desktop_queue.state.json")
        app.render_queue_engine = engine
    return engine


def _sync(app) -> None:
    engine = _ensure_engine(app)
    card = getattr(app, "render_queue_card", None)
    if card is not None:
        try:
            card.refresh(engine)
        except Exception:
            pass
    try:
        bridge = app.controller._native_bridge() if hasattr(app, "controller") else None
        editor_publication.publish_render_queue(app, bridge=bridge, force=True)
    except Exception:
        pass


def build_render_queue_actions(app) -> RenderQueueUiActions:
    """Attach render-queue callbacks to *app* and return actions for RenderQueueCard."""

    def add_current() -> None:
        proj = getattr(app, "project", None)
        is_playable = bool(
            proj is not None
            and callable(getattr(proj, "is_playable_shot", None))
            and proj.is_playable_shot()
        )
        duration = float(getattr(proj, "duration", 0.0) or 0.0) if proj is not None else 0.0
        keyframes = list(getattr(proj, "keyframes", ()) or ()) if proj is not None else []
        if not (is_playable and len(keyframes) >= 2 and duration > 0.05):
            msg = "Add at least 2 camera keyframes with non-zero duration before adding a shot to the Render Queue."
            if hasattr(app, "status_text"):
                app.status_text.set(msg)
            if callable(getattr(app, "_error", None)):
                app._error("Render Queue", ValueError(msg))
            return
        engine = _ensure_engine(app)
        qdir = default_desktop_queue_dir()
        shots_dir = qdir / "desktop_queue.shots"
        shots_dir.mkdir(parents=True, exist_ok=True)
        item_id = f"shot-{len(engine.order) + 1:03d}-{secrets.token_hex(2)}"
        shot_file = shots_dir / f"{item_id}.dolly.json"
        if proj is not None and callable(getattr(proj, "save", None)):
            proj.save(shot_file)
        name = (getattr(proj, "name", "") or "Untitled shot") if proj is not None else "Untitled shot"
        out_raw = app.video_path.get().strip() if hasattr(app, "video_path") else ""
        out_dir = Path(out_raw).parent if out_raw else qdir
        fps = int(app.video_fps.get()) if hasattr(app, "video_fps") else 60
        mode = "stage" if getattr(getattr(app, "controller", None), "_stage_map", None) else "replay"
        fixed_step = (
            bool(app.video_fixed_step.get())
            if getattr(app, "video_fixed_step", None) is not None else True
        )
        raw_speed = (
            app.video_export_speed.get()
            if getattr(app, "video_export_speed", None) is not None else 1.0
        )
        try:
            speed = float(raw_speed)
            if not (0.05 <= speed <= 4.0):
                speed = 1.0
        except (TypeError, ValueError):
            speed = 1.0
        raw_shutter = (
            app.video_shutter_samples.get()
            if getattr(app, "video_shutter_samples", None) is not None else 1
        )
        raw_angle = (
            app.video_shutter_angle.get()
            if getattr(app, "video_shutter_angle", None) is not None else 180
        )
        shutter_samples = shutter.parse_samples(raw_shutter) if fixed_step else 1
        shutter_angle = shutter.parse_angle(raw_angle)
        codec = DEFAULT_CODEC_KEY
        if getattr(app, "video_codec", None) is not None:
            raw_codec = str(app.video_codec.get() or "").strip()
            codec = CODEC_LABEL_TO_KEY.get(
                raw_codec, raw_codec if raw_codec in CODEC_BY_KEY else DEFAULT_CODEC_KEY
            )
        raw_container = (
            str(app.video_container.get() or "").strip().lower()
            if getattr(app, "video_container", None) is not None else None
        )
        configured_ffmpeg = (
            (app.ffmpeg_path.get().strip() or None)
            if getattr(app, "ffmpeg_path", None) is not None else None
        )
        has_ffmpeg = bool(resolve_ffmpeg(configured_ffmpeg) or bundled_ffmpeg_path())
        resolved_container = resolve_container(codec, raw_container, ffmpeg_available=has_ffmpeg)
        out_path = out_dir / f"{safe_stem(name)}_{item_id}.{resolved_container}"
        game_audio = bool(
            getattr(app, "video_game_audio", None) and app.video_game_audio.get()
        )
        reconstructed_audio = (
            False if mode == "stage"
            else bool(
                getattr(app, "video_reconstructed_audio", None)
                and app.video_reconstructed_audio.get()
            )
        )
        passes: list[str] = ["color"]
        if getattr(app, "video_depth", None) and app.video_depth.get():
            passes.append("depth")
        if getattr(app, "video_depth_exr", None) and app.video_depth_exr.get():
            passes.append("depth_exr")
        if getattr(app, "video_layer_world", None) and app.video_layer_world.get():
            passes.append("world")
        if getattr(app, "video_layer_players", None) and app.video_layer_players.get():
            passes.append("players")
        if getattr(app, "video_layer_effects", None) and app.video_layer_effects.get():
            passes.append("effects")
        if getattr(app, "video_layer_sky", None) and app.video_layer_sky.get():
            passes.append("sky")
        if game_audio or reconstructed_audio:
            passes.append("audio")
        overrides = {
            "write_timing_sidecar": bool(
                getattr(app, "video_timing_sidecar", None) and app.video_timing_sidecar.get()
            ),
            "save_project_copy": bool(
                getattr(app, "video_save_project", None) and app.video_save_project.get()
            ),
            "fixed_step": fixed_step,
            "speed": speed,
            "container": resolved_container,
            "game_audio": game_audio,
            "reconstructed_audio": reconstructed_audio,
        }
        spec = QueueItemSpec(
            item_id=item_id,
            shot_path=shot_file,
            output_path=out_path,
            shot_name=name,
            kind="shot",
            mode=mode,
            codec=codec,
            fps=fps,
            shutter_samples=shutter_samples,
            shutter_angle=shutter_angle,
            passes=tuple(passes),
            overrides=overrides,
            game_audio=game_audio,
            reconstructed_audio=reconstructed_audio,
        )
        engine.add_item(spec)
        _persist_desktop_specs(engine)
        app.status_text.set(f"Added {name} to render queue ({len(engine.order)} total).")
        _sync(app)

    def load_manifest() -> None:
        raw = filedialog.askopenfilename(
            title="Load render queue manifest",
            filetypes=[("JSON queue manifest", "*.json"), ("All files", "*.*")],
            parent=app.root,
        )
        if not raw:
            return
        try:
            manifest = cli_render.load_queue_manifest(Path(raw))
            specs = [_spec_from_cli_item(it) for it in manifest.items]
            qdir = default_desktop_queue_dir()
            engine = RenderQueueEngine(
                specs,
                state_path=qdir / "desktop_queue.state.json",
            )
            app.render_queue_engine = engine
            _persist_desktop_specs(engine)
            app.status_text.set(f"Loaded {len(engine.order)} queued shot(s) from {Path(raw).name}.")
            _sync(app)
        except Exception as exc:
            app._error("Load render queue", exc)

    def save_manifest() -> None:
        engine = _ensure_engine(app)
        raw = filedialog.asksaveasfilename(
            title="Save render queue manifest",
            defaultextension=".json",
            filetypes=[("JSON queue manifest", "*.json")],
            parent=app.root,
        )
        if not raw:
            return
        try:
            cli_render.save_queue_manifest(Path(raw), [engine.specs[i] for i in engine.order])
            app.status_text.set(f"Saved render queue ({len(engine.order)} items) to {Path(raw).name}.")
        except Exception as exc:
            app._error("Save render queue", exc)

    def start_or_resume() -> None:
        engine = _ensure_engine(app)
        if getattr(app, "_render_queue_thread", None) and app._render_queue_thread.is_alive():
            engine.resume()
            _sync(app)
            return
        if engine.status in ("paused", "paused_after_crash", "cancelled", "faulted"):
            engine.resume()
        if not engine.order:
            app.status_text.set("Render queue is empty; add a shot first.")
            return
        ffmpeg = resolve_ffmpeg(app.ffmpeg_path.get().strip() or None) or bundled_ffmpeg_path()
        raw_game = app.game_path.get().strip() if hasattr(app, "game_path") else ""
        game_path = Path(raw_game) if raw_game else None

        def _post_sync() -> None:
            try:
                if app.root.winfo_exists():
                    app.root.after(0, lambda: _sync(app))
            except Exception:
                pass

        def _worker() -> None:
            session = RecordingSession(
                app.controller,
                app.video_export,
                ffmpeg_path=Path(ffmpeg) if ffmpeg else None,
                game_path=game_path,
            )
            runner = ControllerQueueRunner(
                engine,
                session.execute_item,
                on_state_change=lambda _eng: _post_sync(),
            )
            app._render_queue_runner = runner
            try:
                runner.run_all()
            finally:
                _post_sync()

        t = threading.Thread(target=_worker, name="dolly-render-queue", daemon=True)
        app._render_queue_thread = t
        t.start()
        app.status_text.set("Render queue running…")
        _sync(app)

    def pause() -> None:
        engine = _ensure_engine(app)
        engine.request_pause()
        app.status_text.set("Render queue pausing after active shot.")
        _sync(app)

    def retry_failed() -> None:
        engine = _ensure_engine(app)
        count = engine.retry_all_failed()
        app.status_text.set(f"Re-queued {count} failed/interrupted item(s).")
        _sync(app)

    def cancel_all() -> None:
        engine = _ensure_engine(app)
        runner = getattr(app, "_render_queue_runner", None)
        if runner is not None and callable(getattr(runner, "cancel", None)):
            runner._cancel_event.set()
        try:
            app._stop_video_recording(cancel=True)
        except Exception:
            pass
        engine.cancel_all()
        app.status_text.set("Render queue cancelled.")
        _sync(app)

    def move_up(item_id: str) -> None:
        engine = _ensure_engine(app)
        if engine.move_item(item_id, -1):
            _persist_desktop_specs(engine)
            _sync(app)

    def move_down(item_id: str) -> None:
        engine = _ensure_engine(app)
        if engine.move_item(item_id, 1):
            _persist_desktop_specs(engine)
            _sync(app)

    def skip_item(item_id: str) -> None:
        engine = _ensure_engine(app)
        if item_id == engine.active_item_id():
            try:
                app._stop_video_recording(cancel=True)
            except Exception:
                pass
        engine.skip_item(item_id)
        _sync(app)

    def retry_item(item_id: str) -> None:
        engine = _ensure_engine(app)
        engine.retry_item(item_id)
        _sync(app)

    def remove_item(item_id: str) -> None:
        engine = _ensure_engine(app)
        if engine.remove_item(item_id):
            _persist_desktop_specs(engine)
            _sync(app)

    app._refresh_render_queue_ui = lambda: _sync(app)
    app._queue_add_current_shot = add_current
    app._queue_start_runner = start_or_resume
    app._queue_cancel_all = cancel_all
    app._queue_skip_active = skip_item

    return RenderQueueUiActions(
        add_current=add_current,
        load_manifest=load_manifest,
        save_manifest=save_manifest,
        start_or_resume=start_or_resume,
        pause=pause,
        retry_failed=retry_failed,
        cancel_all=cancel_all,
        move_up=move_up,
        move_down=move_down,
        skip_item=skip_item,
        retry_item=retry_item,
        remove_item=remove_item,
    )
