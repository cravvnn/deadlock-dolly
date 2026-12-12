"""Kara-styled desktop Face Capture window for Live Link Face (iPhone binary/OSC),
the optional Webcam MediaPipe Face Landmarker add-on, and audio-driven lip-sync.

Streams live facial expressions and head rotation directly onto the selected
character in Deadlock (using coalesced undo merge keys so live preview never
floods ShotHistory) and records RDP-decimated Pose keyframes onto the Anim
timeline as a single atomic Undo step. The Audio File source analyzes a voice
clip (:mod:`dolly.audio_lipsync`) into mouth shapes, previews them on the meters
and the hero, and writes them as Pose keys at the playhead.
"""
from __future__ import annotations

from dataclasses import replace
import math
from pathlib import Path
import threading
import time
import tkinter as tk
from tkinter import ttk

from . import audio_lipsync as al, face_capture as fc, object_picker as picks, rig_pose, ui_theme, webcam_face as wf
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


class AudioWaveformPreview(tk.Canvas):
    """Kara waveform strip: a rounded ``field`` plate, a ``track`` centreline and ``accent`` peak bars."""

    HEIGHT = 42

    def __init__(self, parent):
        s = self.s = ui_scale(parent)
        super().__init__(
            parent,
            background=T["panel"],
            highlightthickness=0,
            borderwidth=0,
            takefocus=0,
            height=px(s, self.HEIGHT),
            width=1,
        )
        self._peaks: tuple[float, ...] = ()
        self._cursor_frac: float | None = None
        self._seen_size: tuple[int, int] | None = None
        self._cursor_item: int | None = None
        self._empty_text = "No audio loaded"
        self.bind("<Configure>", self._configured, add="+")

    @property
    def peaks(self) -> tuple[float, ...]:
        return self._peaks

    def _configured(self, event) -> None:
        size = (event.width, event.height)
        if size != self._seen_size and event.width > 16:
            self._seen_size = size
            self._redraw()

    def set_peaks(self, peaks: tuple[float, ...] | list[float], *, empty_text: str = "No audio loaded") -> None:
        self._peaks = tuple(max(0.0, min(1.0, float(v))) for v in peaks)
        self._empty_text = empty_text
        self._cursor_frac = None
        self._redraw()

    def set_cursor(self, frac: float | None) -> None:
        self._cursor_frac = None if frac is None else max(0.0, min(1.0, float(frac)))
        self._place_cursor()

    def _size(self) -> tuple[int, int]:
        if self._seen_size is not None:
            return self._seen_size
        return max(1, self.winfo_width()), max(1, self.winfo_height())

    def _redraw(self) -> None:
        self.delete("all")
        self._cursor_item = None
        s = self.s
        width, height = self._size()
        if width <= 16:
            return
        top = self.winfo_toplevel()
        r = px(s, 4)
        plate = T["field"]
        self.create_rectangle(r, 0, width - r, height, width=0, fill=plate)
        self.create_rectangle(0, r, width, height - r, width=0, fill=plate)
        for which, x, y in (("nw", 0, 0), ("ne", width - r, 0), ("sw", 0, height - r), ("se", width - r, height - r)):
            self.create_image(x, y, anchor="nw", image=art.corner_face(top, r, plate, which, surface=T["panel"]))
        pad = px(s, 8)
        mid = height // 2
        x0, x1 = pad, width - pad
        self.create_rectangle(x0, mid, x1, mid + hairline(s), width=0, fill=T["track"])
        if not self._peaks or max(self._peaks) <= 0.0:
            self.create_text(
                width // 2, mid, text=self._empty_text, anchor="center",
                font=fonts.font(self, "small"), fill=T["dim"],
            )
            return
        count = len(self._peaks)
        span = max(1.0, (x1 - x0) / count)
        bar = max(1, int(span * 0.62))
        half = max(1, mid - px(s, 6))
        for i, peak in enumerate(self._peaks):
            if peak <= 0.002:
                continue
            x = int(x0 + i * span)
            h = max(1, int(round(peak * half)))
            self.create_rectangle(x, mid - h, x + bar, mid + h + hairline(s), width=0, fill=T["accent"])
        self._place_cursor()

    def _place_cursor(self) -> None:
        if self._cursor_frac is None or not self._peaks:
            if self._cursor_item is not None:
                self.itemconfigure(self._cursor_item, state="hidden")
            return
        s = self.s
        width, height = self._size()
        pad = px(s, 8)
        x = int(pad + self._cursor_frac * max(1, width - 2 * pad))
        if self._cursor_item is None:
            self._cursor_item = self.create_rectangle(0, 0, 0, 0, width=0, fill=T["text"])
        self.coords(self._cursor_item, x, px(s, 4), x + max(1, px(s, 2)), height - px(s, 4))
        self.itemconfigure(self._cursor_item, state="normal")
        self.tag_raise(self._cursor_item)


class FaceCaptureWindow:
    """Non-modal Kara tool window for iPhone Live Link / Webcam capture and audio lip-sync."""

    def __init__(self, app):
        self.app = app
        self._closed = False
        self._active_source: fc.LiveLinkFaceReceiver | wf.WebcamFaceTracker | None = None
        self._recording = False
        self._record_start_playhead = 0.0
        self._record_t0 = 0.0
        self._anim_synced = False
        self._countdown_job: str | None = None
        self._countdown_left = 0
        self._timeline_audio_checked = 0.0
        self._last_applied_packet = -1
        self._last_diag_update = 0.0
        self._poll_job: str | None = None
        self._hero_choices: list[tuple[int, int, str]] = []  # (index, uid, label)
        self._readouts: list[tk.StringVar] = []
        self._installing_addon = False
        self._source_mode = "iphone"
        self._lan_ips = fc.local_lan_ipv4_addresses()
        # Audio File source.
        self._audio_path: Path | None = None
        self._audio_pcm: tuple[list[float], int] | None = None
        self._audio_result: al.AudioLipSyncResult | None = None
        self._audio_result_key: tuple | None = None
        self._audio_thread: threading.Thread | None = None
        self._audio_load_token = 0
        self._audio_lock = threading.Lock()
        self._audio_pending: tuple | None = None
        self._audio_preview_job: str | None = None
        self._audio_previewing = False
        self._audio_preview_t0 = 0.0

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
        self._drive_head_xyz_var = tk.BooleanVar(self.win, True)
        self._head_xyz_mode_var = tk.StringVar(self.win, "Lean (Body)")
        self._drive_eyes_var = tk.BooleanVar(self.win, True)
        self._drive_morphs_var = tk.BooleanVar(self.win, True)
        self._mirror_var = tk.BooleanVar(self.win, True)
        self._smooth_var = tk.DoubleVar(self.win, 45.0)
        self._gain_var = tk.DoubleVar(self.win, 1.0)
        self._tol_var = tk.DoubleVar(self.win, 3.0)
        self._addon_var = tk.StringVar(self.win, wf.addon_status().summary)
        self._head_var = tk.StringVar(self.win, "Yaw +0.0°  Pitch +0.0°  Roll +0.0°")
        self._webcam_preview_photo: tk.PhotoImage | None = None
        self._last_preview_ppm: bytes | None = None
        self._message_var = tk.StringVar(self.win, "")
        self._audio_file_var = tk.StringVar(self.win, "No file chosen")
        self._audio_info_var = tk.StringVar(
            self.win, "WAV reads directly · MP3, OGG, FLAC, M4A and AAC decode through FFmpeg"
        )
        self._audio_at_playhead_var = tk.BooleanVar(self.win, True)
        self._audio_start_var = tk.StringVar(self.win, f"{self._playhead():.2f}")
        self._audio_blinks_var = tk.BooleanVar(self.win, True)
        self._audio_backend_var = tk.StringVar(self.win, "Built-in (Fast)")
        self._audio_transcript_var = tk.StringVar(self.win, "")
        found_rhubarb = al.find_rhubarb()
        self._rhubarb_path: Path | None = found_rhubarb
        self._rhubarb_cues_cache: tuple[tuple, float, tuple[al.VisemeCue, ...]] | None = None
        self._sync_anim_var = tk.BooleanVar(self.win, True)
        self._countdown_var = tk.BooleanVar(self.win, True)
        self._asym_var = tk.StringVar(self.win, "L/R symmetric")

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
            width=132,
        )
        row.gap(6)
        self._tab_webcam = row.widget(
            ttk.Button(
                row.host,
                text="Webcam MediaPipe",
                style="Kit.Tab.TButton",
                command=lambda: self._set_source("webcam"),
            ),
            width=144,
        )
        row.gap(6)
        self._tab_audio = row.widget(
            ttk.Button(
                row.host,
                text="Audio File",
                style="Kit.Tab.TButton",
                command=lambda: self._set_source("audio"),
            ),
            width=100,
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
        row.gap(10)
        row.widget(
            ttk.Checkbutton(
                row.host,
                text="Mirror",
                variable=self._mirror_var,
                command=self._apply_live_config,
                style="Kit.TCheckbutton",
            )
        )
        row.gap(12)
        self._addon_pill = row.widget(StatusPill(row.host, surface=panel))
        row.push()
        self._install_btn = row.button("Install Webcam Add-On…", self._install_addon)
        wc.text(textvariable=self._addon_var, tone="dim", top=6)
        preview_row = wc.row(height=wf.PREVIEW_HEIGHT + 4, top=8)
        preview_row.label("Preview", width=_LABEL_W)
        self._webcam_preview = tk.Canvas(
            preview_row.host,
            width=wf.PREVIEW_WIDTH,
            height=wf.PREVIEW_HEIGHT,
            background=T["field"],
            highlightthickness=1,
            highlightbackground=T["dim"],
            borderwidth=0,
        )
        self._webcam_preview_img_id = self._webcam_preview.create_image(
            wf.PREVIEW_WIDTH // 2, wf.PREVIEW_HEIGHT // 2, anchor="center"
        )
        self._webcam_preview_txt_id = self._webcam_preview.create_text(
            wf.PREVIEW_WIDTH // 2, wf.PREVIEW_HEIGHT // 2,
            text="Camera off", fill=T["muted"], font=fonts.font(self.win, "small"),
        )
        preview_row.widget(self._webcam_preview, width=wf.PREVIEW_WIDTH, height=wf.PREVIEW_HEIGHT)
        preview_row.gap(12)
        self._webcam_hint_var = tk.StringVar(
            self.win,
            "Tracks expressions, head pitch/yaw/roll, and 3D head XYZ lean. "
            "Click Calibrate Neutral after sitting comfortably.",
        )
        preview_row.widget(
            tk.Label(
                preview_row.host,
                textvariable=self._webcam_hint_var,
                bg=panel,
                fg=T["dim"],
                font=fonts.font(self.win, "small"),
                justify="left",
                wraplength=px(s, 230),
                anchor="nw",
            ),
            width="fill",
            height=wf.PREVIEW_HEIGHT,
        )
        wc.set_visible(False)

        au = self._audio = c1.section(top=12)
        row = au.row()
        row.label("Audio file", width=_LABEL_W)
        row.widget(
            tk.Label(
                row.host,
                textvariable=self._audio_file_var,
                bg=panel,
                fg=T["text"],
                font=fonts.font(self.win, "body"),
                anchor="w",
                padx=0,
                pady=0,
                borderwidth=0,
            ),
            width="fill",
        )
        row.gap(10)
        self._audio_timeline_btn = row.button(
            "Use timeline", self._use_timeline_audio, kind="quiet", state="disabled"
        )
        row.info(
            "Use timeline loads the voice clip on the Anim timeline at its offset. "
            "Load audio in the Anim dock first to enable it."
        )
        row.gap(6)
        self._audio_browse_btn = row.button("Browse…", self._browse_audio, kind="quiet")
        self._waveform = AudioWaveformPreview(au.host)
        au.block(self._waveform, top=8, height=AudioWaveformPreview.HEIGHT)
        au.text(textvariable=self._audio_info_var, tone="dim", top=6)
        row = au.row(height=20, top=8)
        row.label("Start", width=_LABEL_W)
        row.widget(
            ttk.Checkbutton(
                row.host,
                text="At playhead",
                variable=self._audio_at_playhead_var,
                command=self._sync_audio_start,
                style="Kit.TCheckbutton",
            )
        )
        row.gap(10)
        self._audio_start_entry = ttk.Entry(
            row.host, textvariable=self._audio_start_var, style="Kit.TEntry"
        )
        row.widget(self._audio_start_entry, width=number_width(self._audio_start_entry, "9999.99", 64) / s)
        row.gap(6)
        row.label("s")
        row.push()
        row.widget(
            ttk.Checkbutton(
                row.host,
                text="Natural blinks",
                variable=self._audio_blinks_var,
                style="Kit.TCheckbutton",
            )
        )
        row = au.row(top=8)
        row.label("Analyzer", width=_LABEL_W)
        self._audio_backend_combo = row.widget(
            ttk.Combobox(
                row.host,
                textvariable=self._audio_backend_var,
                values=("Built-in (Fast)", "Rhubarb (Phoneme)"),
                state="readonly",
                style="Kit.TCombobox",
            ),
            width=165,
        )
        self._audio_backend_combo.bind("<<ComboboxSelected>>", self._on_audio_backend_changed)
        row.gap(8)
        self._rhubarb_browse_btn = row.button(
            "Locate Rhubarb…", self._browse_rhubarb, kind="quiet"
        )
        row.info(
            "Built-in uses zero-dependency speech energy. Rhubarb (MIT) uses an optional "
            "rhubarb.exe binary for phoneme-accurate A-H/X visemes."
        )
        row = au.row(top=6)
        row.label("Transcript", width=_LABEL_W)
        self._audio_transcript_entry = ttk.Entry(
            row.host, textvariable=self._audio_transcript_var, style="Kit.TEntry"
        )
        row.widget(self._audio_transcript_entry, width="fill")
        row.gap(6)
        self._audio_reanalyze_btn = row.button(
            "Re-analyze", self._reanalyze_audio, kind="quiet"
        )
        au.set_visible(False)
        self._sync_audio_start()
        self._sync_audio_backend_ui()

        ro = self._rec_opts = c1.section(top=10)
        row = ro.row(height=20)
        row.label("Record", width=_LABEL_W)
        row.widget(
            ttk.Checkbutton(
                row.host,
                text="Sync with Anim playback",
                variable=self._sync_anim_var,
                style="Kit.TCheckbutton",
            )
        )
        row.gap(16)
        row.widget(
            ttk.Checkbutton(
                row.host,
                text="3-2-1 countdown",
                variable=self._countdown_var,
                style="Kit.TCheckbutton",
            )
        )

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
        row = c2.row(height=24)
        row.label("Drive", width=_LABEL_W)
        for i, (name, var) in enumerate((
            ("Head", self._drive_head_var),
            ("Head XYZ", self._drive_head_xyz_var),
            ("Eyes", self._drive_eyes_var),
            ("Morphs", self._drive_morphs_var),
        )):
            if i:
                row.gap(12)
            row.widget(
                ttk.Checkbutton(
                    row.host,
                    text=name,
                    variable=var,
                    command=self._apply_live_config,
                    style="Kit.TCheckbutton",
                )
            )
        row.push()
        self._head_xyz_combo = row.widget(
            ttk.Combobox(
                row.host,
                textvariable=self._head_xyz_mode_var,
                values=("Lean (Body)", "Root (6-DoF)", "Lean + Root"),
                state="readonly",
                style="Kit.TCombobox",
            ),
            width=116,
        )
        self._head_xyz_combo.bind("<<ComboboxSelected>>", lambda _e: self._apply_live_config())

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
        c3.text(textvariable=self._asym_var, tone="dim", top=6)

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
        if mode not in ("iphone", "webcam", "audio"):
            return
        self._stop_audio_preview()
        self._cancel_countdown()
        self._source_mode = mode
        self._iphone.set_visible(mode == "iphone")
        self._webcam.set_visible(mode == "webcam")
        self._audio.set_visible(mode == "audio")
        self._rec_opts.set_visible(mode != "audio")
        for tab, key in ((self._tab_iphone, "iphone"), (self._tab_webcam, "webcam"), (self._tab_audio, "audio")):
            tab.configure(style="Kit.Tab.Selected.TButton" if key == mode else "Kit.Tab.TButton")
        if mode == "webcam":
            self._sync_addon_ui(wf.addon_status())
        if mode == "audio":
            self._sync_audio_start()
            if self._audio_result is not None:
                self._pill.set("idle", "Audio ready")
            else:
                self._pill.set("idle", "Idle")
        else:
            self._pill.set("idle", "Idle")
        self._message_var.set("")
        self._sync_running_controls()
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
        audio = self._source_mode == "audio"
        if audio:
            self._sync_timeline_audio_btn()
            previewing = self._audio_previewing
            self._start_btn.configure(
                text="Stop Preview" if previewing else "Preview Meters",
                state="normal" if self._audio_result is not None else "disabled",
            )
            self._cal_btn.configure(state="disabled")
            self._reset_btn.configure(state="disabled")
            if not self._recording:
                self._rec_btn.configure(
                    text="Write Lip-Sync Keys",
                    state="normal" if self._audio_result is not None else "disabled",
                )
        else:
            self._start_btn.configure(text="Stop" if running else "Start Listening", state="normal")
            self._cal_btn.configure(state="normal" if running else "disabled")
            self._reset_btn.configure(state="normal" if running else "disabled")
            if not self._recording and self._countdown_job is None:
                self._rec_btn.configure(text="Record to Anim Timeline", state="normal")
        tab_state = "disabled" if running else "normal"
        self._tab_iphone.configure(state=tab_state)
        self._tab_webcam.configure(state=tab_state)
        self._tab_audio.configure(state=tab_state)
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

    def _selected_head_xyz_mode(self) -> str:
        raw = self._head_xyz_mode_var.get().casefold()
        if "both" in raw or "+" in raw:
            return "both"
        if "root" in raw:
            return "root"
        return "lean"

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
            drive_head_xyz=bool(self._drive_head_xyz_var.get()),
            head_xyz_mode=self._selected_head_xyz_mode(),
            drive_eyes=bool(self._drive_eyes_var.get()),
            drive_morphs=bool(self._drive_morphs_var.get()),
            mirror=bool(self._mirror_var.get()),
        )

    def _apply_live_config(self) -> None:
        src = self._active_source
        if src is not None:
            cfg = self._make_config()
            src.config.smoothing_min_cutoff = cfg.smoothing_min_cutoff
            src.config.gain = cfg.gain
            src.config.drive_head = cfg.drive_head
            src.config.drive_head_xyz = cfg.drive_head_xyz
            src.config.head_xyz_mode = cfg.head_xyz_mode
            src.config.drive_eyes = cfg.drive_eyes
            src.config.drive_morphs = cfg.drive_morphs
            src.config.mirror = cfg.mirror

    def _toggle_listen(self) -> None:
        if self._source_mode == "audio":
            self._toggle_audio_preview()
            return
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
        self._publish_app_state()

    def _stop_source(self) -> None:
        self._cancel_countdown()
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
            self._reset_webcam_preview()
            self._sync_running_controls()
        self._publish_app_state()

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
        if self._source_mode == "audio":
            self._write_audio_keys()
            return
        if self._countdown_job is not None:
            self._cancel_countdown(message="Recording cancelled.")
            return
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
        if self._countdown_var.get():
            self._countdown_left = 3
            self._rec_btn.configure(text="Cancel")
            self._countdown_tick()
            return
        self._begin_record()

    def _countdown_tick(self) -> None:
        self._countdown_job = None
        if self._closed or self._active_source is None:
            return
        if self._countdown_left <= 0:
            self._begin_record()
            return
        self._pill.set("wait", f"Starting in {self._countdown_left}…")
        self._message_var.set("Get ready…")
        self._countdown_left -= 1
        try:
            if self.win.winfo_exists():
                self._countdown_job = self.win.after(1000, self._countdown_tick)
        except tk.TclError:
            pass

    def _cancel_countdown(self, *, message: str | None = None) -> None:
        job, self._countdown_job = self._countdown_job, None
        self._countdown_left = 0
        if job is None:
            return
        try:
            self.win.after_cancel(job)
        except tk.TclError:
            pass
        if self._closed:
            return
        try:
            if not self.win.winfo_exists():
                return
        except tk.TclError:
            return
        self._rec_btn.configure(text="Record to Anim Timeline")
        if self._active_source is None:
            self._pill.set("idle", "Idle")
        if message:
            self._message_var.set(message)

    def _anim_transport(self, play: bool) -> bool:
        """Start or pause Anim playback through the app's hook when it has
        one (``_anim_set_playing(bool)`` or ``_anim_play_toggle()``); False
        when there is none (the take then keys from the playhead by wall clock)."""
        app = self.app
        try:
            setter = getattr(app, "_anim_set_playing", None)
            if callable(setter):
                setter(bool(play))
                return True
            toggle = getattr(app, "_anim_play_toggle", None)
            if callable(toggle):
                if bool(getattr(app, "_anim_playing", not play)) != bool(play):
                    toggle()
                return True
        except Exception:
            return False
        return False

    def _begin_record(self) -> None:
        src = self._active_source
        hero = self._selected_hero()
        if src is None or hero is None or self._closed:
            self._sync_running_controls()
            return
        self._record_start_playhead = self._playhead()
        self._record_t0 = time.monotonic()
        src.start_recording()
        self._recording = True
        self._anim_synced = bool(self._sync_anim_var.get()) and self._anim_transport(True)
        self._rec_btn.configure(text="Stop & Write Keys")
        self._pill.set("rec", "Recording")
        synced = " in sync with Anim playback" if self._anim_synced else ""
        self._message_var.set(
            f"Recording onto {hero[2]} from {self._record_start_playhead:.2f} s{synced}…"
        )
        self._publish_app_state()

    def _finish_record(self) -> None:
        self._recording = False
        if self._anim_synced:
            self._anim_synced = False
            self._anim_transport(False)
        if not self._closed and self.win.winfo_exists():
            self._rec_btn.configure(text="Record to Anim Timeline")
        src = self._active_source
        if src is None:
            self._publish_app_state()
            return
        samples = src.stop_recording()
        hero = self._selected_hero()
        if not samples or hero is None:
            if not self._closed and self.win.winfo_exists():
                self._message_var.set("Recording stopped (no frames received).")
            self._publish_app_state()
            return
        idx, uid, label = hero
        objects = picks.objects(self.app.project)
        if not 0 <= idx < len(objects) or int(getattr(objects[idx], "uid", 0)) != uid:
            self._refresh_heroes()
            if not self._closed and self.win.winfo_exists():
                question_dialog.showinfo(
                    "Face Capture",
                    "That character is no longer in the scene. Pick a target hero and try again.",
                    parent=self.win,
                )
            self._publish_app_state()
            return
        # Key the first frame at its wall-clock delay after the record start,
        # so the take lines up with the timeline it played against.
        lead = float(samples[0][0]) - self._record_t0
        start = self._record_start_playhead + (lead if 0.0 <= lead <= 2.0 else 0.0)
        base_pose = objects[idx].rig_pose
        updated_tl, written = fc.record_face_take_to_timeline(
            getattr(self.app.project, "anim_timeline", None),
            uid,
            samples,
            base_pose=base_pose,
            start_time_s=start,
            epsilon=float(self._tol_var.get()),
            replace_range=True,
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
            self._publish_app_state()
        else:
            self._publish_app_state()

    # ------------------------------------------------------------------ Audio File source

    def _playhead(self) -> float:
        try:
            return max(0.0, float(getattr(self.app, "_anim_playhead", 0.0) or 0.0))
        except (TypeError, ValueError):
            return 0.0

    def _sync_audio_start(self) -> None:
        at_playhead = bool(self._audio_at_playhead_var.get())
        if at_playhead:
            self._audio_start_var.set(f"{self._playhead():.2f}")
        self._audio_start_entry.configure(state="disabled" if at_playhead else "normal")

    def _audio_start_time(self) -> float:
        if self._audio_at_playhead_var.get():
            return self._playhead()
        try:
            value = float(self._audio_start_var.get().strip() or 0.0)
            return value if math.isfinite(value) else self._playhead()
        except ValueError:
            return self._playhead()

    def _configured_ffmpeg(self) -> str | None:
        var = getattr(self.app, "ffmpeg_path", None)
        try:
            value = var.get() if hasattr(var, "get") else var
        except tk.TclError:
            return None
        text = str(value).strip() if value else ""
        return text or None

    def _timeline_audio(self) -> tuple[Path, float] | None:
        """The Anim timeline's audio ``(path, offset_s)`` when a readable file is loaded."""
        audio = getattr(getattr(self.app, "project", None), "anim_audio", None)
        if not audio:
            return None
        if isinstance(audio, dict):
            path, offset = audio.get("path"), audio.get("offset_s", 0.0)
        else:
            path, offset = getattr(audio, "path", None), getattr(audio, "offset_s", 0.0)
        if not path:
            return None
        try:
            p = Path(str(path))
            if not p.is_file():
                return None
            return p, float(offset or 0.0)
        except (OSError, TypeError, ValueError):
            return None

    def _sync_timeline_audio_btn(self) -> None:
        self._timeline_audio_checked = time.monotonic()
        state = "normal" if self._timeline_audio() is not None else "disabled"
        try:
            self._audio_timeline_btn.configure(state=state)
        except tk.TclError:
            pass

    def _use_timeline_audio(self) -> None:
        found = self._timeline_audio()
        if found is None:
            self._sync_timeline_audio_btn()
            self._message_var.set("Load audio on the Anim timeline first.")
            return
        path, offset = found
        self._audio_at_playhead_var.set(False)
        self._sync_audio_start()
        self._audio_start_var.set(f"{offset:.2f}")
        self._load_audio(path)
        if offset < 0.0:
            self._message_var.set(
                f"Using timeline audio {path.name} (offset {offset:+.2f} s; lip-sync trims to 0.00 s)."
            )
        else:
            self._message_var.set(f"Using timeline audio {path.name} at {offset:.2f} s.")

    def _browse_audio(self) -> None:
        from tkinter import filedialog

        initial = str(self._audio_path.parent) if self._audio_path is not None else None
        kwargs = {
            "parent": self.win,
            "title": "Choose a voice clip for lip-sync",
            "filetypes": al.FILE_TYPES,
        }
        if initial:
            kwargs["initialdir"] = initial
        try:
            grab = self.win.grab_current()
            if grab is not None:
                grab.grab_release()
        except (tk.TclError, AttributeError, KeyError):
            pass
        try:
            try:
                from .gui import _run_file_dialog
            except ImportError:
                path = filedialog.askopenfilename(**kwargs)
            else:
                path = _run_file_dialog(self.app, filedialog.askopenfilename, **kwargs)
        except tk.TclError:
            path = ""
        finally:
            if not self._closed:
                try:
                    if self.win.winfo_exists():
                        self.win.lift()
                        self.win.focus_force()
                except tk.TclError:
                    pass
        if path and not self._closed:
            self._load_audio(path)

    def _selected_audio_backend(self) -> str:
        return "rhubarb" if "rhubarb" in self._audio_backend_var.get().casefold() else "biquad"

    def _sync_audio_backend_ui(self) -> None:
        is_rhubarb = self._selected_audio_backend() == "rhubarb"
        state = "normal" if is_rhubarb else "disabled"
        self._audio_transcript_entry.configure(state=state)
        self._audio_reanalyze_btn.configure(
            state="normal" if (self._audio_path is not None) else "disabled"
        )

    def _on_audio_backend_changed(self, _event=None) -> None:
        self._sync_audio_backend_ui()
        if self._selected_audio_backend() == "rhubarb":
            found = al.find_rhubarb(self._rhubarb_path)
            if found is not None:
                self._rhubarb_path = found
            else:
                self._message_var.set("Rhubarb not found yet — click Locate Rhubarb… to pick rhubarb.exe.")
                return
        if self._audio_path is not None:
            self._load_audio(self._audio_path)

    def _browse_rhubarb(self) -> None:
        from tkinter import filedialog

        filetypes = (
            ("Rhubarb CLI", "rhubarb.exe" if Path.cwd().drive else "rhubarb"),
            ("All files", "*.*"),
        )
        try:
            from .gui import _run_file_dialog
            chosen = _run_file_dialog(
                self.app, filedialog.askopenfilename, parent=self.win,
                title="Locate MIT Rhubarb CLI executable", filetypes=filetypes,
            )
        except Exception:
            chosen = filedialog.askopenfilename(
                parent=self.win, title="Locate MIT Rhubarb CLI executable", filetypes=filetypes,
            )
        if not chosen or self._closed:
            return
        self._rhubarb_path = Path(chosen)
        self._rhubarb_cues_cache = None
        self._message_var.set(f"Rhubarb CLI set to {self._rhubarb_path.name}.")
        if self._selected_audio_backend() == "rhubarb" and self._audio_path is not None:
            self._load_audio(self._audio_path)

    def _reanalyze_audio(self) -> None:
        if self._audio_path is not None:
            self._rhubarb_cues_cache = None
            self._load_audio(self._audio_path)

    def _audio_settings_key(self) -> tuple:
        smooth = round(float(self._smooth_var.get()), 1)
        gain = round(float(self._gain_var.get()), 3)
        backend = self._selected_audio_backend()
        rhubarb_str = str(self._rhubarb_path) if self._rhubarb_path else ""
        transcript = self._audio_transcript_var.get().strip() if backend == "rhubarb" else ""
        return (smooth, gain, bool(self._audio_blinks_var.get()), backend, rhubarb_str, transcript)

    def _analyze_pcm(
        self,
        pcm: tuple[list[float], int],
        key: tuple,
        *,
        audio_path: Path | None = None,
    ) -> al.AudioLipSyncResult:
        smooth, gain, blinks, backend, rhubarb_str, transcript = key
        samples, rate = pcm
        if backend == "rhubarb":
            path = audio_path or self._audio_path
            if path is None:
                raise al.AudioLipSyncError("Choose an audio file first.")
            cache_key = (str(path), rhubarb_str, transcript)
            cached = self._rhubarb_cues_cache
            if cached is not None and cached[0] == cache_key:
                dur_s, cues = cached[1], cached[2]
            else:
                dur_s, cues = al.run_rhubarb_cues(
                    path,
                    rhubarb=rhubarb_str or None,
                    transcript=transcript or None,
                    samples=samples,
                    sample_rate=rate,
                    ffmpeg=self._configured_ffmpeg(),
                )
                self._rhubarb_cues_cache = (cache_key, dur_s, cues)
            duration = max(dur_s, len(samples) / float(rate))
            return al.analyze_rhubarb_cues(
                cues, duration, rate, al.waveform_peaks(samples),
                fps=30.0,
                gain=gain,
                smoothing=smooth / 100.0,
                add_blinks=blinks,
                add_head_emphasis=True,
            )
        return al.analyze_samples(
            samples, rate,
            fps=30.0,
            gain=gain,
            smoothing=smooth / 100.0,
            add_blinks=blinks,
            add_head_emphasis=True,
        )

    def _load_audio(self, path) -> None:
        """Decode and analyze ``path`` on a worker thread; the UI updates when it lands."""
        p = Path(path)
        self._stop_audio_preview()
        with self._audio_lock:
            self._audio_load_token += 1
            token = self._audio_load_token
            self._audio_pending = None
        # Clear any previous clip so preview/write cannot fire on stale audio while decoding.
        self._audio_path = None
        self._audio_pcm = None
        self._audio_result = None
        self._audio_result_key = None
        key = self._audio_settings_key()
        ffmpeg = self._configured_ffmpeg()
        self._audio_file_var.set(p.name)
        self._audio_info_var.set("Analyzing speech…")
        self._waveform.set_peaks((), empty_text="Analyzing…")
        if self._source_mode == "audio":
            self._pill.set("wait", "Analyzing audio")
        self._sync_running_controls()

        def worker() -> None:
            try:
                pcm = al.load_audio_mono(p, ffmpeg=ffmpeg)
                if not pcm[0]:
                    raise al.AudioLipSyncError(f"“{p.name}” contains no audio samples.")
                result = self._analyze_pcm(pcm, key, audio_path=p)
            except Exception as exc:
                # Tk is only touched on the UI thread: _poll picks this up.
                with self._audio_lock:
                    if token == self._audio_load_token:
                        self._audio_pending = (token, p, None, None, None, str(exc))
                return
            with self._audio_lock:
                if token == self._audio_load_token:
                    self._audio_pending = (token, p, pcm, result, key, None)

        thread = self._audio_thread = threading.Thread(
            target=worker, name="dolly-audio-lipsync", daemon=True
        )
        thread.start()

    def _audio_loaded(self, token, path, pcm, result, key, error) -> None:
        if self._closed or token != self._audio_load_token:
            return
        try:
            if not self.win.winfo_exists():
                return
        except tk.TclError:
            return
        if error or result is None:
            self._audio_path = None
            self._audio_pcm = None
            self._audio_result = None
            self._audio_result_key = None
            self._audio_file_var.set("No file chosen")
            self._audio_info_var.set("Could not read that file.")
            self._waveform.set_peaks(())
            if self._source_mode == "audio":
                self._pill.set("error", "Audio error")
            self._sync_running_controls()
            if self._source_mode == "audio":
                question_dialog.showwarning("Audio Lip-Sync", error or "Could not read audio.", parent=self.win)
            return
        self._audio_path = Path(path)
        self._audio_pcm = pcm
        self._audio_result = result
        self._audio_result_key = key
        self._waveform.set_peaks(result.waveform_peaks)
        rate = result.sample_rate
        rate_text = f"{rate / 1000:.1f} kHz" if rate % 1000 else f"{rate // 1000} kHz"
        backend_note = (
            f" · Rhubarb ({len(result.viseme_cues)} cues)"
            if result.backend == "rhubarb"
            else ""
        )
        self._audio_info_var.set(
            f"{result.duration_s:.2f} s · {rate_text} · {result.frame_count} frames analyzed{backend_note}"
        )
        self._sync_audio_backend_ui()
        if self._source_mode == "audio":
            self._pill.set("idle", "Audio ready")
            self._message_var.set(f"Loaded {self._audio_path.name}.")
        self._sync_running_controls()

    def _current_audio_result(self) -> al.AudioLipSyncResult | None:
        """The analyzed take, re-analyzed when Gain, Smoothing or blinks changed."""
        if self._audio_pcm is None:
            return self._audio_result
        key = self._audio_settings_key()
        if key != self._audio_result_key:
            self._audio_result = self._analyze_pcm(self._audio_pcm, key)
            self._audio_result_key = key
        return self._audio_result

    def _routed_audio_patch(self, patch: dict) -> dict:
        return al.route_patch(
            patch,
            drive_head=bool(self._drive_head_var.get()),
            drive_morphs=bool(self._drive_morphs_var.get()),
        )

    def _toggle_audio_preview(self) -> None:
        if self._audio_previewing:
            self._stop_audio_preview()
            return
        result = self._current_audio_result()
        if result is None or not result.samples:
            return
        self._audio_previewing = True
        self._audio_preview_t0 = time.monotonic()
        self._message_var.set("")
        self._audio_preview_job = self.win.after(0, self._audio_preview_tick)
        self._sync_running_controls()

    def _audio_preview_tick(self) -> None:
        self._audio_preview_job = None
        if self._closed or not self._audio_previewing:
            return
        result = self._audio_result
        if result is None:
            self._stop_audio_preview()
            return
        t = time.monotonic() - self._audio_preview_t0
        if t > result.duration_s:
            self._stop_audio_preview(message="Preview finished.")
            return
        patch = self._routed_audio_patch(result.patch_at(t))
        self._update_meters(patch)
        self._waveform.set_cursor(t / max(1e-6, result.duration_s))
        self._pill.set("live", f"Preview {t:4.1f} / {result.duration_s:.1f} s")
        if self._stream_live_var.get():
            self._apply_live_pose_to_hero(patch)
        if not self._closed and self._audio_previewing:
            try:
                if self.win.winfo_exists():
                    self._audio_preview_job = self.win.after(33, self._audio_preview_tick)
            except tk.TclError:
                pass

    def _stop_audio_preview(self, *, message: str | None = None) -> None:
        was_active = self._audio_previewing or self._audio_preview_job is not None
        self._audio_previewing = False
        job, self._audio_preview_job = self._audio_preview_job, None
        if job is not None:
            try:
                self.win.after_cancel(job)
            except tk.TclError:
                pass
        if self._closed:
            return
        try:
            if not self.win.winfo_exists():
                return
        except tk.TclError:
            return
        if was_active:
            self._waveform.set_cursor(None)
            self._update_meters({})
            if self._source_mode == "audio":
                self._pill.set("idle", "Audio ready" if self._audio_result is not None else "Idle")
            if message:
                self._message_var.set(message)
            self._sync_running_controls()

    def _write_audio_keys(self) -> None:
        self._stop_audio_preview()
        result = self._current_audio_result()
        if result is None:
            question_dialog.showinfo(
                "Audio Lip-Sync", "Choose an audio file first.", parent=self.win
            )
            return
        hero = self._selected_hero()
        if hero is None:
            question_dialog.showinfo(
                "Audio Lip-Sync",
                "Place a character in Scene first to write lip-sync keys.",
                parent=self.win,
            )
            return
        if not (self._drive_head_var.get() or self._drive_morphs_var.get()):
            self._message_var.set("Turn on Head or Morphs under Drive to write lip-sync keys.")
            return
        idx, uid, label = hero
        objects = picks.objects(self.app.project)
        if not 0 <= idx < len(objects) or int(getattr(objects[idx], "uid", 0)) != uid:
            self._refresh_heroes()
            question_dialog.showinfo(
                "Audio Lip-Sync",
                "That character is no longer in the scene. Pick a target hero and try again.",
                parent=self.win,
            )
            return
        base_pose = objects[idx].rig_pose
        start = self._audio_start_time()
        updated_tl, written = al.write_audio_lipsync_to_timeline(
            getattr(self.app.project, "anim_timeline", None),
            uid,
            result,
            base_pose=base_pose,
            start_time_s=start,
            epsilon=float(self._tol_var.get()),
            drive_head=bool(self._drive_head_var.get()),
            drive_morphs=bool(self._drive_morphs_var.get()),
        )
        if written <= 0:
            self._message_var.set("No lip-sync keys written.")
            return
        self.app.project = replace(self.app.project, anim_timeline=updated_tl)
        name = self._audio_path.name if self._audio_path is not None else "audio"
        self._commit_to_app(
            f"Wrote {written} lip-sync keys from {name} onto {label} at {start:.2f} s."
        )
        if not self._closed and self.win.winfo_exists():
            self._message_var.set(f"Wrote {written} lip-sync keys onto {label}.")

    def _publish_app_state(self) -> None:
        app = self.app
        pub = getattr(app, "_publish_editor_state", None)
        if callable(pub):
            try:
                pub()
            except Exception:
                pass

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
        for group in ("controls", "face", "face_expr", "face_lr"):
            if pose_patch.get(group):
                existing = dict(merged.get(group) or {})
                if group == "face_expr":
                    existing.pop("preset", None)
                    existing.pop("strength", None)
                existing.update(pose_patch[group])
                merged[group] = existing
        if pose_patch.get("root_pos") is not None:
            merged["root_pos"] = list(pose_patch["root_pos"])
        validated = rig_pose.validate(merged)
        if validated == objects[idx].rig_pose:
            return
        self.app.project = picks.set_rig_pose(self.app.project, idx, validated)
        self._commit_to_app(merge_key=("face_capture_live", uid))

    def _reset_webcam_preview(self) -> None:
        self._last_preview_ppm = None
        self._webcam_preview_photo = None
        try:
            self._webcam_preview.itemconfigure(self._webcam_preview_img_id, image="")
            self._webcam_preview.itemconfigure(self._webcam_preview_txt_id, text="Camera off", state="normal")
            self._webcam_preview.configure(highlightbackground=T["dim"])
        except tk.TclError:
            pass

    def _refresh_webcam_preview(self, tracker: wf.WebcamFaceTracker) -> None:
        ppm, detected = tracker.latest_preview_ppm()
        if ppm is None or ppm is self._last_preview_ppm:
            return
        self._last_preview_ppm = ppm
        try:
            photo = tk.PhotoImage(master=self.win, data=ppm)
            self._webcam_preview_photo = photo
            self._webcam_preview.itemconfigure(self._webcam_preview_img_id, image=photo)
            self._webcam_preview.itemconfigure(self._webcam_preview_txt_id, state="hidden")
            self._webcam_preview.configure(
                highlightbackground=T["status_ready"] if detected else T["warn"]
            )
        except tk.TclError:
            pass

    def _update_meters(self, pose_patch: dict) -> None:
        ctrl = pose_patch.get("controls") or {}
        yaw = float(ctrl.get("head_yaw", 0.0))
        pitch = float(ctrl.get("head_pitch", 0.0))
        roll = float(ctrl.get("head_roll", 0.0))
        src = self._active_source
        xyz_text = ""
        if src is not None and hasattr(src, "head_xyz_cm"):
            hx, hy, hz = src.head_xyz_cm()
            if abs(hx) >= 0.5 or abs(hy) >= 0.5 or abs(hz) >= 0.5:
                xyz_text = f"  XYZ {hx:+.0f}/{hy:+.0f}/{hz:+.0f}cm"
        self._head_var.set(f"Yaw {yaw:+5.1f}°  Pitch {pitch:+5.1f}°  Roll {roll:+5.1f}°{xyz_text}")
        vals = [
            float((pose_patch.get(grp) or {}).get(key, 0.0))
            for _title, grp, key, _lo, _hi in _METER_CHANNELS
        ]
        self._meters.show(vals)
        asym = fc.face_asymmetry(pose_patch)
        if asym:
            parts = [f"{name} {left} / {right}" for name, (left, right) in list(asym.items())[:3]]
            self._asym_var.set("Asymmetric L/R · " + " · ".join(parts))
        else:
            self._asym_var.set("L/R symmetric")

    def _schedule_poll(self) -> None:
        job, self._poll_job = self._poll_job, None
        if job is not None:
            try:
                self.win.after_cancel(job)
            except tk.TclError:
                pass
        if not self._closed:
            try:
                if self.win.winfo_exists():
                    self._poll_job = self.win.after(33, self._poll)
            except tk.TclError:
                pass

    def _poll(self) -> None:
        job, self._poll_job = self._poll_job, None
        if job is not None:
            try:
                self.win.after_cancel(job)
            except tk.TclError:
                pass
        if self._closed or not self.win.winfo_exists():
            return
        with self._audio_lock:
            pending, self._audio_pending = self._audio_pending, None
        if pending is not None:
            self._audio_loaded(*pending)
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
                if self._countdown_job is not None:
                    pass  # the countdown owns the pill
                elif self._recording:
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

                if isinstance(src, wf.WebcamFaceTracker):
                    self._refresh_webcam_preview(src)
                if stats.packets_received != self._last_applied_packet and pose:
                    self._last_applied_packet = stats.packets_received
                    self._update_meters(pose)
                    if self._stream_live_var.get():
                        self._apply_live_pose_to_hero(pose)
        elif self._source_mode == "audio" and time.monotonic() - self._timeline_audio_checked >= 1.0:
            self._sync_timeline_audio_btn()
        self._schedule_poll()

    def _shutdown_cleanup(self) -> None:
        self._closed = True
        self._audio_load_token += 1
        self._cancel_countdown()
        if self._audio_preview_job is not None:
            try:
                self.win.after_cancel(self._audio_preview_job)
            except tk.TclError:
                pass
            self._audio_preview_job = None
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


__all__ = [
    "AudioWaveformPreview", "FaceActivityMeters", "FaceCaptureWindow", "StatusPill",
    "open_face_capture_window",
]
