"""Kara-styled Voice & Sound Studio: stock VPK voiceline/conversation browser
and full-width Multi-Bus Stage Audio lanes.

Designed to match Deadlock Dolly's desktop "Dolly Blue" kit
(:mod:`dolly.ui_theme`, :mod:`dolly.ui.art`, :mod:`dolly.ui.kit_page`,
:mod:`dolly.face_capture_ui`) and the in-game Anim dock's audio drawer
(``native/src/dolly_anim_panel.cpp``):
  * Single-column layout (1168 x 772, 1120 px content matching the in-game dock)
    with Dolly's top cobalt-to-obsidian gradient backdrop.
  * Card 1 — **Sound Browser**: segmented category switch (Conversations,
    Voicelines, Abilities, Weapons), Hero filter, recessed search field with
    magnifier, virtualized canvas list (no raw ttk.Treeview chrome), and an
    audio voice-note bubble script pane for multi-hero conversation chains.
  * Card 2 — **Stage Audio**: full-width 3-bus timeline (Music, Voice, SFX)
    using the native cobalt/slate played-vs-ahead waveform with shaded
    gain-reduction ducking rendered directly inside the Music waveform, low-chroma
    gold Voice pills and teal SFX pills, direct drag/scrub manipulation, and an
    inline live-commit inspector strip.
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
from .ui import art, fonts, kit_fields
from .ui.canvas_controls import CanvasLink, mix
from .ui.chrome import style_title_bar, work_area
from .ui.kit_controls import KitButton, KitSlider
from .ui.kit_page import ColumnSpec, KitPage
from .ui.scale import hairline, px, ui_scale

T = ui_theme.TOKENS

# Bus accent tokens harmonized with native/src/dolly_anim_panel.cpp (kFaceGold & native teal).
BUS_MUSIC = "#2f5cb7"
BUS_VOICE = "#d7c27f"
BUS_SFX = "#74a89e"

TROUGH_BG = T["field_disabled"]  # #131416 (matches native bg_field at 55% over panel)
GRID_LINE = T["panel_alt"]       # #17171a
SELECTION_INK = "#dce1ea"

# Pre-mixed Music waveform colours (native Anim drawer cobalt/slate palette over trough).
WAVE_PLAYED_ENV = "#2d54ad"
WAVE_PLAYED_RMS = "#6e90d2"
WAVE_PLAYED_RIM = "#9ab1e8"
WAVE_AHEAD_ENV = "#3e495c"
WAVE_AHEAD_RMS = "#6c788e"
WAVE_MUTED_ENV = "#3d4148"
WAVE_MUTED_RMS = "#5f636c"
WAVE_AXIS = "#27292c"
WAVE_DUCK_GHOST = mix("#4a5870", TROUGH_BG, 0.35)

BROWSER_CATEGORIES: tuple[tuple[str, int], ...] = (
    ("Conversations", 112),
    ("Voicelines", 92),
    ("Abilities", 76),
    ("Weapons", 80),
)

DUCK_CHOICES: tuple[tuple[str, float], ...] = (
    ("−6 dB", -6.0),
    ("−12 dB", -12.0),
    ("−18 dB", -18.0),
    ("−24 dB", -24.0),
)


# --------------------------------------------------------------------------- small canvas helpers


def _elide_text(font_obj, text: str, max_px: int) -> str:
    """Binary-search elision using exact font metrics (never character-count guessing)."""
    if not text or max_px <= 8:
        return ""
    if font_obj.measure(text) <= max_px:
        return text
    ell = "…"
    ell_w = font_obj.measure(ell)
    if ell_w >= max_px:
        return ""
    lo, hi = 0, len(text)
    while lo < hi:
        mid = (lo + hi + 1) // 2
        if font_obj.measure(text[:mid]) + ell_w <= max_px:
            lo = mid
        else:
            hi = mid - 1
    return (text[:lo].rstrip() + ell) if lo > 0 else ""


def _draw_rounded_rect(canvas: tk.Canvas, top, x0: float, y0: float, x1: float, y1: float,
                       radius: int, fill: str, *, outline: str | None = None,
                       surface: str = T["panel"]) -> None:
    """Draw an antialiased rounded rectangle using Dolly's cached ``art.corner_face``."""
    ix0, iy0, ix1, iy1 = int(round(x0)), int(round(y0)), int(round(x1)), int(round(y1))
    w, h = ix1 - ix0, iy1 - iy0
    if w <= 2 or h <= 2:
        return
    r = max(1, min(int(radius), w // 2, h // 2))
    canvas.create_rectangle(ix0 + r, iy0, ix1 - r, iy1, width=0, fill=fill)
    canvas.create_rectangle(ix0, iy0 + r, ix1, iy1 - r, width=0, fill=fill)
    for which, cx, cy in (
        ("nw", ix0, iy0), ("ne", ix1 - r, iy0),
        ("sw", ix0, iy1 - r), ("se", ix1 - r, iy1 - r),
    ):
        canvas.create_image(
            cx, cy, anchor="nw",
            image=art.corner_face(top, r, fill, which, outline=outline, surface=surface),
        )
    if outline:
        canvas.create_line(ix0 + r, iy0, ix1 - r, iy0, fill=outline, width=1)
        canvas.create_line(ix0 + r, iy1 - 1, ix1 - r, iy1 - 1, fill=outline, width=1)
        canvas.create_line(ix0, iy0 + r, ix0, iy1 - r, fill=outline, width=1)
        canvas.create_line(ix1 - 1, iy0 + r, ix1 - 1, iy1 - r, fill=outline, width=1)


def _play_icon(top, size: int, color: str, surface: str) -> tk.PhotoImage:
    s = float(size)
    m = s * 0.24
    pts = [((m + s * 0.06, m), (s - m, s * 0.5), (m + s * 0.06, s - m), (m + s * 0.06, m))]
    return art.stroke_rgba(top, size, size, pts, max(1.3, s * 0.11), color, surface=surface)


def _pause_icon(top, size: int, color: str, surface: str) -> tk.PhotoImage:
    s = float(size)
    m = s * 0.26
    x1, x2 = s * 0.36, s * 0.64
    pts = [((x1, m), (x1, s - m)), ((x2, m), (x2, s - m))]
    return art.stroke_rgba(top, size, size, pts, max(1.6, s * 0.14), color, surface=surface)


def _plus_icon(top, size: int, color: str, surface: str) -> tk.PhotoImage:
    s = float(size)
    m = s * 0.26
    c = s * 0.5
    pts = [((m, c), (s - m, c)), ((c, m), (c, s - m))]
    return art.stroke_rgba(top, size, size, pts, max(1.4, s * 0.11), color, surface=surface)


def _synthetic_speech_peaks(seed_text: str, count: int = 36) -> list[float]:
    """Subtle deterministic speech cadence contour while real peaks decode lazily."""
    h = 2166136261
    for ch in seed_text:
        h = ((h ^ ord(ch)) * 16777619) & 0xFFFFFFFF
    out: list[float] = []
    for i in range(count):
        t = i / max(1, count - 1)
        env = math.sin(math.pi * t) ** 0.75
        syllable = 0.45 + 0.55 * abs(math.sin((i + (h % 17)) * 0.62) * math.cos((i + (h % 11)) * 0.29))
        out.append(round(min(0.95, max(0.10, env * syllable)), 3))
    return out


def _speaker_short_name(clip_name: str) -> tuple[str, str]:
    """Split ``'Abrams (02): Match Start'`` into ``('Abrams', '02')`` for clean clip labels."""
    text = str(clip_name or "").strip()
    if not text:
        return "Clip", ""
    head = text.split(":", 1)[0].strip()
    if "(" in head and head.endswith(")"):
        name, _, tail = head.partition("(")
        return name.strip() or head, tail[:-1].strip()
    return head, ""


# --------------------------------------------------------------------------- Kara Search Field


class KaraSegmentSwitch(tk.Canvas):
    """Kara ModeSwitch-style segmented category bar: active segment gets a ``button`` plate."""

    def __init__(self, parent, segments: tuple[tuple[str, int], ...], initial: str, *, on_change=None):
        s = self.s = ui_scale(parent)
        self._segments = segments
        self._active = initial
        self._hover = ""
        self._on_change = on_change
        self._rects: list[tuple[float, float, str]] = []
        gap = px(s, 4)
        total_w = sum(px(s, w) for _, w in segments) + gap * max(0, len(segments) - 1)
        self._box_h = px(s, 30)
        super().__init__(
            parent, background=T["panel"], highlightthickness=0, borderwidth=0,
            takefocus=0, width=total_w, height=self._box_h,
        )
        self.bind("<Motion>", self._on_motion, add="+")
        self.bind("<Leave>", self._on_leave, add="+")
        self.bind("<Button-1>", self._on_click, add="+")
        self._draw()

    def set_active(self, name: str) -> None:
        if name != self._active:
            self._active = name
            self._draw()

    def _hit(self, x: float) -> str:
        for x0, x1, name in self._rects:
            if x0 <= x <= x1:
                return name
        return ""

    def _on_motion(self, event) -> None:
        h = self._hit(event.x)
        if h != self._hover:
            self._hover = h
            self._draw()

    def _on_leave(self, _event) -> None:
        if self._hover:
            self._hover = ""
            self._draw()

    def _on_click(self, event) -> None:
        name = self._hit(event.x)
        if name and name != self._active:
            self._active = name
            self._draw()
            if callable(self._on_change):
                self._on_change(name)

    def _draw(self) -> None:
        self.delete("all")
        self._rects = []
        s = self.s
        top = self.winfo_toplevel()
        gap = px(s, 4)
        h = self._box_h
        body_font = fonts.font(self, "body")
        x = 0
        for name, width_dp in self._segments:
            w = px(s, width_dp)
            active = (name == self._active)
            hovered = (name == self._hover)
            if active:
                _draw_rounded_rect(self, top, x, 0, x + w, h, px(s, 4), T["button"], surface=T["panel"])
                fg = T["text"]
            elif hovered:
                _draw_rounded_rect(self, top, x, 0, x + w, h, px(s, 4), T["rail_hover"], surface=T["panel"])
                fg = T["text"]
            else:
                fg = T["muted"]
            self.create_text(x + w // 2, h // 2, text=name, font=body_font, fill=fg)
            self._rects.append((x, x + w, name))
            x += w + gap


class KaraSearchField(tk.Canvas):
    """Recessed Kara search pill (radius 4, magnifier icon, placeholder, zero outer border)."""

    def __init__(self, parent, textvariable: tk.StringVar, *, placeholder: str = "Search lines", width: int = 260):
        s = self.s = ui_scale(parent)
        self._box_w = px(s, width)
        self._box_h = px(s, 30)
        super().__init__(
            parent, background=T["panel"], highlightthickness=0, borderwidth=0,
            takefocus=0, width=self._box_w, height=self._box_h,
        )
        top = self.winfo_toplevel()
        _draw_rounded_rect(self, top, 0, 0, self._box_w, self._box_h, px(s, 4), T["field"], surface=T["panel"])
        icon = art.magnifier_rgba(top, s, T["dim"], surface=T["field"])
        self._icon_ref = icon
        self.create_image(px(s, 11), self._box_h // 2, anchor="w", image=icon)

        self.entry = tk.Entry(
            self,
            textvariable=textvariable,
            background=T["field"],
            foreground=T["text"],
            insertbackground=T["text"],
            selectbackground=T["selected"],
            selectforeground=T["text"],
            relief="flat",
            borderwidth=0,
            highlightthickness=0,
            font=(ui_theme.FONT_VALUE, ui_theme.FONT_SIZES["body"]),
        )
        self.entry.place(x=px(s, 30), y=px(s, 5), width=self._box_w - px(s, 38), height=self._box_h - px(s, 10))
        self._ph_label = tk.Label(
            self, text=placeholder, background=T["field"], foreground=T["dim"],
            font=fonts.font(self, "body"), anchor="w", cursor="xterm",
        )
        self._ph_var = textvariable
        self._ph_label.bind("<Button-1>", lambda _e: self.entry.focus_set())
        self.entry.bind("<FocusIn>", lambda _e: self._sync_placeholder(), add="+")
        self.entry.bind("<FocusOut>", lambda _e: self._sync_placeholder(), add="+")
        textvariable.trace_add("write", lambda *_a: self._sync_placeholder())
        self._sync_placeholder()

    def _sync_placeholder(self) -> None:
        try:
            focused = (self.focus_get() is self.entry)
        except (tk.TclError, KeyError):
            focused = False
        if not self._ph_var.get() and not focused:
            s = self.s
            self._ph_label.place(x=px(s, 30), y=px(s, 5),
                                 width=self._box_w - px(s, 38), height=self._box_h - px(s, 10))
        else:
            self._ph_label.place_forget()


# --------------------------------------------------------------------------- Virtualized Sound List Canvas


class SoundListCanvas(tk.Canvas):
    """Virtualized Kara result list on ``panel`` (no raw ttk.Treeview chrome or clam arrows)."""

    def __init__(self, parent, *, on_select=None, on_play=None, on_add=None, on_drag_start=None):
        s = self.s = ui_scale(parent)
        self._on_select = on_select
        self._on_play = on_play
        self._on_add = on_add
        self._on_drag_start = on_drag_start
        self._mode = "Conversations"
        self._show_hero_col = True
        self._items: list = []
        self._selected = -1
        self._hover = -1
        self._hover_btn = ""   # "", "play", "add"
        self._scroll_y = 0.0
        self._thumb_drag: tuple[float, float] | None = None
        self._press_xy: tuple[int, int] | None = None
        self._dragging = False
        self._btn_rects: dict[str, tuple[float, float, float, float]] = {}
        super().__init__(
            parent, background=T["panel"], highlightthickness=0, borderwidth=0,
            takefocus=1, width=1, height=1,
        )
        self.bind("<Configure>", lambda _e: self._draw(), add="+")
        self.bind("<Motion>", self._on_motion, add="+")
        self.bind("<Leave>", self._on_leave, add="+")
        self.bind("<Button-1>", self._on_press, add="+")
        self.bind("<B1-Motion>", self._on_drag, add="+")
        self.bind("<ButtonRelease-1>", self._on_release, add="+")
        self.bind("<Double-1>", self._on_double, add="+")
        self.bind("<MouseWheel>", self._on_wheel, add="+")

    def _row_h(self) -> int:
        return px(self.s, 44 if self._mode == "Conversations" else 32)

    def set_items(self, mode: str, items: list, *, show_hero_col: bool = True, select_first: bool = True) -> None:
        self._mode = mode
        self._items = list(items)
        self._show_hero_col = bool(show_hero_col)
        self._scroll_y = 0.0
        self._hover = -1
        self._hover_btn = ""
        self._selected = 0 if (select_first and self._items) else -1
        self._draw()
        if self._selected >= 0 and callable(self._on_select):
            self._on_select(self._selected)

    def select_index(self, idx: int, *, notify: bool = True) -> None:
        if not (0 <= idx < len(self._items)):
            return
        self._selected = idx
        rh = self._row_h()
        h = max(1, self.winfo_height())
        top_y = idx * rh
        if top_y < self._scroll_y:
            self._scroll_y = float(top_y)
        elif top_y + rh > self._scroll_y + h:
            self._scroll_y = float(top_y + rh - h)
        self._clamp_scroll()
        self._draw()
        if notify and callable(self._on_select):
            self._on_select(idx)

    def _max_scroll(self) -> float:
        total = len(self._items) * self._row_h()
        return max(0.0, float(total - max(1, self.winfo_height())))

    def _clamp_scroll(self) -> None:
        self._scroll_y = max(0.0, min(self._max_scroll(), self._scroll_y))

    def _index_at_y(self, y: float) -> int:
        idx = int((y + self._scroll_y) // max(1, self._row_h()))
        return idx if 0 <= idx < len(self._items) else -1

    def _on_wheel(self, event) -> str:
        delta = -1.0 if event.delta > 0 else 1.0
        self._scroll_y += delta * self._row_h() * 2.2
        self._clamp_scroll()
        self._draw()
        return "break"

    def _on_motion(self, event) -> None:
        idx = self._index_at_y(event.y)
        btn = ""
        if idx == self._hover:
            for key, (x0, y0, x1, y1) in self._btn_rects.items():
                if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                    btn = key
                    break
        if idx != self._hover or btn != self._hover_btn:
            self._hover = idx
            self._hover_btn = btn
            self._draw()

    def _on_leave(self, _event) -> None:
        if self._hover != -1 or self._hover_btn:
            self._hover = -1
            self._hover_btn = ""
            self._draw()

    def _on_press(self, event) -> None:
        self._press_xy = (event.x, event.y)
        self._dragging = False
        # Check scrollbar thumb hit
        w = self.winfo_width()
        if self._max_scroll() > 0 and event.x >= w - px(self.s, 10):
            self._thumb_drag = (float(event.y), self._scroll_y)
            return
        idx = self._index_at_y(event.y)
        if idx < 0:
            return
        if idx == self._hover:
            for key, (x0, y0, x1, y1) in self._btn_rects.items():
                if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                    self._selected = idx
                    self._draw()
                    if key == "play" and callable(self._on_play):
                        self._on_play(idx)
                    elif key == "add" and callable(self._on_add):
                        self._on_add(idx)
                    return
        self.select_index(idx, notify=True)

    def _on_drag(self, event) -> None:
        if self._thumb_drag is not None:
            y0, sy0 = self._thumb_drag
            h = max(1, self.winfo_height())
            total = max(1, len(self._items) * self._row_h())
            self._scroll_y = sy0 + (event.y - y0) * (total / h)
            self._clamp_scroll()
            self._draw()
            return
        if self._press_xy and not self._dragging and self._selected >= 0:
            if math.hypot(event.x - self._press_xy[0], event.y - self._press_xy[1]) > 8:
                self._dragging = True
                if callable(self._on_drag_start):
                    self._on_drag_start(self._items[self._selected], event)

    def _on_release(self, _event) -> None:
        self._thumb_drag = None
        self._press_xy = None
        self._dragging = False

    def _on_double(self, event) -> None:
        idx = self._index_at_y(event.y)
        if idx >= 0 and callable(self._on_play):
            self._on_play(idx)

    def _draw(self) -> None:
        self.delete("all")
        self._btn_rects = {}
        w, h = self.winfo_width(), self.winfo_height()
        if w < 40 or h < 24:
            return
        s = self.s
        top = self.winfo_toplevel()
        rh = self._row_h()
        small = fonts.font(self, "small")
        val_font = fonts.font(self, "body")
        val_med = (ui_theme.FONT_VALUE, -px(s, 12))
        val_med_obj = fonts.font(self, "body")

        if not self._items:
            self.create_text(w // 2, h // 2, text="No matching lines", font=small, fill=T["dim"])
            return

        first = max(0, int(self._scroll_y // rh))
        last = min(len(self._items), int((self._scroll_y + h) // rh) + 2)
        scroll_pad = px(s, 10) if self._max_scroll() > 0 else px(s, 2)
        rx1 = w - scroll_pad

        for idx in range(first, last):
            y0 = int(idx * rh - self._scroll_y)
            y1 = y0 + rh
            item = self._items[idx]
            selected = (idx == self._selected)
            hovered = (idx == self._hover)

            # Subtle Library-style 1 px card_edge divider above non-highlighted rows
            if idx > 0 and not selected and not hovered and (idx - 1) != self._selected:
                self.create_line(px(s, 6), y0, rx1 - px(s, 6), y0, fill=T["card_edge"], width=1)

            row_surface = T["panel"]
            if selected or hovered:
                row_surface = T["selected"] if selected else T["rail_hover"]
                _draw_rounded_rect(self, top, 0, y0 + 1, rx1, y1 - 1, px(s, 4),
                                   row_surface, surface=T["panel"])

            right_reserve = px(s, 58)
            if hovered:
                # Two 22x22 antialiased coverage icons: Play and Add-to-Track
                bsz = px(s, 22)
                by0 = y0 + (rh - bsz) // 2
                ax0 = rx1 - px(s, 6) - bsz
                px0 = ax0 - px(s, 4) - bsz
                p_col = T["text"] if self._hover_btn == "play" else T["muted"]
                a_col = T["text"] if self._hover_btn == "add" else T["muted"]
                self.create_image(px0, by0, anchor="nw", image=_play_icon(top, bsz, p_col, row_surface))
                self.create_image(ax0, by0, anchor="nw", image=_plus_icon(top, bsz, a_col, row_surface))
                self._btn_rects["play"] = (px0, by0, px0 + bsz, by0 + bsz)
                self._btn_rects["add"] = (ax0, by0, ax0 + bsz, by0 + bsz)
                right_reserve = px(s, 62)

            if self._mode == "Conversations":
                chain: vs.ConversationChain = item
                speakers = " ↔ ".join(chain.heroes[:2]) if len(chain.heroes) >= 2 else (chain.heroes[0] if chain.heroes else "Hero")
                sub = chain.title.rsplit("·", 1)[-1].strip() if "·" in chain.title else chain.chain_id
                avail = max(40, rx1 - px(s, 14) - right_reserve)
                self.create_text(px(s, 10), y0 + px(s, 14), text=_elide_text(val_med_obj, speakers, avail),
                                 anchor="w", font=val_med, fill=T["text"])
                self.create_text(px(s, 10), y0 + px(s, 31), text=sub, anchor="w", font=small, fill=T["dim"])
                if not hovered:
                    self.create_text(rx1 - px(s, 10), y0 + rh // 2, text=f"{len(chain.turns)} turns",
                                     anchor="e", font=small, fill=T["muted"])
            else:
                row: vs.SoundRow = item
                hero_w = px(s, 96) if (self._show_hero_col and not hovered) else 0
                avail = max(40, rx1 - px(s, 18) - hero_w - (right_reserve if hovered else 0))
                self.create_text(px(s, 10), y0 + rh // 2, text=_elide_text(val_font, row.name, avail),
                                 anchor="w", font=val_med, fill=T["text"])
                if self._show_hero_col and not hovered:
                    self.create_text(rx1 - px(s, 10), y0 + rh // 2,
                                     text=_elide_text(small, row.hero_name, hero_w),
                                     anchor="e", font=small, fill=T["muted"])

        # Slim 4 px overlay scroll thumb (shown only on overflow; no clam arrows)
        max_sc = self._max_scroll()
        if max_sc > 0:
            total = len(self._items) * rh
            thumb_h = max(px(s, 28), int(h * (h / total)))
            frac = self._scroll_y / max_sc
            ty0 = int(frac * (h - thumb_h))
            tw = px(s, 4)
            tx0 = w - tw - px(s, 2)
            col = T["scroll_hover"] if self._thumb_drag is not None else T["track"]
            _draw_rounded_rect(self, top, tx0, ty0, tx0 + tw, ty0 + thumb_h, px(s, 2), col, surface=T["panel"])


# --------------------------------------------------------------------------- Voice-Note Conversation Script Canvas


class ConversationScriptCanvas(tk.Canvas):
    """Audio voice-note bubble view for multi-hero conversation chains (never a filename table)."""

    def __init__(self, parent, *, on_play_turn=None, on_add_turn=None, on_drag_turn=None):
        s = self.s = ui_scale(parent)
        self._on_play_turn = on_play_turn
        self._on_add_turn = on_add_turn
        self._on_drag_turn = on_drag_turn
        self._chain: vs.ConversationChain | None = None
        self._peaks_by_path: dict[str, tuple[list[float], float]] = {}
        self._playing_idx: int = -1
        self._playing_progress: float = 0.0
        self._hover_idx: int = -1
        self._hover_plus: bool = False
        self._scroll_y: float = 0.0
        self._content_h: float = 0.0
        self._bubble_hits: list[tuple[float, float, float, float, int]] = []
        self._plus_hits: list[tuple[float, float, float, float, int]] = []
        self._press_xy: tuple[int, int, int] | None = None
        super().__init__(
            parent, background=T["panel"], highlightthickness=0, borderwidth=0,
            takefocus=0, width=1, height=1,
        )
        self.bind("<Configure>", lambda _e: self._draw(), add="+")
        self.bind("<Motion>", self._on_motion, add="+")
        self.bind("<Leave>", self._on_leave, add="+")
        self.bind("<Button-1>", self._on_press, add="+")
        self.bind("<B1-Motion>", self._on_drag, add="+")
        self.bind("<ButtonRelease-1>", self._on_release, add="+")
        self.bind("<MouseWheel>", self._on_wheel, add="+")

    def set_chain(self, chain: vs.ConversationChain | None) -> None:
        self._chain = chain
        self._playing_idx = -1
        self._playing_progress = 0.0
        self._hover_idx = -1
        self._scroll_y = 0.0
        self._draw()

    def set_turn_peaks(self, path: str, peaks: list[float], duration_s: float) -> None:
        self._peaks_by_path[path] = (list(peaks), float(duration_s))
        self._draw()

    def set_playing(self, turn_idx: int, progress: float = 0.0) -> None:
        self._playing_idx = turn_idx
        self._playing_progress = max(0.0, min(1.0, float(progress)))
        self._draw()

    def _clamp_scroll(self) -> None:
        max_sc = max(0.0, self._content_h - max(1, self.winfo_height()))
        self._scroll_y = max(0.0, min(max_sc, self._scroll_y))

    def _on_wheel(self, event) -> str:
        self._scroll_y += (-1.0 if event.delta > 0 else 1.0) * px(self.s, 48)
        self._clamp_scroll()
        self._draw()
        return "break"

    def _on_motion(self, event) -> None:
        h_idx, on_plus = -1, False
        for x0, y0, x1, y1, idx in self._plus_hits:
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                h_idx, on_plus = idx, True
                break
        if h_idx < 0:
            for x0, y0, x1, y1, idx in self._bubble_hits:
                if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                    h_idx = idx
                    break
        if h_idx != self._hover_idx or on_plus != self._hover_plus:
            self._hover_idx, self._hover_plus = h_idx, on_plus
            self._draw()

    def _on_leave(self, _event) -> None:
        if self._hover_idx != -1 or self._hover_plus:
            self._hover_idx, self._hover_plus = -1, False
            self._draw()

    def _on_press(self, event) -> None:
        self._press_xy = None
        for x0, y0, x1, y1, idx in self._plus_hits:
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                if callable(self._on_add_turn):
                    self._on_add_turn(idx)
                return
        for x0, y0, x1, y1, idx in self._bubble_hits:
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                self._press_xy = (event.x, event.y, idx)
                return

    def _on_drag(self, event) -> None:
        if self._press_xy is None or self._chain is None:
            return
        x0, y0, idx = self._press_xy
        if math.hypot(event.x - x0, event.y - y0) > 8:
            self._press_xy = None
            if callable(self._on_drag_turn) and 0 <= idx < len(self._chain.turns):
                self._on_drag_turn(self._chain.turns[idx], event)

    def _on_release(self, _event) -> None:
        if self._press_xy is not None:
            _x, _y, idx = self._press_xy
            self._press_xy = None
            if callable(self._on_play_turn):
                self._on_play_turn(idx)

    def _draw(self) -> None:
        self.delete("all")
        self._bubble_hits = []
        self._plus_hits = []
        w, h = self.winfo_width(), self.winfo_height()
        if w < 100 or h < 40:
            return
        s = self.s
        top = self.winfo_toplevel()
        small = fonts.font(self, "small")
        dur_font = (ui_theme.FONT_VALUE, -px(s, 10))
        init_font = (ui_theme.FONT_VALUE, -px(s, 9))

        if self._chain is None or not self._chain.turns:
            self.create_text(w // 2, h // 2, text="Select a conversation to audition turns",
                             font=small, fill=T["dim"])
            return

        speaker_a = self._chain.hero_keys[0] if self._chain.hero_keys else ""
        pad_x = px(s, 6)
        scroll_pad = px(s, 10)
        usable_w = max(140, w - pad_x - scroll_pad)
        bubble_h = px(s, 36)
        disc_d = px(s, 18)
        y = px(s, 4) - self._scroll_y
        prev_speaker = None

        for idx, turn in enumerate(self._chain.turns):
            is_b = (turn.hero_key != speaker_a and len(self._chain.hero_keys) > 1)
            if idx > 0:
                y += px(s, 14 if turn.hero_key != prev_speaker else 8)

            # Speaker badge row once per speaker run
            if turn.hero_key != prev_speaker:
                disc_col = T["accent_disabled"] if is_b else T["button"]
                initial = (turn.hero_name[:1] or "?").upper()
                turn_tag = f"{turn.convo_turn:02d}"
                if not is_b:
                    dx = pad_x + disc_d // 2
                    dy = y + disc_d // 2
                    self.create_image(dx, dy, anchor="center", image=art.dot_rgba(top, disc_d, disc_col))
                    self.create_text(dx, dy, text=initial, font=init_font, fill=T["text"])
                    self.create_text(pad_x + disc_d + px(s, 7), dy, text=turn.hero_name, anchor="w",
                                     font=small, fill=T["muted"])
                    nw = small.measure(turn.hero_name)
                    self.create_text(pad_x + disc_d + px(s, 13) + nw, dy, text=turn_tag, anchor="w",
                                     font=dur_font, fill=T["dim"])
                else:
                    rx = pad_x + usable_w
                    dx = rx - disc_d // 2
                    dy = y + disc_d // 2
                    self.create_image(dx, dy, anchor="center", image=art.dot_rgba(top, disc_d, disc_col))
                    self.create_text(dx, dy, text=initial, font=init_font, fill=T["text"])
                    self.create_text(rx - disc_d - px(s, 7), dy, text=turn.hero_name, anchor="e",
                                     font=small, fill=T["muted"])
                    nw = small.measure(turn.hero_name)
                    self.create_text(rx - disc_d - px(s, 13) - nw, dy, text=turn_tag, anchor="e",
                                     font=dur_font, fill=T["dim"])
                y += disc_d + px(s, 5)
            prev_speaker = turn.hero_key

            # Voice-note bubble
            peaks_info = self._peaks_by_path.get(turn.path)
            if peaks_info is not None:
                peaks, dur = peaks_info
            else:
                dur = 1.6 + (abs(hash(turn.path)) % 18) * 0.14
                peaks = _synthetic_speech_peaks(turn.path, 36)

            bw = int(max(px(s, 140), min(usable_w * 0.70, px(s, 76 + dur * 56))))
            bx0 = pad_x if not is_b else (pad_x + usable_w - bw)
            bx1 = bx0 + bw
            by0, by1 = y, y + bubble_h

            playing = (idx == self._playing_idx)
            hovered = (idx == self._hover_idx)
            fill = T["sidebar_top"] if is_b else T["field"]
            outline = T["accent"] if playing else (T["edge"] if hovered else None)
            _draw_rounded_rect(self, top, bx0, by0, bx1, by1, px(s, 6), fill, outline=outline, surface=T["panel"])
            self._bubble_hits.append((bx0, by0, bx1, by1, idx))

            # Play / Pause glyph inside bubble left
            ico_sz = px(s, 16)
            ico_x = bx0 + px(s, 10)
            ico_y = by0 + (bubble_h - ico_sz) // 2
            ico_col = T["text"] if (playing or hovered) else T["muted"]
            ico = _pause_icon(top, ico_sz, ico_col, fill) if playing else _play_icon(top, ico_sz, ico_col, fill)
            self.create_image(ico_x, ico_y, anchor="nw", image=ico)

            # Duration label on bubble right
            dur_lbl = f"{dur:.1f} s"
            dur_x = bx1 - px(s, 10)
            self.create_text(dur_x, by0 + bubble_h // 2, text=dur_lbl, anchor="e",
                             font=dur_font, fill=T["muted"])

            # Mini waveform bars (2 px wide, 3 px pitch, +/-10 px)
            wx0 = ico_x + ico_sz + px(s, 8)
            wx1 = dur_x - px(s, 34)
            mid_y = by0 + bubble_h / 2.0
            if wx1 > wx0 + 12:
                pitch = max(2, px(s, 3))
                bw_bar = max(1, px(s, 2))
                nbars = max(4, int((wx1 - wx0) // pitch))
                max_amp = px(s, 10)
                for bi in range(nbars):
                    frac = bi / max(1, nbars - 1)
                    p = peaks[min(len(peaks) - 1, int(frac * len(peaks)))]
                    amp = max(1.5, p * max_amp)
                    cx = wx0 + bi * pitch
                    if playing:
                        col = T["accent_hover"] if frac <= self._playing_progress else T["dim"]
                    else:
                        col = mix(T["accent_hover"] if is_b else T["muted"], fill, 0.62 if peaks_info else 0.36)
                    self.create_rectangle(cx, mid_y - amp, cx + bw_bar, mid_y + amp, width=0, fill=col)

            # Hover "+" affordance outside the bubble's inner edge
            if hovered:
                psz = px(s, 22)
                py0 = by0 + (bubble_h - psz) // 2
                px0 = (bx1 + px(s, 6)) if not is_b else (bx0 - px(s, 6) - psz)
                p_bg = T["button_hover"] if self._hover_plus else T["button"]
                _draw_rounded_rect(self, top, px0, py0, px0 + psz, py0 + psz, px(s, 4), p_bg, surface=T["panel"])
                self.create_image(px0, py0, anchor="nw",
                                  image=_plus_icon(top, psz, T["text"] if self._hover_plus else T["muted"], p_bg))
                self._plus_hits.append((px0, py0, px0 + psz, py0 + psz, idx))

            y = by1

        self._content_h = y + self._scroll_y + px(s, 8)
        max_sc = max(0.0, self._content_h - h)
        if max_sc > 0:
            thumb_h = max(px(s, 24), int(h * (h / max(1.0, self._content_h))))
            ty0 = int((self._scroll_y / max_sc) * (h - thumb_h))
            tw = px(s, 4)
            tx0 = w - tw - px(s, 2)
            _draw_rounded_rect(self, top, tx0, ty0, tx0 + tw, ty0 + thumb_h, px(s, 2), T["track"], surface=T["panel"])


# --------------------------------------------------------------------------- Full-Width Stage Audio Lanes Canvas


class MultiBusTrackCanvas(tk.Canvas):
    """Full-width 3-bus Kara audio timeline matching ``native/src/dolly_anim_panel.cpp``.

    Lanes (fixed native design px):
      * 18 px Ruler + 2 px gap
      * 36 px Music (native cobalt/slate played-vs-ahead waveform; auto-duck
        rendered directly as a smooth gain-reduction bite inside the waveform)
      * 2 px gap + 30 px Voice (low-chroma ``kFaceGold`` pills)
      * 2 px gap + 24 px SFX (low-chroma teal pills)
      * 4 px gap + 13 px zoom / scroll bar
    """

    RULER_H = 18
    MUSIC_H = 36
    VOICE_H = 30
    SFX_H = 24
    LANE_GAP = 2
    BAR_GAP = 4
    BAR_H = 13
    GUTTER_W = 118
    TRACK_X0 = 132
    HEIGHT = RULER_H + LANE_GAP + MUSIC_H + LANE_GAP + VOICE_H + LANE_GAP + SFX_H + BAR_GAP + BAR_H + 4

    def __init__(self, parent, *, on_select=None, on_commit_move=None, on_toggle_bus_mute=None,
                 on_scrub=None, on_audition_clip=None, on_delete_clip=None):
        s = self.s = ui_scale(parent)
        self._on_select = on_select
        self._on_commit_move = on_commit_move
        self._on_toggle_bus_mute = on_toggle_bus_mute
        self._on_scrub = on_scrub
        self._on_audition_clip = on_audition_clip
        self._on_delete_clip = on_delete_clip

        self._track: dict | None = None
        self._playhead_s: float = 0.0
        self._duration_s: float = 16.0
        self._view_start: float = 0.0
        self._view_span: float = 16.0
        self._selected_id: int | None = None

        self._clip_hits: list[tuple[float, float, float, float, int, str]] = []
        self._mute_hits: list[tuple[float, float, float, float, str]] = []
        self._lane_ys: dict[str, tuple[float, float]] = {}
        self._bar_rect: tuple[float, float, float, float] = (0, 0, 0, 0)
        self._drag_clip: dict | None = None
        self._scrubbing = False
        self._bar_drag: tuple[float, float] | None = None
        self._ghost_drop: tuple[str, float, float] | None = None  # (bus, start_s, dur_s)

        super().__init__(
            parent, background=T["panel"], highlightthickness=0, borderwidth=0,
            takefocus=1, height=px(s, self.HEIGHT), width=1,
        )
        self.bind("<Configure>", lambda _e: self._draw(), add="+")
        self.bind("<Button-1>", self._on_press, add="+")
        self.bind("<B1-Motion>", self._on_drag, add="+")
        self.bind("<ButtonRelease-1>", self._on_release, add="+")
        self.bind("<Double-1>", self._on_double, add="+")
        self.bind("<Control-MouseWheel>", self._on_zoom, add="+")
        self.bind("<MouseWheel>", self._on_pan_wheel, add="+")
        self.bind("<Delete>", self._on_key_delete, add="+")
        self.bind("<KeyPress-m>", self._on_key_mute, add="+")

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
        span = float(duration_s or 0.0)
        if self._track:
            for clip in aa.all_clips(self._track, include_muted=True):
                end = max(0.0, float(clip["start_s"])) + max(1.0, float(clip["duration_s"] or 2.0))
                span = max(span, end)
        prev_dur = self._duration_s
        self._duration_s = max(10.0, math.ceil(span / 2.0) * 2.0)
        if abs(self._view_span - prev_dur) < 0.01 or self._view_span > self._duration_s:
            self._view_start = 0.0
            self._view_span = self._duration_s
        self._draw()

    def set_ghost_drop(self, bus: str | None, start_s: float = 0.0, dur_s: float = 2.0) -> None:
        self._ghost_drop = (bus, max(0.0, start_s), max(0.4, dur_s)) if bus else None
        self._draw()

    def lane_and_time_at_root(self, root_x: int, root_y: int) -> tuple[str | None, float]:
        x = root_x - self.winfo_rootx()
        y = root_y - self.winfo_rooty()
        for bus, (y0, y1) in self._lane_ys.items():
            if y0 <= y <= y1:
                return bus, max(0.0, self._x_to_t(x))
        return None, max(0.0, self._x_to_t(x))

    def _tl_bounds(self) -> tuple[float, float]:
        s = self.s
        w = max(200, self.winfo_width())
        return float(px(s, self.TRACK_X0)), float(w - px(s, 4))

    def _t_to_x(self, sec: float) -> float:
        x0, x1 = self._tl_bounds()
        frac = (sec - self._view_start) / max(0.1, self._view_span)
        return x0 + frac * (x1 - x0)

    def _x_to_t(self, x: float) -> float:
        x0, x1 = self._tl_bounds()
        frac = (x - x0) / max(1.0, x1 - x0)
        return self._view_start + frac * self._view_span

    def _on_zoom(self, event) -> str:
        anchor_t = self._x_to_t(event.x)
        factor = 0.82 if event.delta > 0 else 1.22
        new_span = max(3.0, min(self._duration_s, self._view_span * factor))
        x0, x1 = self._tl_bounds()
        frac = max(0.0, min(1.0, (event.x - x0) / max(1.0, x1 - x0)))
        self._view_span = new_span
        self._view_start = max(0.0, min(self._duration_s - new_span, anchor_t - frac * new_span))
        self._draw()
        return "break"

    def _on_pan_wheel(self, event) -> str:
        if self._view_span >= self._duration_s - 0.05:
            return "break"
        step = (-1.0 if event.delta > 0 else 1.0) * self._view_span * 0.12
        self._view_start = max(0.0, min(self._duration_s - self._view_span, self._view_start + step))
        self._draw()
        return "break"

    def _on_key_delete(self, _event) -> None:
        if self._selected_id is not None and callable(self._on_delete_clip):
            self._on_delete_clip(self._selected_id)

    def _on_key_mute(self, _event) -> None:
        if self._selected_id is not None and self._track and callable(self._on_commit_move):
            clip = next((c for c in aa.all_clips(self._track, include_muted=True)
                         if c["id"] == self._selected_id), None)
            if clip:
                self._on_commit_move(clip["id"], clip["start_s"], clip["bus"], not clip["muted"])

    def _on_press(self, event) -> None:
        self.focus_set()
        # 1. Per-bus M mute toggle in gutter
        for x0, y0, x1, y1, bus in self._mute_hits:
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                if callable(self._on_toggle_bus_mute):
                    self._on_toggle_bus_mute(bus)
                return
        # 2. Bottom zoom/scroll bar
        bx0, by0, bx1, by1 = self._bar_rect
        if bx0 <= event.x <= bx1 and by0 <= event.y <= by1:
            self._bar_drag = (float(event.x), self._view_start)
            return
        # 3. Ruler scrub
        tl_x0, tl_x1 = self._tl_bounds()
        if event.y <= px(self.s, self.RULER_H + 4) and tl_x0 <= event.x <= tl_x1:
            self._scrubbing = True
            self._playhead_s = max(0.0, min(self._duration_s, self._x_to_t(event.x)))
            self._draw()
            if callable(self._on_scrub):
                self._on_scrub(self._playhead_s)
            return
        # 4. Clip hit (select + arm direct horizontal/vertical drag)
        for x0, y0, x1, y1, cid, bus in reversed(self._clip_hits):
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                self._selected_id = cid
                clip = (next((c for c in aa.all_clips(self._track, include_muted=True) if c["id"] == cid), None)
                        if self._track else None)
                if clip is not None:
                    self._drag_clip = {
                        "id": cid, "orig_start": float(clip["start_s"]), "start": float(clip["start_s"]),
                        "orig_bus": clip["bus"], "bus": clip["bus"],
                        "press_x": float(event.x), "moved": False,
                    }
                self._draw()
                if callable(self._on_select):
                    self._on_select(cid)
                return
        # Empty area deselects
        if self._selected_id is not None:
            self._selected_id = None
            self._draw()
            if callable(self._on_select):
                self._on_select(None)

    def _on_drag(self, event) -> None:
        if self._bar_drag is not None:
            px0, vs0 = self._bar_drag
            bx0, _, bx1, _ = self._bar_rect
            delta_t = (event.x - px0) / max(1.0, bx1 - bx0) * self._duration_s
            self._view_start = max(0.0, min(self._duration_s - self._view_span, vs0 + delta_t))
            self._draw()
            return
        if self._scrubbing:
            self._playhead_s = max(0.0, min(self._duration_s, self._x_to_t(event.x)))
            self._draw()
            if callable(self._on_scrub):
                self._on_scrub(self._playhead_s)
            return
        if self._drag_clip is not None:
            dc = self._drag_clip
            tl_x0, tl_x1 = self._tl_bounds()
            dt = (event.x - dc["press_x"]) / max(1.0, tl_x1 - tl_x0) * self._view_span
            if abs(event.x - dc["press_x"]) > 3:
                dc["moved"] = True
            cand = max(0.0, dc["orig_start"] + dt)
            if self._track:
                cand = aa.snap_time(self._track, cand)
            dc["start"] = round(cand, 2)
            # Allow vertical drag between Voice and SFX lanes for non-primary clips
            if dc["id"] != 0:
                for b in ("voice", "sfx"):
                    y0, y1 = self._lane_ys.get(b, (0, 0))
                    if y0 <= event.y <= y1:
                        dc["bus"] = b
                        break
            self._draw()

    def _on_release(self, _event) -> None:
        self._bar_drag = None
        self._scrubbing = False
        if self._drag_clip is not None:
            dc = self._drag_clip
            self._drag_clip = None
            if dc["moved"] and callable(self._on_commit_move):
                if abs(dc["start"] - dc["orig_start"]) > 1e-3 or dc["bus"] != dc["orig_bus"]:
                    self._on_commit_move(dc["id"], dc["start"], dc["bus"], None)

    def _on_double(self, event) -> None:
        for x0, y0, x1, y1, cid, _bus in reversed(self._clip_hits):
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                if callable(self._on_audition_clip):
                    self._on_audition_clip(cid)
                return

    @staticmethod
    def _duck_gain_at(t: float, voice_spans: list[tuple[float, float]], duck_db: float) -> float:
        """Smooth gain envelope matching FFmpeg sidechaincompress (25 ms attack, 350 ms release)."""
        if not voice_spans:
            return 1.0
        target = 10.0 ** (duck_db / 20.0)
        attack = 0.04
        release = 0.35
        env = 0.0
        for s0, s1 in voice_spans:
            if s0 <= t <= s1:
                env = 1.0
                break
            if s0 - attack < t < s0:
                u = (t - (s0 - attack)) / attack
                env = max(env, u * u * (3.0 - 2.0 * u))
            elif s1 < t < s1 + release:
                u = 1.0 - (t - s1) / release
                env = max(env, u * u * (3.0 - 2.0 * u))
        return 1.0 - env * (1.0 - target)

    def _draw(self) -> None:
        self.delete("all")
        self._clip_hits = []
        self._mute_hits = []
        self._lane_ys = {}
        w, h = self.winfo_width(), self.winfo_height()
        if w < 220 or h < 90:
            return
        s = self.s
        top = self.winfo_toplevel()
        tl_x0, tl_x1 = self._tl_bounds()
        tl_w = max(40.0, tl_x1 - tl_x0)
        small = fonts.font(self, "small")
        ruler_font = (ui_theme.FONT_VALUE, -px(s, 10))
        m_font = (ui_theme.FONT_VALUE, -px(s, 9))

        ruler_h = px(s, self.RULER_H)
        gap = px(s, self.LANE_GAP)
        lane_specs = (
            ("music", "Music", BUS_MUSIC, px(s, self.MUSIC_H)),
            ("voice", "Voice", BUS_VOICE, px(s, self.VOICE_H)),
            ("sfx", "SFX", BUS_SFX, px(s, self.SFX_H)),
        )

        # Gather clips (applying live drag preview if active)
        clips_by_bus: dict[str, list[dict]] = {"music": [], "voice": [], "sfx": []}
        if self._track:
            for clip in aa.all_clips(self._track, include_muted=True):
                c = dict(clip)
                if self._drag_clip and c["id"] == self._drag_clip["id"]:
                    c["start_s"] = self._drag_clip["start"]
                    c["bus"] = self._drag_clip["bus"]
                clips_by_bus.setdefault(c["bus"], []).append(c)

        auto_duck = bool(self._track and self._track.get("auto_duck"))
        duck_db = float(self._track.get("duck_amount_db", aa.DUCK_DEFAULT_DB)) if self._track else aa.DUCK_DEFAULT_DB
        voice_spans = [
            (max(0.0, float(c["start_s"])), max(0.0, float(c["start_s"])) + max(0.3, float(c["duration_s"] or 1.8)))
            for c in clips_by_bus["voice"] if not c.get("muted")
        ]

        # 1. Ruler ticks & labels (clean, no outer box)
        step = 1.0 if self._view_span <= 10.0 else (2.0 if self._view_span <= 24.0 else 5.0)
        t_tick = math.ceil(self._view_start / step) * step
        grid_xs: list[float] = []
        while t_tick <= self._view_start + self._view_span + 1e-6:
            gx = self._t_to_x(t_tick)
            if tl_x0 <= gx <= tl_x1:
                grid_xs.append(gx)
                self.create_line(gx, ruler_h - px(s, 5), gx, ruler_h, fill=T["dim"], width=1)
                lbl = f"{int(t_tick)}s" if abs(t_tick - round(t_tick)) < 1e-3 else f"{t_tick:.1f}s"
                anc = "e" if gx > tl_x1 - px(s, 22) else "w"
                dx = -px(s, 3) if anc == "e" else px(s, 3)
                self.create_text(gx + dx, ruler_h - px(s, 9), text=lbl, anchor=anc, font=ruler_font, fill=T["dim"])
            t_tick += step

        # 2. Three stacked lanes (Music -> Voice -> SFX)
        y = ruler_h + gap
        gutter_x1 = px(s, self.GUTTER_W)
        for bus, label, bus_color, lh in lane_specs:
            ly0, ly1 = y, y + lh
            self._lane_ys[bus] = (ly0, ly1)
            bus_clips = clips_by_bus[bus]
            bus_muted = bool(bus_clips) and all(c.get("muted") for c in bus_clips)

            # Gutter: 6 px dot + small muted bus name + 18x18 M toggle
            dot_d = px(s, 6)
            mid_y = ly0 + lh // 2
            lbl_y = (ly0 + px(s, 11)) if (bus == "music" and auto_duck) else mid_y
            self.create_image(px(s, 4) + dot_d // 2, lbl_y, anchor="center",
                              image=art.dot_rgba(top, dot_d, T["dim"] if bus_muted else bus_color))
            self.create_text(px(s, 16), lbl_y, text=label, anchor="w", font=small, fill=T["muted"])
            if bus == "music" and auto_duck:
                self.create_text(px(s, 16), ly0 + px(s, 25), text=f"Duck {duck_db:+.0f} dB".replace("-", "−"),
                                 anchor="w", font=m_font, fill=T["dim"])

            msz = px(s, 18)
            mx0 = gutter_x1 - msz
            my0 = mid_y - msz // 2
            m_bg = T["selected"] if bus_muted else T["button"]
            m_fg = T["text"] if bus_muted else T["muted"]
            _draw_rounded_rect(self, top, mx0, my0, mx0 + msz, my0 + msz, px(s, 3), m_bg, surface=T["panel"])
            self.create_text(mx0 + msz // 2, my0 + msz // 2, text="M", font=m_font, fill=m_fg)
            self._mute_hits.append((mx0, my0, mx0 + msz, my0 + msz, bus))

            # Trough (bg_field at 55%, radius 3, subtle gridlines inside only)
            _draw_rounded_rect(self, top, tl_x0, ly0, tl_x1, ly1, px(s, 3), TROUGH_BG, surface=T["panel"])
            for gx in grid_xs:
                if tl_x0 + 3 < gx < tl_x1 - 3:
                    self.create_line(gx, ly0 + 1, gx, ly1 - 1, fill=GRID_LINE, width=1)

            if bus == "music":
                self._draw_music_lane(top, tl_x0, tl_x1, ly0, ly1, bus_clips, auto_duck, duck_db, voice_spans, small)
            else:
                self._draw_clip_lane(top, tl_x0, tl_x1, ly0, ly1, bus, bus_color, bus_clips, small)

            # Drag-drop ghost pill preview
            if self._ghost_drop and self._ghost_drop[0] == bus:
                _, gs, gd = self._ghost_drop
                gx0 = max(tl_x0 + 1, self._t_to_x(gs))
                gx1 = min(tl_x1 - 1, max(gx0 + px(s, 16), self._t_to_x(gs + gd)))
                _draw_rounded_rect(self, top, gx0, ly0 + 2, gx1, ly1 - 2, px(s, 4),
                                   mix(bus_color, TROUGH_BG, 0.28), outline=bus_color, surface=TROUGH_BG)

            y = ly1 + gap

        # 3. Bottom 13 px zoom / scroll bar
        by0 = y + px(s, self.BAR_GAP - self.LANE_GAP)
        by1 = by0 + px(s, self.BAR_H)
        self._bar_rect = (tl_x0, by0, tl_x1, by1)
        _draw_rounded_rect(self, top, tl_x0, by0, tl_x1, by1, px(s, 3), TROUGH_BG, surface=T["panel"])
        vis_f0 = self._view_start / max(0.1, self._duration_s)
        vis_f1 = min(1.0, (self._view_start + self._view_span) / max(0.1, self._duration_s))
        tx0 = tl_x0 + vis_f0 * tl_w
        tx1 = max(tx0 + px(s, 24), tl_x0 + vis_f1 * tl_w)
        _draw_rounded_rect(self, top, tx0 + 2, by0 + 2, tx1 - 2, by1 - 2, px(s, 2),
                           T["button_hover"] if self._bar_drag else T["button"], surface=TROUGH_BG)

        # 4. Native-style playhead line & shield cap
        ph_x = self._t_to_x(self._playhead_s)
        if tl_x0 <= ph_x <= tl_x1:
            lanes_bottom = y - gap
            self.create_line(ph_x, ruler_h, ph_x, lanes_bottom, fill=T["text"], width=1)
            hw = px(s, 4.5)
            cap_h = px(s, 6.5)
            tip_y = ruler_h
            cap_top = max(1, tip_y - cap_h - px(s, 3))
            self.create_polygon(
                ph_x - hw, cap_top,
                ph_x + hw, cap_top,
                ph_x + hw, cap_top + cap_h,
                ph_x, tip_y,
                ph_x - hw, cap_top + cap_h,
                fill=T["text"], outline="",
            )

    def _draw_music_lane(self, top, tl_x0: float, tl_x1: float, ly0: float, ly1: float,
                         clips: list[dict], auto_duck: bool, duck_db: float,
                         voice_spans: list[tuple[float, float]], small) -> None:
        s = self.s
        mid_y = (ly0 + ly1) / 2.0
        if not clips:
            self.create_text((tl_x0 + tl_x1) / 2, mid_y, text="No music track loaded",
                             font=small, fill=T["dim"])
            return

        # Centre axis line matching native drawer
        self.create_line(tl_x0 + 2, mid_y, tl_x1 - 2, mid_y, fill=WAVE_AXIS, width=1)
        max_half = (ly1 - ly0) * 0.43

        for clip in clips:
            cid = int(clip["id"])
            start = float(clip["start_s"])
            dur = max(0.5, float(clip["duration_s"] or self._duration_s))
            cx0 = max(tl_x0 + 2, self._t_to_x(start))
            cx1 = min(tl_x1 - 2, self._t_to_x(start + dur))
            if cx1 <= cx0 + 2:
                continue
            muted = bool(clip.get("muted"))
            peaks = (self._track.get("waveform_peaks") if (clip.get("primary") and self._track) else None) or []
            if not peaks:
                peaks = _synthetic_speech_peaks(clip.get("name", "music"), 96)

            ix0, ix1 = int(cx0), int(cx1)
            step_px = max(1, px(s, 2))
            rim_pts: list[float] = []
            for x in range(ix0, ix1, step_px):
                t = self._x_to_t(x)
                frac = max(0.0, min(0.9999, (t - start) / dur))
                idx = int(frac * len(peaks))
                pk = float(peaks[idx])
                rms = pk * 0.56
                played = (t <= self._playhead_s)
                gain = self._duck_gain_at(t, voice_spans, duck_db) if (auto_duck and not muted) else 1.0

                raw_h = max(1.0, pk * max_half)
                duck_h = max(1.0, pk * gain * max_half)
                core_h = max(1.0, rms * gain * max_half)

                # Shaded un-ducked ghost silhouette behind the ducked waveform
                if gain < 0.96 and not muted:
                    self.create_line(x, mid_y - raw_h, x, mid_y + raw_h, fill=WAVE_DUCK_GHOST, width=step_px)

                env_col = WAVE_MUTED_ENV if muted else (WAVE_PLAYED_ENV if played else WAVE_AHEAD_ENV)
                rms_col = WAVE_MUTED_RMS if muted else (WAVE_PLAYED_RMS if played else WAVE_AHEAD_RMS)
                self.create_line(x, mid_y - duck_h, x, mid_y + duck_h, fill=env_col, width=step_px)
                self.create_line(x, mid_y - core_h, x, mid_y + core_h, fill=rms_col, width=step_px)
                if played and not muted:
                    rim_pts.extend([x, mid_y - duck_h])

            if len(rim_pts) >= 4:
                self.create_line(*rim_pts, fill=WAVE_PLAYED_RIM, width=1)

            if self._selected_id == cid:
                sel_col = mix(SELECTION_INK, TROUGH_BG, 0.70)
                self.create_rectangle(cx0, ly0 + 1, cx1, ly1 - 1, outline=sel_col, width=1)
            self._clip_hits.append((cx0, ly0, cx1, ly1, cid, "music"))

    def _draw_clip_lane(self, top, tl_x0: float, tl_x1: float, ly0: float, ly1: float,
                        bus: str, bus_color: str, clips: list[dict], small) -> None:
        s = self.s
        mid_y = (ly0 + ly1) / 2.0
        if not clips:
            hint = "Drag voicelines or conversations here" if bus == "voice" else "Drag ability or weapon sounds here"
            self.create_text((tl_x0 + tl_x1) / 2, mid_y, text=hint, font=small, fill=T["dim"])
            return

        for clip in clips:
            cid = int(clip["id"])
            start = float(clip["start_s"])
            dur = max(0.35, float(clip["duration_s"] or 1.8))
            cx0 = max(tl_x0 + 1, self._t_to_x(start))
            cx1 = min(tl_x1 - 1, self._t_to_x(start + dur))
            if cx1 <= tl_x0 + 2 or cx0 >= tl_x1 - 2:
                continue
            cw = max(px(s, 12), cx1 - cx0)
            cx1 = min(tl_x1 - 1, cx0 + cw)
            cy0, cy1 = ly0 + 2, ly1 - 2
            muted = bool(clip.get("muted"))
            selected = (self._selected_id == cid)

            fill = T["field_disabled"] if muted else mix(bus_color, TROUGH_BG, 0.16)
            if selected:
                outline = mix(SELECTION_INK, fill, 0.70)
            elif muted:
                outline = T["edge_disabled"]
            else:
                outline = mix(bus_color, TROUGH_BG, 0.42)
            _draw_rounded_rect(self, top, cx0, cy0, cx1, cy1, px(s, 4), fill, outline=outline, surface=TROUGH_BG)

            # Clean speaker-only label elided by exact font width (hidden below 56 px)
            label_end_x = cx0 + px(s, 5)
            if cw >= px(s, 56):
                speaker, turn_num = _speaker_short_name(clip.get("name", ""))
                ink = T["muted_disabled"] if muted else mix("#ffffff", bus_color, 0.50)
                avail = int(cw - px(s, 14))
                shown = _elide_text(small, speaker, avail)
                self.create_text(cx0 + px(s, 8), mid_y, text=shown, anchor="w", font=small, fill=ink)
                sw = small.measure(shown)
                label_end_x = cx0 + px(s, 8) + sw
                if turn_num and not muted:
                    rem = avail - sw - px(s, 5)
                    if rem >= small.measure(turn_num):
                        self.create_text(label_end_x + px(s, 5), mid_y, text=turn_num,
                                         anchor="w", font=small, fill=mix(ink, fill, 0.55))
                        label_end_x += px(s, 5) + small.measure(turn_num)

            # Subtle inner waveform bars cleanly to the right of the label (never colliding with text)
            if not muted and cx1 - label_end_x >= px(s, 22):
                peaks = _synthetic_speech_peaks(clip.get("name", str(cid)), 28)
                pitch = max(2, px(s, 3))
                wx0, wx1 = label_end_x + px(s, 8), cx1 - px(s, 6)
                max_a = max(2.0, (cy1 - cy0) * 0.27)
                nb = max(2, int((wx1 - wx0) // pitch))
                base_bar = mix(bus_color, TROUGH_BG, 0.62)
                for bi in range(nb):
                    bx = wx0 + bi * pitch
                    t_bar = self._x_to_t(bx)
                    p = peaks[min(len(peaks) - 1, int(bi * len(peaks) / nb))]
                    a = max(1.0, p * max_a)
                    col = bus_color if t_bar <= self._playhead_s else base_bar
                    self.create_line(bx, mid_y - a, bx, mid_y + a, fill=col, width=1)

            self._clip_hits.append((cx0, cy0, cx1, cy1, cid, bus))


# --------------------------------------------------------------------------- Main Window


class SoundBrowserWindow:
    """Kara-styled desktop Voice & Sound Studio window (single-column, 1120 px content)."""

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
        self._hero_label_to_key: dict[str, str] = {"All heroes": ""}
        self._active_category = "Conversations"
        self._drag_payload = None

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
        win.title("Voice & Sound · Deadlock Dolly")
        win.configure(background=T["bg"])
        win.protocol("WM_DELETE_WINDOW", self.close)
        if parent is not None:
            try:
                win.transient(parent)
            except tk.TclError:
                pass
        style_title_bar(win)

        s = self._s = ui_scale(win)
        w, h = px(s, 1168), px(s, 772)
        wa = work_area(parent or win)
        wx = wa[0] + max(0, (wa[2] - wa[0] - w) // 2)
        wy = wa[1] + max(0, (wa[3] - wa[1] - h) // 2)
        win.geometry(f"{w}x{h}+{wx}+{wy}")
        win.minsize(px(s, 1000), px(s, 660))

        # Signature Dolly top cobalt-to-obsidian gradient backdrop behind header
        self._backdrop = tk.Canvas(win, background=T["bg"], highlightthickness=0, borderwidth=0, takefocus=0)
        self._backdrop.place(x=0, y=0, relwidth=1.0, height=px(s, 120))
        self._grad_ref = None
        self._backdrop.bind("<Configure>", self._redraw_backdrop, add="+")

        # Footer first (FaceCapture pattern: single quiet status line + Close)
        self._message_var = tk.StringVar(win, value="Select a conversation or drag lines onto Stage Audio.")
        footer = tk.Frame(win, background=T["bg"])
        footer.pack(side="bottom", fill="x", padx=px(s, 24), pady=(px(s, 6), px(s, 16)))
        KitButton(footer, text="Close", kind="quiet", command=self.close, surface=T["bg"]).pack(side="right")
        tk.Label(footer, textvariable=self._message_var, background=T["bg"], foreground=T["muted"],
                 font=fonts.font(win, "body"), anchor="w").pack(side="left")

        # Header (FaceCapture pattern: page_title left, compact StatusPill right)
        hdr = tk.Frame(win, background=T["stage_top"])
        hdr.pack(side="top", fill="x", padx=px(s, 24), pady=(px(s, 18), px(s, 12)))
        tk.Label(hdr, text="Voice & Sound", background=T["stage_top"], foreground=T["text"],
                 font=fonts.font(win, "page_title")).pack(side="left")
        self._pill = StatusPill(hdr, surface=T["stage_top"])
        self._pill.pack(side="right")
        self._pill.set("wait", "Indexing…")

        # Body: single column KitPage filling the full 1120 px content area (in-game dock width)
        body = tk.Frame(win, background=T["bg"])
        body.pack(side="top", fill="both", expand=True, padx=px(s, 24))
        page = self._page = KitPage(
            body,
            columns=ColumnSpec(main=1120, side=0, gap=0, main_min=920, side_min=0),
            fade=False,
        )
        page.pack(fill="both", expand=True)

        # ============================================================== Card 1: Sound Browser
        c_browser = page.add_card("Sound Browser")
        self._hero_var = tk.StringVar(win, value="All heroes")
        self._query_var = tk.StringVar(win, value="")
        self._count_var = tk.StringVar(win, value="Indexing stock sounds…")
        self._convo_gap_var = tk.StringVar(win, value="0.25")
        self._script_title_var = tk.StringVar(win, value="Select a conversation")
        self._script_turns_var = tk.StringVar(win, value="")

        # Toolbar row (30 px): segmented category switch + Hero dropdown + Search field
        trow = c_browser.row()
        self._cat_switch = KaraSegmentSwitch(
            trow.host, BROWSER_CATEGORIES, self._active_category, on_change=self._set_category,
        )
        switch_w = sum(w for _, w in BROWSER_CATEGORIES) + 4 * (len(BROWSER_CATEGORIES) - 1)
        trow.widget(self._cat_switch, width=switch_w)
        trow.gap(12)
        self._hero_combo = trow.widget(
            ttk.Combobox(trow.host, textvariable=self._hero_var, values=("All heroes",),
                         state="readonly", style="Kit.TCombobox"),
            width=176,
        )
        self._hero_combo.bind("<<ComboboxSelected>>", lambda _e: self._refresh_results())
        trow.push()
        self._search_field = KaraSearchField(trow.host, self._query_var, placeholder="Search lines", width=260)
        trow.widget(self._search_field, width=260)
        self._query_var.trace_add("write", lambda *_a: self._refresh_results())

        # Two borderless panes inside one container directly on panel (#0f1012)
        split_host = tk.Frame(c_browser.host, background=T["panel"])
        split_host.columnconfigure(0, minsize=px(s, 400), weight=0)
        split_host.columnconfigure(1, minsize=px(s, 24), weight=0)
        split_host.columnconfigure(2, weight=1)
        split_host.rowconfigure(0, weight=1)

        # Left pane: virtualized SoundListCanvas + bottom count
        left_pane = tk.Frame(split_host, background=T["panel"])
        left_pane.grid(row=0, column=0, sticky="nsew")
        self._list_canvas = SoundListCanvas(
            left_pane,
            on_select=self._on_list_selected,
            on_play=self._on_list_play,
            on_add=self._on_list_add,
            on_drag_start=self._start_item_drag,
        )
        self._list_canvas.pack(fill="both", expand=True)
        tk.Label(left_pane, textvariable=self._count_var, background=T["panel"], foreground=T["dim"],
                 font=fonts.font(win, "small"), anchor="w").pack(fill="x", pady=(px(s, 6), 0))

        # Subtle 1 px vertical divider centred in the 24 px gap
        div_col = tk.Frame(split_host, background=T["panel"], width=px(s, 24))
        div_col.grid(row=0, column=1, sticky="ns")
        tk.Frame(div_col, background=T["card_edge"], width=1).place(relx=0.5, rely=0.0, relheight=1.0)

        # Right pane: header + voice-note script canvas (or single-sound detail)
        right_pane = tk.Frame(split_host, background=T["panel"])
        right_pane.grid(row=0, column=2, sticky="nsew")

        shdr = tk.Frame(right_pane, background=T["panel"], height=px(s, 30))
        shdr.pack(fill="x", pady=(0, px(s, 10)))
        shdr.pack_propagate(False)
        tk.Label(shdr, textvariable=self._script_title_var, background=T["panel"], foreground=T["text"],
                 font=(ui_theme.FONT_VALUE, ui_theme.FONT_SIZES["body"])).pack(side="left")
        tk.Label(shdr, textvariable=self._script_turns_var, background=T["panel"], foreground=T["dim"],
                 font=fonts.font(win, "small")).pack(side="left", padx=(px(s, 8), 0))

        self._add_chain_btn = KitButton(shdr, text="Add to Voice lane", kind="primary",
                                        command=self._drop_active_selection, surface=T["panel"])
        self._add_chain_btn.pack(side="right")
        self._play_all_btn = KitButton(shdr, text="Play all", kind="quiet",
                                       command=self._toggle_play_active, surface=T["panel"])
        self._play_all_btn.pack(side="right", padx=(0, px(s, 12)))

        self._gap_frame = tk.Frame(shdr, background=T["panel"])
        self._gap_frame.pack(side="right", padx=(0, px(s, 10)))
        tk.Label(self._gap_frame, text="Gap", background=T["panel"], foreground=T["dim"],
                 font=fonts.font(win, "small")).pack(side="left", padx=(0, px(s, 6)))
        ttk.Entry(self._gap_frame, textvariable=self._convo_gap_var, style="Kit.TEntry",
                  width=5).pack(side="left")

        # Conversation bubble canvas
        self._script_canvas = ConversationScriptCanvas(
            right_pane,
            on_play_turn=self._audition_turn_idx,
            on_add_turn=self._drop_turn_idx,
            on_drag_turn=self._start_item_drag,
        )
        self._script_canvas.pack(fill="both", expand=True)

        # Single-sound preview pane (swapped in when a standalone line/ability/weapon is selected)
        self._single_frame = tk.Frame(right_pane, background=T["panel"])
        self._single_badge_var = tk.StringVar(win, value="")
        tk.Label(self._single_frame, textvariable=self._single_badge_var, background=T["panel"],
                 foreground=T["muted"], font=fonts.font(win, "small"), anchor="w").pack(fill="x", pady=(px(s, 6), px(s, 10)))
        self._waveform = AudioWaveformPreview(self._single_frame)
        self._waveform.configure(height=px(s, 56))
        self._waveform.pack(fill="x")
        self._single_link_canvas = tk.Canvas(self._single_frame, background=T["panel"],
                                             highlightthickness=0, borderwidth=0, height=px(s, 26))
        self._single_link_canvas.pack(fill="x", pady=(px(s, 12), 0))
        self._parent_chain_link: CanvasLink | None = None

        c_browser.block(split_host, top=14, height=264)

        # ============================================================== Card 2: Stage Audio (Full Width)
        c_audio = page.add_card("Stage Audio")

        self._auto_duck_var = tk.BooleanVar(win, value=False)
        self._duck_depth_var = tk.StringVar(win, value=DUCK_CHOICES[1][0])
        self._export_stems_var = tk.BooleanVar(win, value=False)
        self._include_export_var = tk.BooleanVar(win, value=True)

        # Compact mix controls placed right on the Stage Audio card title line (zero third card!)
        hdr_controls = tk.Frame(c_audio.host, background=T["panel"])
        ttk.Checkbutton(hdr_controls, text="Duck music", variable=self._auto_duck_var,
                        command=self._commit_mix_flags, style="Kit.TCheckbutton").pack(side="left")
        self._duck_combo = ttk.Combobox(hdr_controls, textvariable=self._duck_depth_var,
                                        values=tuple(lbl for lbl, _ in DUCK_CHOICES),
                                        state="readonly", style="Kit.TCombobox", width=7)
        self._duck_combo.pack(side="left", padx=(px(s, 6), px(s, 16)))
        self._duck_combo.bind("<<ComboboxSelected>>", lambda _e: self._commit_mix_flags())
        ttk.Checkbutton(hdr_controls, text="Export stems", variable=self._export_stems_var,
                        command=self._commit_mix_flags, style="Kit.TCheckbutton").pack(side="left", padx=(0, px(s, 16)))
        ttk.Checkbutton(hdr_controls, text="Include in export", variable=self._include_export_var,
                        command=self._commit_mix_flags, style="Kit.TCheckbutton").pack(side="left")
        self._audio_hdr_controls = hdr_controls
        c_audio.host.bind("<Configure>", self._place_audio_header_controls, add="+")

        self._track_canvas = MultiBusTrackCanvas(
            c_audio.host,
            on_select=self._on_clip_selected,
            on_commit_move=self._on_clip_direct_edit,
            on_toggle_bus_mute=self._on_toggle_bus_mute,
            on_scrub=self._on_playhead_scrub,
            on_audition_clip=self._audition_clip_id,
            on_delete_clip=self._remove_clip_id,
        )
        c_audio.block(self._track_canvas, top=6, height=MultiBusTrackCanvas.HEIGHT)

        # Inline 30 px Inspector Strip (live-commit, zero Apply button!)
        self._clip_label_var = tk.StringVar(win, value="Select a clip to adjust timing or gain, or drag directly on lanes.")
        self._clip_start_var = tk.StringVar(win, value="0.00")
        self._clip_gain_var = tk.DoubleVar(win, value=0.0)
        self._clip_gain_text = tk.StringVar(win, value="+0.0 dB")
        self._clip_muted_var = tk.BooleanVar(win, value=False)

        irow = c_audio.row(top=10)
        self._insp_dot = tk.Canvas(irow.host, background=T["panel"], highlightthickness=0,
                                   width=px(s, 10), height=px(s, 18))
        irow.widget(self._insp_dot, width=10)
        irow.gap(6)
        irow.label(textvariable=self._clip_label_var, width=250)
        irow.gap(16)
        irow.label("Start", tone="dim", width=34)
        irow.gap(6)
        self._insp_start_entry = irow.widget(
            ttk.Entry(irow.host, textvariable=self._clip_start_var, style="Kit.TEntry"),
            width=64,
        )
        self._insp_start_entry.bind("<Return>", lambda _e: self._commit_inspector_start())
        self._insp_start_entry.bind("<FocusOut>", lambda _e: self._commit_inspector_start())
        irow.gap(16)
        irow.label("Gain", tone="dim", width=30)
        irow.gap(6)
        self._insp_gain_slider = KitSlider(
            irow.host, variable=self._clip_gain_var, from_=-36.0, to=12.0,
            command=self._on_gain_slide,
        )
        self._insp_gain_slider.bind("<ButtonRelease-1>", lambda _e: self._commit_inspector_gain(), add="+")
        irow.widget(self._insp_gain_slider, width=160)
        irow.gap(8)
        irow.label(textvariable=self._clip_gain_text, width=54)
        irow.gap(12)
        irow.widget(ttk.Checkbutton(irow.host, text="Mute", variable=self._clip_muted_var,
                                    command=self._commit_inspector_mute, style="Kit.TCheckbutton"))
        irow.push()
        self._insp_remove_btn = irow.button("Remove", self._remove_selected_clip, kind="quiet")

        # Global drag-to-lane release hook
        win.bind("<B1-Motion>", self._on_global_drag_motion, add="+")
        win.bind("<ButtonRelease-1>", self._on_global_drag_release, add="+")

    def _redraw_backdrop(self, event) -> None:
        if event.width < 10 or event.height < 10:
            return
        img = art.column_gradient(self.window, event.width, event.height,
                                  T["stage_top"], T["bg"], event.height)
        self._grad_ref = img
        self._backdrop.delete("all")
        self._backdrop.create_image(0, 0, anchor="nw", image=img)

    def _place_audio_header_controls(self, event) -> None:
        if event.width < 300:
            return
        s = self._s
        req_w = self._audio_hdr_controls.winfo_reqwidth()
        req_h = self._audio_hdr_controls.winfo_reqheight()
        x = max(px(s, 140), event.width - px(s, 20) - req_w)
        y = px(s, 15)
        self._audio_hdr_controls.place(x=x, y=y, width=req_w, height=req_h)

    # ------------------------------------------------------------------ catalog & browser

    def _set_category(self, category: str) -> None:
        if category == self._active_category:
            return
        self._active_category = category
        self._cat_switch.set_active(category)
        self._refresh_results()

    def _load_catalog_async(self) -> None:
        vpk = self._resolve_vpk()
        if vpk is None:
            self._pill.set("error", "VPK missing")
            self._count_var.set("Set your Deadlock folder in Settings to browse stock sounds.")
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
        self._pill.set("live", f"{len(catalog.rows):,} sounds")
        self._hero_label_to_key = {"All heroes": ""}
        labels = ["All heroes"]
        for key, display in catalog.heroes:
            lbl = display if display not in self._hero_label_to_key else f"{display} ({key})"
            self._hero_label_to_key[lbl] = key
            labels.append(lbl)
        self._hero_combo.configure(values=tuple(labels))
        self._refresh_results()

    def _refresh_results(self) -> None:
        if self._catalog is None:
            return
        cat = self._active_category
        hero_lbl = self._hero_var.get()
        hkey = self._hero_label_to_key.get(hero_lbl, "")
        query = self._query_var.get().strip()

        if cat == "Conversations":
            chains = vs.search_conversations(self._catalog, query, hero_key=hkey, limit=300)
            self._visible_chains = chains
            self._visible_rows = []
            self._count_var.set(f"{len(chains):,} of {len(self._catalog.conversations):,}")
            self._list_canvas.set_items("Conversations", chains, show_hero_col=(not hkey))
        else:
            rows = vs.search(self._catalog, query, category=cat, hero_key=hkey, limit=400)
            self._visible_rows = rows
            self._visible_chains = []
            self._count_var.set(f"{len(rows):,} of {len(self._catalog.rows):,}")
            self._list_canvas.set_items(cat, rows, show_hero_col=(not hkey))

    def _show_script_view(self, show_convo: bool) -> None:
        if show_convo:
            self._single_frame.pack_forget()
            self._gap_frame.pack(side="right", padx=(0, px(self._s, 10)))
            self._script_canvas.pack(fill="both", expand=True)
            self._play_all_btn.configure(text="Play all")
            self._add_chain_btn.configure(text="Add to Voice lane")
        else:
            self._script_canvas.pack_forget()
            self._gap_frame.pack_forget()
            self._single_frame.pack(fill="both", expand=True)
            self._play_all_btn.configure(text="Play")
            bus_lbl = "Voice" if (self._selected_row and self._selected_row.default_bus == "voice") else "SFX"
            self._add_chain_btn.configure(text=f"Add to {bus_lbl} lane")

    def _on_list_selected(self, idx: int) -> None:
        if self._active_category == "Conversations":
            if not (0 <= idx < len(self._visible_chains)):
                return
            chain = self._visible_chains[idx]
            self._selected_chain = chain
            self._selected_row = chain.turns[0] if chain.turns else None
            self._script_title_var.set(chain.title)
            self._script_turns_var.set(f"{len(chain.turns)} turns")
            self._show_script_view(True)
            self._script_canvas.set_chain(chain)
        else:
            if not (0 <= idx < len(self._visible_rows)):
                return
            row = self._visible_rows[idx]
            self._selected_row = row
            self._selected_chain = (
                self._catalog.conversation_by_id(row.convo_id)
                if (self._catalog and row.convo_id) else None
            )
            self._script_title_var.set(row.name)
            self._script_turns_var.set(row.hero_name)
            self._show_script_view(False)
            self._single_badge_var.set(f"{row.hero_name} · {row.category}")
            self._waveform.set_peaks(_synthetic_speech_peaks(row.path, 96))
            self._single_link_canvas.delete("all")
            self._parent_chain_link = None
            if self._selected_chain is not None:
                chain_ref = self._selected_chain
                self._parent_chain_link = CanvasLink(
                    self._single_link_canvas,
                    f"Part of {chain_ref.title}",
                    command=lambda c=chain_ref: self._jump_to_chain(c),
                )
                self._parent_chain_link.place(0, px(self._s, 2))

    def _jump_to_chain(self, chain: vs.ConversationChain) -> None:
        self._hero_var.set("All heroes")
        self._query_var.set("")
        self._set_category("Conversations")
        for idx, c in enumerate(self._visible_chains):
            if c.chain_id == chain.chain_id:
                self._list_canvas.select_index(idx, notify=True)
                break

    def _on_list_play(self, idx: int) -> None:
        self._on_list_selected(idx)
        self._toggle_play_active()

    def _on_list_add(self, idx: int) -> None:
        self._on_list_selected(idx)
        self._drop_active_selection()

    # ------------------------------------------------------------------ audition & drops

    def _stop_audition(self) -> None:
        self._chain_play_stop.set()
        self._player.stop()
        self._script_canvas.set_playing(-1, 0.0)

    def _toggle_play_active(self) -> None:
        if self._player.playing:
            self._stop_audition()
            self._message_var.set("Playback stopped.")
            return
        if self._active_category == "Conversations" and self._selected_chain is not None:
            self._audition_chain(self._selected_chain)
        elif self._selected_row is not None:
            self._audition_row(self._selected_row)

    def _audition_turn_idx(self, idx: int) -> None:
        if self._selected_chain and 0 <= idx < len(self._selected_chain.turns):
            self._audition_row(self._selected_chain.turns[idx], turn_idx=idx)

    def _audition_row(self, row: vs.SoundRow, *, turn_idx: int = -1) -> None:
        vpk = self._resolve_vpk()
        if vpk is None:
            return
        self._stop_audition()
        self._message_var.set(f"Decoding {row.hero_name}: {row.name}…")
        ffmpeg = self._resolve_ffmpeg()

        def worker() -> None:
            try:
                pcm, rate, ch, dur = vs.decode_sound_pcm(vpk, row.path, ffmpeg=ffmpeg)
                peaks, _rms = aa.compute_waveform_profile(pcm, channels=ch, num_bins=48, is_int16=True)
            except Exception as exc:  # noqa: BLE001
                self._post_ui(lambda e=str(exc): self._message_var.set(f"Could not audition: {e}"))
                return

            def start_play() -> None:
                if self._closed:
                    return
                self._script_canvas.set_turn_peaks(row.path, peaks, dur)
                if turn_idx >= 0:
                    self._script_canvas.set_playing(turn_idx, 0.45)
                else:
                    self._waveform.set_peaks(peaks)
                self._message_var.set(f"Playing {row.hero_name}: {row.name} ({dur:.1f} s)")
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
                    peaks, _rms = aa.compute_waveform_profile(pcm, channels=ch, num_bins=48, is_int16=True)
                except Exception:  # noqa: BLE001
                    continue
                if stop_ev.is_set() or self._closed:
                    break

                def play_turn(i=idx, r=turn, p=pcm, rt=rate, c=ch, d=dur, pk=peaks) -> None:
                    if self._closed or stop_ev.is_set():
                        return
                    self._script_canvas.set_turn_peaks(r.path, pk, d)
                    self._script_canvas.set_playing(i, 0.5)
                    self._message_var.set(f"{r.hero_name} ({r.convo_turn:02d}/{len(chain.turns):02d}) · {d:.1f} s")
                    self._player.load_pcm(p, rt, channels=c, path=r.path)
                    self._player.play(0.0)

                self._post_ui(play_turn)
                stop_ev.wait(max(0.2, dur) + gap_s)
            self._post_ui(lambda: self._script_canvas.set_playing(-1, 0.0))

        threading.Thread(target=worker, daemon=True).start()

    def _playhead_s(self) -> float:
        return max(0.0, float(self._track_canvas._playhead_s or 0.0))

    def _drop_active_selection(self, *, at_time: float | None = None, force_bus: str | None = None) -> None:
        if self._active_category == "Conversations" and self._selected_chain is not None:
            self._drop_chain(self._selected_chain, at_time=at_time)
        elif self._selected_row is not None:
            self._drop_row(self._selected_row, at_time=at_time, force_bus=force_bus)

    def _drop_turn_idx(self, idx: int) -> None:
        if self._selected_chain and 0 <= idx < len(self._selected_chain.turns):
            self._drop_row(self._selected_chain.turns[idx], force_bus="voice")

    def _drop_row(self, row: vs.SoundRow, *, at_time: float | None = None, force_bus: str | None = None) -> None:
        vpk = self._resolve_vpk()
        if vpk is None:
            return
        start_s = self._playhead_s() if at_time is None else max(0.0, float(at_time))
        ffmpeg = self._resolve_ffmpeg()
        self._message_var.set(f"Adding {row.hero_name}: {row.name}…")

        def worker() -> None:
            try:
                wav, dur = vs.extract_sound_wav(vpk, row.path, ffmpeg=ffmpeg, cache_dir=self._cache_dir)
            except Exception as exc:  # noqa: BLE001
                self._post_ui(lambda e=str(exc): self._message_var.set(f"Could not add line: {e}"))
                return

            def finish() -> None:
                if self._closed:
                    return
                cur = getattr(getattr(self.app, "project", None), "anim_audio", None)
                bus = force_bus if force_bus in aa.AUDIO_BUSES else row.default_bus
                updated = vs.drop_sound_to_track(cur, row, wav, start_s=start_s, duration_s=dur, bus=bus)
                self._commit_track(updated, f"Added {row.hero_name} at {start_s:.2f} s ({bus.capitalize()}).")

            self._post_ui(finish)

        threading.Thread(target=worker, daemon=True).start()

    def _drop_chain(self, chain: vs.ConversationChain, *, at_time: float | None = None) -> None:
        vpk = self._resolve_vpk()
        if vpk is None or not chain.turns:
            return
        start_s = self._playhead_s() if at_time is None else max(0.0, float(at_time))
        try:
            gap_s = max(0.0, min(5.0, float(self._convo_gap_var.get() or 0.25)))
        except ValueError:
            gap_s = 0.25
        ffmpeg = self._resolve_ffmpeg()
        self._message_var.set(f"Adding {chain.title} ({len(chain.turns)} turns)…")

        def worker() -> None:
            extracted: list[tuple[vs.SoundRow, Path, float]] = []
            try:
                for turn in chain.turns:
                    wav, dur = vs.extract_sound_wav(vpk, turn.path, ffmpeg=ffmpeg, cache_dir=self._cache_dir)
                    extracted.append((turn, wav, dur))
            except Exception as exc:  # noqa: BLE001
                self._post_ui(lambda e=str(exc): self._message_var.set(f"Could not add conversation: {e}"))
                return

            def finish() -> None:
                if self._closed:
                    return
                cur = getattr(getattr(self.app, "project", None), "anim_audio", None)
                updated = vs.drop_conversation_to_track(cur, chain, extracted, start_s=start_s, turn_gap_s=gap_s)
                self._commit_track(updated, f"Added {chain.title} ({len(extracted)} turns) at {start_s:.2f} s.")

            self._post_ui(finish)

        threading.Thread(target=worker, daemon=True).start()

    # ------------------------------------------------------------------ drag-to-lane

    def _start_item_drag(self, payload, event) -> None:
        self._drag_payload = payload
        self._on_global_drag_motion(event)

    def _on_global_drag_motion(self, event) -> None:
        if self._drag_payload is None:
            return
        lane, t = self._track_canvas.lane_and_time_at_root(event.x_root, event.y_root)
        if lane in ("voice", "sfx"):
            dur = 4.0 if isinstance(self._drag_payload, vs.ConversationChain) else 1.8
            self._track_canvas.set_ghost_drop(lane, t, dur)
        else:
            self._track_canvas.set_ghost_drop(None)

    def _on_global_drag_release(self, event) -> None:
        if self._drag_payload is None:
            return
        payload = self._drag_payload
        self._drag_payload = None
        lane, t = self._track_canvas.lane_and_time_at_root(event.x_root, event.y_root)
        self._track_canvas.set_ghost_drop(None)
        if lane in ("voice", "sfx"):
            if isinstance(payload, vs.ConversationChain):
                self._drop_chain(payload, at_time=t)
            elif isinstance(payload, vs.SoundRow):
                self._drop_row(payload, at_time=t, force_bus=lane)

    # ------------------------------------------------------------------ Stage Audio state & direct edits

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
        self._message_var.set(note)
        self._refresh_track_panel()

    def _refresh_track_panel(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        playhead = float(getattr(self.app, "_anim_playhead", 0.0) or 0.0)
        self._track_canvas.set_state(track, playhead_s=playhead, selected_id=self._selected_clip_id)
        if track:
            self._include_export_var.set(bool(track.get("include_in_export", False)))
            self._export_stems_var.set(bool(track.get("export_stems", False)))
            self._auto_duck_var.set(bool(track.get("auto_duck", False)))
            db = float(track.get("duck_amount_db", aa.DUCK_DEFAULT_DB))
            nearest = min(DUCK_CHOICES, key=lambda pair: abs(pair[1] - db))
            self._duck_depth_var.set(nearest[0])
            self._duck_combo.configure(state="readonly" if self._auto_duck_var.get() else "disabled")
        self._sync_inspector(track)

    def _sync_inspector(self, track: dict | None) -> None:
        self._insp_dot.delete("all")
        clip = (next((c for c in aa.all_clips(track, include_muted=True) if c["id"] == self._selected_clip_id), None)
                if (track and self._selected_clip_id is not None) else None)
        if clip is None:
            self._clip_label_var.set("Select a clip to edit, or drag directly on lanes.")
            self._clip_start_var.set("0.00")
            self._clip_gain_var.set(0.0)
            self._clip_gain_text.set("+0.0 dB")
            self._clip_muted_var.set(False)
            return
        bus_col = {"music": BUS_MUSIC, "voice": BUS_VOICE, "sfx": BUS_SFX}.get(clip["bus"], BUS_VOICE)
        s = self._s
        self._insp_dot.create_image(px(s, 5), px(s, 9), anchor="center",
                                    image=art.dot_rgba(self.window, px(s, 6), bus_col))
        self._clip_label_var.set(str(clip.get("name") or "Clip"))
        self._clip_start_var.set(f"{float(clip['start_s']):.2f}")
        g = float(clip["gain_db"])
        self._clip_gain_var.set(g)
        self._clip_gain_text.set(f"{g:+.1f} dB")
        self._clip_muted_var.set(bool(clip["muted"]))

    def _on_clip_selected(self, clip_id: int | None) -> None:
        self._selected_clip_id = clip_id
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        self._sync_inspector(track)

    def _on_playhead_scrub(self, time_s: float) -> None:
        if hasattr(self.app, "_anim_playhead"):
            self.app._anim_playhead = float(time_s)

    def _on_clip_direct_edit(self, clip_id: int, start_s: float, bus: str, muted: bool | None) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track:
            return
        if clip_id == 0:
            updated = aa.set_offset_s(track, start_s)
            if muted is not None and bool(updated["muted"]) != muted:
                updated = aa.toggle_mute(updated)
        else:
            changes = {"start_s": start_s, "bus": bus}
            if muted is not None:
                changes["muted"] = muted
            updated = aa.update_clip(track, clip_id, **changes)
        self._commit_track(updated, f"Moved clip to {start_s:.2f} s ({bus.capitalize()}).")

    def _on_toggle_bus_mute(self, bus: str) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track:
            return
        clips = [c for c in aa.all_clips(track, include_muted=True) if c["bus"] == bus]
        if not clips:
            return
        target_mute = not all(c.get("muted") for c in clips)
        updated = dict(track)
        if updated.get("path") and updated.get("bus", aa.DEFAULT_BUS) == bus:
            updated["muted"] = target_mute
        if updated.get("clips"):
            updated["clips"] = [
                ({**c, "muted": target_mute} if c["bus"] == bus else dict(c))
                for c in updated["clips"]
            ]
        self._commit_track(updated, f"{'Muted' if target_mute else 'Unmuted'} {bus.capitalize()} bus.")

    def _on_gain_slide(self, value) -> None:
        try:
            self._clip_gain_text.set(f"{float(value):+.1f} dB")
        except (TypeError, ValueError):
            pass

    def _commit_inspector_start(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track or self._selected_clip_id is None:
            return
        try:
            val = float(self._clip_start_var.get())
        except ValueError:
            return
        if self._selected_clip_id == 0:
            updated = aa.set_offset_s(track, val)
        else:
            updated = aa.update_clip(track, self._selected_clip_id, start_s=val)
        self._commit_track(updated, f"Set clip start to {val:.2f} s.")

    def _commit_inspector_gain(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track or self._selected_clip_id is None:
            return
        val = round(float(self._clip_gain_var.get()), 1)
        if self._selected_clip_id == 0:
            updated = aa.set_gain_db(track, val)
        else:
            updated = aa.update_clip(track, self._selected_clip_id, gain_db=val)
        self._commit_track(updated, f"Set clip gain to {val:+.1f} dB.")

    def _commit_inspector_mute(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track or self._selected_clip_id is None:
            return
        muted = bool(self._clip_muted_var.get())
        if self._selected_clip_id == 0:
            updated = aa.toggle_mute(track) if bool(track["muted"]) != muted else track
        else:
            updated = aa.update_clip(track, self._selected_clip_id, muted=muted)
        self._commit_track(updated, "Muted clip." if muted else "Unmuted clip.")

    def _audition_clip_id(self, clip_id: int) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track:
            return
        clip = next((c for c in aa.all_clips(track, include_muted=True) if c["id"] == clip_id), None)
        if clip and clip.get("path") and Path(clip["path"]).is_file():
            self._stop_audition()
            try:
                self._player.load(clip["path"], ffmpeg=self._resolve_ffmpeg())
                self._player.play(0.0, gain_db=float(clip["gain_db"]))
                self._message_var.set(f"Playing {clip['name']}…")
            except Exception as exc:  # noqa: BLE001
                self._message_var.set(f"Could not play clip: {exc}")

    def _remove_clip_id(self, clip_id: int) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        if not track:
            return
        updated = aa.clear_audio(track, keep_markers=True) if clip_id == 0 else aa.remove_clip(track, clip_id)
        if self._selected_clip_id == clip_id:
            self._selected_clip_id = None
        self._commit_track(updated, "Removed clip.")

    def _remove_selected_clip(self) -> None:
        if self._selected_clip_id is not None:
            self._remove_clip_id(self._selected_clip_id)

    def _commit_mix_flags(self) -> None:
        track = aa.validate(getattr(getattr(self.app, "project", None), "anim_audio", None))
        self._duck_combo.configure(state="readonly" if self._auto_duck_var.get() else "disabled")
        if not track:
            return
        updated = dict(track)
        updated["include_in_export"] = bool(self._include_export_var.get())
        updated = aa.toggle_export_stems(updated, bool(self._export_stems_var.get()))
        updated = aa.toggle_auto_duck(updated, bool(self._auto_duck_var.get()))
        chosen = self._duck_depth_var.get()
        depth = next((db for lbl, db in DUCK_CHOICES if lbl == chosen), aa.DUCK_DEFAULT_DB)
        updated = aa.set_duck_amount_db(updated, depth)
        self._commit_track(updated, "Updated Stage Audio mix settings.")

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
    """Open or focus the Kara-styled Voice & Sound Studio window."""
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
    "BROWSER_CATEGORIES", "BUS_MUSIC", "BUS_SFX", "BUS_VOICE", "ConversationScriptCanvas",
    "DUCK_CHOICES", "KaraSearchField", "MultiBusTrackCanvas", "SoundBrowserWindow",
    "SoundListCanvas", "open_sound_browser_window",
]
