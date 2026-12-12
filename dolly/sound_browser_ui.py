"""Kara-styled VPK Hero Voiceline & Conversation Browser + Multi-Bus Stage Audio Track.

Uses the exact desktop "Dolly Blue" UI kit (:mod:`dolly.ui_theme`,
:class:`dolly.ui.kit_page.KitPage`, :class:`dolly.ui.kit_card.KitCard`,
:class:`dolly.face_capture_ui.StatusPill`, :class:`dolly.face_capture_ui.AudioWaveformPreview`)
so the browser and multi-bus audio lanes read as a native part of Dolly's
desktop shell.

Layout (two-column Kara bento):
  * Left column — **VPK Voiceline & Sound Browser**: filter by Category
    (Conversations / Voicelines / Abilities / Weapons / All), Hero, and search
    text; inspect multi-turn hero conversation chains; audition through
    ``winmm`` ``waveOut``; and drop a single line or entire conversation chain
    onto the Stage Audio Track.
  * Right column — **Stage Audio Track (Multi-Bus Lanes)**: three dedicated,
    non-clashing horizontal bus lanes (``MUSIC`` in Dolly Blue, ``VOICE`` in
    warm Amber/Gold with auto-ducking indicator over Music, ``SFX`` in cool
    Mint/Teal) over a shared time ruler, plus Clip Inspector and ``L2-05``
    Multi-Bus Stem Export / Auto-Duck controls.
"""
from __future__ import annotations

from dataclasses import replace
import math
from pathlib import Path
import threading
import tkinter as tk
from tkinter import ttk

from . import anim_audio as aa, audio_lipsync, ui_theme, vpk_sounds as vs
from .face_capture_ui import AudioWaveformPreview, StatusPill
from .ui import art, fonts
from .ui.chrome import style_title_bar, work_area
from .ui.kit_page import ColumnSpec, KitPage
from .ui.scale import hairline, px, ui_scale

T = ui_theme.TOKENS

# Distinct, Kara-harmonized bus colors so Music, Voice, and SFX lanes never clash visually.
BUS_PALETTE: dict[str, dict[str, str]] = {
    "music": {
        "label": "MUSIC",
        "tag_bg": "#182747",
        "tag_fg": "#8ab6ff",
        "clip_bg": "#152340",
        "clip_border": "#2f5cb7",
        "clip_stripe": "#50aaff",
        "wave": "#50aaff",
    },
    "voice": {
        "label": "VOICE",
        "tag_bg": "#332915",
        "tag_fg": "#e8c879",
        "clip_bg": "#2b2314",
        "clip_border": "#9a7d39",
        "clip_stripe": "#e8c879",
        "wave": "#e8c879",
    },
    "sfx": {
        "label": "SFX",
        "tag_bg": "#172d2b",
        "tag_fg": "#8bc1b8",
        "clip_bg": "#142725",
        "clip_border": "#4a7871",
        "clip_stripe": "#8bc1b8",
        "wave": "#8bc1b8",
    },
}

DUCK_DEPTH_CHOICES: tuple[tuple[str, float], ...] = (
    ("Gentle (-6 dB)", -6.0),
    ("Standard (-12 dB)", -12.0),
    ("Deep (-18 dB)", -18.0),
    ("Broadcast (-24 dB)", -24.0),
)


class MultiBusTrackCanvas(tk.Canvas):
    """Three-lane Kara audio timeline showing Music, Voice, and SFX without clashing.

    Clicking a clip selects it and invokes ``on_select(clip_id)`` (``0`` for the
    primary music bed, positive int for bus clips). When ``auto_duck`` is on and
    both Music and Voice are present, renders a subtle ducking envelope across
    the Music lane wherever Voice clips speak.
    """

    HEIGHT = 188
    RULER_H = 22
    LANE_H = 46
    LANE_GAP = 7
    HEADER_W = 62

    def __init__(self, parent, *, on_select=None):
        s = self.s = ui_scale(parent)
        self._on_select = on_select
        self._track: dict | None = None
        self._playhead_s: float = 0.0
        self._duration_s: float = 12.0
        self._selected_id: int | None = None
        self._hitboxes: list[tuple[float, float, float, float, int]] = []
        super().__init__(
            parent,
            background=T["panel"],
            highlightthickness=0,
            borderwidth=0,
            takefocus=0,
            height=px(s, self.HEIGHT),
            width=1,
        )
        self.bind("<Configure>", lambda _e: self._draw(), add="+")
        self.bind("<Button-1>", self._clicked, add="+")

    def set_state(
        self,
        track: dict | None,
        *,
        playhead_s: float = 0.0,
        duration_s: float | None = None,
        selected_id: int | None = None,
    ) -> None:
        self._track = aa.validate(track) if track else None
        self._playhead_s = max(0.0, float(playhead_s or 0.0))
        self._selected_id = selected_id
        # Compute timeline span covering all clips cleanly.
        span = float(duration_s or 0.0)
        if self._track:
            for clip in aa.all_clips(self._track, include_muted=True):
                end = max(0.0, float(clip["start_s"])) + max(1.0, float(clip["duration_s"] or 2.0))
                span = max(span, end)
        self._duration_s = max(8.0, math.ceil(span / 2.0) * 2.0)
        self._draw()

    def _clicked(self, event) -> None:
        for x0, y0, x1, y1, cid in reversed(self._hitboxes):
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                self._selected_id = cid
                self._draw()
                if callable(self._on_select):
                    self._on_select(cid)
                return

    def _draw(self) -> None:
        self.delete("all")
        self._hitboxes = []
        w = self.winfo_width()
        h = self.winfo_height()
        if w < 120 or h < 80:
            return
        s = self.s
        top = self.winfo_toplevel()
        r = px(s, 6)
        hl = hairline(s)

        # Rounded recessed outer plate matching Kara's field cards.
        self.create_rectangle(r, 0, w - r, h, width=0, fill=T["field"])
        self.create_rectangle(0, r, w, h - r, width=0, fill=T["field"])
        for which, cx, cy in (("nw", 0, 0), ("ne", w - r, 0), ("sw", 0, h - r), ("se", w - r, h - r)):
            self.create_image(cx, cy, anchor="nw",
                              image=art.corner_face(top, r, T["field"], which, surface=T["panel"]))
        self.create_rectangle(hl, hl, w - hl, h - hl, outline=T["edge"], width=hl)

        hdr_w = px(s, self.HEADER_W)
        ruler_h = px(s, self.RULER_H)
        lane_h = px(s, self.LANE_H)
        gap = px(s, self.LANE_GAP)
        pad_r = px(s, 18)
        tl_x0 = hdr_w + px(s, 4)
        tl_x1 = max(tl_x0 + 40, w - pad_r)
        tl_w = tl_x1 - tl_x0

        small = fonts.font(self, "small")
        val_font = (ui_theme.FONT_VALUE, -px(s, 10))
        tag_font = (ui_theme.FONT_VALUE, -px(s, 9))

        def t_to_x(sec: float) -> float:
            frac = max(0.0, min(1.0, sec / max(0.1, self._duration_s)))
            return tl_x0 + frac * tl_w

        # Ruler header bar
        self.create_line(tl_x0, ruler_h, tl_x1, ruler_h, fill=T["edge"], width=hl)
        self.create_text(px(s, 10), ruler_h // 2, text="BUS", anchor="w", font=tag_font, fill=T["dim"])

        step = 2.0 if self._duration_s <= 20.0 else (5.0 if self._duration_s <= 60.0 else 10.0)
        t = 0.0
        while t <= self._duration_s + 1e-6:
            x = t_to_x(t)
            self.create_line(x, ruler_h - px(s, 5), x, ruler_h, fill=T["dim"], width=hl)
            self.create_line(x, ruler_h + 1, x, h - px(s, 6), fill="#1d1e22", width=hl)
            lbl = f"{int(t)}s" if abs(t - round(t)) < 1e-3 else f"{t:.1f}s"
            anchor = "e" if t >= self._duration_s - 1e-3 else "w"
            dx = -px(s, 3) if anchor == "e" else px(s, 3)
            self.create_text(x + dx, ruler_h // 2, text=lbl, anchor=anchor, font=tag_font, fill=T["dim"])
            t += step

        clips_by_bus: dict[str, list[dict]] = {"music": [], "voice": [], "sfx": []}
        if self._track:
            for clip in aa.all_clips(self._track, include_muted=True):
                clips_by_bus.setdefault(clip["bus"], []).append(clip)

        auto_duck = bool(self._track and self._track.get("auto_duck"))
        voice_spans = [
            (max(0.0, float(c["start_s"])), max(0.0, float(c["start_s"])) + max(0.3, float(c["duration_s"] or 1.5)))
            for c in clips_by_bus["voice"] if not c.get("muted")
        ]

        lanes = ("music", "voice", "sfx")
        for idx, bus in enumerate(lanes):
            pal = BUS_PALETTE[bus]
            ly0 = ruler_h + px(s, 6) + idx * (lane_h + gap)
            ly1 = ly0 + lane_h
            # Lane background trough
            self.create_rectangle(tl_x0, ly0, tl_x1, ly1, fill="#111216", outline="#1e1f24", width=hl)

            # Left bus badge pill
            bx0, by0, bx1, by1 = px(s, 8), ly0 + px(s, 9), hdr_w - px(s, 4), ly1 - px(s, 9)
            self.create_rectangle(bx0, by0, bx1, by1, fill=pal["tag_bg"], outline=pal["clip_border"], width=hl)
            self.create_text((bx0 + bx1) / 2, (by0 + by1) / 2, text=pal["label"], font=tag_font, fill=pal["tag_fg"])

            bus_clips = clips_by_bus[bus]
            if not bus_clips:
                hint = ("Import Music track or assign a clip to Music" if bus == "music"
                        else "Drop VPK Voicelines or Conversation Chains here" if bus == "voice"
                        else "Drop VPK Abilities / Weapons SFX here")
                self.create_text(tl_x0 + px(s, 10), (ly0 + ly1) / 2, text=hint, anchor="w",
                                 font=small, fill=T["dim"])
                continue

            for clip in bus_clips:
                cid = int(clip["id"])
                start = max(0.0, float(clip["start_s"]))
                dur = max(0.35, float(clip["duration_s"] or 2.0))
                cx0 = t_to_x(start)
                cx1 = max(cx0 + px(s, 18), t_to_x(start + dur))
                cy0 = ly0 + px(s, 4)
                cy1 = ly1 - px(s, 4)
                muted = bool(clip.get("muted"))
                selected = (self._selected_id == cid)

                fill = "#191a1f" if muted else pal["clip_bg"]
                outline = T["text"] if selected else (T["dim"] if muted else pal["clip_border"])
                stripe = T["dim"] if muted else pal["clip_stripe"]
                self.create_rectangle(cx0, cy0, cx1, cy1, fill=fill, outline=outline,
                                      width=max(hl, px(s, 1.5)) if selected else hl)
                self.create_rectangle(cx0, cy0, cx0 + px(s, 3), cy1, fill=stripe, width=0)

                # Draw compact waveform bars in the lower band of the primary music track
                # so the track label & auto-duck badge stay clean in the top band.
                if clip.get("primary") and self._track and self._track.get("waveform_peaks"):
                    peaks = self._track["waveform_peaks"]
                    bar_area_w = max(8, int(cx1 - cx0 - px(s, 8)))
                    step_px = max(2, px(s, 3))
                    nbars = max(1, bar_area_w // step_px)
                    mid_y = cy0 + px(s, 27)
                    max_amp = max(3.0, (cy1 - cy0) * 0.22)
                    for bi in range(nbars):
                        p_idx = int(bi * len(peaks) / nbars)
                        amp = max(1.0, float(peaks[min(len(peaks) - 1, p_idx)]) * max_amp)
                        bx = cx0 + px(s, 5) + bi * step_px
                        if bx < cx1 - px(s, 3):
                            self.create_line(bx, mid_y - amp, bx, mid_y + amp,
                                             fill=T["dim"] if muted else pal["wave"], width=1)

                # Clip title (elided cleanly to block width)
                title = clip.get("name") or Path(clip.get("path", "")).name or "Clip"
                if muted:
                    title = f"[Muted] {title}"
                avail = max(16, int(cx1 - cx0 - px(s, 10)))
                shown = title
                if len(shown) > 3 and avail < len(shown) * px(s, 6):
                    max_chars = max(3, int(avail // max(4, px(s, 6))))
                    shown = shown[:max_chars - 1] + "…"
                text_y = cy0 + px(s, 9) if clip.get("primary") else (cy0 + cy1) / 2
                self.create_text(cx0 + px(s, 7), text_y, text=shown, anchor="w",
                                 font=val_font, fill=T["muted"] if muted else T["text"])
                self._hitboxes.append((cx0, cy0, cx1, cy1, cid))

            # Auto-duck visual envelope over Music lane whenever Voice is active!
            if bus == "music" and auto_duck and voice_spans:
                duck_db = float(self._track.get("duck_amount_db", aa.DUCK_DEFAULT_DB))
                drop_frac = min(0.75, max(0.32, abs(duck_db) / 26.0))
                top_y = ly0 + px(s, 18)
                duck_y = top_y + (ly1 - top_y - px(s, 5)) * drop_frac
                pts: list[float] = [tl_x0, top_y]
                for vs0, vs1 in sorted(voice_spans):
                    x_a = t_to_x(vs0)
                    x_b = t_to_x(vs1)
                    ramp = px(s, 5)
                    pts.extend([max(tl_x0, x_a - ramp), top_y, x_a, duck_y, x_b, duck_y, min(tl_x1, x_b + ramp), top_y])
                pts.extend([tl_x1, top_y])
                self.create_line(*pts, fill="#e8c879", width=max(1, px(s, 1.5)), dash=(3, 2))
                self.create_text(tl_x1 - px(s, 6), ly0 + px(s, 11),
                                 text=f"Auto-Duck {duck_db:+.0f} dB", anchor="e",
                                 font=tag_font, fill="#e8c879")

        # Shared playhead cursor across all 3 lanes
        px_x = t_to_x(self._playhead_s)
        self.create_line(px_x, ruler_h, px_x, h - px(s, 4), fill=T["text"], width=max(1, px(s, 1.5)))
        self.create_polygon(
            px_x - px(s, 4), ruler_h - px(s, 6),
            px_x + px(s, 4), ruler_h - px(s, 6),
            px_x, ruler_h,
            fill=T["accent"], outline="",
        )


class SoundBrowserWindow:
    """Non-modal Kara desktop window for VPK Voicelines, Conversation Chains, and Multi-Bus Audio."""

    def __init__(self, app, *, vpk_path=None, cache_dir=None, ffmpeg_path=None, auto_load: bool = True):
        self.app = app
        self._closed = False
        self._vpk_path = Path(vpk_path) if vpk_path else None
        self._cache_dir = Path(cache_dir) if cache_dir else None
        self._ffmpeg_override = Path(ffmpeg_path) if ffmpeg_path else None
        self._catalog: vs.SoundCatalog | None = None
        self._player = aa.AnimAudioPlayer()
        self._visible_rows: list[vs.SoundRow] = []
        self._visible_chains: list[vs.ConversationChain] = []
        self._selected_row: vs.SoundRow | None = None
        self._selected_chain: vs.ConversationChain | None = None
        self._selected_clip_id: int | None = None
        self._chain_play_stop = threading.Event()
        self._hero_label_to_key: dict[str, str] = {"All Heroes": ""}

        self._build_window()
        self._refresh_track_panel()
        if auto_load:
            self._load_catalog_async()

    def _post_ui(self, fn) -> None:
        if self._closed:
            return
        try:
            self.window.after(0, fn)
        except (tk.TclError, RuntimeError):
            pass

    def _resolve_vpk(self) -> Path | None:
        from . import launcher, vpk_models
        if self._vpk_path:
            found = vpk_models.resolve_vpk(self._vpk_path)
            if found:
                return found
        game = getattr(self.app, "game_path", None)
        raw = game.get().strip() if hasattr(game, "get") else ""
        if raw:
            found = vpk_models.resolve_vpk(raw)
            if found:
                return found
        try:
            discovered = launcher.discover_game()
        except Exception:  # noqa: BLE001
            discovered = None
        return vpk_models.resolve_vpk(discovered) if discovered else None

    def _resolve_ffmpeg(self):
        if self._ffmpeg_override and self._ffmpeg_override.is_file():
            return self._ffmpeg_override
        ff = getattr(self.app, "ffmpeg_path", None)
        raw = ff.get().strip() if hasattr(ff, "get") else ""
        return audio_lipsync.find_ffmpeg(raw or None)

    def _build_window(self) -> None:
        parent = getattr(self.app, "root", None)
        win = self.window = tk.Toplevel(parent)
        win.title("Voiceline & Audio Studio")
        win.configure(background=T["bg"])
        win.protocol("WM_DELETE_WINDOW", self.close)
        if parent is not None:
            try:
                win.transient(parent)
            except tk.TclError:
                pass
        style_title_bar(win)

        s = self._s = ui_scale(win)
        w = px(s, 1148)
        h = px(s, 788)
        wa = work_area(parent or win)
        wx = wa[0] + max(0, (wa[2] - wa[0] - w) // 2)
        wy = wa[1] + max(0, (wa[3] - wa[1] - h) // 2)
        win.geometry(f"{w}x{h}+{wx}+{wy}")
        win.minsize(px(s, 920), px(s, 660))
        self._install_table_style(win, s)

        # Top Kara header bar
        hdr = tk.Frame(win, background=T["bg"])
        hdr.pack(fill="x", padx=px(s, 20), pady=(px(s, 14), px(s, 6)))
        tk.Label(hdr, text="Voiceline & Audio Studio", background=T["bg"], foreground=T["strong"],
                 font=fonts.font(win, "page_title")).pack(side="left")
        self._pill = StatusPill(hdr, surface=T["bg"])
        self._pill.pack(side="right")
        self._pill.set("wait", "Indexing VPK…")

        body = tk.Frame(win, background=T["bg"])
        body.pack(fill="both", expand=True)

        # Two-column Kara KitPage bento (left: VPK Browser, right: Multi-Bus Stage Audio Track)
        page = self._page = KitPage(body, columns=ColumnSpec(main=545, side=535, gap=20), fade=False)
        page.pack(fill="both", expand=True)
        left, right = page.columns()

        # --- LEFT COLUMN: Card 1 — VPK Hero Voicelines & Conversations ---
        c_vpk = left.add_card(
            "VPK Hero Voicelines & Conversations",
            info="Read-only index of stock Deadlock pak01_dir.vpk sounds (Voicelines, Conversations, "
                 "Abilities, Weapons). Audition instantly and drop onto the Stage Audio Track.",
        )
        self._cat_var = tk.StringVar(win, value="Conversations")
        self._hero_var = tk.StringVar(win, value="All Heroes")
        self._query_var = tk.StringVar(win, value="")
        self._count_var = tk.StringVar(win, value="Loading stock VPK…")
        self._drop_start_var = tk.StringVar(win, value="0.0")
        self._convo_gap_var = tk.StringVar(win, value="0.25")
        self._audition_info_var = tk.StringVar(win, value="Select a voiceline or conversation to audition.")

        row = c_vpk.row()
        row.label("Category", width=64)
        row.gap(8)
        self._cat_combo = row.widget(
            ttk.Combobox(row.host, textvariable=self._cat_var, values=vs.CATEGORY_FILTERS,
                         state="readonly", style="Kit.TCombobox"),
            width=128,
        )
        self._cat_combo.bind("<<ComboboxSelected>>", lambda _e: self._refresh_results())
        row.gap(12)
        row.label("Hero", width=36)
        row.gap(8)
        self._hero_combo = row.widget(
            ttk.Combobox(row.host, textvariable=self._hero_var, values=("All Heroes",),
                         state="readonly", style="Kit.TCombobox"),
            width="fill",
        )
        self._hero_combo.bind("<<ComboboxSelected>>", lambda _e: self._refresh_results())

        row = c_vpk.row(top=8)
        row.label("Search", width=64)
        row.gap(8)
        self._search_entry = row.widget(
            ttk.Entry(row.host, textvariable=self._query_var, style="Kit.TEntry"),
            width="fill",
        )
        self._query_var.trace_add("write", lambda *_a: self._refresh_results())

        # Results Treeview styled with dark Kara flat heading + recessed field body
        tree_frame = tk.Frame(c_vpk.host, background=T["field"], highlightbackground=T["edge"],
                              highlightcolor=T["edge"], highlightthickness=hairline(s), bd=0)
        self._tree = ttk.Treeview(
            tree_frame, columns=("hero", "title", "meta"), show="headings",
            selectmode="browse", style="SoundBrowser.Treeview",
        )
        self._tree.heading("hero", text="Hero", anchor="w")
        self._tree.heading("title", text="Voiceline / Conversation", anchor="w")
        self._tree.heading("meta", text="Info", anchor="e")
        self._tree.column("hero", width=px(s, 128), minwidth=px(s, 84), stretch=False)
        self._tree.column("title", width=px(s, 240), minwidth=px(s, 140), stretch=True)
        self._tree.column("meta", width=px(s, 84), minwidth=px(s, 64), stretch=False, anchor="e")
        tree_scroll = ttk.Scrollbar(tree_frame, orient="vertical", command=self._tree.yview,
                                    style="SoundBrowser.Vertical.TScrollbar")
        self._tree.configure(yscrollcommand=tree_scroll.set)
        self._tree.pack(side="left", fill="both", expand=True)
        tree_scroll.pack(side="right", fill="y")
        self._tree.bind("<<TreeviewSelect>>", self._on_result_selected)
        self._tree.bind("<Double-1>", lambda _e: self._audition_selected())
        c_vpk.block(tree_frame, top=10, height=180)
        c_vpk.text(textvariable=self._count_var, tone="dim", top=6)

        # Conversation chain turn inspector (shown cleanly right under results)
        c_convo = left.add_card(
            "Conversation Chain & Audition",
            info="Multi-hero exchanges are stitched in turn order across hero folders so you can "
                 "audition or drop the whole dialogue onto the Voice lane in one click.",
        )
        turns_frame = tk.Frame(c_convo.host, background=T["field"], highlightbackground=T["edge"],
                               highlightcolor=T["edge"], highlightthickness=hairline(s), bd=0)
        self._turns_tree = ttk.Treeview(
            turns_frame, columns=("turn", "speaker", "line"), show="headings",
            selectmode="browse", style="SoundBrowser.Treeview",
        )
        self._turns_tree.heading("turn", text="#", anchor="w")
        self._turns_tree.heading("speaker", text="Speaker", anchor="w")
        self._turns_tree.heading("line", text="Line", anchor="w")
        self._turns_tree.column("turn", width=px(s, 38), stretch=False)
        self._turns_tree.column("speaker", width=px(s, 108), stretch=False)
        self._turns_tree.column("line", width=px(s, 260), stretch=True)
        self._turns_tree.pack(fill="both", expand=True)
        self._turns_tree.bind("<Double-1>", lambda _e: self._audition_selected_turn())
        c_convo.block(turns_frame, top=4, height=96)

        self._waveform = AudioWaveformPreview(c_convo.host)
        c_convo.block(self._waveform, top=8, height=AudioWaveformPreview.HEIGHT)
        c_convo.text(textvariable=self._audition_info_var, tone="dim", top=6)

        row = c_convo.row(top=8)
        row.label("Drop at (s)", width=68)
        row.gap(6)
        row.widget(ttk.Entry(row.host, textvariable=self._drop_start_var, style="Kit.TEntry"), width=56)
        row.gap(12)
        row.label("Turn gap (s)", width=74)
        row.gap(6)
        row.widget(ttk.Entry(row.host, textvariable=self._convo_gap_var, style="Kit.TEntry"), width=52)
        row.gap(12)
        self._play_btn = row.button("Audition", self._audition_selected)
        row.gap(8)
        self._stop_btn = row.button("Stop", self._stop_audition)

        row = c_convo.row(top=10)
        self._drop_line_btn = row.button("Drop Line onto Track", self._drop_selected_line, kind="primary")
        row.gap(10)
        self._drop_convo_btn = row.button("Drop Full Conversation", self._drop_selected_conversation, kind="primary")

        # --- RIGHT COLUMN: Card 2 — Multi-Bus Stage Audio Track ---
        c_track = right.add_card(
            "Stage Audio Track (Multi-Bus Lanes)",
            info="Music, Voice, and SFX live on separate color-coded bus lanes so VPK voicelines "
                 "never clash with your primary music bed. Enable Auto-Duck to dip Music automatically "
                 "whenever Voice clips speak.",
        )
        self._track_canvas = MultiBusTrackCanvas(c_track.host, on_select=self._on_clip_selected)
        c_track.block(self._track_canvas, top=4, height=MultiBusTrackCanvas.HEIGHT)

        # Selected clip inspector
        self._clip_label_var = tk.StringVar(win, value="Click any clip on the Music, Voice, or SFX lanes to edit.")
        self._clip_bus_var = tk.StringVar(win, value="Voice")
        self._clip_start_var = tk.StringVar(win, value="0.0")
        self._clip_gain_var = tk.StringVar(win, value="0.0")
        self._clip_muted_var = tk.BooleanVar(win, value=False)

        c_track.text(textvariable=self._clip_label_var, tone="muted", top=8)
        row = c_track.row(top=8)
        row.label("Bus", width=36)
        row.gap(6)
        self._clip_bus_combo = row.widget(
            ttk.Combobox(row.host, textvariable=self._clip_bus_var,
                         values=("Voice", "SFX", "Music"), state="readonly", style="Kit.TCombobox"),
            width=84,
        )
        row.gap(10)
        row.label("Start (s)", width=54)
        row.gap(6)
        row.widget(ttk.Entry(row.host, textvariable=self._clip_start_var, style="Kit.TEntry"), width=56)
        row.gap(10)
        row.label("Gain (dB)", width=58)
        row.gap(6)
        row.widget(ttk.Entry(row.host, textvariable=self._clip_gain_var, style="Kit.TEntry"), width=52)

        row = c_track.row(top=10)
        row.widget(ttk.Checkbutton(row.host, text="Muted", variable=self._clip_muted_var,
                                   style="Kit.TCheckbutton"))
        row.gap(14)
        row.button("Apply Clip Edit", self._apply_clip_edit)
        row.gap(8)
        row.button("Remove Clip", self._remove_selected_clip)

        # --- RIGHT COLUMN: Card 3 — Multi-Bus Mixdown & Stems (L2-05) ---
        c_mix = right.add_card(
            "Multi-Bus Stems & Auto-Ducking",
            info="Renders isolated 48 kHz stereo WAV stems (Voice, SFX, Music) plus a master mix "
                 "using FFmpeg sidechaincompress to duck Music automatically under dialogue.",
        )
        self._include_export_var = tk.BooleanVar(win, value=True)
        self._export_stems_var = tk.BooleanVar(win, value=False)
        self._auto_duck_var = tk.BooleanVar(win, value=False)
        self._duck_depth_var = tk.StringVar(win, value=DUCK_DEPTH_CHOICES[1][0])
        self._mix_summary_var = tk.StringVar(win, value="")

        row = c_mix.row(height=18)
        row.widget(ttk.Checkbutton(row.host, text="Include audio mix in video export",
                                   variable=self._include_export_var, command=self._commit_mix_flags,
                                   style="Kit.TCheckbutton"))
        row = c_mix.row(height=18, top=6)
        row.widget(ttk.Checkbutton(row.host, text="Export isolated 48 kHz WAV stems (Voice / SFX / Music)",
                                   variable=self._export_stems_var, command=self._commit_mix_flags,
                                   style="Kit.TCheckbutton"))
        row = c_mix.row(height=18, top=6)
        row.widget(ttk.Checkbutton(row.host, text="Auto-duck Music under Voice (sidechain)",
                                   variable=self._auto_duck_var, command=self._commit_mix_flags,
                                   style="Kit.TCheckbutton"))
        row = c_mix.row(top=8)
        row.label("Duck depth", width=76)
        row.gap(8)
        duck_combo = row.widget(
            ttk.Combobox(row.host, textvariable=self._duck_depth_var,
                         values=tuple(lbl for lbl, _db in DUCK_DEPTH_CHOICES),
                         state="readonly", style="Kit.TCombobox"),
            width=155,
        )
        duck_combo.bind("<<ComboboxSelected>>", lambda _e: self._commit_mix_flags())
        c_mix.text(textvariable=self._mix_summary_var, tone="dim", top=8)

        page.bento([((c_vpk, c_convo), (c_track, c_mix))])

    @staticmethod
    def _install_table_style(win, scale: float) -> None:
        style = ttk.Style(win)
        try:
            if style.theme_use() != "clam":
                style.theme_use("clam")
        except tk.TclError:
            pass
        val_font = (ui_theme.FONT_VALUE, ui_theme.FONT_SIZES["body"])
        head_font = (ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["small"])
        style.layout("SoundBrowser.Treeview", [
            ("Treeview.treearea", {"sticky": "nswe"}),
        ])
        style.configure(
            "SoundBrowser.Treeview",
            background=T["field"],
            fieldbackground=T["field"],
            foreground=T["muted"],
            bordercolor=T["field"],
            lightcolor=T["field"],
            darkcolor=T["field"],
            rowheight=px(scale, 26),
            font=val_font,
            borderwidth=0,
            relief="flat",
        )
        style.map(
            "SoundBrowser.Treeview",
            background=[("selected", T["selected"])],
            foreground=[("selected", T["text"])],
        )
        style.configure(
            "SoundBrowser.Vertical.TScrollbar",
            background=T["edge"],
            troughcolor=T["field"],
            bordercolor=T["field"],
            lightcolor=T["edge"],
            darkcolor=T["edge"],
            arrowcolor=T["muted"],
            borderwidth=0,
            arrowsize=px(scale, 11),
            relief="flat",
        )
        style.map("SoundBrowser.Vertical.TScrollbar", background=[("active", T["scroll_hover"])])
        style.layout("SoundBrowser.Treeview.Heading", [
            ("Treeheading.cell", {"sticky": "nswe"}),
            ("Treeheading.border", {"sticky": "nswe", "children": [
                ("Treeheading.padding", {"sticky": "nswe", "children": [
                    ("Treeheading.text", {"sticky": "we"}),
                ]}),
            ]}),
        ])
        style.configure(
            "SoundBrowser.Treeview.Heading",
            background=T["panel"],
            foreground=T["dim"],
            bordercolor=T["edge"],
            lightcolor=T["panel"],
            darkcolor=T["panel"],
            relief="flat",
            borderwidth=0,
            padding=(px(scale, 8), px(scale, 5)),
            font=head_font,
        )
        style.map("SoundBrowser.Treeview.Heading", background=[("active", T["panel_alt"])])

    # ------------------------------------------------------------------ catalog

    def _load_catalog_async(self) -> None:
        vpk = self._resolve_vpk()
        if vpk is None:
            self._pill.set("error", "VPK not found")
            self._count_var.set("Set your Deadlock folder in Settings to browse stock VPK sounds.")
            return

        def worker() -> None:
            try:
                catalog = vs.load_or_scan(vpk, cache_dir=self._cache_dir)
            except Exception as exc:  # noqa: BLE001
                self._post_ui(lambda err=str(exc): self._on_catalog_failed(err))
                return
            self._post_ui(lambda cat=catalog: self._on_catalog_loaded(cat))

        threading.Thread(target=worker, daemon=True, name="dolly-vpk-sounds").start()

    def _on_catalog_failed(self, err: str) -> None:
        if self._closed:
            return
        self._pill.set("error", "Index failed")
        self._count_var.set(f"Could not read stock VPK: {err}")

    def _on_catalog_loaded(self, catalog: vs.SoundCatalog) -> None:
        if self._closed:
            return
        self._catalog = catalog
        self._pill.set("live", f"{len(catalog.rows):,} sounds · {len(catalog.conversations):,} convos")
        self._hero_label_to_key = {"All Heroes": ""}
        labels = ["All Heroes"]
        for key, display in catalog.heroes:
            lbl = display if display not in self._hero_label_to_key else f"{display} ({key})"
            self._hero_label_to_key[lbl] = key
            labels.append(lbl)
        self._hero_combo.configure(values=tuple(labels))
        self._refresh_results()

    def _refresh_results(self) -> None:
        if self._catalog is None:
            return
        cat = self._cat_var.get()
        hkey = self._hero_label_to_key.get(self._hero_var.get(), "")
        query = self._query_var.get().strip()

        for item in self._tree.get_children():
            self._tree.delete(item)
        self._visible_rows = []
        self._visible_chains = []

        if cat == "Conversations":
            chains = vs.search_conversations(self._catalog, query, hero_key=hkey, limit=300)
            self._visible_chains = chains
            for idx, chain in enumerate(chains):
                heroes_col = " ↔ ".join(chain.heroes[:2])
                self._tree.insert("", "end", iid=f"c:{idx}",
                                  values=(heroes_col, chain.title, f"{len(chain.turns)} turns"))
            self._count_var.set(f"Showing {len(chains)} conversation chains (of {len(self._catalog.conversations):,} total).")
            if chains:
                self._tree.selection_set("c:0")
                self._on_result_selected()
        else:
            rows = vs.search(self._catalog, query, category=cat, hero_key=hkey, limit=400)
            self._visible_rows = rows
            for idx, r in enumerate(rows):
                tag = f"Convo #{r.convo_turn:02d}" if r.convo_id else r.category
                self._tree.insert("", "end", iid=f"r:{idx}",
                                  values=(r.hero_name, r.name, tag))
            self._count_var.set(f"Showing {len(rows)} stock sounds (of {len(self._catalog.rows):,} indexed).")
            if rows:
                self._tree.selection_set("r:0")
                self._on_result_selected()

    def _on_result_selected(self, _event=None) -> None:
        sel = self._tree.selection()
        if not sel:
            return
        iid = sel[0]
        for item in self._turns_tree.get_children():
            self._turns_tree.delete(item)

        if iid.startswith("c:"):
            chain = self._visible_chains[int(iid[2:])]
            self._selected_chain = chain
            self._selected_row = chain.turns[0] if chain.turns else None
            for i, turn in enumerate(chain.turns):
                self._turns_tree.insert("", "end", iid=f"t:{i}",
                                        values=(f"{turn.convo_turn:02d}", turn.hero_name, turn.name))
            if chain.turns:
                self._turns_tree.selection_set("t:0")
            self._audition_info_var.set(f"{chain.title} · {len(chain.turns)} turns · double-click a turn or Audition")
        elif iid.startswith("r:"):
            row = self._visible_rows[int(iid[2:])]
            self._selected_row = row
            self._selected_chain = (
                self._catalog.conversation_by_id(row.convo_id)
                if (self._catalog and row.convo_id) else None
            )
            if self._selected_chain is not None:
                for i, turn in enumerate(self._selected_chain.turns):
                    self._turns_tree.insert("", "end", iid=f"t:{i}",
                                            values=(f"{turn.convo_turn:02d}", turn.hero_name, turn.name))
            else:
                self._turns_tree.insert("", "end", iid="t:0",
                                        values=("01", row.hero_name, row.name))
            self._audition_info_var.set(f"{row.hero_name} · {row.name} ({row.default_bus.upper()} bus)")

    # ------------------------------------------------------------------ audition & drop

    def _stop_audition(self) -> None:
        self._chain_play_stop.set()
        self._player.stop()

    def _audition_selected_turn(self) -> None:
        sel = self._turns_tree.selection()
        if sel and self._selected_chain is not None:
            idx = int(sel[0][2:])
            if 0 <= idx < len(self._selected_chain.turns):
                self._audition_row(self._selected_chain.turns[idx])
                return
        if self._selected_row is not None:
            self._audition_row(self._selected_row)

    def _audition_selected(self) -> None:
        if self._cat_var.get() == "Conversations" and self._selected_chain is not None:
            self._audition_chain(self._selected_chain)
        elif self._selected_row is not None:
            self._audition_row(self._selected_row)

    def _audition_row(self, row: vs.SoundRow) -> None:
        vpk = self._resolve_vpk()
        if vpk is None:
            return
        self._stop_audition()
        self._audition_info_var.set(f"Decoding {row.hero_name}: {row.name}…")
        ffmpeg = self._resolve_ffmpeg()

        def worker() -> None:
            try:
                pcm, rate, ch, dur = vs.decode_sound_pcm(vpk, row.path, ffmpeg=ffmpeg)
                peaks, _rms = aa.compute_waveform_profile(pcm, channels=ch, num_bins=96, is_int16=True)
            except Exception as exc:  # noqa: BLE001
                self._post_ui(lambda e=str(exc): self._audition_info_var.set(f"Audition failed: {e}"))
                return
            def start_play() -> None:
                if self._closed:
                    return
                self._waveform.set_peaks(peaks)
                self._audition_info_var.set(f"Playing {row.hero_name}: {row.name} ({dur:.2f}s)")
                self._player.load_pcm(pcm, rate, channels=ch, path=row.path)
                self._player.play(0.0)
            self._post_ui(start_play)

        threading.Thread(target=worker, daemon=True).start()

    def _audition_chain(self, chain: vs.ConversationChain) -> None:
        vpk = self._resolve_vpk()
        if vpk is None or not chain.turns:
            return
        self._stop_audition()
        self._chain_play_stop = threading.Event()
        stop_ev = self._chain_play_stop
        ffmpeg = self._resolve_ffmpeg()
        try:
            gap_s = max(0.0, min(2.0, float(self._convo_gap_var.get() or 0.25)))
        except ValueError:
            gap_s = 0.25

        def worker() -> None:
            for idx, turn in enumerate(chain.turns):
                if stop_ev.is_set() or self._closed:
                    break
                try:
                    pcm, rate, ch, dur = vs.decode_sound_pcm(vpk, turn.path, ffmpeg=ffmpeg)
                    peaks, _rms = aa.compute_waveform_profile(pcm, channels=ch, num_bins=96, is_int16=True)
                except Exception:  # noqa: BLE001
                    continue
                if stop_ev.is_set() or self._closed:
                    break

                def play_turn(i=idx, r=turn, p=pcm, rt=rate, c=ch, d=dur, pk=peaks) -> None:
                    if self._closed or stop_ev.is_set():
                        return
                    try:
                        self._turns_tree.selection_set(f"t:{i}")
                        self._turns_tree.see(f"t:{i}")
                    except tk.TclError:
                        pass
                    self._waveform.set_peaks(pk)
                    self._audition_info_var.set(f"Turn {r.convo_turn:02d}/{len(chain.turns):02d} · {r.hero_name}: {r.name} ({d:.2f}s)")
                    self._player.load_pcm(p, rt, channels=c, path=r.path)
                    self._player.play(0.0)

                self._post_ui(play_turn)
                stop_ev.wait(max(0.2, dur) + gap_s)

        threading.Thread(target=worker, daemon=True).start()

    def _drop_start_s(self) -> float:
        try:
            return max(0.0, float(self._drop_start_var.get() or 0.0))
        except ValueError:
            return max(0.0, float(getattr(self.app, "_anim_playhead", 0.0) or 0.0))

    def _commit_track(self, new_track: dict | None, note: str) -> None:
        validated = aa.validate(new_track)
        if hasattr(self.app, "project") and self.app.project is not None:
            self.app.project = replace(self.app.project, anim_audio=validated)
            if hasattr(self.app, "shot_history"):
                try:
                    self.app.shot_history.record(self.app.project, note)
                except Exception:  # noqa: BLE001
                    pass
            if hasattr(self.app, "_refresh_project"):
                try:
                    self.app._refresh_project()
                except Exception:  # noqa: BLE001
                    pass
        self._audition_info_var.set(note)
        self._refresh_track_panel()

    def _drop_selected_line(self) -> None:
        row = self._selected_row
        vpk = self._resolve_vpk()
        if row is None or vpk is None:
            return
        start_s = self._drop_start_s()
        ffmpeg = self._resolve_ffmpeg()
        self._audition_info_var.set(f"Extracting {row.hero_name}: {row.name}…")

        def worker() -> None:
            try:
                wav, dur = vs.extract_sound_wav(vpk, row.path, ffmpeg=ffmpeg, cache_dir=self._cache_dir)
            except Exception as exc:  # noqa: BLE001
                self._post_ui(lambda e=str(exc): self._audition_info_var.set(f"Drop failed: {e}"))
                return
            def finish() -> None:
                if self._closed:
                    return
                cur = getattr(getattr(self.app, "project", None), "anim_audio", None)
                updated = vs.drop_sound_to_track(cur, row, wav, start_s=start_s, duration_s=dur)
                self._drop_start_var.set(f"{start_s + dur + 0.25:.2f}")
                self._commit_track(updated, f"Added {row.hero_name}: {row.name} to {row.default_bus.upper()} lane.")
            self._post_ui(finish)

        threading.Thread(target=worker, daemon=True).start()

    def _drop_selected_conversation(self) -> None:
        chain = self._selected_chain
        vpk = self._resolve_vpk()
        if chain is None or not chain.turns or vpk is None:
            self._drop_selected_line()
            return
        start_s = self._drop_start_s()
        try:
            gap_s = max(0.0, min(5.0, float(self._convo_gap_var.get() or 0.25)))
        except ValueError:
            gap_s = 0.25
        ffmpeg = self._resolve_ffmpeg()
        self._audition_info_var.set(f"Extracting {len(chain.turns)} turns for {chain.title}…")

        def worker() -> None:
            extracted: list[tuple[vs.SoundRow, Path, float]] = []
            try:
                for turn in chain.turns:
                    wav, dur = vs.extract_sound_wav(vpk, turn.path, ffmpeg=ffmpeg, cache_dir=self._cache_dir)
                    extracted.append((turn, wav, dur))
            except Exception as exc:  # noqa: BLE001
                self._post_ui(lambda e=str(exc): self._audition_info_var.set(f"Convo drop failed: {e}"))
                return
            def finish() -> None:
                if self._closed:
                    return
                cur = getattr(getattr(self.app, "project", None), "anim_audio", None)
                updated = vs.drop_conversation_to_track(
                    cur, chain, extracted, start_s=start_s, turn_gap_s=gap_s,
                )
                total = sum(d + gap_s for _r, _w, d in extracted)
                self._drop_start_var.set(f"{start_s + total:.2f}")
                self._commit_track(updated, f"Dropped {chain.title} ({len(extracted)} turns) onto VOICE lane.")
            self._post_ui(finish)

        threading.Thread(target=worker, daemon=True).start()

    # ------------------------------------------------------------------ multi-bus track panel

    def _refresh_track_panel(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        playhead = float(getattr(self.app, "_anim_playhead", 0.0) or 0.0)
        self._track_canvas.set_state(track, playhead_s=playhead, selected_id=self._selected_clip_id)

        if track:
            self._include_export_var.set(bool(track.get("include_in_export", False)))
            self._export_stems_var.set(bool(track.get("export_stems", False)))
            self._auto_duck_var.set(bool(track.get("auto_duck", False)))
            db = float(track.get("duck_amount_db", aa.DUCK_DEFAULT_DB))
            nearest = min(DUCK_DEPTH_CHOICES, key=lambda pair: abs(pair[1] - db))
            self._duck_depth_var.set(nearest[0])
            clips = aa.all_clips(track, include_muted=True)
            counts = {b: sum(1 for c in clips if c["bus"] == b) for b in aa.AUDIO_BUSES}
            self._mix_summary_var.set(
                f"Active buses · Music: {counts['music']}  |  Voice: {counts['voice']}  |  SFX: {counts['sfx']}"
            )
        else:
            self._mix_summary_var.set("No audio on Stage track yet — import Music or drop VPK Voicelines.")

    def _on_clip_selected(self, clip_id: int) -> None:
        self._selected_clip_id = clip_id
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track:
            return
        clip = next((c for c in aa.all_clips(track, include_muted=True) if c["id"] == clip_id), None)
        if clip is None:
            return
        self._clip_label_var.set(f"Selected: {clip['name']} ({'Primary Track' if clip.get('primary') else f'Clip #{clip_id}'})")
        self._clip_bus_var.set(aa.BUS_LABELS.get(clip["bus"], "Voice"))
        self._clip_start_var.set(f"{float(clip['start_s']):.2f}")
        self._clip_gain_var.set(f"{float(clip['gain_db']):.1f}")
        self._clip_muted_var.set(bool(clip["muted"]))

    def _apply_clip_edit(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track or self._selected_clip_id is None:
            return
        bus = self._clip_bus_var.get().strip().casefold()
        try:
            start_s = float(self._clip_start_var.get())
            gain_db = float(self._clip_gain_var.get())
        except ValueError:
            return
        muted = bool(self._clip_muted_var.get())
        if self._selected_clip_id == 0:
            updated = aa.set_bus(track, bus)
            updated = aa.set_offset_s(updated, start_s)
            updated = aa.set_gain_db(updated, gain_db)
            if bool(updated["muted"]) != muted:
                updated = aa.toggle_mute(updated)
        else:
            updated = aa.update_clip(track, self._selected_clip_id,
                                     bus=bus, start_s=start_s, gain_db=gain_db, muted=muted)
        self._commit_track(updated, "Updated audio clip settings.")

    def _remove_selected_clip(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track or self._selected_clip_id is None:
            return
        if self._selected_clip_id == 0:
            updated = aa.clear_audio(track, keep_markers=True)
        else:
            updated = aa.remove_clip(track, self._selected_clip_id)
        self._selected_clip_id = None
        self._clip_label_var.set("Clip removed.")
        self._commit_track(updated, "Removed clip from Stage audio track.")

    def _commit_mix_flags(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track:
            return
        updated = dict(track)
        updated["include_in_export"] = bool(self._include_export_var.get())
        updated = aa.toggle_export_stems(updated, bool(self._export_stems_var.get()))
        updated = aa.toggle_auto_duck(updated, bool(self._auto_duck_var.get()))
        chosen_lbl = self._duck_depth_var.get()
        depth = next((db for lbl, db in DUCK_DEPTH_CHOICES if lbl == chosen_lbl), aa.DUCK_DEFAULT_DB)
        updated = aa.set_duck_amount_db(updated, depth)
        self._commit_track(updated, "Updated multi-bus audio export settings.")

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        self._stop_audition()
        self._player.close()
        try:
            self.window.destroy()
        except tk.TclError:
            pass
        if getattr(self.app, "_sound_browser_window", None) is self:
            self.app._sound_browser_window = None


def open_sound_browser_window(app) -> SoundBrowserWindow:
    """Open or focus the Kara-styled VPK Voiceline & Audio Studio window."""
    existing = getattr(app, "_sound_browser_window", None)
    if existing is not None and not getattr(existing, "_closed", True):
        try:
            existing.window.deiconify()
            existing.window.lift()
            existing.window.focus_force()
            existing._refresh_track_panel()
            return existing
        except tk.TclError:
            pass
    win = SoundBrowserWindow(app)
    app._sound_browser_window = win
    return win


__all__ = [
    "BUS_PALETTE", "DUCK_DEPTH_CHOICES", "MultiBusTrackCanvas",
    "SoundBrowserWindow", "open_sound_browser_window",
]
