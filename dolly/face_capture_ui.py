"""Kara-styled desktop Face Capture window for Live Link Face (iPhone OSC)
and the optional Webcam MediaPipe Face Landmarker add-on.

Streams live facial expressions + head rotation directly onto the selected
character in Deadlock (using coalesced undo merge keys so live preview never
floods ShotHistory) and records RDP-decimated Pose keyframes onto the Anim
timeline as a single atomic Undo step.
"""
from __future__ import annotations

from dataclasses import replace
import socket
import threading
import tkinter as tk
from tkinter import messagebox, ttk

from . import face_capture as fc, object_picker as picks, rig_pose, ui_theme, webcam_face as wf

_BG = ui_theme.TOKENS.get("bg", "#101116")
_SURFACE = ui_theme.TOKENS.get("panel", "#16181f")
_BORDER = ui_theme.TOKENS.get("edge", "#262934")
_TEXT = ui_theme.TOKENS.get("strong", "#e8eaf2")
_MUTED = ui_theme.TOKENS.get("muted", "#9aa0b4")
_ACCENT = ui_theme.TOKENS.get("accent", "#4e78ff")

_METER_CHANNELS: tuple[tuple[str, str, str, int, int], ...] = (
    ("Jaw", "face", "jaw", 0, 100),
    ("Smile", "face", "smile", -100, 100),
    ("Blink", "face", "blink", 0, 100),
    ("Brows", "face", "brows", -100, 100),
    ("Squint", "face_expr", "squint", -100, 100),
    ("Sneer", "face_expr", "sneer", 0, 100),
    ("Pucker", "face_expr", "pucker", -100, 100),
    ("Brow tilt", "face_expr", "brow_tilt", -100, 100),
    ("Jaw side", "face_expr", "jaw_side", -100, 100),
    ("Tongue", "face_expr", "tongue", 0, 100),
)


def _local_lan_ip() -> str:
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sock.connect(("8.8.8.8", 80))
            return str(sock.getsockname()[0])
        finally:
            sock.close()
    except OSError:
        return "127.0.0.1"


class FaceCaptureWindow:
    """Non-modal tool window for live iPhone OSC / Webcam facial capture."""

    def __init__(self, app):
        self.app = app
        self._source_var = tk.StringVar(value="iphone")
        self._port_var = tk.StringVar(value=str(fc.DEFAULT_OSC_PORT))
        self._cam_var = tk.StringVar(value="0")
        self._hero_var = tk.StringVar(value="")
        self._stream_live_var = tk.BooleanVar(value=True)
        self._drive_head_var = tk.BooleanVar(value=True)
        self._drive_eyes_var = tk.BooleanVar(value=True)
        self._drive_morphs_var = tk.BooleanVar(value=True)
        self._smooth_var = tk.DoubleVar(value=45.0)
        self._gain_var = tk.DoubleVar(value=1.0)
        self._tol_var = tk.DoubleVar(value=3.0)
        self._status_var = tk.StringVar(
            value=f"Idle · PC LAN IP: {_local_lan_ip()} · UDP {fc.DEFAULT_OSC_PORT}"
        )
        self._addon_var = tk.StringVar(value=wf.addon_status().summary)
        self._head_var = tk.StringVar(value="Head: +0.0° yaw · +0.0° pitch")

        self._active_source: fc.LiveLinkFaceReceiver | wf.WebcamFaceTracker | None = None
        self._recording = False
        self._record_start_playhead = 0.0
        self._last_applied_packet = -1
        self._poll_job: str | None = None
        self._hero_choices: list[tuple[int, int, str]] = []  # (index, uid, label)
        self._meter_bars: dict[str, tuple[tk.Canvas, int, int, int, int]] = {}
        self._installing_addon = False

        self.win = tk.Toplevel(app.root)
        self.win.title("Deadlock Dolly — Face Capture")
        self.win.configure(bg=_BG)
        self.win.resizable(False, False)
        self.win.protocol("WM_DELETE_WINDOW", self.close)
        try:
            self.win.transient(app.root)
        except tk.TclError:
            pass

        self._build_ui()
        self._refresh_heroes()
        self._sync_source_visibility()
        self._schedule_poll()

    def _build_ui(self) -> None:
        pad = dict(padx=14, pady=8)
        root_f = tk.Frame(self.win, bg=_BG)
        root_f.pack(fill="both", expand=True, padx=14, pady=12)

        # Header
        tk.Label(
            root_f,
            text="Face Capture Studio",
            bg=_BG,
            fg=_TEXT,
            font=("Segoe UI Semibold", 13),
        ).pack(anchor="w")
        tk.Label(
            root_f,
            textvariable=self._status_var,
            bg=_BG,
            fg=_MUTED,
            font=("Segoe UI", 9),
        ).pack(anchor="w", pady=(2, 10))

        # Target Hero + Source card
        card1 = tk.Frame(root_f, bg=_SURFACE, highlightthickness=1,
                         highlightbackground=_BORDER)
        card1.pack(fill="x", pady=(0, 10))
        inner1 = tk.Frame(card1, bg=_SURFACE)
        inner1.pack(fill="x", **pad)

        row_h = tk.Frame(inner1, bg=_SURFACE)
        row_h.pack(fill="x", pady=(0, 6))
        tk.Label(row_h, text="Target Hero", bg=_SURFACE, fg=_MUTED,
                 width=12, anchor="w").pack(side="left")
        self._hero_combo = ttk.Combobox(row_h, textvariable=self._hero_var, state="readonly", width=28)
        self._hero_combo.pack(side="left", fill="x", expand=True)
        ttk.Button(row_h, text="Refresh", width=8, command=self._refresh_heroes).pack(side="left", padx=(6, 0))

        row_s = tk.Frame(inner1, bg=_SURFACE)
        row_s.pack(fill="x", pady=(0, 6))
        tk.Label(row_s, text="Source", bg=_SURFACE, fg=_MUTED,
                 width=12, anchor="w").pack(side="left")
        ttk.Radiobutton(
            row_s, text="iPhone Live Link OSC", value="iphone",
            variable=self._source_var, command=self._sync_source_visibility,
        ).pack(side="left", padx=(0, 12))
        ttk.Radiobutton(
            row_s, text="Webcam (MediaPipe Add-On)", value="webcam",
            variable=self._source_var, command=self._sync_source_visibility,
        ).pack(side="left")

        # iPhone OSC options
        self._iphone_frame = tk.Frame(inner1, bg=_SURFACE)
        tk.Label(self._iphone_frame, text="UDP Port", bg=_SURFACE, fg=_MUTED,
                 width=12, anchor="w").pack(side="left")
        ttk.Entry(self._iphone_frame, textvariable=self._port_var, width=8).pack(side="left")
        tk.Label(
            self._iphone_frame,
            text=f"  Set Live Link Face OSC IP → {_local_lan_ip()}",
            bg=_SURFACE, fg=_MUTED, font=("Segoe UI", 8),
        ).pack(side="left")

        # Webcam MediaPipe options
        self._webcam_frame = tk.Frame(inner1, bg=_SURFACE)
        w_top = tk.Frame(self._webcam_frame, bg=_SURFACE)
        w_top.pack(fill="x")
        tk.Label(w_top, text="Camera #", bg=_SURFACE, fg=_MUTED,
                 width=12, anchor="w").pack(side="left")
        ttk.Entry(w_top, textvariable=self._cam_var, width=6).pack(side="left")
        self._install_btn = ttk.Button(
            w_top, text="Install Webcam Add-On…", command=self._install_addon
        )
        self._install_btn.pack(side="right")
        tk.Label(
            self._webcam_frame, textvariable=self._addon_var,
            bg=_SURFACE, fg=_MUTED, font=("Segoe UI", 8),
            wraplength=420, justify="left",
        ).pack(anchor="w", pady=(4, 0))

        # Action row: Start/Stop + Calibrate + Stream Live
        row_act = tk.Frame(inner1, bg=_SURFACE)
        row_act.pack(fill="x", pady=(8, 0))
        self._start_btn = ttk.Button(row_act, text="Start Listening", command=self._toggle_listen)
        self._start_btn.pack(side="left")
        ttk.Button(row_act, text="Calibrate Neutral", command=self._calibrate).pack(side="left", padx=(6, 0))
        ttk.Button(row_act, text="Clear Cal", command=self._clear_calibration).pack(side="left", padx=(6, 0))
        ttk.Checkbutton(row_act, text="Stream live to hero", variable=self._stream_live_var).pack(side="right")

        # Routing + Sliders card
        card2 = tk.Frame(root_f, bg=_SURFACE, highlightthickness=1,
                         highlightbackground=_BORDER)
        card2.pack(fill="x", pady=(0, 10))
        inner2 = tk.Frame(card2, bg=_SURFACE)
        inner2.pack(fill="x", **pad)

        row_rt = tk.Frame(inner2, bg=_SURFACE)
        row_rt.pack(fill="x", pady=(0, 6))
        tk.Label(row_rt, text="Routing", bg=_SURFACE, fg=_MUTED,
                 width=12, anchor="w").pack(side="left")
        ttk.Checkbutton(row_rt, text="Head", variable=self._drive_head_var,
                        command=self._apply_live_config).pack(side="left", padx=(0, 10))
        ttk.Checkbutton(row_rt, text="Eyes", variable=self._drive_eyes_var,
                        command=self._apply_live_config).pack(side="left", padx=(0, 10))
        ttk.Checkbutton(row_rt, text="Morphs", variable=self._drive_morphs_var,
                        command=self._apply_live_config).pack(side="left")

        for label, var, lo, hi, fmt in (
            ("Smoothing", self._smooth_var, 0.0, 100.0, "{:.0f}%"),
            ("Gain", self._gain_var, 0.5, 2.0, "{:.2f}x"),
            ("Key Tolerance", self._tol_var, 1.0, 12.0, "{:.1f}"),
        ):
            r = tk.Frame(inner2, bg=_SURFACE)
            r.pack(fill="x", pady=2)
            tk.Label(r, text=label, bg=_SURFACE, fg=_MUTED,
                     width=12, anchor="w").pack(side="left")
            val_lbl = tk.Label(r, text=fmt.format(var.get()), bg=_SURFACE,
                               fg=_TEXT, width=6, anchor="e")
            val_lbl.pack(side="right")

            def _on_slide(_v, v=var, l=val_lbl, f=fmt):
                l.configure(text=f.format(v.get()))
                self._apply_live_config()

            ttk.Scale(r, from_=lo, to=hi, variable=var, command=_on_slide).pack(
                side="left", fill="x", expand=True, padx=(0, 8)
            )

        # Live Activity Meters card
        card3 = tk.Frame(root_f, bg=_SURFACE, highlightthickness=1,
                         highlightbackground=_BORDER)
        card3.pack(fill="x", pady=(0, 10))
        inner3 = tk.Frame(card3, bg=_SURFACE)
        inner3.pack(fill="x", **pad)
        head_row = tk.Frame(inner3, bg=_SURFACE)
        head_row.pack(fill="x", pady=(0, 6))
        tk.Label(head_row, text="Live Channels", bg=_SURFACE, fg=_TEXT,
                 font=("Segoe UI Semibold", 9)).pack(side="left")
        tk.Label(head_row, textvariable=self._head_var, bg=_SURFACE, fg=_MUTED,
                 font=("Consolas", 8)).pack(side="right")

        grid = tk.Frame(inner3, bg=_SURFACE)
        grid.pack(fill="x")
        for idx, (title, _grp, key, lo, hi) in enumerate(_METER_CHANNELS):
            col = idx % 2
            row = idx // 2
            cell = tk.Frame(grid, bg=_SURFACE)
            cell.grid(row=row, column=col, sticky="ew", padx=(0 if col == 0 else 10, 0), pady=2)
            grid.columnconfigure(col, weight=1)
            tk.Label(cell, text=title, bg=_SURFACE, fg=_MUTED,
                     width=9, anchor="w", font=("Segoe UI", 8)).pack(side="left")
            cv = tk.Canvas(cell, width=128, height=10, bg="#101218", highlightthickness=1,
                           highlightbackground=_BORDER)
            cv.pack(side="left", fill="x", expand=True)
            bar_id = cv.create_rectangle(0, 0, 0, 10, fill=_ACCENT, width=0)
            self._meter_bars[key] = (cv, bar_id, lo, hi, 128)

        # Record to Anim Timeline footer
        row_rec = tk.Frame(root_f, bg=_BG)
        row_rec.pack(fill="x", pady=(2, 0))
        self._rec_btn = ttk.Button(
            row_rec, text="● Record to Anim Timeline", command=self._toggle_record
        )
        self._rec_btn.pack(side="left", fill="x", expand=True)
        ttk.Button(row_rec, text="Close", width=10, command=self.close).pack(side="right", padx=(8, 0))

    def _sync_source_visibility(self) -> None:
        self._iphone_frame.pack_forget()
        self._webcam_frame.pack_forget()
        if self._source_var.get() == "iphone":
            self._iphone_frame.pack(fill="x", pady=(2, 0))
        else:
            st = wf.addon_status()
            self._addon_var.set(st.summary)
            self._install_btn.configure(state="disabled" if st.ready else "normal")
            self._webcam_frame.pack(fill="x", pady=(2, 0))

    def _refresh_heroes(self) -> None:
        self._hero_choices.clear()
        objects = picks.objects(self.app.project)
        for idx, obj in enumerate(objects):
            if getattr(obj, "is_character", False) and getattr(obj, "uid", 0):
                label = f"{obj.name or 'Character'} (#{obj.uid})"
                self._hero_choices.append((idx, int(obj.uid), label))
        labels = [item[2] for item in self._hero_choices]
        self._hero_combo["values"] = labels
        if labels and self._hero_var.get() not in labels:
            self._hero_var.set(labels[0])
        elif not labels:
            self._hero_var.set("(Place a character in Scene first)")

    def _selected_hero(self) -> tuple[int, int, str] | None:
        want = self._hero_var.get()
        for entry in self._hero_choices:
            if entry[2] == want:
                return entry
        return self._hero_choices[0] if self._hero_choices else None

    def _make_config(self) -> fc.FaceCaptureConfig:
        try:
            port = max(1, min(65535, int(self._port_var.get().strip() or fc.DEFAULT_OSC_PORT)))
        except ValueError:
            port = fc.DEFAULT_OSC_PORT
        # Smoothing 0..100 maps smoothly to One-Euro min_cutoff 4.0 (snappy) .. 0.45 (heavy smooth)
        smooth_frac = max(0.0, min(1.0, float(self._smooth_var.get()) / 100.0))
        min_cutoff = 4.0 - smooth_frac * 3.55
        return fc.FaceCaptureConfig(
            port=port,
            smoothing_min_cutoff=min_cutoff,
            smoothing_beta=0.15,
            gain=float(self._gain_var.get()),
            drive_head=bool(self._drive_head_var.get()),
            drive_eyes=bool(self._drive_eyes_var.get()),
            drive_morphs=bool(self._drive_morphs_var.get()),
        )

    def _apply_live_config(self) -> None:
        src = self._active_source
        if src is not None:
            cfg = self._make_config()
            src.config.smoothing_min_cutoff = cfg.smoothing_min_cutoff
            src.config.gain = cfg.gain
            src.config.drive_head = cfg.drive_head
            src.config.drive_eyes = cfg.drive_eyes
            src.config.drive_morphs = cfg.drive_morphs

    def _toggle_listen(self) -> None:
        if self._active_source is not None:
            self._stop_source()
            return
        cfg = self._make_config()
        if self._source_var.get() == "iphone":
            src = fc.LiveLinkFaceReceiver(cfg)
            try:
                bound = src.start()
            except OSError as exc:
                messagebox.showerror("Face Capture", f"Could not bind UDP port {cfg.port}:\n{exc}", parent=self.win)
                return
            self._active_source = src
            self._start_btn.configure(text="Stop Listening")
            self._status_var.set(f"Listening on UDP {_local_lan_ip()}:{bound} — waiting for iPhone...")
        else:
            try:
                cam_idx = max(0, int(self._cam_var.get().strip() or "0"))
            except ValueError:
                cam_idx = 0
            src = wf.WebcamFaceTracker(cfg, camera_index=cam_idx)
            try:
                src.start()
            except Exception as exc:
                messagebox.showerror("Webcam Face Capture", str(exc), parent=self.win)
                return
            self._active_source = src
            self._start_btn.configure(text="Stop Webcam")
            self._status_var.set(f"Starting Webcam #{cam_idx} (MediaPipe Face Landmarker)...")

    def _stop_source(self) -> None:
        if self._recording:
            self._finish_record()
        src = self._active_source
        self._active_source = None
        if src is not None:
            src.stop()
        self._start_btn.configure(text="Start Listening")
        self._status_var.set(f"Stopped · PC LAN IP: {_local_lan_ip()} · UDP {self._port_var.get()}")

    def _calibrate(self) -> None:
        if self._active_source is not None:
            self._active_source.calibrate_neutral()
            self._status_var.set("Calibrated neutral expression and resting head angle.")

    def _clear_calibration(self) -> None:
        if self._active_source is not None:
            self._active_source.clear_calibration()
            self._status_var.set("Cleared neutral calibration.")

    def _install_addon(self) -> None:
        if self._installing_addon:
            return
        self._installing_addon = True
        self._install_btn.configure(state="disabled")
        self._addon_var.set("Installing optional Webcam MediaPipe add-on (this may take a minute)...")

        def worker():
            try:
                st = wf.install_webcam_addon(
                    on_progress=lambda m: self.win.after(0, lambda msg=m: self._addon_var.set(msg))
                )
                self.win.after(0, lambda: self._addon_installed(st, None))
            except Exception as exc:
                self.win.after(0, lambda err=str(exc): self._addon_installed(None, err))

        threading.Thread(target=worker, name="dolly-webcam-addon-install", daemon=True).start()

    def _addon_installed(self, status, error: str | None) -> None:
        self._installing_addon = False
        if error:
            self._addon_var.set(f"Install failed: {error}")
            self._install_btn.configure(state="normal")
            messagebox.showerror("Webcam Add-On", error, parent=self.win)
            return
        self._addon_var.set(status.summary)
        self._install_btn.configure(state="disabled" if status.ready else "normal")

    def _toggle_record(self) -> None:
        if self._recording:
            self._finish_record()
            return
        if self._active_source is None:
            self._toggle_listen()
            if self._active_source is None:
                return
        hero = self._selected_hero()
        if hero is None:
            messagebox.showinfo("Face Capture", "Place a character in Scene first to record facial keys.", parent=self.win)
            return
        self._record_start_playhead = float(getattr(self.app, "_anim_playhead", 0.0) or 0.0)
        self._active_source.start_recording()
        self._recording = True
        self._rec_btn.configure(text="■ Stop & Write Anim Keys")
        self._status_var.set(f"RECORDING onto {hero[2]} starting at {self._record_start_playhead:.2f} s...")

    def _finish_record(self) -> None:
        self._recording = False
        self._rec_btn.configure(text="● Record to Anim Timeline")
        src = self._active_source
        if src is None:
            return
        samples = src.stop_recording()
        hero = self._selected_hero()
        if not samples or hero is None:
            self._status_var.set("Recording stopped (no frames received).")
            return
        idx, uid, label = hero
        objects = picks.objects(self.app.project)
        base_pose = objects[idx].rig_pose if 0 <= idx < len(objects) else {}
        updated_tl, written = fc.record_face_take_to_timeline(
            getattr(self.app.project, "anim_timeline", None),
            uid,
            samples,
            base_pose=base_pose,
            start_time_s=self._record_start_playhead,
            epsilon=float(self._tol_var.get()),
        )
        if written > 0:
            self.app.project = replace(self.app.project, anim_timeline=updated_tl)
            self._commit_to_app(f"Recorded {written} facial keys (from {len(samples)} frames) onto {label}.")
            self._status_var.set(f"Wrote {written} Anim Pose keys (from {len(samples)} frames) onto {label}.")
        else:
            self._status_var.set("Recording stopped (no keyframes written).")

    def _commit_to_app(self, message: str | None = None, merge_key=None) -> None:
        app = self.app
        prev_group = getattr(app, "_history_edit_group", None)
        app._history_edit_group = merge_key
        try:
            refresh = getattr(app, "_refresh_objects", None)
            if callable(refresh):
                refresh()
            record = getattr(app, "_record_shot_edit", None)
            if callable(record):
                record()
            if message and hasattr(app, "status_text"):
                app.status_text.set(message)
            pub = getattr(app, "_publish_editor_state", None)
            if callable(pub):
                pub()
        finally:
            app._history_edit_group = prev_group

    def _apply_live_pose_to_hero(self, pose_patch: dict) -> None:
        hero = self._selected_hero()
        if hero is None:
            return
        idx, uid, _label = hero
        objects = picks.objects(self.app.project)
        if not 0 <= idx < len(objects) or int(getattr(objects[idx], "uid", 0)) != uid:
            self._refresh_heroes()
            return
        merged = dict(objects[idx].rig_pose or {})
        for group in ("controls", "face", "face_expr"):
            if pose_patch.get(group):
                existing = dict(merged.get(group) or {})
                if group == "face_expr":
                    existing.pop("preset", None)
                    existing.pop("strength", None)
                existing.update(pose_patch[group])
                merged[group] = existing
        validated = rig_pose.validate(merged)
        if validated == objects[idx].rig_pose:
            return
        self.app.project = picks.set_rig_pose(self.app.project, idx, validated)
        self._commit_to_app(merge_key=("face_capture_live", uid))

    def _update_meters(self, pose_patch: dict) -> None:
        ctrl = pose_patch.get("controls") or {}
        self._head_var.set(
            f"Head: {float(ctrl.get('head_yaw', 0.0)):+5.1f}° yaw · "
            f"{float(ctrl.get('head_pitch', 0.0)):+5.1f}° pitch"
        )
        for _title, grp, key, lo, hi in _METER_CHANNELS:
            cv, bar_id, _lo, _hi, width = self._meter_bars[key]
            val = float((pose_patch.get(grp) or {}).get(key, 0.0))
            if lo < 0:
                mid = width * 0.5
                frac = max(-1.0, min(1.0, val / float(hi)))
                x0 = mid if frac >= 0 else mid + frac * mid
                x1 = mid + frac * mid if frac >= 0 else mid
                cv.coords(bar_id, x0, 0, x1, 10)
            else:
                frac = max(0.0, min(1.0, val / float(hi)))
                cv.coords(bar_id, 0, 0, frac * width, 10)

    def _schedule_poll(self) -> None:
        self._poll_job = self.win.after(33, self._poll)

    def _poll(self) -> None:
        self._poll_job = None
        if not self.win.winfo_exists():
            return
        src = self._active_source
        if src is not None:
            if isinstance(src, wf.WebcamFaceTracker) and src.last_error:
                err = src.last_error
                self._stop_source()
                self._status_var.set(f"Webcam error: {err}")
            else:
                pose, _facs, stats = src.snapshot()
                if stats.packets_received != self._last_applied_packet and pose:
                    self._last_applied_packet = stats.packets_received
                    self._update_meters(pose)
                    if not self._recording:
                        cal = " · calibrated" if stats.calibrated else ""
                        self._status_var.set(
                            f"LIVE {stats.fps:.1f} Hz · {stats.last_sender}{cal}"
                        )
                    if self._stream_live_var.get():
                        self._apply_live_pose_to_hero(pose)
        self._schedule_poll()

    def close(self) -> None:
        if self._poll_job is not None:
            try:
                self.win.after_cancel(self._poll_job)
            except tk.TclError:
                pass
            self._poll_job = None
        self._stop_source()
        if self.win.winfo_exists():
            self.win.destroy()
        if getattr(self.app, "_face_capture_window", None) is self:
            self.app._face_capture_window = None


def open_face_capture_window(app) -> FaceCaptureWindow:
    existing = getattr(app, "_face_capture_window", None)
    if existing is not None and existing.win.winfo_exists():
        existing._refresh_heroes()
        existing.win.lift()
        existing.win.focus_force()
        return existing
    window = FaceCaptureWindow(app)
    app._face_capture_window = window
    return window


__all__ = ["FaceCaptureWindow", "open_face_capture_window"]
