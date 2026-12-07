"""Kara-styled desktop Face Capture window for Live Link Face (iPhone binary/OSC)
and the optional Webcam MediaPipe Face Landmarker add-on.

Streams live facial expressions and head rotation directly onto the selected
character in Deadlock (using coalesced undo merge keys so live preview never
floods ShotHistory) and records RDP-decimated Pose keyframes onto the Anim
timeline as a single atomic Undo step.
"""
from __future__ import annotations

from dataclasses import replace
import threading
import time
import tkinter as tk
from tkinter import ttk

from . import face_capture as fc, object_picker as picks, rig_pose, ui_theme, webcam_face as wf
from .ui import art, fonts, question_dialog
from .ui.chrome import frame_size, style_title_bar, work_area
from .ui.kit_controls import KitSlider
from .ui.kit_fields import number_width
from .ui.kit_page import KitPage
from .ui.scale import hairline, px, ui_scale

T = ui_theme.TOKENS
_LABEL_W = 108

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


class StatusPill(tk.Canvas):
    """Compact Kara status pill with an antialiased rounded plate and coloured dot."""

    TONES: dict[str, tuple[str, str]] = {
        "idle": ("status_ready", "muted"),
        "wait": ("warn", "text"),
        "live": ("status_busy", "text"),
        "rec": ("status_error", "text"),
        "error": ("status_error", "status_error"),
    }

    def __init__(self, parent, *, surface: str):
        s = self.s = ui_scale(parent)
        self._surface = surface
        self._fill = T["field"] if surface != T["field"] else T["panel"]
        super().__init__(
            parent,
            background=surface,
            highlightthickness=0,
            borderwidth=0,
            takefocus=0,
            height=px(s, 22),
            width=1,
        )
        self._font = fonts.font(self, "small")
        r = self._r = px(s, 4)
        top = self.winfo_toplevel()
        self._plate = (
            self.create_rectangle(0, 0, 0, 0, width=0, fill=self._fill),
            self.create_rectangle(0, 0, 0, 0, width=0, fill=self._fill),
        )
        self._corners = [
            self.create_image(
                0, 0, anchor="nw",
                image=art.corner_face(top, r, self._fill, which, surface=surface),
            )
            for which in ("nw", "ne", "sw", "se")
        ]
        self._dot = self.create_image(0, 0, anchor="center")
        self._text = self.create_text(0, 0, anchor="w", font=self._font, fill=T["muted"])
        self._state_key: tuple[str, str] | None = None
        self.set("idle", "Idle")

    def set(self, tone: str, text: str) -> None:
        key = (tone, text)
        if key == self._state_key:
            return
        self._state_key = key
        s, r = self.s, self._r
        h = px(s, 22)
        dot, ink = self.TONES.get(tone, self.TONES["idle"])
        self.itemconfigure(self._dot, image=art.dot_rgba(self.winfo_toplevel(), px(s, 6), T[dot]))
        self.itemconfigure(self._text, text=text, fill=T[ink])
        w = px(s, 9) + px(s, 6) + px(s, 6) + self._font.measure(text) + px(s, 10)
        tk.Canvas.configure(self, width=w)
        self.coords(self._plate[0], r, 0, w - r, h)
        self.coords(self._plate[1], 0, r, w, h - r)
        for item, (x, y) in zip(self._corners, ((0, 0), (w - r, 0), (0, h - r), (w - r, h - r))):
            self.coords(item, x, y)
        self.coords(self._dot, px(s, 9) + px(s, 3), h // 2)
        self.coords(self._text, px(s, 9) + px(s, 12), h // 2)


class FaceActivityMeters(tk.Canvas):
    """Two-column Kara channel meter canvas with rounded tracks and bipolar centre ticks."""

    ROW = 22

    def __init__(self, parent, channels: tuple[tuple[str, str, str, int, int], ...] = _METER_CHANNELS):
        s = self.s = ui_scale(parent)
        self._channels = channels
        rows = (len(channels) + 1) // 2
        super().__init__(
            parent,
            background=T["panel"],
            highlightthickness=0,
            borderwidth=0,
            takefocus=0,
            height=px(s, self.ROW * rows - 6),
            width=1,
        )
        self._bars: list[tuple[int, tuple[int, ...], int, bool, int, int, int, int, int]] = []
        self._seen_w: int | None = None
        self._last_values: tuple[float, ...] = tuple(0.0 for _ in channels)
        self.bind("<Configure>", self._configured, add="+")

    def _configured(self, event) -> None:
        if event.width != self._seen_w and event.width > 16:
            self._seen_w = event.width
            self._build(event.width)
            self.show(self._last_values)

    def _build(self, width: int) -> None:
        self.delete("all")
        self._bars = []
        s = self.s
        top = self.winfo_toplevel()
        r = max(1, px(s, 3))
        gap, label_w, value_w = px(s, 24), px(s, 64), px(s, 34)
        col_w = max(label_w + value_w + r * 4, (width - gap) // 2)
        small = fonts.font(self, "small")
        value_font = (ui_theme.FONT_VALUE, -px(s, 11))
        for i, (title, _grp, _key, lo, _hi) in enumerate(self._channels):
            bipolar = lo < 0
            x0 = (i % 2) * (col_w + gap)
            mid = (i // 2) * px(s, self.ROW) + px(s, 8)
            self.create_text(x0, mid, text=title, anchor="w", font=small, fill=T["muted"])
            t0, t1 = x0 + label_w, x0 + col_w - value_w
            y0, y1 = mid - r, mid + r
            self.create_rectangle(t0 + r, y0, t1 - r, y1, width=0, fill=T["track"])
            for which, cx, cy in (
                ("nw", t0, y0), ("ne", t1 - r, y0),
                ("sw", t0, y1 - r), ("se", t1 - r, y1 - r),
            ):
                self.create_image(
                    cx, cy, anchor="nw",
                    image=art.corner_face(top, r, T["track"], which, surface=T["panel"]),
                )
            fill = self.create_rectangle(0, 0, 0, 0, width=0, fill=T["accent"])
            caps: tuple[int, ...] = ()
            if bipolar:
                tick = (t0 + t1) // 2
                self.create_rectangle(
                    tick, y0 - px(s, 2), tick + hairline(s), y1 + px(s, 2),
                    width=0, fill=T["dim"],
                )
            else:
                caps = tuple(
                    self.create_image(
                        cx, cy, anchor="nw", state="hidden",
                        image=art.corner_face(top, r, T["accent"], which, surface=T["panel"]),
                    )
                    for which, cx, cy in (("nw", t0, y0), ("sw", t0, y1 - r))
                )
            value = self.create_text(
                x0 + col_w, mid, text="0", anchor="e", font=value_font, fill=T["muted"]
            )
            self._bars.append((fill, caps, value, bipolar, t0, t1, y0, y1, r))

    def show(self, values: tuple[float, ...] | list[float]) -> None:
        self._last_values = tuple(float(v) for v in values)
        for (fill, caps, value, bipolar, t0, t1, y0, y1, r), v in zip(self._bars, self._last_values):
            if bipolar:
                if abs(v) < 0.5:
                    self.itemconfigure(fill, state="hidden")
                    text = "0"
                else:
                    mid = (t0 + t1) / 2.0
                    half = max(0.0, (t1 - t0) / 2.0 - r)
                    x = mid + max(-1.0, min(1.0, v / 100.0)) * half
                    self.coords(fill, min(mid, x), y0, max(mid, x), y1)
                    self.itemconfigure(fill, state="normal")
                    text = f"{v:+.0f}"
            else:
                f = max(0.0, min(1.0, v / 100.0))
                if f <= 0.0:
                    self.itemconfigure(fill, state="hidden")
                    for cap in caps:
                        self.itemconfigure(cap, state="hidden")
                else:
                    x = t0 + r + f * max(0.0, (t1 - t0 - 2 * r))
                    self.coords(fill, t0 + r, y0, x, y1)
                    self.itemconfigure(fill, state="normal")
                    for cap in caps:
                        self.itemconfigure(cap, state="normal")
                text = f"{v:.0f}"
            self.itemconfigure(value, text=text)


class FaceCaptureWindow:
    """Non-modal Kara tool window for live iPhone Live Link / Webcam facial capture."""

    def __init__(self, app):
        self.app = app
        self._closed = False
        self._active_source: fc.LiveLinkFaceReceiver | wf.WebcamFaceTracker | None = None
        self._recording = False
        self._record_start_playhead = 0.0
        self._last_applied_packet = -1
        self._last_diag_update = 0.0
        self._poll_job: str | None = None
        self._hero_choices: list[tuple[int, int, str]] = []  # (index, uid, label)
        self._readouts: list[tk.StringVar] = []
        self._installing_addon = False
        self._source_mode = "iphone"
        self._lan_ips = fc.local_lan_ipv4_addresses()

        self.win = tk.Toplevel(app.root)
        self.win.withdraw()
        self.win.title("Face Capture · Deadlock Dolly")
        self.win.configure(bg=T["bg"])
        self.win.resizable(False, False)
        try:
            self.win.transient(app.root)
        except tk.TclError:
            pass
        style_title_bar(self.win)
        self.win.protocol("WM_DELETE_WINDOW", self.close)
        self.win.bind("<Escape>", lambda _e: self.close())
        self.win.bind("<Destroy>", self._on_destroy, add="+")

        self._scale = ui_scale(self.win)
        self._dp = lambda v: px(self._scale, v)  # noqa: E731

        primary_ip = self._lan_ips[0]
        extra = f" (+{len(self._lan_ips) - 1})" if len(self._lan_ips) > 1 else ""

        # Keep every Tk variable anchored on self.
        self._port_var = tk.StringVar(self.win, str(fc.DEFAULT_OSC_PORT))
        self._ip_var = tk.StringVar(self.win, primary_ip + extra)
        self._diag_var = tk.StringVar(
            self.win, "Waiting to start · accepts Live Link binary & OSC"
        )
        self._cam_var = tk.StringVar(self.win, "0")
        self._hero_var = tk.StringVar(self.win, "")
        self._stream_live_var = tk.BooleanVar(self.win, True)
        self._drive_head_var = tk.BooleanVar(self.win, True)
        self._drive_eyes_var = tk.BooleanVar(self.win, True)
        self._drive_morphs_var = tk.BooleanVar(self.win, True)
        self._smooth_var = tk.DoubleVar(self.win, 45.0)
        self._gain_var = tk.DoubleVar(self.win, 1.0)
        self._tol_var = tk.DoubleVar(self.win, 3.0)
        self._addon_var = tk.StringVar(self.win, wf.addon_status().summary)
        self._head_var = tk.StringVar(self.win, "Yaw   +0.0°   Pitch   +0.0°")
        self._message_var = tk.StringVar(self.win, "")

        self._build_ui()
        self._refresh_heroes()
        self._sync_addon_ui(wf.addon_status())
        self._sync_running_controls()
        self._fit(center=True)
        self.win.deiconify()
        self._schedule_poll()

    def _build_ui(self) -> None:
        dp = self._dp
        s = self._scale
        panel = T["panel"]

        # Footer first so it can never be clipped when scrolling kicks in.
        self._actions = ttk.Frame(self.win, padding=dp((24, 0, 24, 20)))
        self._actions.pack(side="bottom", fill="x")
        self._rec_btn = ttk.Button(
            self._actions,
            text="Record to Anim Timeline",
            style="Primary.TButton",
            command=self._toggle_record,
        )
        self._rec_btn.pack(side="right")
        ttk.Button(
            self._actions, text="Close", style="Quiet.TButton", command=self.close
        ).pack(side="right", padx=dp((0, 10)))
        ttk.Label(
            self._actions, textvariable=self._message_var, style="Muted.TLabel"
        ).pack(side="left")

        body = ttk.Frame(self.win, padding=dp((24, 22, 6, 0)))
        body.pack(side="top", fill="both", expand=True)

        self._header = tk.Frame(body, bg=T["bg"])
        self._header.pack(fill="x", pady=dp((0, 15)), padx=dp((0, 18)))
        tk.Label(
            self._header,
            text="Face Capture",
            bg=T["bg"],
            fg=T["text"],
            font=fonts.font(self.win, "page_title"),
            anchor="w",
        ).pack(side="left")
        self._pill = StatusPill(self._header, surface=T["bg"])
        self._pill.pack(side="right")

        page = self._page = KitPage(body, fade=False)
        page.pack(fill="both", expand=True)
        page.pack_propagate(False)

        # Card 1 — Target and Source
        info_c1 = "Pick the hero to drive, then where the face data comes from."
        if len(self._lan_ips) > 1:
            info_c1 += "\n\nDetected PC LAN IPs: " + ", ".join(self._lan_ips)
        c1 = page.add_card("Target and Source", info=info_c1)

        row = c1.row()
        row.label("Target hero", width=_LABEL_W)
        self._hero_combo = row.widget(
            ttk.Combobox(
                row.host,
                textvariable=self._hero_var,
                state="readonly",
                style="Kit.TCombobox",
            ),
            width="fill",
        )
        row.gap(10)
        row.button("Refresh", self._refresh_heroes, kind="quiet")

        row = c1.row(top=6)
        row.label("Source", width=_LABEL_W)
        self._tab_iphone = row.widget(
            ttk.Button(
                row.host,
                text="iPhone Live Link",
                style="Kit.Tab.Selected.TButton",
                command=lambda: self._set_source("iphone"),
            ),
            width=140,
        )
        row.gap(6)
        self._tab_webcam = row.widget(
            ttk.Button(
                row.host,
                text="Webcam MediaPipe",
                style="Kit.Tab.TButton",
                command=lambda: self._set_source("webcam"),
            ),
            width=150,
        )

        # Source settings sections live ABOVE the action row.
        ip = self._iphone = c1.section(top=12)
        row = ip.row()
        row.label("UDP port", width=_LABEL_W)
        self._port_entry = ttk.Entry(row.host, textvariable=self._port_var, style="Kit.TEntry")
        row.widget(self._port_entry, width=number_width(self._port_entry, "65535", 64) / s)
        row.gap(16)
        row.label("This PC")
        row.gap(8)
        row.label(textvariable=self._ip_var, tone="text")
        row.gap(10)
        row.button("Copy IP", self._copy_ip, kind="quiet")
        ip.text(
            "In Live Link Face, add this PC as a Live Link target (UDP 11111). OSC works too.",
            tone="dim",
            top=6,
        )
        diag_row = ip.row(height=18, top=4)
        diag_row.widget(
            tk.Label(
                diag_row.host,
                textvariable=self._diag_var,
                bg=panel,
                fg=T["dim"],
                font=fonts.font(self.win, "small"),
                anchor="w",
                padx=0,
                pady=0,
                borderwidth=0,
            ),
            width="fill",
        )

        wc = self._webcam = c1.section(top=12)
        row = wc.row()
        row.label("Camera", width=_LABEL_W)
        self._cam_combo = row.widget(
            ttk.Combobox(
                row.host,
                textvariable=self._cam_var,
                values=("0", "1", "2", "3"),
                state="readonly",
                style="Kit.TCombobox",
            ),
            width=64,
        )
        row.gap(16)
        self._addon_pill = row.widget(StatusPill(row.host, surface=panel))
        row.push()
        self._install_btn = row.button("Install Webcam Add-On…", self._install_addon)
        wc.text(textvariable=self._addon_var, tone="dim", top=6)
        wc.set_visible(False)

        row = c1.row(top=15)
        self._start_btn = row.button(
            "Start Listening", self._toggle_listen, kind="primary", width=124
        )
        row.gap(10)
        self._cal_btn = row.button("Calibrate Neutral", self._calibrate)
        row.gap(10)
        self._reset_btn = row.button("Reset", self._clear_calibration, kind="quiet")
        row.push()
        row.widget(
            ttk.Checkbutton(
                row.host,
                text="Stream live to hero",
                variable=self._stream_live_var,
                style="Kit.TCheckbutton",
            )
        )

        # Card 2 — Tuning and Routing
        c2 = page.add_card("Tuning and Routing")
        row = c2.row(height=20)
        row.label("Drive", width=_LABEL_W)
        for i, (name, var) in enumerate((
            ("Head", self._drive_head_var),
            ("Eyes", self._drive_eyes_var),
            ("Morphs", self._drive_morphs_var),
        )):
            if i:
                row.gap(16)
            row.widget(
                ttk.Checkbutton(
                    row.host,
                    text=name,
                    variable=var,
                    command=self._apply_live_config,
                    style="Kit.TCheckbutton",
                )
            )

        value_face = (ui_theme.FONT_VALUE, ui_theme.FONT_SIZES["body"])
        sliders = (
            ("Smoothing", self._smooth_var, 0.0, 100.0, "{:.0f}%",
             "Higher steadies jitter but adds lag."),
            ("Gain", self._gain_var, 0.5, 2.0, "{:.2f}x",
             "Scales every expression."),
            ("Key tolerance", self._tol_var, 1.0, 12.0, "{:.1f}",
             "Higher writes fewer keys when a take is recorded."),
        )
        for i, (label, var, lo, hi, fmt, info) in enumerate(sliders):
            row = c2.row(top=12 if i == 0 else 6)
            row.label(label, width=_LABEL_W, info=info)
            readout = tk.StringVar(self.win, fmt.format(var.get()))
            self._readouts.append(readout)
            row.widget(
                KitSlider(
                    row.host,
                    from_=lo,
                    to=hi,
                    variable=var,
                    command=lambda _v, v=var, t=readout, f=fmt: (
                        t.set(f.format(v.get())),
                        self._apply_live_config(),
                    ),
                ),
                width="fill",
                height=12,
            )
            row.gap(10)
            row.widget(
                tk.Label(
                    row.host,
                    textvariable=readout,
                    bg=panel,
                    fg=T["muted"],
                    font=value_face,
                    anchor="e",
                    padx=0,
                    pady=0,
                    borderwidth=0,
                ),
                width=44,
            )

        # Card 3 — Live Activity
        c3 = page.add_card("Live Activity")
        c3.trailing.widget(
            tk.Label(
                c3.host,
                textvariable=self._head_var,
                bg=panel,
                fg=T["muted"],
                anchor="e",
                padx=0,
                pady=0,
                borderwidth=0,
                font=(ui_theme.FONT_MONO, -dp(11)),
            ),
            width=200,
        )
        self._meters = FaceActivityMeters(c3.host)
        c3.block(self._meters)

    def _fit(self, *, center: bool = False) -> None:
        page, dp = self._page, self._dp
        page.layout_now()
        self.win.update_idletasks()
        left, top, right, bottom = work_area(self.app.root)
        chrome_w, chrome_h_frame = frame_size()
        chrome_h = (
            chrome_h_frame
            + self._header.winfo_reqheight()
            + dp(22 + 15)
            + self._actions.winfo_reqheight()
        )
        room = max(dp(page.MIN_VIEWPORT), bottom - top - chrome_h)
        page.configure(
            width=dp(613) + dp(page.GUTTER),
            height=max(dp(page.MIN_VIEWPORT), min(page.content_height + page.end_gap(), room)),
        )
        if center:
            self.win.update_idletasks()
            req_w = self.win.winfo_reqwidth() + chrome_w
            req_h = self.win.winfo_reqheight() + chrome_h_frame
            x = max(left, left + (right - left - req_w) // 2)
            y = max(top, top + (bottom - top - req_h) // 2)
            self.win.geometry(f"+{x}+{y}")

    def _set_source(self, mode: str) -> None:
        if self._active_source is not None or mode == self._source_mode:
            return
        self._source_mode = mode
        is_iphone = mode == "iphone"
        self._iphone.set_visible(is_iphone)
        self._webcam.set_visible(not is_iphone)
        self._tab_iphone.configure(
            style="Kit.Tab.Selected.TButton" if is_iphone else "Kit.Tab.TButton"
        )
        self._tab_webcam.configure(
            style="Kit.Tab.Selected.TButton" if not is_iphone else "Kit.Tab.TButton"
        )
        if not is_iphone:
            self._sync_addon_ui(wf.addon_status())
        self._fit()

    def _sync_addon_ui(self, status: wf.AddonStatus) -> None:
        self._addon_var.set(status.summary)
        if status.ready:
            self._addon_pill.set("live", "Add-on ready")
        else:
            self._addon_pill.set("wait", "Add-on missing")
        self._install_btn.set_visible(not status.ready)
        if not status.ready and not self._installing_addon:
            self._install_btn.configure(state="normal")

    def _sync_running_controls(self) -> None:
        running = self._active_source is not None
        self._start_btn.configure(text="Stop" if running else "Start Listening")
        self._cal_btn.configure(state="normal" if running else "disabled")
        self._reset_btn.configure(state="normal" if running else "disabled")
        tab_state = "disabled" if running else "normal"
        self._tab_iphone.configure(state=tab_state)
        self._tab_webcam.configure(state=tab_state)
        self._port_entry.configure(state=tab_state)
        self._cam_combo.configure(state="disabled" if running else "readonly")

    def _copy_ip(self) -> None:
        ip = self._lan_ips[0] if self._lan_ips else "127.0.0.1"
        try:
            self.win.clipboard_clear()
            self.win.clipboard_append(ip)
            self._message_var.set(f"Copied {ip}")
        except tk.TclError:
            pass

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
        self._last_applied_packet = -1
        self._last_diag_update = 0.0
        if self._source_mode == "iphone":
            src = fc.LiveLinkFaceReceiver(cfg)
            try:
                bound = src.start()
            except OSError as exc:
                question_dialog.showwarning(
                    "Face Capture",
                    f"Could not bind UDP port {cfg.port}:\n{exc}",
                    parent=self.win,
                )
                self._pill.set("error", "Port busy")
                return
            self._active_source = src
            self._pill.set("wait", f"Listening · UDP {bound}")
            self._diag_var.set(
                f"Listening on UDP {bound} · 0 packets yet (check Firewall & same Wi-Fi)"
            )
            self._message_var.set("")
        else:
            try:
                cam_idx = max(0, int(self._cam_var.get().strip() or "0"))
            except ValueError:
                cam_idx = 0
            src = wf.WebcamFaceTracker(cfg, camera_index=cam_idx)
            try:
                src.start()
            except Exception as exc:
                question_dialog.showwarning("Webcam Face Capture", str(exc), parent=self.win)
                self._pill.set("error", "Add-on missing")
                return
            self._active_source = src
            self._pill.set("wait", f"Starting webcam #{cam_idx}")
            self._message_var.set("")
        self._sync_running_controls()

    def _stop_source(self) -> None:
        if self._recording:
            self._finish_record()
        src = self._active_source
        self._active_source = None
        if src is not None:
            try:
                src.stop()
            except Exception:
                pass
        if not self._closed and self.win.winfo_exists():
            self._pill.set("idle", "Idle")
            self._diag_var.set("Waiting to start · accepts Live Link binary & OSC")
            self._sync_running_controls()

    def _calibrate(self) -> None:
        if self._active_source is not None:
            self._active_source.calibrate_neutral()
            self._message_var.set("Calibrated neutral expression and resting head angle.")

    def _clear_calibration(self) -> None:
        if self._active_source is not None:
            self._active_source.clear_calibration()
            self._message_var.set("Cleared neutral calibration.")

    def _install_addon(self) -> None:
        if self._installing_addon:
            return
        self._installing_addon = True
        self._install_btn.configure(state="disabled")
        self._addon_pill.set("wait", "Installing…")
        self._addon_var.set("Installing optional Webcam MediaPipe add-on (this may take a minute)…")

        def worker() -> None:
            try:
                st = wf.install_webcam_addon(
                    on_progress=lambda m: self._post_ui(lambda msg=m: self._addon_var.set(msg))
                )
                self._post_ui(lambda: self._addon_installed(st, None))
            except Exception as exc:
                self._post_ui(lambda err=str(exc): self._addon_installed(None, err))

        threading.Thread(target=worker, name="dolly-webcam-addon-install", daemon=True).start()

    def _post_ui(self, fn) -> None:
        if self._closed:
            return
        try:
            if self.win.winfo_exists():
                self.win.after(0, fn)
        except tk.TclError:
            pass

    def _addon_installed(self, status: wf.AddonStatus | None, error: str | None) -> None:
        self._installing_addon = False
        if self._closed or not self.win.winfo_exists():
            return
        if error or status is None:
            self._addon_var.set(f"Install failed: {error}")
            self._addon_pill.set("error", "Install failed")
            self._install_btn.configure(state="normal")
            question_dialog.showwarning("Webcam Add-On", error or "Install failed.", parent=self.win)
            return
        self._sync_addon_ui(status)
        self._message_var.set("Webcam add-on installed.")
        self._fit()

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
            question_dialog.showinfo(
                "Face Capture",
                "Place a character in Scene first to record facial keys.",
                parent=self.win,
            )
            return
        self._record_start_playhead = float(getattr(self.app, "_anim_playhead", 0.0) or 0.0)
        self._active_source.start_recording()
        self._recording = True
        self._rec_btn.configure(text="Stop & Write Keys")
        self._pill.set("rec", "Recording")
        self._message_var.set(
            f"Recording onto {hero[2]} from {self._record_start_playhead:.2f} s…"
        )

    def _finish_record(self) -> None:
        self._recording = False
        if not self._closed and self.win.winfo_exists():
            self._rec_btn.configure(text="Record to Anim Timeline")
        src = self._active_source
        if src is None:
            return
        samples = src.stop_recording()
        hero = self._selected_hero()
        if not samples or hero is None:
            if not self._closed and self.win.winfo_exists():
                self._message_var.set("Recording stopped (no frames received).")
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
            self._commit_to_app(
                f"Recorded {written} facial keys (from {len(samples)} frames) onto {label}."
            )
            if not self._closed and self.win.winfo_exists():
                self._message_var.set(
                    f"Wrote {written} Anim Pose keys (from {len(samples)} frames) onto {label}."
                )
        elif not self._closed and self.win.winfo_exists():
            self._message_var.set("Recording stopped (no keyframes written).")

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
        yaw = float(ctrl.get("head_yaw", 0.0))
        pitch = float(ctrl.get("head_pitch", 0.0))
        self._head_var.set(f"Yaw {yaw:+6.1f}°   Pitch {pitch:+6.1f}°")
        vals = [
            float((pose_patch.get(grp) or {}).get(key, 0.0))
            for _title, grp, key, _lo, _hi in _METER_CHANNELS
        ]
        self._meters.show(vals)

    def _schedule_poll(self) -> None:
        if not self._closed:
            self._poll_job = self.win.after(33, self._poll)

    def _poll(self) -> None:
        self._poll_job = None
        if self._closed or not self.win.winfo_exists():
            return
        src = self._active_source
        if src is not None:
            if isinstance(src, wf.WebcamFaceTracker) and src.last_error:
                err = src.last_error
                self._stop_source()
                self._pill.set("error", "Webcam error")
                self._message_var.set(err)
            else:
                pose, _facs, stats = src.snapshot()
                now = time.monotonic()
                fresh = stats.packets_received > 0 and (now - stats.last_packet_time) <= 1.0
                if self._recording:
                    self._pill.set("rec", "Recording")
                elif fresh:
                    cal = " · calibrated" if stats.calibrated else ""
                    if isinstance(src, fc.LiveLinkFaceReceiver):
                        proto = stats.last_protocol or "LiveLink"
                    else:
                        proto = f"Webcam #{src.camera_index}"
                    self._pill.set("live", f"LIVE {stats.fps:.0f} Hz · {proto}{cal}")
                else:
                    if isinstance(src, fc.LiveLinkFaceReceiver):
                        self._pill.set("wait", f"Listening · UDP {src.bound_port}")
                    else:
                        self._pill.set("wait", f"Webcam #{src.camera_index} · waiting")

                # Update diagnostic line at most twice a second.
                if isinstance(src, fc.LiveLinkFaceReceiver) and (now - self._last_diag_update) >= 0.5:
                    self._last_diag_update = now
                    if stats.packets_received > 0:
                        self._diag_var.set(
                            f"Received {stats.packets_received:,} packets · "
                            f"dropped {stats.packets_dropped} · {stats.last_sender}"
                        )
                    elif stats.packets_dropped > 0:
                        self._diag_var.set(
                            f"Dropped {stats.packets_dropped} unrecognized packets "
                            f"(hex: {stats.last_drop_preview})"
                        )
                    else:
                        self._diag_var.set(
                            f"Listening on UDP {src.bound_port} · 0 packets yet "
                            "(check Firewall & same Wi-Fi)"
                        )

                if stats.packets_received != self._last_applied_packet and pose:
                    self._last_applied_packet = stats.packets_received
                    self._update_meters(pose)
                    if self._stream_live_var.get():
                        self._apply_live_pose_to_hero(pose)
        self._schedule_poll()

    def _shutdown_cleanup(self) -> None:
        self._closed = True
        if self._poll_job is not None:
            try:
                self.win.after_cancel(self._poll_job)
            except tk.TclError:
                pass
            self._poll_job = None
        self._stop_source()
        if getattr(self.app, "_face_capture_window", None) is self:
            self.app._face_capture_window = None

    def _on_destroy(self, event) -> None:
        if event.widget is self.win:
            self._shutdown_cleanup()

    def close(self) -> None:
        self._shutdown_cleanup()
        try:
            if self.win.winfo_exists():
                self.win.destroy()
        except tk.TclError:
            pass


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


__all__ = ["FaceActivityMeters", "FaceCaptureWindow", "StatusPill", "open_face_capture_window"]
