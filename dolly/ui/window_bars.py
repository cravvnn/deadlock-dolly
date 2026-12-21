"""The window's own title bar and link bar (USER-ADDITIONS UPDATE 20, Figma Frame 79 [design reference]).

Kara: "It's a custom title bar: replace the Windows title bar, draggable, with
minimise/maximise/close on the right like normal" and "that's where File and Edit will be".

- :class:`TitleBar` ("Custom Bar" [design reference], 29 design px across the top, the bottom bar's height): File and Edit at
  the left open the app's menus; minimize, maximize/restore and close at the right, sized like
  Windows 11's caption buttons scaled to the bar. Pressing anywhere else on the bar starts
  Windows' own move loop through :class:`.window_chrome.WindowChrome` (snapping,
  drag-from-maximized); double-clicking it maximizes or restores; right-clicking it opens the
  window menu.
- :class:`LinkBar` ("Custom Bar" [design reference], 29 design px across the bottom): the YouTube and
  Discord icons (links that open the browser), a divider and the credit line.

Both are plain canvases: the background is one opaque image (the design's horizontal gradient
with its 1 px line that fades in and out) rebuilt only when the width changes; everything else
is a canvas item. Hover and press colours ramp on the shared animator (:mod:`.tween`). Neither
bar takes keyboard focus. Page modules never import this one.

Portions adapted from RenderLock 0.3.0b16 (agr/gui_chrome.py), Copyright (c) 2026 Cravvnn, MIT License
"""
from __future__ import annotations

import re
import tkinter as tk
from tkinter import font as tkfont
import webbrowser

from .. import ui_theme
from . import art, fonts
from .boil import IdleUpdate
from .scale import hairline, px
from .tween import ColorRamp
from .window_chrome import window_tag

TOP_HEIGHT = 29
BOTTOM_HEIGHT = 29
PAD_X = 15
MENU_PAD = 8
BUTTON_WIDTH = 42
GLYPH = 8
ICON = 18
ICON_Y = 6
ICON_REACH = 5
YOUTUBE_X, DISCORD_X = 15, 43
DIVIDER_X, DIVIDER_TOP, DIVIDER_BOTTOM = 71, 7.75, 22.25
CREDIT_X, CREDIT_Y, CREDIT_Y_FALLBACK = 81, 15, 14
LABEL_RAISE = 1
CREDIT = "Dolly by Cravvnn · UX/UI by Kara"
CREDIT_PARTS = (("Dolly by ", None), ("Cravvnn", "cravvnn"), (" · UX/UI by ", None), ("Kara", "kara"))

DISCORD_URL = "https://discord.gg/XTefeBUqX5"
YOUTUBE_URL = "https://www.youtube.com/@Cravvnn"
CRAVVNN_URL = "https://github.com/cravvnn"
KARA_URL = "https://www.youtube.com/@KaraMongus"

TOP_FILL = ((0.0, "titlebar_left", 1.0), (1.0, "titlebar_right", 1.0))
TOP_LINE = ((0.0, "bar_line_clear", 0.0), (0.1538, "titlebar_line", 1.0), (0.9567, "titlebar_line", 0.0))
BOTTOM_FILL = ((0.0, "linkbar_left", 1.0), (1.0, "linkbar_right", 1.0))
BOTTOM_LINE = ((0.0, "bar_line_clear", 0.0), (0.7115, "linkbar_line", 1.0), (0.9567, "titlebar_line", 0.0))

MENUS = ("File", "Edit")
BUTTONS = ("minimize", "maximize", "close")
PLATE_HOVER = ("caption_tint", 0.06)
PLATE_PRESSED = ("caption_tint", 0.04)
CLOSE_HOVER = ("caption_close", 1.0)
CLOSE_PRESSED = ("caption_close", 0.9)
GLYPH_RECHECK_MS = 50
GLYPHS = {"minimize": "", "maximize": "", "restore": "", "close": ""}

ICON_PATHS = {
    "youtube": "M7.18959 11.3275V6.27687C8.98258 7.12056 10.3712 7.93558 12.0136 8.81427C10.659 9.56551 "
               "8.98258 10.4084 7.18959 11.3275ZM17.1819 3.76496C16.8726 3.35747 16.3455 3.04028 15.7843 "
               "2.93527C14.1347 2.62202 3.84389 2.62113 2.19524 2.93527C1.7452 3.01963 1.34445 3.22356 1.0002 "
               "3.5404C-0.450326 4.88671 0.00419956 12.1065 0.353832 13.276C0.500856 13.7823 0.690921 14.1473 "
               "0.930285 14.387C1.23868 14.7038 1.66092 14.922 2.14592 15.0198C3.50411 15.3007 10.5012 15.4578 "
               "15.7556 15.062C16.2397 14.9776 16.6682 14.7524 17.0062 14.4221C18.3473 13.0812 18.2559 5.45592 "
               "17.1819 3.76496Z",
    "discord": "M15.2477 3.17085C14.0825 2.6257 12.8367 2.2295 11.5342 2.00391C11.3742 2.29311 11.1873 2.68211 "
               "11.0585 2.99155C9.67387 2.78332 8.30201 2.78332 6.94287 2.99155C6.81404 2.68211 6.62292 2.29311 "
               "6.46152 2.00391C5.15761 2.2295 3.91032 2.62716 2.74514 3.17374C0.394982 6.72514 -0.242108 "
               "10.1883 0.0764375 13.6024C1.63519 14.7664 3.14581 15.4735 4.63093 15.9362C4.99762 15.4316 "
               "5.32465 14.8951 5.60638 14.3297C5.06981 14.1258 4.5559 13.8742 4.07031 13.5821C4.19913 13.4867 "
               "4.32514 13.3869 4.44689 13.2842C7.40865 14.6695 10.6267 14.6695 13.5531 13.2842C13.6762 13.3869 "
               "13.8022 13.4867 13.9296 13.5821C13.4426 13.8756 12.9273 14.1273 12.3907 14.3312C12.6724 14.8951 "
               "12.9981 15.433 13.3662 15.9377C14.8527 15.4749 16.3647 14.7678 17.9235 13.6024C18.2973 9.64464 "
               "17.285 6.21325 15.2477 3.17085ZM6.00988 11.5028C5.12079 11.5028 4.39166 10.6727 4.39166 9.66198C"
               "4.39166 8.65122 5.10522 7.81977 6.00988 7.81977C6.91457 7.81977 7.64367 8.64977 7.6281 9.66198C"
               "7.62951 10.6727 6.91457 11.5028 6.00988 11.5028ZM11.9901 11.5028C11.101 11.5028 10.3718 10.6727 "
               "10.3718 9.66198C10.3718 8.65122 11.0854 7.81977 11.9901 7.81977C12.8947 7.81977 13.6238 8.64977 "
               "13.6083 9.66198C13.6083 10.6727 12.8947 11.5028 11.9901 11.5028Z",
}


def bars_px(scale: float) -> int:
    return px(scale, TOP_HEIGHT) + px(scale, BOTTOM_HEIGHT)


def link_url(name: str) -> str:
    return {"youtube": YOUTUBE_URL, "discord": DISCORD_URL, "cravvnn": CRAVVNN_URL, "kara": KARA_URL}[name]


def _path_polygons(path, scale, steps=12):
    tokens = re.findall(r"[A-Za-z]|[-+]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?", path)
    polygons, points = [], []
    x = y = start_x = start_y = 0.0
    command, i = "", 0
    while i < len(tokens):
        if tokens[i].isalpha():
            command, i = tokens[i], i + 1
            if command in "Zz":
                if len(points) > 2:
                    polygons.append(points)
                points, x, y = [], start_x, start_y
            continue
        relative = command.islower()
        ox, oy = (x, y) if relative else (0.0, 0.0)
        kind = command.upper()
        count = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6}[kind]
        v = [float(t) for t in tokens[i:i + count]]
        i += count
        if kind == "M":
            if len(points) > 2:
                polygons.append(points)
            x, y = start_x, start_y = ox + v[0], oy + v[1]
            points = [(x, y)]
            command = "l" if relative else "L"
        elif kind == "L":
            x, y = ox + v[0], oy + v[1]
            points.append((x, y))
        elif kind == "H":
            x = ox + v[0]
            points.append((x, y))
        elif kind == "V":
            y = oy + v[0]
            points.append((x, y))
        else:
            (x1, y1), (x2, y2), (x3, y3) = (ox + v[0], oy + v[1]), (ox + v[2], oy + v[3]), (ox + v[4], oy + v[5])
            for k in range(1, steps + 1):
                t = k / steps
                a, b, c, d = (1 - t) ** 3, 3 * (1 - t) ** 2 * t, 3 * (1 - t) * t * t, t ** 3
                points.append((a * x + b * x1 + c * x2 + d * x3, a * y + b * y1 + c * y2 + d * y3))
            x, y = x3, y3
    if len(points) > 2:
        polygons.append(points)
    return [[(px_ * scale, py_ * scale) for px_, py_ in points] for points in polygons]


def _coverage(polygons, size, rows=5):
    edges = [(a, b) for points in polygons for a, b in zip(points, points[1:] + points[:1]) if a[1] != b[1]]
    cover = [[0.0] * size for _ in range(size)]
    for row in range(size):
        line = cover[row]
        for s in range(rows):
            yy = row + (s + 0.5) / rows
            xs = sorted(x0 + (yy - y0) * (x1 - x0) / (y1 - y0)
                        for (x0, y0), (x1, y1) in edges if (y0 <= yy) != (y1 <= yy))
            for left, right in zip(xs[::2], xs[1::2]):
                left, right = max(0.0, left), min(float(size), right)
                column = int(left)
                while column < right:
                    line[column] += (min(right, column + 1) - max(left, column)) / rows
                    column += 1
    return cover


_COVERAGE: dict = {}


def icon_coverage(name: str, size: int):
    key = (name, size)
    cover = _COVERAGE.get(key)
    if cover is None:
        cover = _COVERAGE[key] = _coverage(_path_polygons(ICON_PATHS[name], size / ICON), size)
    return cover


def icon_image(widget, name: str, size: int, colour: str) -> tk.PhotoImage:
    r, g, b = ui_theme.rgb(colour)
    rows = b"".join(bytes((r, g, b, min(255, int(255 * c + .5)))) for line in icon_coverage(name, size) for c in line)
    return art.photo_rgba(widget, size, size, rows)


def _stops(stops):
    return sorted((float(t), ui_theme.rgb(ui_theme.TOKENS[token]), float(alpha)) for t, token, alpha in stops)


def _hex(values) -> str:
    return "#" + "".join(f"{max(0, min(255, round(value))):02x}" for value in values)


def overlay(base: str, ink: str, alpha: float) -> str:
    ink = ui_theme.TOKENS.get(ink, ink)
    return _hex([b + (i - b) * alpha for b, i in zip(ui_theme.rgb(base), ui_theme.rgb(ink))])


class _Bar(tk.Canvas):

    def __init__(self, master, *, scale: float, height: int, fill, line, line_at: str):
        self.scale = scale
        self.bar_height = px(scale, height)
        self.line = hairline(scale)
        self._fill = _stops(fill)
        self._stroke = _stops(line)
        self._line_at = line_at
        super().__init__(master, height=self.bar_height, width=1, background=_hex(self._fill[0][1]),
                         highlightthickness=0, borderwidth=0, takefocus=0)
        self.background = None
        self._background_width = 0
        self._background_item = self.create_image(0, 0, anchor="nw", tags="background")
        self._relayout = IdleUpdate(self, self._layout_now)
        self.bind("<Configure>", self._relayout, add="+")

    def fill_at(self, x: float) -> str:
        width = max(1, self.winfo_width())
        colour, _alpha = art._sample(self._fill, min(1.0, max(0.0, (x + .5) / width)))
        return _hex(colour)

    def content_middle(self) -> float:
        top = self.line if self._line_at == "top" else 0
        return top + (self.bar_height - self.line) / 2.0

    def _paint_background(self, width: int) -> None:
        fill, stroke = [], []
        for column in range(width):
            t = (column + .5) / width
            base, _alpha = art._sample(self._fill, t)
            ink, alpha = art._sample(self._stroke, t)
            fill.append(_hex(base))
            stroke.append(_hex([b + (c - b) * alpha for b, c in zip(base, ink)]))
        height, line = self.bar_height, self.line
        image = tk.PhotoImage(master=self, width=width, height=height)
        body, edge = "{" + " ".join(fill) + "}", "{" + " ".join(stroke) + "}"
        if self._line_at == "top":
            image.put(edge, to=(0, 0, width, line))
            image.put(body, to=(0, line, width, height))
        else:
            image.put(body, to=(0, 0, width, height - line))
            image.put(edge, to=(0, height - line, width, height))
        self.background = image
        self._background_width = width
        self.itemconfigure(self._background_item, image=image)
        self.tag_lower(self._background_item)

    def _layout_now(self) -> None:
        width = self.winfo_width()
        if width <= 1:
            return
        if width != self._background_width:
            self._paint_background(width)
        self.layout(width)

    def layout(self, width: int) -> None:
        """Place the bar's items for ``width``."""


class _Plate:

    def __init__(self, bar: _Bar, hover, pressed=None):
        self.bar = bar
        self._hover, self._pressed = hover, pressed
        self.item = bar.create_rectangle(0, 0, 0, 0, width=0, state="hidden")
        rest, hover_colour, pressed_colour = self.colours(bar.fill_at(0))
        self.ramp = ColorRamp(bar, self._paint, rest, hover_colour, pressed=pressed_colour)

    def colours(self, rest: str):
        return (rest, overlay(rest, *self._hover),
                overlay(rest, *self._pressed) if self._pressed is not None else None)

    def _paint(self, colour: str) -> None:
        self.bar.itemconfigure(self.item, fill=colour, state="hidden" if colour == self.ramp.rest else "normal")

    def place(self, left: int, top: int, right: int, bottom: int) -> None:
        self.bar.coords(self.item, left, top, right, bottom)
        rest = self.bar.fill_at((left + right) / 2.0)
        if rest != self.ramp.rest:
            ramp = self.ramp
            ramp.set_colours(*self.colours(rest))
            if not ramp.active:
                ramp.jump(ramp.colour_at(ramp.value))


class TitleBar(_Bar):

    def __init__(self, master, *, scale: float, chrome, menus, on_close):
        super().__init__(master, scale=scale, height=TOP_HEIGHT, fill=TOP_FILL, line=TOP_LINE, line_at="bottom")
        tokens = ui_theme.TOKENS
        self.chrome = chrome
        self.on_close = on_close
        self.menus = dict(menus)
        self.button_width = px(scale, BUTTON_WIDTH)
        self._font = fonts.font(self, "body")
        family = fonts.family_available(self, "icon")
        self._glyph_font = tkfont.Font(root=self, family=family, size=-px(scale, GLYPH)) if family else None
        self.hovered = None
        self.pressed = None
        self.opened = None
        self.window_active = True
        self.caption_buttons = True
        self.menu_boxes: dict[str, tuple[int, int]] = {}
        self.button_boxes: dict[str, tuple[int, int]] = {}
        self._labels, self._label_ramps, self._menu_plates = {}, {}, {}
        for name in self.menus:
            self._menu_plates[name] = _Plate(self, PLATE_HOVER)
            item = self._labels[name] = self.create_text(0, 0, text=name, anchor="w", font=self._font,
                                                         fill=tokens["muted"])
            self._label_ramps[name] = ColorRamp(self, lambda colour, item=item: self.itemconfigure(item, fill=colour),
                                                tokens["muted"], tokens["text"])
        self._button_plates, self._glyph_ramps, self.glyphs = {}, {}, {}
        for name in BUTTONS:
            close = name == "close"
            self._button_plates[name] = _Plate(self, CLOSE_HOVER if close else PLATE_HOVER,
                                               CLOSE_PRESSED if close else PLATE_PRESSED)
            tag = "glyph_" + name
            self._glyph_ramps[name] = ColorRamp(self, lambda colour, tag=tag: self.itemconfigure(tag, fill=colour),
                                                tokens["muted"], tokens["text"], pressed=tokens["text"])
            self.glyphs[name] = None
        self.title_divider = self.create_rectangle(0, 0, 0, 0, fill=tokens["dim"], width=0)
        self.title_item = self.create_text(0, 0, text="", anchor="w", font=self._font, fill=tokens["muted"])
        self.bind("<Motion>", self._on_motion)
        self.bind("<Leave>", self.drop_hover)
        self.bind("<ButtonPress-1>", self._on_press)
        self.bind("<ButtonRelease-1>", self._on_release)
        self.bind("<Double-Button-1>", self._on_double)
        self.bind("<ButtonRelease-3>", self._on_menu_click)
        tag = window_tag(self.winfo_toplevel())
        self.bind_class(tag, "<Activate>", lambda event: self.set_window_active(True), add="+")
        self.bind_class(tag, "<Deactivate>", lambda event: self.set_window_active(False), add="+")
        self.bind_class(tag, "<Configure>", lambda event: self.update_glyphs(), add="+")
        self.bind_class(tag, "<Map>", lambda event: self.update_glyphs(), add="+")
        self._glyph_check = None


    def layout(self, width: int) -> None:
        s = self.scale
        middle = self.content_middle()
        bottom = self.bar_height - self.line
        pad = px(s, MENU_PAD)
        left = px(s, PAD_X) - pad
        for name, item in self._labels.items():
            text = self._font.measure(name)
            right = left + pad + text + pad
            self.coords(item, left + pad, middle - px(s, LABEL_RAISE))
            self._menu_plates[name].place(left, 0, right, bottom)
            self.menu_boxes[name] = (left, right)
            left = right
        x = left - pad + px(s, CREDIT_X - DIVIDER_X)
        half = px(s, (DIVIDER_BOTTOM - DIVIDER_TOP) / 2)
        self.coords(self.title_divider, x, middle - half, x + self.line, middle + half)
        self.coords(self.title_item, x + px(s, CREDIT_X - DIVIDER_X), middle - px(s, LABEL_RAISE))
        self.button_boxes = {}
        if self.caption_buttons:
            for index, name in enumerate(BUTTONS):
                left = width - (len(BUTTONS) - index) * self.button_width
                self.button_boxes[name] = (left, left + self.button_width)
                self._button_plates[name].place(left, 0, left + self.button_width, bottom)
        self.glyphs = {}
        self.delete("glyph")
        self.update_glyphs()

    def set_title(self, text: str) -> None:
        self.itemconfigure(self.title_item, text=text)

    def set_caption_buttons(self, shown: bool) -> None:
        shown = bool(shown)
        if shown == self.caption_buttons:
            return
        self.caption_buttons = shown
        if not shown:
            if self.hovered is not None and self.hovered[0] == "button":
                self.drop_hover()
            for plate in self._button_plates.values():
                plate.ramp.jump(plate.ramp.rest)
        if self.winfo_width() > 1:
            self.layout(self.winfo_width())

    def update_glyphs(self) -> None:
        if not self.button_boxes or not self.winfo_exists():
            return
        middle = self.content_middle()
        for name in BUTTONS:
            glyph = "restore" if name == "maximize" and self.chrome.zoomed() else name
            left, right = self.button_boxes[name]
            centre = (left + right) // 2
            if self.glyphs.get(name) == (glyph, centre):
                continue
            tag = "glyph_" + name
            self.delete(tag)
            colour = self._glyph_ramps[name].colour
            if self._glyph_font is not None:
                self.create_text(centre, middle, text=GLYPHS[glyph], font=self._glyph_font, fill=colour,
                                 tags=("glyph", tag))
            else:
                self._draw_glyph(glyph, centre, middle, colour, tag)
            self.glyphs[name] = (glyph, centre)

    def _draw_glyph(self, glyph, cx, cy, ink, tag):
        s, w, tags = px(self.scale, GLYPH) / 2.0, hairline(self.scale), ("glyph", tag)
        if glyph == "minimize":
            self.create_line(cx - s, cy, cx + s, cy, fill=ink, width=w, tags=tags)
        elif glyph == "close":
            self.create_line(cx - s, cy - s, cx + s, cy + s, fill=ink, width=w, tags=tags)
            self.create_line(cx - s, cy + s, cx + s, cy - s, fill=ink, width=w, tags=tags)
        else:
            inset = px(self.scale, 2) if glyph == "restore" else 0
            self.create_line(cx - s, cy - s + inset, cx + s - inset, cy - s + inset, cx + s - inset, cy + s,
                             cx - s, cy + s, cx - s, cy - s + inset, fill=ink, width=w, tags=tags)
            if inset:
                self.create_line(cx - s + inset, cy - s, cx + s, cy - s, cx + s, cy + s - inset,
                                 fill=ink, width=w, tags=tags)


    def hit(self, x: float, y: float):
        if not 0 <= y < self.bar_height:
            return None
        for name, (left, right) in self.button_boxes.items():
            if left <= x < right:
                return "button", name
        for name, (left, right) in self.menu_boxes.items():
            if left <= x < right:
                return "menu", name
        return None

    def set_window_active(self, active: bool) -> None:
        if active == self.window_active:
            return
        self.window_active = active
        tokens = ui_theme.TOKENS
        rest = tokens["muted"] if active else tokens["dim"]
        for name, ramp in self._glyph_ramps.items():
            at_rest = ramp.value == 0.0 and not ramp.active
            ramp.set_colours(rest, tokens["text"], tokens["text"])
            if at_rest:
                ramp.jump(rest)

    def _set_hover(self, hit) -> None:
        if hit == self.hovered:
            return
        old, self.hovered = self.hovered, hit
        for target, entering in ((old, False), (hit, True)):
            if target is None:
                continue
            kind, name = target
            if kind == "menu":
                if name == self.opened:
                    continue
                ramps = (self._menu_plates[name].ramp, self._label_ramps[name])
            else:
                if not entering and self.pressed == name:
                    continue
                ramps = (self._button_plates[name].ramp, self._glyph_ramps[name])
            for ramp in ramps:
                ramp.enter() if entering else ramp.leave()

    def drop_hover(self, _event=None) -> None:
        if self.pressed is not None:
            name, self.pressed = self.pressed, None
            self._button_plates[name].ramp.release()
            self._glyph_ramps[name].release()
        self._set_hover(None)


    def _on_motion(self, event):
        self._set_hover(self.hit(event.x, event.y))

    def _on_press(self, event):
        hit = self.hit(event.x, event.y)
        if hit is None:
            self.chrome.start_move()
            return "break"
        kind, name = hit
        if kind == "menu":
            return self.open_menu(name)
        self._set_hover(hit)
        self.pressed = name
        self._button_plates[name].ramp.press()
        self._glyph_ramps[name].press()
        return "break"

    def _on_release(self, event):
        name, self.pressed = self.pressed, None
        if name is None:
            return None
        self._button_plates[name].ramp.release()
        self._glyph_ramps[name].release()
        hit = self.hit(event.x, event.y)
        if hit != ("button", name):
            self._set_hover(hit)
            if self.hovered != ("button", name):
                self._button_plates[name].ramp.leave()
                self._glyph_ramps[name].leave()
            return "break"
        self.invoke(name)
        return "break"

    def _on_double(self, event):
        hit = self.hit(event.x, event.y)
        if hit is None:
            self._toggle_maximize()
            return "break"
        return self._on_press(event)

    def _on_menu_click(self, event):
        if self.hit(event.x, event.y) is None:
            self.chrome.system_menu(event.x_root, event.y_root)
        return "break"


    def invoke(self, name: str) -> None:
        if name == "minimize":
            self.chrome.minimize()
        elif name == "maximize":
            self._toggle_maximize()
        elif name == "close":
            self.on_close()

    def _toggle_maximize(self) -> None:
        self.chrome.toggle_maximize()
        if self._glyph_check is not None:
            self.after_cancel(self._glyph_check)
        self._glyph_check = self.after(GLYPH_RECHECK_MS, self._recheck_glyphs)

    def _recheck_glyphs(self) -> None:
        self._glyph_check = None
        self.update_glyphs()

    def open_menu(self, name: str):
        menu = self.menus.get(name)
        if menu is None or self.opened is not None:
            return "break"
        self.opened = name
        self._menu_plates[name].ramp.jump(self._menu_plates[name].ramp.hover)
        self._label_ramps[name].jump(self._label_ramps[name].hover)
        left, _right = self.menu_boxes.get(name, (0, 0))
        try:
            self.update_idletasks()
            menu.tk_popup(self.winfo_rootx() + left, self.winfo_rooty() + self.bar_height)
        finally:
            try:
                menu.grab_release()
            except tk.TclError:
                pass
            self.opened = None
            self._menu_closed(name)
        return "break"

    def _menu_closed(self, name: str) -> None:
        try:
            x, y = self.winfo_pointerxy()
            hit = self.hit(x - self.winfo_rootx(), y - self.winfo_rooty())
        except tk.TclError:
            return
        self.hovered = hit
        if hit != ("menu", name):
            self._menu_plates[name].ramp.leave()
            self._label_ramps[name].leave()
            if hit is not None:
                self.hovered = None
                self._set_hover(hit)


class LinkBar(_Bar):

    LINKS = (("youtube", YOUTUBE_X), ("discord", DISCORD_X))

    def __init__(self, master, *, scale: float):
        super().__init__(master, scale=scale, height=BOTTOM_HEIGHT, fill=BOTTOM_FILL, line=BOTTOM_LINE,
                         line_at="top")
        tokens = ui_theme.TOKENS
        s = scale
        size = px(s, ICON)
        reach = px(s, ICON_REACH)
        self.icons, self.ramps, self.boxes = {}, {}, {}
        self._faces: dict = {}
        self.hovered = self.pressed = None
        for name, x in self.LINKS:
            left = px(s, x)
            item = self.icons[name] = self.create_image(left, px(s, ICON_Y), anchor="nw",
                                                        image=self._face(name, tokens["linkbar_ink"]))
            self.ramps[name] = ColorRamp(self, lambda _colour, item=item, name=name:
                                         self.itemconfigure(item, image=self.ramps[name].image()),
                                         tokens["linkbar_ink"], tokens["muted"], pressed=tokens["text"],
                                         images=lambda colour, name=name: self._face(name, colour))
            self.boxes[name] = (left - reach, left + size + reach)
        x = px(s, DIVIDER_X - .5)
        self.divider = self.create_rectangle(x, px(s, DIVIDER_TOP), x + self.line, px(s, DIVIDER_BOTTOM),
                                             fill=tokens["linkbar_ink"], width=0)
        font = fonts.font(self, "small")
        y = px(s, CREDIT_Y if fonts.family_available(self, "small") == ui_theme.UI_FACE else CREDIT_Y_FALLBACK)
        x, self.credit_items = px(s, CREDIT_X), []
        for text, name in CREDIT_PARTS:
            item = self.create_text(x, y, text=text, anchor="w", font=font, fill=tokens["linkbar_ink"])
            self.credit_items.append(item)
            width = font.measure(text)
            if name is not None:
                self.ramps[name] = ColorRamp(self, lambda colour, item=item: self.itemconfigure(item, fill=colour),
                                             tokens["linkbar_ink"], tokens["muted"], pressed=tokens["text"])
                self.boxes[name] = (x, x + width)
            x += width
        self.credit = self.credit_items[0]
        self.bind("<Motion>", self._on_motion)
        self.bind("<Leave>", self.drop_hover)
        self.bind("<ButtonPress-1>", self._on_press)
        self.bind("<ButtonRelease-1>", self._on_release)

    def _face(self, name: str, colour: str) -> tk.PhotoImage:
        image = self._faces.get((name, colour))
        if image is None:
            image = self._faces[(name, colour)] = icon_image(self, name, px(self.scale, ICON), colour)
        return image

    def link_at(self, x: float, y: float):
        if not 0 <= y < self.bar_height:
            return None
        return next((name for name, (left, right) in self.boxes.items() if left <= x < right), None)

    def _set_hover(self, name) -> None:
        if name == self.hovered:
            return
        old, self.hovered = self.hovered, name
        if old is not None and old != self.pressed:
            self.ramps[old].leave()
        if name is not None:
            self.ramps[name].enter()
        self.configure(cursor="hand2" if name is not None else "")

    def drop_hover(self, _event=None) -> None:
        if self.pressed is not None:
            name, self.pressed = self.pressed, None
            self.ramps[name].leave()
        self._set_hover(None)

    def _on_motion(self, event):
        self._set_hover(self.link_at(event.x, event.y))

    def _on_press(self, event):
        name = self.link_at(event.x, event.y)
        if name is not None:
            self._set_hover(name)
            self.pressed = name
            self.ramps[name].press()
        return "break"

    def _on_release(self, event):
        name, self.pressed = self.pressed, None
        if name is None:
            return "break"
        self.ramps[name].release()
        over = self.link_at(event.x, event.y)
        if over != name:
            self.ramps[name].leave()
            self._set_hover(over)
            return "break"
        self.open_link(name)
        return "break"

    def open_link(self, name: str) -> bool:
        url = link_url(name)
        if not url:
            return False
        try:
            webbrowser.open(url, new=2)
        except (webbrowser.Error, OSError):
            pass
        return True
