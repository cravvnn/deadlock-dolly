"""Kara-styled HSV colour swatch and floating picker popup for the desktop Scene page.

Matches the in-game Kara colour swatch & HSV picker (``dolly_rail_drawers.cpp``)
1:1 using the desktop ``ui_theme.TOKENS`` palette:

- ``KaraColorSwatch``: rounded ``field`` pill with a 16x16 rounded colour chip,
  uppercase ``#RRGGBB`` hex readout, and optional quick-preset colour dots.
- ``KaraColorPopup``: borderless floating dark popup with a smooth 2D
  Saturation/Value square, vertical Hue spectrum bar, editable hex field, and
  quick-preset buttons.
"""
from __future__ import annotations

import colorsys
import math
import tkinter as tk
from tkinter import ttk
from typing import Callable

from .. import ui_theme
from . import art, chrome, fonts
from .scale import px, ui_scale

__all__ = [
    "LIGHT_COLOR_PRESETS",
    "KaraColorPopup",
    "KaraColorSwatch",
    "clamp01",
    "parse_hex_rgb",
    "rgb_to_hex",
]

LIGHT_COLOR_PRESETS: tuple[tuple[str, tuple[float, float, float]], ...] = (
    ("2700K", (1.00, 0.72, 0.45)),
    ("4000K", (1.00, 0.87, 0.72)),
    ("5600K", (1.00, 0.98, 0.96)),
    ("8000K", (0.76, 0.86, 1.00)),
)


def clamp01(value: float) -> float:
    if not math.isfinite(value):
        return 1.0
    return 0.0 if value < 0.0 else (1.0 if value > 1.0 else float(value))


def rgb_to_hex(rgb: tuple[float, float, float]) -> str:
    r = int(round(clamp01(rgb[0]) * 255.0))
    g = int(round(clamp01(rgb[1]) * 255.0))
    b = int(round(clamp01(rgb[2]) * 255.0))
    return f"#{r:02X}{g:02X}{b:02X}"


def parse_hex_rgb(text: str) -> tuple[float, float, float] | None:
    raw = str(text or "").strip().lstrip("#")
    if len(raw) == 3:
        raw = "".join(ch * 2 for ch in raw)
    if len(raw) != 6:
        return None
    try:
        r = int(raw[0:2], 16) / 255.0
        g = int(raw[2:4], 16) / 255.0
        b = int(raw[4:6], 16) / 255.0
    except ValueError:
        return None
    return (r, g, b)


def _rounded(canvas: tk.Canvas, x0: float, y0: float, x1: float, y1: float,
             radius: float, **kwargs) -> int:
    r = min(radius, max(0.0, (x1 - x0) / 2.0), max(0.0, (y1 - y0) / 2.0))
    return canvas.create_polygon(
        x0 + r, y0, x1 - r, y0, x1, y0, x1, y0 + r, x1, y1 - r, x1, y1,
        x1 - r, y1, x0 + r, y1, x0, y1, x0, y1 - r, x0, y0 + r, x0, y0,
        smooth=True, splinesteps=12, **kwargs,
    )


def _read_channel_var(var: tk.Variable, default: float = 1.0) -> float:
    try:
        val = float(var.get())
    except (tk.TclError, ValueError, TypeError):
        return default
    if not math.isfinite(val):
        return default
    if 1.0 < val <= 255.0:
        return val / 255.0
    return clamp01(val)


def _sv_image(root: tk.Misc, size: int, hue: float) -> tk.PhotoImage:
    # Build a crisp RGBA Saturation-Value gradient at the requested Hue.
    hr, hg, hb = colorsys.hsv_to_rgb(hue % 1.0, 1.0, 1.0)
    rows = bytearray(size * size * 4)
    denom = max(1, size - 1)
    idx = 0
    for y in range(size):
        v = 1.0 - (y / denom)
        for x in range(size):
            s = x / denom
            r = int(round(v * ((1.0 - s) + s * hr) * 255.0))
            g = int(round(v * ((1.0 - s) + s * hg) * 255.0))
            b = int(round(v * ((1.0 - s) + s * hb) * 255.0))
            rows[idx] = r
            rows[idx + 1] = g
            rows[idx + 2] = b
            rows[idx + 3] = 255
            idx += 4
    return art.photo_rgba(root, size, size, bytes(rows))


def _hue_bar_image(root: tk.Misc, width: int, height: int) -> tk.PhotoImage:
    rows = bytearray(width * height * 4)
    denom = max(1, height - 1)
    idx = 0
    for y in range(height):
        h = y / denom
        rf, gf, bf = colorsys.hsv_to_rgb(h, 1.0, 1.0)
        r = int(round(rf * 255.0))
        g = int(round(gf * 255.0))
        b = int(round(bf * 255.0))
        for _ in range(width):
            rows[idx] = r
            rows[idx + 1] = g
            rows[idx + 2] = b
            rows[idx + 3] = 255
            idx += 4
    return art.photo_rgba(root, width, height, bytes(rows))


class KaraColorPopup:
    """Floating Kara-styled HSV colour picker anchored to a :class:`KaraColorSwatch`."""

    def __init__(self, swatch: KaraColorSwatch):
        self.swatch = swatch
        self.root = swatch._root()
        prev = getattr(self.root, "_dolly_color_popup", None)
        if prev is not None and prev is not self:
            prev.close()
        self.root._dolly_color_popup = self

        self.scale = ui_scale(swatch)
        self.dp = lambda n: px(self.scale, n)
        self.previous_grab = swatch.grab_current()
        self._dragging_sv = False
        self._dragging_hue = False
        self._dirty = False

        r, g, b = swatch.get_rgb()
        h, s, v = colorsys.rgb_to_hsv(r, g, b)
        self._h = h
        self._s = s
        self._v = v

        pad = self.dp(12)
        self._sv_size = self.dp(176)
        self._hue_w = self.dp(20)
        gap = self.dp(10)
        hex_h = self.dp(28)
        preset_h = self.dp(26) if swatch.presets else 0
        preset_gap = self.dp(8) if swatch.presets else 0

        self.width = pad * 2 + self._sv_size + gap + self._hue_w
        self.height = pad * 2 + self._sv_size + self.dp(10) + hex_h + preset_gap + preset_h

        t = ui_theme.TOKENS
        self.top = tk.Toplevel(swatch)
        self.top.withdraw()
        self.top.overrideredirect(True)
        self.top.transient(swatch.winfo_toplevel())
        self.top.configure(bg=t["edge"])
        self.top.bind("<Destroy>", self._destroyed, add="+")
        self.top.protocol("WM_DELETE_WINDOW", self.close)

        self.outer = tk.Canvas(
            self.top, bg=t["edge"], bd=0, highlightthickness=0,
            width=self.width, height=self.height,
        )
        self.outer.pack(fill="both", expand=True)
        _rounded(
            self.outer, 0, 0, self.width, self.height, self.dp(6),
            fill=t["panel"], outline=t["edge"], width=max(1, self.dp(1)),
        )

        # Saturation-Value square
        self.sv_canvas = tk.Canvas(
            self.top, width=self._sv_size, height=self._sv_size,
            bg=t["field"], bd=0, highlightthickness=1,
            highlightbackground=t["edge"], cursor="crosshair",
        )
        self.sv_canvas.place(x=pad, y=pad, width=self._sv_size, height=self._sv_size)
        self._sv_img = None
        self._sv_img_item = None
        self._sv_reticle_outer = None
        self._sv_reticle_inner = None
        self.sv_canvas.bind("<ButtonPress-1>", self._sv_down)
        self.sv_canvas.bind("<B1-Motion>", self._sv_move)
        self.sv_canvas.bind("<ButtonRelease-1>", self._sv_up)

        # Vertical Hue bar
        hue_x = pad + self._sv_size + gap
        self.hue_canvas = tk.Canvas(
            self.top, width=self._hue_w, height=self._sv_size,
            bg=t["field"], bd=0, highlightthickness=1,
            highlightbackground=t["edge"], cursor="sb_v_double_arrow",
        )
        self.hue_canvas.place(x=hue_x, y=pad, width=self._hue_w, height=self._sv_size)
        self._hue_img = _hue_bar_image(self.top, self._hue_w, self._sv_size)
        self.hue_canvas.create_image(0, 0, anchor="nw", image=self._hue_img)
        self._hue_bar_item = None
        self.hue_canvas.bind("<ButtonPress-1>", self._hue_down)
        self.hue_canvas.bind("<B1-Motion>", self._hue_move)
        self.hue_canvas.bind("<ButtonRelease-1>", self._hue_up)

        # Preview chip + editable #RRGGBB hex input
        row_y = pad + self._sv_size + self.dp(10)
        chip_w = self.dp(28)
        self.preview_canvas = tk.Canvas(
            self.top, width=chip_w, height=hex_h,
            bg=t["panel"], bd=0, highlightthickness=0,
        )
        self.preview_canvas.place(x=pad, y=row_y, width=chip_w, height=hex_h)
        self._preview_rect = _rounded(
            self.preview_canvas, 1, 1, chip_w - 1, hex_h - 1, self.dp(4),
            fill=rgb_to_hex((r, g, b)), outline=t["edge"], width=1,
        )

        self._hex_var = tk.StringVar(value=rgb_to_hex((r, g, b)))
        hex_x = pad + chip_w + self.dp(8)
        hex_w = self.width - pad - hex_x
        self.hex_entry = ttk.Entry(
            self.top, textvariable=self._hex_var,
            font=fonts.font(swatch, "body"),
        )
        self.hex_entry.place(x=hex_x, y=row_y, width=hex_w, height=hex_h)
        self.hex_entry.bind("<Return>", self._commit_hex)
        self.hex_entry.bind("<KP_Enter>", self._commit_hex)
        self.hex_entry.bind("<FocusOut>", self._commit_hex)

        # Quick preset chips along bottom row (matching in-game Light & 3D Text popups)
        self._preset_buttons: list[tk.Button] = []
        if swatch.presets:
            py = row_y + hex_h + preset_gap
            count = len(swatch.presets)
            inner_w = self.width - pad * 2
            pgap = self.dp(4)
            btn_w = max(self.dp(36), (inner_w - pgap * (count - 1)) // count)
            for idx, (label, prgb) in enumerate(swatch.presets):
                bx = pad + idx * (btn_w + pgap)
                btn = tk.Button(
                    self.top, text=label, relief="flat", bd=0,
                    bg=t["button"], fg=t["text"],
                    activebackground=t["button_hover"], activeforeground=t["text"],
                    font=fonts.font(swatch, "small"), cursor="hand2",
                    command=lambda c=prgb: self._apply_preset(c),
                )
                btn.place(x=bx, y=py, width=btn_w, height=preset_h)
                self._preset_buttons.append(btn)

        self._redraw_sv_gradient()
        self._redraw_cursors()

        self.top.bind("<ButtonPress-1>", self._outside, add="+")
        self.top.bind("<Escape>", lambda _e: self.close())

        # Position cleanly beside the swatch within the active monitor work area.
        x = swatch.winfo_rootx()
        y = swatch.winfo_rooty() + swatch.winfo_height() + self.dp(6)
        left, top_edge, right, bottom = chrome.work_area(swatch.winfo_toplevel())
        if y + self.height > bottom:
            y = swatch.winfo_rooty() - self.height - self.dp(6)
        x = max(left, min(x, right - self.width))
        y = max(top_edge, min(y, bottom - self.height))
        self.top.geometry(f"{self.width}x{self.height}{x:+d}{y:+d}")
        self.top.deiconify()
        self.top.lift()
        self.top.grab_set()

    def _current_rgb(self) -> tuple[float, float, float]:
        r, g, b = colorsys.hsv_to_rgb(self._h % 1.0, clamp01(self._s), clamp01(self._v))
        return (clamp01(r), clamp01(g), clamp01(b))

    def _redraw_sv_gradient(self) -> None:
        self._sv_img = _sv_image(self.top, self._sv_size, self._h)
        if self._sv_img_item is None:
            self._sv_img_item = self.sv_canvas.create_image(0, 0, anchor="nw", image=self._sv_img)
        else:
            self.sv_canvas.itemconfigure(self._sv_img_item, image=self._sv_img)
        self.sv_canvas.tag_lower(self._sv_img_item)

    def _redraw_cursors(self) -> None:
        sx = clamp01(self._s) * (self._sv_size - 1)
        sy = (1.0 - clamp01(self._v)) * (self._sv_size - 1)
        r_out = self.dp(6)
        r_in = self.dp(4)
        if self._sv_reticle_outer is None:
            self._sv_reticle_outer = self.sv_canvas.create_oval(
                sx - r_out, sy - r_out, sx + r_out, sy + r_out,
                outline="#000000", width=2,
            )
            self._sv_reticle_inner = self.sv_canvas.create_oval(
                sx - r_in, sy - r_in, sx + r_in, sy + r_in,
                outline="#ffffff", width=2,
            )
        else:
            self.sv_canvas.coords(self._sv_reticle_outer, sx - r_out, sy - r_out, sx + r_out, sy + r_out)
            self.sv_canvas.coords(self._sv_reticle_inner, sx - r_in, sy - r_in, sx + r_in, sy + r_in)

        hy = (self._h % 1.0) * (self._sv_size - 1)
        hh = max(2, self.dp(3))
        if self._hue_bar_item is None:
            self._hue_bar_item = self.hue_canvas.create_rectangle(
                1, hy - hh, self._hue_w - 1, hy + hh,
                outline="#ffffff", fill="", width=2,
            )
        else:
            self.hue_canvas.coords(self._hue_bar_item, 1, hy - hh, self._hue_w - 1, hy + hh)

        hex_val = rgb_to_hex(self._current_rgb())
        self.preview_canvas.itemconfigure(self._preview_rect, fill=hex_val)
        if self.top.focus_get() is not self.hex_entry:
            self._hex_var.set(hex_val)

    def _update_from_sv(self, x: float, y: float) -> None:
        denom = max(1, self._sv_size - 1)
        self._s = clamp01(x / denom)
        self._v = clamp01(1.0 - (y / denom))
        self._dirty = True
        self._redraw_cursors()
        self.swatch.set_rgb(self._current_rgb(), commit=False)

    def _update_from_hue(self, y: float) -> None:
        denom = max(1, self._sv_size - 1)
        self._h = clamp01(y / denom)
        if self._h >= 1.0:
            self._h = 0.999
        self._dirty = True
        self._redraw_sv_gradient()
        self._redraw_cursors()
        self.swatch.set_rgb(self._current_rgb(), commit=False)

    def _sv_down(self, event):
        self._dragging_sv = True
        self._update_from_sv(event.x, event.y)
        return "break"

    def _sv_move(self, event):
        if self._dragging_sv:
            self._update_from_sv(event.x, event.y)
        return "break"

    def _sv_up(self, event):
        if self._dragging_sv:
            self._dragging_sv = False
            self._update_from_sv(event.x, event.y)
            self._dirty = False
            self.swatch.set_rgb(self._current_rgb(), commit=True)
        return "break"

    def _hue_down(self, event):
        self._dragging_hue = True
        self._update_from_hue(event.y)
        return "break"

    def _hue_move(self, event):
        if self._dragging_hue:
            self._update_from_hue(event.y)
        return "break"

    def _hue_up(self, event):
        if self._dragging_hue:
            self._dragging_hue = False
            self._update_from_hue(event.y)
            self._dirty = False
            self.swatch.set_rgb(self._current_rgb(), commit=True)
        return "break"

    def _commit_hex(self, _event=None):
        parsed = parse_hex_rgb(self._hex_var.get())
        if parsed is None:
            self._hex_var.set(rgb_to_hex(self._current_rgb()))
            return "break"
        self._h, self._s, self._v = colorsys.rgb_to_hsv(*parsed)
        self._dirty = False
        self._redraw_sv_gradient()
        self._redraw_cursors()
        self.swatch.set_rgb(parsed, commit=True)
        return "break"

    def _apply_preset(self, rgb: tuple[float, float, float]) -> None:
        self._h, self._s, self._v = colorsys.rgb_to_hsv(*rgb)
        self._dirty = False
        self._redraw_sv_gradient()
        self._redraw_cursors()
        self.swatch.set_rgb(rgb, commit=True)

    def _outside(self, event):
        x = event.x_root - self.top.winfo_rootx()
        y = event.y_root - self.top.winfo_rooty()
        if not (0 <= x < self.width and 0 <= y < self.height):
            self.close()
            return "break"
        return None

    def _destroyed(self, event):
        if event.widget is self.top and getattr(self.root, "_dolly_color_popup", None) is self:
            self.root._dolly_color_popup = None

    def close(self) -> None:
        if self._dirty:
            self._dirty = False
            self.swatch.set_rgb(self._current_rgb(), commit=True)
        try:
            if not self.top.winfo_exists():
                return
            self.top.grab_release()
            self.top.destroy()
            if self.previous_grab and self.previous_grab.winfo_exists():
                self.previous_grab.grab_set()
        except tk.TclError:
            pass


class KaraColorSwatch(tk.Canvas):
    """Clickable Kara colour swatch pill backed by three RGB StringVars."""

    def __init__(
        self,
        master: tk.Misc,
        r_var: tk.Variable,
        g_var: tk.Variable,
        b_var: tk.Variable,
        *,
        on_commit: Callable[[object], object] | None = None,
        presets: tuple[tuple[str, tuple[float, float, float]], ...] = (),
        surface: str | None = None,
    ):
        self._scale = ui_scale(master)
        self._dp = lambda n: px(self._scale, n)
        self._vars = (r_var, g_var, b_var)
        self._on_commit = on_commit
        self.presets = tuple(presets)
        self._state = "normal"
        self._hover_pill = False
        self._surface = surface or ui_theme.TOKENS["panel"]
        self._pill_w = self._dp(104)
        self._height = self._dp(30)
        super().__init__(
            master,
            width=self._pill_w,
            height=self._height,
            bg=self._surface,
            bd=0,
            highlightthickness=0,
            cursor="hand2",
        )
        self._traces: list[tuple[tk.Variable, str]] = []
        for var in self._vars:
            tok = var.trace_add("write", lambda *_a: self.redraw())
            self._traces.append((var, tok))
        self.bind("<Destroy>", self._on_destroy, add="+")
        self.bind("<Configure>", lambda _e: self.redraw(), add="+")
        self.bind("<Motion>", self._on_motion, add="+")
        self.bind("<Leave>", self._on_leave, add="+")
        self.bind("<ButtonPress-1>", self._on_click, add="+")
        self.redraw()

    def _on_destroy(self, event) -> None:
        if event.widget is not self:
            return
        for var, tok in self._traces:
            try:
                var.trace_remove("write", tok)
            except tk.TclError:
                pass
        self._traces.clear()

    def get_rgb(self) -> tuple[float, float, float]:
        return (
            _read_channel_var(self._vars[0], 1.0),
            _read_channel_var(self._vars[1], 1.0),
            _read_channel_var(self._vars[2], 1.0),
        )

    def set_rgb(self, rgb: tuple[float, float, float], *, commit: bool = True) -> None:
        vals = (clamp01(rgb[0]), clamp01(rgb[1]), clamp01(rgb[2]))
        for var, val in zip(self._vars, vals):
            formatted = f"{round(val, 4):g}"
            try:
                if str(var.get()) != formatted:
                    var.set(formatted)
            except tk.TclError:
                pass
        self.redraw()
        if commit and self._on_commit is not None and self._state != "disabled":
            self._on_commit(None)

    def open_popup(self) -> KaraColorPopup | None:
        if self._state == "disabled":
            return None
        return KaraColorPopup(self)

    def configure(self, cnf=None, **kw):
        if cnf and "state" in cnf:
            kw["state"] = cnf.pop("state")
        if "state" in kw:
            new_state = str(kw.pop("state"))
            self._state = "disabled" if new_state == "disabled" else "normal"
            try:
                super().configure(cursor="" if self._state == "disabled" else "hand2")
            except tk.TclError:
                pass
            self.redraw()
        if cnf or kw:
            return super().configure(cnf, **kw)
        return None

    config = configure

    def cget(self, key: str):
        if key == "state":
            return self._state
        return super().cget(key)

    def _hit_pill(self, x: float, y: float) -> bool:
        return 0 <= x <= self._pill_w and 0 <= y <= self._height

    def _on_motion(self, event) -> None:
        if self._state == "disabled":
            return
        pill = self._hit_pill(event.x, event.y)
        if pill != self._hover_pill:
            self._hover_pill = pill
            self.redraw()

    def _on_leave(self, _event) -> None:
        if self._hover_pill:
            self._hover_pill = False
            self.redraw()

    def _on_click(self, event) -> None:
        if self._state == "disabled":
            return
        if self._hit_pill(event.x, event.y):
            self.open_popup()

    def redraw(self) -> None:
        try:
            self.delete("all")
        except tk.TclError:
            return
        t = ui_theme.TOKENS
        disabled = self._state == "disabled"
        rgb = self.get_rgb()
        hex_str = rgb_to_hex(rgb)
        h = max(self._height, int(self.winfo_height()) if self.winfo_height() > 1 else self._height)
        pw = self._pill_w
        border = t["muted"] if (self._hover_pill and not disabled) else t["edge"]
        bg = t["disabled_bg"] if disabled else t["field"]
        _rounded(self, 1, 1, pw - 1, h - 1, self._dp(6), fill=bg, outline=border, width=1)

        cs = self._dp(16)
        cx0 = self._dp(8)
        cy0 = (h - cs) // 2
        _rounded(
            self, cx0, cy0, cx0 + cs, cy0 + cs, self._dp(3),
            fill=hex_str, outline="#45454b" if not disabled else t["edge"], width=1,
        )
        self.create_text(
            cx0 + cs + self._dp(8), h * 0.5, anchor="w",
            text=hex_str[1:],
            font=fonts.font(self, "small"),
            fill=t["disabled_fg"] if disabled else t["text"],
        )
