"""Desktop GUI glue connecting ExportPage's RenderQueueCard to RenderQueueEngine and DLYQUE01."""
from __future__ import annotations

from pathlib import Path
import secrets
import threading
from tkinter import filedialog

from . import cli_render, editor_publication
from .recording_session import ControllerQueueRunner
from .render_queue import QueueItemSpec, RenderQueueEngine, default_desktop_queue_dir
from .ui.render_queue_ui import RenderQueueUiActions
from .video_export import bundled_ffmpeg_path, resolve_ffmpeg, safe_stem


def _ensure_engine(app) -> RenderQueueEngine:
    engine = getattr(app, "render_queue_engine", None)
    if engine is None:
        qdir = default_desktop_queue_dir()
        engine = RenderQueueEngine([], state_path=qdir / "desktop_queue.state.json")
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
        engine = _ensure_engine(app)
        qdir = default_desktop_queue_dir()
        shots_dir = qdir / "desktop_queue.shots"
        shots_dir.mkdir(parents=True, exist_ok=True)
        item_id = f"shot-{len(engine.order) + 1:03d}-{secrets.token_hex(2)}"
        shot_file = shots_dir / f"{item_id}.dolly.json"
        proj = getattr(app, "project", None)
        if proj is not None and callable(getattr(proj, "save", None)):
            proj.save(shot_file)
        name = (getattr(proj, "name", "") or "Untitled shot") if proj is not None else "Untitled shot"
        out_raw = app.video_path.get().strip() if hasattr(app, "video_path") else ""
        out_dir = Path(out_raw).parent if out_raw else qdir
        out_path = out_dir / f"{safe_stem(name)}_{item_id}.mp4"
        fps = int(app.video_fps.get()) if hasattr(app, "video_fps") else 60
        mode = "stage" if getattr(getattr(app, "controller", None), "_stage_map", None) else "replay"
        layers: list[str] = []
        if getattr(app, "video_layer_world", None) and app.video_layer_world.get():
            layers.append("world")
        if getattr(app, "video_layer_players", None) and app.video_layer_players.get():
            layers.append("players")
        if getattr(app, "video_layer_effects", None) and app.video_layer_effects.get():
            layers.append("effects")
        if getattr(app, "video_layer_sky", None) and app.video_layer_sky.get():
            layers.append("sky")
        spec = QueueItemSpec(
            item_id=item_id,
            shot_path=shot_file,
            output_path=out_path,
            shot_name=name,
            kind="shot",
            mode=mode,
            fps=fps,
            depth=bool(getattr(app, "video_depth", None) and app.video_depth.get()),
            depth_exr=bool(getattr(app, "video_depth_exr", None) and app.video_depth_exr.get()),
            layers=tuple(layers),
        )
        engine.add_item(spec)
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
            manifest = cli_render.load_manifest(Path(raw))
            qdir = default_desktop_queue_dir()
            engine = RenderQueueEngine(
                manifest.items,
                state_path=qdir / "desktop_queue.state.json",
            )
            app.render_queue_engine = engine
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
            cli_render.save_manifest(Path(raw), [engine.specs[i] for i in engine.order])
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

        def _post_sync() -> None:
            try:
                if app.root.winfo_exists():
                    app.root.after(0, lambda: _sync(app))
            except Exception:
                pass

        def _worker() -> None:
            runner = ControllerQueueRunner(
                app.controller,
                ffmpeg_path=Path(ffmpeg) if ffmpeg else None,
            )
            try:
                runner.run_queue(engine, on_update=lambda _eng: _post_sync())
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
        engine.cancel_all()
        try:
            app._stop_video_recording(cancel=True)
        except Exception:
            pass
        app.status_text.set("Render queue cancelled.")
        _sync(app)

    def move_up(item_id: str) -> None:
        engine = _ensure_engine(app)
        idx = engine.order.index(item_id) if item_id in engine.order else -1
        if idx > 0:
            engine.move_item(item_id, idx - 1)
            _sync(app)

    def move_down(item_id: str) -> None:
        engine = _ensure_engine(app)
        idx = engine.order.index(item_id) if item_id in engine.order else -1
        if 0 <= idx < len(engine.order) - 1:
            engine.move_item(item_id, idx + 1)
            _sync(app)

    def skip_item(item_id: str) -> None:
        engine = _ensure_engine(app)
        engine.skip_item(item_id)
        _sync(app)

    def retry_item(item_id: str) -> None:
        engine = _ensure_engine(app)
        engine.retry_item(item_id)
        _sync(app)

    def remove_item(item_id: str) -> None:
        engine = _ensure_engine(app)
        engine.remove_item(item_id)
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
