"""Desktop controls for the Circle camera tool."""
from __future__ import annotations

import math
import tkinter as tk
from dataclasses import fields
from tkinter import simpledialog, ttk

from .. import ui_theme
from ..circle_path import Circle, circle_duration
from ..path import AUTHORED_POSITION_LIMIT, Keyframe, Project
from . import shot_commands
from .chrome import style_title_bar
from .question_dialog import restoring_grab
from .scale import px, ui_scale


class _CircleDialog(simpledialog.Dialog):
    def __init__(self, parent, project, initial, preview):
        self.project = project
        self.initial = initial
        self.preview = preview
        self.preview_job = None
        self.syncing_slider = False
        super().__init__(parent, title="Circle camera path")

    def body(self, master):
        self.configure(bg=ui_theme.TOKENS["bg"])
        master.configure(bg=ui_theme.TOKENS["bg"])
        style_title_bar(self)
        scale = ui_scale(self)
        form = ttk.Frame(master, padding=px(scale, (18, 12, 18, 8)))
        form.pack(fill="both", expand=True)
        self.values = {field.name: tk.StringVar(self, value=str(getattr(self.initial, field.name)
                       if getattr(self.initial, field.name) is not None else ""))
                       for field in fields(Circle) if field.name != "clockwise"}
        self.values["speed"] = tk.StringVar(self)
        self.mode = tk.StringVar(self, value="Turns")
        self.direction = tk.StringVar(self, value="Clockwise" if self.initial.clockwise else "Counterclockwise")
        self.entries = {}
        for row, pair in enumerate((
            (("start", "Start (shot s)"), ("end", "End (shot s)")),
            (("turns", "Turns"), ("speed", "Speed (turns/s)")),
            (("center_x", "Center X"), ("center_y", "Center Y")),
            (("center_z", "Center Z"), ("height", "Height offset")),
            (("radius", "Radius X"), ("radius_y", "Radius Y")),
            (("angle", "Start angle (°)"), ("rotation", "Axis rotation (°)")),
            (("camera_yaw", "Camera yaw (°)"), ("camera_pitch", "Camera pitch (°)")),
            (("camera_roll", "Camera roll (°)"),),
        )):
            for column, (name, label) in enumerate(pair):
                ttk.Label(form, text=label).grid(row=row, column=2 * column, sticky="w",
                                                padx=px(scale, (8, 8)), pady=px(scale, 4))
                entry = self.entries[name] = ttk.Entry(form, textvariable=self.values[name], width=16)
                entry.grid(row=row, column=2 * column + 1, sticky="ew")
        for column, label, variable, choices in (
            (0, "Set by", self.mode, ("Turns", "Speed")),
            (2, "Direction", self.direction, ("Counterclockwise", "Clockwise")),
        ):
            ttk.Label(form, text=label).grid(row=8, column=column, sticky="w",
                                            padx=px(scale, (8, 8)), pady=px(scale, 4))
            ttk.Combobox(form, textvariable=variable, values=choices, state="readonly", width=14).grid(
                row=8, column=column + 1, sticky="ew")
        ttk.Label(form, text="Blank Radius Y uses Radius X. Camera angles are offsets from center-facing aim.",
                  style="Muted.TLabel", wraplength=px(scale, 400)).grid(
                      row=9, column=0, columnspan=4, sticky="w", pady=px(scale, (10, 0)))
        self.error = tk.StringVar(self)
        ttk.Label(form, textvariable=self.error, foreground=ui_theme.TOKENS["warn"],
                  wraplength=px(scale, 400)).grid(row=10, column=0, columnspan=4, sticky="w")

        for name in ("start", "end", "turns", "speed"):
            self.values[name].trace_add("write", lambda *_, name=name: self._sync_speed(name))
        self.mode.trace_add("write", lambda *_: self._sync_speed())
        self._sync_speed()
        controls = ttk.Frame(form)
        controls.grid(row=11, column=0, columnspan=4, sticky="ew", pady=px(scale, (6, 0)))
        controls.columnconfigure((0, 1, 2), weight=1, uniform="sliders")
        span = max(1000, self.initial.radius, self.initial.radius_y or 0)
        for index, (name, label, low, high) in enumerate((
            ("radius", "Radius X", 1, max(1000, self.initial.radius * 2)),
            ("radius_y", "Radius Y", 1, max(1000, (self.initial.radius_y or self.initial.radius) * 2)),
            ("rotation", "Axis rotation", -180, 180),
            *((name, label, getattr(self.initial, name) - span, getattr(self.initial, name) + span)
              for name, label in (("center_x", "Center X"), ("center_y", "Center Y"), ("center_z", "Center Z"))),
            ("camera_yaw", "Camera yaw", -180, 180),
            ("camera_pitch", "Camera pitch", -180, 180),
            ("camera_roll", "Camera roll", -180, 180),
        )):
            row, column = divmod(index, 3)
            ttk.Label(controls, text=label).grid(row=row * 2, column=column, sticky="w")
            slider = ttk.Scale(controls, from_=low, to=high)
            slider.set(float(self.values[name].get() or self.initial.radius))
            slider.configure(command=lambda value, name=name: self._slide(name, value))
            slider.grid(row=row * 2 + 1, column=column, sticky="ew", padx=px(scale, (0, 8)))
            self.values[name].trace_add("write", lambda *_, name=name, slider=slider:
                                        self._sync_slider(name, slider))
            if name == "radius_y":
                self.values["radius"].trace_add("write", lambda *_, slider=slider:
                                                self._sync_slider("radius_y", slider))
        self.view = tk.Canvas(form, height=px(scale, 132), highlightthickness=0, bg=ui_theme.TOKENS["field"])
        self.view.grid(row=12, column=0, columnspan=4, sticky="ew", pady=px(scale, (8, 0)))
        self.view.bind("<Configure>", self._queue_preview)
        for name in ("angle", "height", "turns"):
            self.values[name].trace_add("write", self._queue_preview)
        self.direction.trace_add("write", self._queue_preview)
        self.entries["start"].selection_range(0, tk.END)
        return self.entries["start"]

    def _slide(self, name, value):
        if not self.syncing_slider:
            self.values[name].set(str(round(float(value), 1)))

    def _sync_slider(self, name, slider):
        try:
            value = self._number("radius" if name == "radius_y" and not self.values[name].get().strip() else name)
            self.syncing_slider = True
            slider.set(value)
        except ValueError:
            pass
        finally:
            self.syncing_slider = False
        self._queue_preview()

    def _queue_preview(self, *_):
        if self.preview_job is None:
            self.preview_job = self.after(33, self._draw_preview)

    def _draw_preview(self):
        self.preview_job = None
        try:
            spec = self._spec()
            (ux, uy), (vx, vy) = spec._axes()
            cx, cy, z = spec.center_x, spec.center_y, spec.center_z + spec.height
            if max(abs(cx) + math.hypot(ux, vx), abs(cy) + math.hypot(uy, vy),
                   abs(z)) > AUTHORED_POSITION_LIMIT or spec.turns <= 0:
                raise ValueError("Invalid preview geometry")
        except ValueError:
            self.view.delete("all")
            if self.preview is not None:
                self.preview(None)
            return
        angle = math.remainder(spec.angle, 360)
        sweep = (-1 if spec.clockwise else 1) * 360 * min(spec.turns, 1)
        rotation = math.remainder(spec.rotation, 360)
        points, keys = [], []
        for i in range(73):
            phase = angle + sweep * i / 72
            cosine, sine = math.cos(math.radians(phase)), math.sin(math.radians(phase))
            x, y = ux * cosine + vx * sine, uy * cosine + vy * sine
            pitch, yaw = spec.camera_angles(x, y, yaw_reference=phase + rotation + 180)
            points.append((x, y))
            keys.append(Keyframe(i / 72, cx + x, cy + y, z, pitch, yaw, spec.camera_roll))
        mid_x, mid_y = self.view.winfo_width() / 2, self.view.winfo_height() / 2
        scale = max(0, min(mid_x - 7, mid_y - 7)) / max(self.initial.radius, spec.radius, spec.radius_y or 0)
        self.view.delete("all")
        self.view.create_line(*(coordinate for x, y in points for coordinate in
                                (mid_x + x * scale, mid_y - y * scale)), fill=ui_theme.TOKENS["accent"], width=2)
        self.view.create_oval(mid_x-2, mid_y-2, mid_x+2, mid_y+2, fill=ui_theme.TOKENS["text"], outline="")
        first_x, first_y = points[0]
        aim = math.radians(keys[0].yaw)
        x, y = mid_x + first_x * scale, mid_y - first_y * scale
        self.view.create_line(x, y, x + 20 * math.cos(aim), y - 20 * math.sin(aim),
                              fill=ui_theme.TOKENS["text"], arrow=tk.LAST)
        if self.preview is not None:
            self.preview(Project(interpolation="linear", keyframes=keys))

    def destroy(self):
        if self.preview_job is not None:
            self.after_cancel(self.preview_job)
        super().destroy()

    def buttonbox(self):
        dp = px(ui_scale(self), (18, 0, 18, 14))
        actions = ttk.Frame(self, padding=dp)
        actions.pack(fill="x")
        ttk.Button(actions, text="Create Circle", command=self.ok, style="Primary.TButton").pack(side="right")
        ttk.Button(actions, text="Cancel", command=self.cancel).pack(side="right", padx=(0, 8))
        self.bind("<Return>", self.ok)
        self.bind("<Escape>", self.cancel)

    def _number(self, name):
        try:
            value = float(self.values[name].get())
            if math.isfinite(value):
                return value
        except ValueError:
            pass
        raise ValueError(f"Enter a finite number for {name.replace('_', ' ')}.")

    def _sync_speed(self, changed=None):
        by_turns = self.mode.get() == "Turns"
        derived = "speed" if by_turns else "turns"
        source = "turns" if by_turns else "speed"
        if changed == derived:
            return
        self.entries[derived].state(("readonly",))
        self.entries[source].state(("!readonly",))
        try:
            duration = circle_duration(self._number("start"), self._number("end"))
            amount = self._number(source)
            result = amount / duration if by_turns else amount * duration
            text = repr(result) if math.isfinite(result) else ""
        except ValueError:
            text = ""
        self.values[derived].set(text)

    def _spec(self):
        return Circle(**{field.name: self._number(field.name) for field in fields(Circle)
                             if field.name not in ("clockwise", "radius_y")},
                          radius_y=self._number("radius_y") if self.values["radius_y"].get().strip() else None,
                          clockwise=self.direction.get() == "Clockwise")

    def validate(self):
        try:
            spec = self._spec()
            self.result = (*shot_commands.create_circle(self.project, spec), spec)
        except ValueError as exc:
            self.error.set(str(exc))
            return False
        return True


def ask_circle(parent, project, start, *, pose=None, initial=None, preview=None):
    """Open the tool with the initial camera position on the orbit."""
    if initial is not None:
        with restoring_grab(parent):
            return _CircleDialog(parent, project, initial, preview).result
    radius = 200.0
    if pose is None:
        pose = project.evaluate(start) if project.keyframes else dict.fromkeys(("x", "y", "z", "yaw"), 0.0)
    yaw = math.remainder(pose["yaw"], 360)
    heading = math.radians(yaw)
    initial = Circle(start, start + 4, 1.0,
                     round(pose["x"] + radius * math.cos(heading), 6),
                     round(pose["y"] + radius * math.sin(heading), 6),
                     round(pose["z"], 6), radius, 0.0, round(yaw + 180, 6), False)
    with restoring_grab(parent):
        return _CircleDialog(parent, project, initial, preview).result
