"""Desktop wiring for high-resolution stills (see ``dolly.screenshot``).

A still reuses the layered export pipeline: a lossless color take with depth,
then the native players capture. The hooks here only redirect the pieces that
differ for a still (the camera project, the players finish step and the final
assembly), so the video export paths are unchanged.
"""
from __future__ import annotations

import copy
from dataclasses import replace
import logging
from pathlib import Path
import time
import tkinter as tk
from tkinter import ttk

from . import player_layer, screenshot
from .display import client_size, focus_window
from .replays import parse_launch_options
from .video_export import (ACTIVE_STATES, BITRATE_PRESETS, VideoOptions, bundled_ffmpeg_path,
                           default_ffmpeg_path, resolve_ffmpeg)

LOG = logging.getLogger(__name__)


def init(app) -> None:
    app._still_run = None
    app.screenshot_depth = tk.BooleanVar(value=True)
    app.screenshot_optical_samples = tk.StringVar(value="1x (Fast)")
    app.screenshot_tiled_mode = tk.StringVar(value="Window size (1x)")
    app.screenshot_ssaa = tk.StringVar(value="1x")
    app.screenshot_render_size = tk.StringVar(
        value=screenshot.render_size_label(app.launch_options.get()))
    app.screenshot_size_text = tk.StringVar(value="Game render size: launch a replay to see it.")


def build(app, *, card) -> None:
    _fill_card(app, card)


def _fill_card(app, card) -> None:
    row = card.row()
    row.label("Render size (next launch)", width=144)
    row.gap(10)
    app.screenshot_size_combo = row.widget(ttk.Combobox(row.host, textvariable=app.screenshot_render_size,
                                                        values=screenshot.RENDER_SIZE_LABELS, state="readonly",
                                                        style="Kit.TCombobox"), width="fill")
    app.screenshot_size_combo.bind("<<ComboboxSelected>>", lambda _e: render_size_changed(app))
    card.text(textvariable=app.screenshot_size_text)
    opt_row = card.row(top=8)
    opt_row.label("True-Lens DOF", width=144)
    opt_row.gap(10)
    app.screenshot_optical_combo = opt_row.widget(
        ttk.Combobox(
            opt_row.host,
            textvariable=app.screenshot_optical_samples,
            values=("1x (Fast)", "16x Optical HDR", "32x Optical HDR", "64x Optical HDR"),
            state="readonly",
            style="Kit.TCombobox",
        ),
        width="fill",
    )
    tile_row = card.row(top=8)
    tile_row.label("Tiled output", width=144)
    tile_row.gap(10)
    app.screenshot_tiled_combo = tile_row.widget(
        ttk.Combobox(
            tile_row.host,
            textvariable=app.screenshot_tiled_mode,
            values=("Window size (1x)", "3840 x 2160 (4K tiled)", "7680 x 4320 (8K tiled)", "15360 x 8640 (16K tiled)"),
            state="readonly",
            style="Kit.TCombobox",
        ),
        width="fill",
    )
    row = card.row(top=10)
    app.screenshot_depth_check = row.widget(ttk.Checkbutton(row.host, text="Include depth (EXR)",
                                                            variable=app.screenshot_depth, style="Kit.TCheckbutton"))
    row.push()
    app.screenshot_button = row.button("Take screenshot", lambda: start(app), kind="primary")
    card.page.watch_focus()


def render_size_changed(app) -> None:
    def operation():
        size = dict(screenshot.RENDER_SIZES)[app.screenshot_render_size.get()]
        text = screenshot.apply_render_size(app.launch_options.get().strip(), size)
        parse_launch_options(text)
        settings = replace(app.app_settings, launch_options=text)
        app.launch_options.set(text)
        app._persist_preferences(settings, "Render size saved. It applies the next time Dolly opens the "
                                           "replay: " + (text or "no display options"))
    app._guard("Screenshot render size", operation)


def refresh(app, ready: bool) -> None:
    button = getattr(app, "screenshot_button", None)
    if button is None:
        return
    idle = getattr(app, "_still_run", None) is None and not app._layer_queue
    for widget, state in ((button, "normal" if ready and idle else "disabled"),
                          (app.screenshot_depth_check, "normal" if idle else "disabled"),
                          (app.screenshot_size_combo, "readonly" if idle else "disabled")):
        if str(widget.cget("state")) != state:
            widget.configure(state=state)
    now = time.monotonic()
    if now - getattr(app, "_screenshot_size_checked", 0.0) < 2.0:
        return
    app._screenshot_size_checked = now
    size = client_size(app.controller.game_pid()) if ready else None
    text = ("Game render size: %d x %d. Stills are saved at this size." % size if size
            else "Game render size: launch a replay to see it.")
    if app.screenshot_size_text.get() != text:
        app.screenshot_size_text.set(text)


def _output_directory(app) -> Path:
    raw = app.video_path.get().strip() if hasattr(app, "video_path") else ""
    if raw:
        directory = Path(raw).expanduser().parent
        try:
            directory.mkdir(parents=True, exist_ok=True)
            if directory.is_dir():
                return directory
        except OSError:
            pass
    pictures = Path.home() / "Pictures"
    return pictures if pictures.is_dir() else Path.home()


def _selected_optical_and_tiled(app) -> tuple[int, tuple[int, int] | None, int]:
    """Resolve True-Lens sample count and tiled target resolution from desktop UI or Kara prefs."""
    from . import tiled_still

    prefs = getattr(app, "_optical_still_prefs", None) or {}
    if "still_samples" in prefs:
        opt_samples = int(prefs.get("still_samples", 1) or 1)
    else:
        opt_samples = 1
        if hasattr(app, "screenshot_optical_samples"):
            label = str(app.screenshot_optical_samples.get() or "")
            for n in (64, 32, 16):
                if label.startswith(f"{n}x"):
                    opt_samples = n
                    break
    tiled_target: tuple[int, int] | None = None
    if "tiled_preset" in prefs:
        t_idx = int(prefs.get("tiled_preset", 0) or 0)
        if 1 <= t_idx < len(tiled_still.TILED_STILL_PRESETS):
            tiled_target = tiled_still.TILED_STILL_PRESETS[t_idx][1]
    elif hasattr(app, "screenshot_tiled_mode"):
        label = str(app.screenshot_tiled_mode.get() or "")
        for preset_label, dims in tiled_still.TILED_STILL_PRESETS:
            if label == preset_label:
                tiled_target = dims
                break
    ssaa = int(prefs.get("ssaa", 1) or 1)
    return opt_samples, tiled_target, ssaa


def start(app, *, mode: str = "auto") -> None:
    if getattr(app, "_bone_picker_context", None):
        app.status_text.set("Finish or cancel Bone Picker before taking a screenshot.")
        return
    if (app.busy or getattr(app, "_still_run", None) is not None or app._layer_queue
            or app.video_export.status().get("state") in ACTIVE_STATES):
        app.status_text.set("Finish the current operation or recording before taking a screenshot.")
        return
    try:
        ffmpeg = resolve_ffmpeg(app.ffmpeg_path.get().strip() or None) or default_ffmpeg_path()
        if ffmpeg is None:
            raise ValueError("Screenshots need FFmpeg. Choose it under Export > FFmpeg runtime.")
        depth = bool(app.screenshot_depth.get())
        path = screenshot.default_still_path(app.project.name, _output_directory(app))
        opt_samples, tiled_target, ssaa = _selected_optical_and_tiled(app)
        want_still = (mode == "still") or (mode == "auto" and (tiled_target is not None or opt_samples > 1))
        if want_still and mode != "hero_plate":
            from . import tiled_still

            focus_window(app.controller.game_pid())
            if tiled_target is not None or opt_samples > 1:
                out_dir = path.parent / path.stem

                def _run_advanced():
                    if tiled_target is not None:
                        return tiled_still.capture_tiled_still(
                            app.controller,
                            out_dir,
                            target_w=tiled_target[0],
                            target_h=tiled_target[1],
                            ffmpeg_path=Path(ffmpeg),
                            ssaa=ssaa,
                            write_exr=depth,
                        )
                    from . import optical_dof as odof_mod
                    dof = getattr(getattr(app, "project", None), "optical_dof", None)
                    if not isinstance(dof, odof_mod.OpticalDof):
                        dof = odof_mod.OPTICAL_DOF_DEFAULT
                    return tiled_still.capture_optical_still(
                        app.controller,
                        out_dir,
                        ffmpeg_path=Path(ffmpeg),
                        samples=opt_samples,
                        aperture_fstop=float(dof.aperture_fstop),
                        focal_length_mm=float(dof.focal_length_mm),
                        focus_distance=float(dof.focus_distance),
                        blades=int(dof.blades),
                        anamorphic_squeeze=float(dof.anamorphic_squeeze),
                    )

                def _done(result):
                    app.status_text.set(f"Saved still to {out_dir}")

                label = (
                    f"Capturing tiled {tiled_target[0]}x{tiled_target[1]} still"
                    if tiled_target is not None
                    else f"Capturing {opt_samples}x True-Lens Optical HDR still"
                )
                if app._submit(label, _run_advanced, _done):
                    app.status_text.set(label + "…")
                return

            # Clean overall full-frame screenshot saved directly to the Export output folder.
            out_png = path.with_suffix(".png")

            def _run_clean_still():
                return tiled_still.capture_clean_screenshot(
                    app.controller,
                    out_png,
                    ffmpeg_path=Path(ffmpeg),
                )

            def _done_clean(_result):
                app.status_text.set(f"Saved screenshot to {out_png}")

            if app._submit("Capturing screenshot", _run_clean_still, _done_clean):
                app.status_text.set("Capturing screenshot…")
            return
        options = VideoOptions(path, screenshot.STILL_FPS, BITRATE_PRESETS["20 Mbps"],
                               codec=screenshot.STILL_CODEC, ffmpeg_path=ffmpeg, fixed_step=True,
                               speed=screenshot.STILL_SPEED, depth=depth, depth_exr=depth,
                               layers=("players",),
                               players_scratch=(app.players_scratch.get().strip() or None) if hasattr(app, "players_scratch") else None).validated()
        base = copy.deepcopy(app.project)
    except (ValueError, OSError) as exc:
        app._error("Screenshot", exc)
        return
    run = screenshot.StillRun(None, options, depth)
    app._still_run = run
    app._pending_auto_play = True
    app._auto_finish_layered = True
    app._base_capture = options
    app._layer_queue = [("players", "capture")]
    app._active_layer_take = None
    publish_hold = getattr(app, "_publish_post_fx_hold", None)
    if callable(publish_hold):
        publish_hold()
    app._take_playing_seen = False
    app._take_audit_seen = set()
    app._take_audit_reported = False
    focus_window(app.controller.game_pid())

    def operation():
        controller = app.controller
        with controller._op_lock:
            snapshot = controller._sample_paused_native_view()
            key, tick = controller._record_native_capture(snapshot, 0.0, pause=False)
        run.project = screenshot.still_project(
            base, key, tick, anim_time=float(getattr(app, "_anim_playhead", 0.0) or 0.0))
        LOG.info("Screenshot at tick %d into %s", tick, run.take_folder)
        return app.video_export.start(options, project=run.project, frozen=False)

    if not app._submit("Preparing screenshot", operation, app._video_operation_done):
        abandon(app)
        app._clear_layer_pipeline()
    else:
        app.status_text.set("Taking screenshot: color, depth and players passes record automatically.")


def abandon(app) -> None:
    app._still_run = None


def snapshot(app):
    run = getattr(app, "_still_run", None)
    if run is None or run.project is None:
        return None
    return copy.deepcopy(run.project)


def finish_player_capture(app, layer):
    run = getattr(app, "_still_run", None)
    if run is None or app._base_capture is None:
        return {"state": "cancelled", "layer": layer, "reason": "run_torn_down"}
    deployment = app.controller.deployment_directory()
    if deployment is None:
        raise RuntimeError("The players capture directory is gone.")
    try:
        request_id = player_layer.capture_request_id(deployment)
    except (OSError, RuntimeError):
        request_id = None
    try:
        player_layer.request_stop(deployment)
    except OSError as exc:
        LOG.warning("Players stop request failed: %s", exc)
    snow_end = getattr(app.controller, "end_snow_suppression", None)
    if callable(snow_end):
        try:
            snow_end()
        except (RuntimeError, ValueError, OSError):
            LOG.warning("Winter snow setting could not be restored after screenshot %s capture", layer)
    from .player_scratch import from_marker
    data_dir = from_marker(deployment)
    status = player_layer.wait_for_capture(deployment, timeout=180.0, request_id=request_id)
    folder = run.take_folder
    index = screenshot.settled_index(folder, Path(run.options.path).name)
    if not status.startswith("complete"):
        # The players pass can end a frame or two before the color take. A still
        # only uses the settled frame, so accept it when that frame is aligned.
        if not (status.startswith(screenshot.SHORT_CAPTURE_STATUSES) and screenshot.settled_frame_aligned(
                data_dir / player_layer.META_NAME, folder, index)):
            raise RuntimeError("The players capture did not finish cleanly: "
                               + (status or "no status was reported"))
        LOG.warning("Players capture ended short; settled frame %d is aligned, using it", index)
    width, height, pixels = screenshot.read_bundle_frame(data_dir / player_layer.BUNDLE_NAME, index)
    alpha, _isolated = screenshot.write_hero_stills(width, height, pixels, folder)
    del pixels
    leftovers = player_layer.cleanup_capture(deployment, folder / layer)
    if leftovers:
        LOG.warning("Screenshot players stills saved; could not remove: %s", ", ".join(leftovers))
    return {"state": "completed", "layer": layer, "master": str(alpha)}


def audit(app, base) -> None:
    if getattr(app, "_still_run", None) is None:
        app._audit_finished_layers(base)


def restore(app):
    app._restore_scene_state()
    run = getattr(app, "_still_run", None)
    if run is None:
        return None
    try:
        ffmpeg = resolve_ffmpeg(run.options.ffmpeg_path) or bundled_ffmpeg_path()
        if ffmpeg is None:
            raise RuntimeError("Screenshot assembly needs FFmpeg; the take folder is kept.")
        outputs = screenshot.finish(Path(ffmpeg), run)
    finally:
        app._still_run = None
    app._enqueue_log("Screenshot saved to " + str(run.take_folder) + " ("
                     + ", ".join(p.name for p in outputs) + ")")
    return str(run.take_folder)


def restored(app, folder) -> None:
    if folder:
        app.status_text.set("Screenshot saved to " + folder)
