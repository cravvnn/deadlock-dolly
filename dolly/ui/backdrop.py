"""Animated window background behind the redesigned shell (Figma [design reference], "BG").

Tk widgets are opaque, so the background is painted on every canvas that shows it: the stage
(header, footer, margins) and the Replay page's canvas (the gaps between its cards). Each
canvas paints it at its own offset, so it reads as one layer fixed to the window, also while
a page scrolls. Three layers, bottom to top, on every attached canvas:

* ``bd_base``: the screen gradient (``stage_top`` to ``bg``) as the few solid bands an 8-bit
  screen shows, seen only while the picture is not (during a resize, or without the art).
  Rectangles instead of an image: a hidden full-window image would still hold its pixels;
* ``bd_pic``: the still picture (gradient, photo, ink wash, sigil and the halftone rim), one
  opaque image shared by every canvas. ``assets/ui`` holds it at the design size; it is
  stretched once for each stage size (stdlib nearest neighbour, at most at the art's own
  resolution) and enlarged with Tk's ``copy -zoom``, and it never changes in between;
* ``bd_vec``: the dark shard, a polygon in eight hand-cut poses. It is clipped to where each
  canvas actually shows the background, pooled, and moved with ``coords``.

Motion stays small. Tk repaints one rectangle around everything that changed on a canvas, and
a picture that changes is a whole-window repaint on every canvas that shows it, twice a second.
So only the shard boils (on screen it is the bottom right corner, beside the stickers), and an
item is sent to Tk only when its look changes. Poses snap on the root's 500 ms boil clock: held,
never tweened. While the window is being resized the picture and shapes step aside, and catch
up once the size has settled. With motion off the design pose stays put; without the art
(``assets`` is None) only the gradient and the design's shard remain.

Portions adapted from RenderLock 0.3.0b16 (agr/gui_backdrop.py), Copyright (c) 2026 Cravvnn, MIT License
"""
from __future__ import annotations

import logging
import math
import random
import tkinter as tk

from .. import ui_theme
from . import art, boil
from .stacked_notebook import is_in_active_tab

LOG = logging.getLogger(__name__)

DESIGN_W, DESIGN_H = 1010, 810
GRADIENT_ROWS = 452
POSE_SEED = 1717
DESIGN_POSE = {"shard": ((381.0, 884.0), (700.0, 772.0), (700.0, 690.5), (1023.5, 741.5), (1175.0, 101.0),
                         (1356.0, 1008.5))}


def clip_polygon(points, a, b, c):
    out = []
    count = len(points)
    for i in range(count):
        p, q = points[i], points[(i + 1) % count]
        fp, fq = a * p[0] + b * p[1] + c, a * q[0] + b * q[1] + c
        if fp >= 0:
            out.append(p)
        if (fp >= 0) != (fq >= 0):
            k = fp / (fp - fq)
            out.append((p[0] + (q[0] - p[0]) * k, p[1] + (q[1] - p[1]) * k))
    return out


def clip_to_box(points, box):
    x0, y0, x1, y1 = box
    for a, b, c in ((1, 0, -x0), (-1, 0, x1), (0, 1, -y0), (0, -1, y1)):
        points = clip_polygon(points, a, b, c)
        if len(points) < 3:
            return []
    return points


def bounds(points):
    xs = [x for x, _y in points]
    ys = [y for _x, y in points]
    return min(xs), min(ys), max(xs), max(ys)


def cover_scale(width, height) -> float:
    return max(width / DESIGN_W, height / DESIGN_H)


def working_zoom(cover, source_scale=1.0) -> int:
    return max(1, math.ceil(cover / source_scale - 1e-6))


def source_map(count, zoom, cover, source_scale, source_size) -> list[int]:
    last = source_size - 1
    step = zoom / cover * source_scale
    return [min(last, max(0, int((i + .5) * step))) for i in range(count)]


class _Surface:

    __slots__ = ("canvas", "areas", "base", "base_looks", "pic", "pic_look", "items", "looks", "offset", "views",
                 "dirty")

    def __init__(self, canvas, areas):
        self.canvas, self.areas = canvas, areas
        self.base: list[int] = []
        self.base_looks: list = []
        self.pic = None
        self.pic_look = None
        self.items: list[int] = []
        self.looks: list = []
        self.offset = None
        self.views: list = []
        self.dirty = True

    def forget_looks(self) -> None:
        self.base_looks = [None] * len(self.base)
        self.pic_look = None
        self.looks = [None] * len(self.items)


class Backdrop:

    @classmethod
    def of(cls, widget) -> "Backdrop | None":
        try:
            top = widget.winfo_toplevel()
        except tk.TclError:
            return None
        return getattr(top, "_dolly_backdrop", None)

    def __init__(self, root, *, scale: float, assets: "art.Assets | None"):
        self.root = root
        self.scale = scale
        self.assets = assets
        manifest = getattr(assets, "manifest", None) or {}
        self._poses = self._read_poses(manifest)
        self._fill = ui_theme.TOKENS.get((manifest.get("shapes") or {}).get("shard_fill") or "",
                                         ui_theme.TOKENS["backdrop_shard"])
        levels = manifest.get("levels") or {}
        files = list(levels.get("files") or ()) if assets is not None else []
        cycle = levels.get("cycle") or (0,)
        self._bands = list(range(len(files))) if levels.get("stacked") else ([cycle[0]] if files else [])
        self._source_scale = float(levels.get("scale") or 1.0)
        self._motion = boil.motion_enabled()
        self._rng = random.Random(POSE_SEED)
        self._pose = 0
        self._frozen = False
        self._destroyed = False
        self._stage = None
        self._size = None
        self._cover = 1.0
        self.surfaces: list[_Surface] = []
        self.base_runs: list[tuple[int, int, str]] = []
        self.display = None
        self.renders = 0
        self._catch_up_job = None
        self._unlisten = None


    @staticmethod
    def _read_poses(manifest):
        poses = []
        for pose in (manifest.get("shapes") or {}).get("poses") or ():
            try:
                shard = tuple((float(x), float(y)) for x, y in pose["shard"])
            except (KeyError, TypeError, ValueError):
                shard = ()
            if len(shard) < 3:
                LOG.warning("Ignoring malformed backdrop poses")
                return [DESIGN_POSE]
            poses.append({"shard": shard})
        return poses or [DESIGN_POSE]

    def install(self) -> None:
        self.root._dolly_backdrop = self
        clock = boil.BoilClock.of(self.root)
        clock.register(self)
        self._unlisten = clock.add_settle_listener(self._settle)
        self.root.bind("<Destroy>", self._root_destroyed, add="+")

    def set_frame(self, stage: tk.Canvas) -> None:
        self._stage = stage
        stage.bind("<Configure>", self._stage_configured, add="+")
        self._schedule_catch_up()

    def attach(self, canvas: tk.Canvas, areas=None) -> None:
        for surface in self.surfaces:
            if surface.canvas is canvas:
                surface.areas, surface.dirty = areas, True
                self._schedule_catch_up()
                return
        surface = _Surface(canvas, areas)
        surface.pic = canvas.create_image(0, 0, anchor="nw", state="hidden", tags=("bd", "bd_pic"))
        canvas.tag_lower("bd_pic")
        self.surfaces.append(surface)
        canvas.bind("<Map>", lambda _e, c=canvas: self.sync(c, redraw=True), add="+")
        canvas.bind("<Destroy>", lambda e, c=canvas: self.detach(c) if e.widget is c else None, add="+")
        self._schedule_catch_up()

    def detach(self, canvas) -> None:
        for surface in list(self.surfaces):
            if surface.canvas is canvas:
                self.surfaces.remove(surface)
                try:
                    canvas.delete(surface.pic, *surface.base, *surface.items)
                except tk.TclError:
                    pass

    def invalidate(self, canvas=None) -> None:
        for surface in self.surfaces:
            if canvas is None or surface.canvas is canvas:
                surface.dirty = True
        self._schedule_catch_up()


    @property
    def pose(self) -> int:
        return self._pose

    @property
    def poses(self):
        return self._poses

    @property
    def frozen(self) -> bool:
        return self._frozen

    def picture_at(self, x, y):
        return self.display.get(int(x), int(y)) if self.display is not None else None

    def winfo_exists(self) -> bool:
        if self._destroyed:
            return False
        try:
            return bool(self.root.winfo_exists())
        except tk.TclError:
            return False

    def advance(self) -> None:
        if self._frozen or self._destroyed or not self._motion or len(self._poses) < 2:
            return
        self._pose = self._rng.choice([i for i in range(len(self._poses)) if i != self._pose])
        for surface in self.surfaces:
            try:
                mapped = surface.canvas.winfo_ismapped() and is_in_active_tab(surface.canvas)
            except tk.TclError:
                continue
            if mapped and surface.offset is not None:
                surface.views = self._views(surface)
                self._draw_vectors(surface)
            else:
                surface.dirty = True


    def _settle(self, frozen: bool) -> None:
        if self._destroyed:
            return
        if frozen:
            self._frozen = True
            for surface in self.surfaces:
                try:
                    surface.canvas.itemconfigure("bd_vec", state="hidden")
                    surface.looks = [None] * len(surface.items)
                    if surface.offset is not None:
                        self._place_images(surface)
                except tk.TclError:
                    surface.forget_looks()
                surface.dirty = True
        else:
            self._frozen = False
            self._schedule_catch_up()

    def _stage_configured(self, event) -> None:
        if event.widget is not self._stage:
            return
        if not self._frozen:
            self._schedule_catch_up()

    def _schedule_catch_up(self) -> None:
        if self._catch_up_job is None and not self._destroyed:
            try:
                self._catch_up_job = self.root.after_idle(self._catch_up)
            except tk.TclError:
                pass

    def _catch_up(self) -> None:
        self._catch_up_job = None
        if self._frozen or self._destroyed:
            return
        size = self._frame_size()
        if size is None:
            return
        if size != self._size:
            self._resize(size)
        self.sync()

    def _frame_size(self):
        frame = self._stage if self._stage is not None else self.root
        try:
            width, height = frame.winfo_width(), frame.winfo_height()
        except tk.TclError:
            return None
        return (width, height) if width > 1 and height > 1 else None

    def _root_destroyed(self, event) -> None:
        if event.widget is not self.root:
            return
        self._destroyed = True
        if self._catch_up_job is not None:
            try:
                self.root.after_cancel(self._catch_up_job)
            except tk.TclError:
                pass
            self._catch_up_job = None
        if self._unlisten is not None:
            self._unlisten()
            self._unlisten = None


    def _build_base(self, size) -> None:
        width, height = size
        ramp = max(1, int(GRADIENT_ROWS * cover_scale(width, height) + .5))
        top, bottom = ui_theme.rgb(ui_theme.TOKENS["stage_top"]), ui_theme.rgb(ui_theme.TOKENS["bg"])
        runs, start, current = [], 0, None
        for row in range(min(height, ramp + 1)):
            t = row / ramp
            color = "#%02x%02x%02x" % tuple(int(a + (b - a) * t + .5) for a, b in zip(top, bottom))
            if color != current:
                if current is not None:
                    runs.append((start, row, current))
                start, current = row, color
        runs.append((start, height, current))
        self.base_runs = runs

    def _resize(self, size) -> None:
        self._size = size
        self._cover = cover_scale(*size)
        cache = getattr(self, "_size_cache", None)
        if cache is None:
            cache = self._size_cache = {}
        cached = cache.get(size)
        if cached is not None and (not self._bands or cached[1] is not None):
            self.base_runs, self.display = cached
        else:
            self._build_base(size)
            self.display = None
            if self._bands:
                try:
                    self.display = self._render_picture(size)
                except (OSError, ValueError, KeyError, IndexError, tk.TclError):
                    LOG.warning("Could not prepare the backdrop picture; showing the plain gradient", exc_info=True)
                    self._bands = []
            if len(cache) >= 6:
                cache.pop(next(iter(cache)))
            cache[size] = (self.base_runs, self.display)
        for surface in self.surfaces:
            surface.dirty = True

    def _source(self):
        width, height, rows = None, 0, []
        for index in self._bands:
            band_w, band_h, rgb = self.assets.level_rgb(index)
            if width is not None and band_w != width:
                raise ValueError("backdrop bands differ in width")
            width, height = band_w, height + band_h
            rows.append(rgb)
        return width, height, b"".join(rows)

    def _render_picture(self, size) -> tk.PhotoImage:
        width, height = size
        source_w, source_h, rgb = self._source()
        zoom = working_zoom(self._cover, self._source_scale)
        tw, th = math.ceil(width / zoom), math.ceil(height / zoom)
        map_x = source_map(tw, zoom, self._cover, self._source_scale, source_w)
        map_y = source_map(th, zoom, self._cover, self._source_scale, source_h)
        if map_x == list(range(source_w)):
            stride = 3 * source_w
            body = b"".join(rgb[row * stride:(row + 1) * stride] for row in map_y)
        else:
            body = art.stretch_rgb(rgb, source_w, source_h, tw, th, map_x, map_y)
        working = tk.PhotoImage(master=self.root, data=b"P6 %d %d 255\n" % (tw, th) + body, format="ppm")
        self.renders += 1
        if zoom == 1:
            return working
        display = tk.PhotoImage(master=self.root, width=width, height=height)
        display.tk.call(display.name, "copy", working.name, "-zoom", zoom, zoom)
        return display


    def _offset(self, canvas):
        frame = self._stage if self._stage is not None else self.root
        return (canvas.winfo_rootx() - frame.winfo_rootx(), canvas.winfo_rooty() - frame.winfo_rooty(),
                canvas.canvasx(0), canvas.canvasy(0))

    def sync(self, canvas=None, *, redraw: bool = False) -> None:
        """Keep the background aligned to the stage after a canvas moved, scrolled or changed
        (``redraw``: its open areas may have changed). Only what differs is sent to Tk."""
        if self._destroyed:
            return
        for surface in list(self.surfaces):
            if canvas is not None and surface.canvas is not canvas:
                continue
            try:
                if not surface.canvas.winfo_ismapped() or not is_in_active_tab(surface.canvas):
                    surface.dirty = True
                    continue
                offset = self._offset(surface.canvas)
            except tk.TclError:
                self.surfaces.remove(surface)
                continue
            if redraw or surface.dirty or offset != surface.offset:
                surface.offset = offset
                surface.views = self._views(surface)
                self._place_images(surface)
                self._draw_vectors(surface)

    def _views(self, surface) -> list:
        c = surface.canvas
        vx, vy, _sx, _sy = surface.offset
        rects = surface.areas() if surface.areas else [(0, 0, c.winfo_width(), c.winfo_height())]
        return [(x0 + vx, y0 + vy, x1 + vx, y1 + vy) for x0, y0, x1, y1 in rects if x1 > x0 and y1 > y0]

    def _place_images(self, surface) -> None:
        c = surface.canvas
        vx, vy, sx, sy = surface.offset
        x, y = int(round(sx - vx)), int(round(sy - vy))
        shown = self.display is not None and not self._frozen
        base, looks, runs = surface.base, surface.base_looks, self.base_runs
        created = False
        while len(base) < len(runs):
            base.append(c.create_rectangle(0, 0, 0, 0, width=0, state="hidden", tags=("bd", "bd_base")))
            looks.append(None)
            created = True
        while len(base) > len(runs):
            c.delete(base.pop())
            looks.pop()
        right = x + (self._size[0] if self._size else c.winfo_width())
        state = "hidden" if shown else "disabled"
        for index, (item, (top, bottom, color)) in enumerate(zip(base, runs)):
            old = looks[index]
            if shown and old is not None and old[2] == "hidden":
                continue
            look = ((x, y + top, right, y + bottom), color, state)
            if old == look:
                continue
            if old is None or old[0] != look[0]:
                c.coords(item, *look[0])
            if old is None or old[1:] != look[1:]:
                c.itemconfigure(item, fill=color, state=state)
            looks[index] = look
        look = ((x, y), str(self.display or ""), "disabled" if shown else "hidden")
        old = surface.pic_look
        if old != look:
            if old is None or old[0] != look[0]:
                c.coords(surface.pic, x, y)
            if old is None or old[1:] != look[1:]:
                c.itemconfigure(surface.pic, image=look[1], state=look[2])
            surface.pic_look = look
        if created:
            self._lower(c)

    def _draw_vectors(self, surface) -> None:
        if self._frozen:
            surface.dirty = True
            return
        surface.dirty = False
        c = surface.canvas
        vx, vy, sx, sy = surface.offset
        s = self._cover if self._size is not None else cover_scale(*(self._frame_size() or (DESIGN_W, DESIGN_H)))
        points = [(x * s, y * s) for x, y in self._poses[self._pose]["shard"]]
        bx0, by0, bx1, by1 = bounds(points)
        items, looks = surface.items, surface.looks
        used, created = 0, False
        for x0, y0, x1, y1 in surface.views:
            view = (x0 - 1, y0 - 1, x1 + 1, y1 + 1)
            if bx1 < view[0] or bx0 > view[2] or by1 < view[1] or by0 > view[3]:
                continue
            piece = clip_to_box(points, view)
            if not piece:
                continue
            coords = []
            for x, y in piece:
                coords += (round(x - vx + sx, 1), round(y - vy + sy, 1))
            coords = tuple(coords)
            if used < len(items):
                if looks[used] != coords:
                    c.coords(items[used], coords)
                    if looks[used] is None:
                        c.itemconfigure(items[used], state="disabled")
                    looks[used] = coords
            else:
                items.append(c.create_polygon(coords, fill=self._fill, outline="", state="disabled",
                                              tags=("bd", "bd_vec")))
                looks.append(coords)
                created = True
            used += 1
        for index in range(used, len(items)):
            if looks[index] is not None:
                c.itemconfigure(items[index], state="hidden")
                looks[index] = None
        if created:
            self._lower(c)

    @staticmethod
    def _lower(canvas) -> None:
        canvas.tag_lower("bd_vec")
        canvas.tag_lower("bd_pic")
        canvas.tag_lower("bd_base")
