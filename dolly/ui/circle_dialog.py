"""Desktop controls for the Circle camera tool."""
from __future__ import annotations

import math
import tkinter as tk
from dataclasses import fields
from tkinter import simpledialog, ttk

from .. import ui_theme
from ..circle_path import Circle, circle_duration
from . import shot_commands
from .chrome import style_title_bar
from .question_dialog import restoring_grab
from .scale import px, ui_scale


class _CircleDialog(simpledialog.Dialog):
    def __init__(self, parent, project, initial):
        self.project = project
        self.initial = initial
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
            ttk.Label(form, text=label).grid(row=6, column=column, sticky="w",
                                            padx=px(scale, (8, 8)), pady=px(scale, 4))
            ttk.Combobox(form, textvariable=variable, values=choices, state="readonly", width=14).grid(
                row=6, column=column + 1, sticky="ew")
        ttk.Label(form, text="Leave Radius Y empty to use Radius X. The camera faces the center.",
                  style="Muted.TLabel", wraplength=px(scale, 400)).grid(
                      row=7, column=0, columnspan=4, sticky="w", pady=px(scale, (10, 0)))
        self.error = tk.StringVar(self)
        ttk.Label(form, textvariable=self.error, foreground=ui_theme.TOKENS["warn"],
                  wraplength=px(scale, 400)).grid(row=8, column=0, columnspan=4, sticky="w")

        for name in ("start", "end", "turns", "speed"):
            self.values[name].trace_add("write", lambda *_, name=name: self._sync_speed(name))
        self.mode.trace_add("write", lambda *_: self._sync_speed())
        self._sync_speed()
        self.entries["start"].selection_range(0, tk.END)
        return self.entries["start"]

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

    def validate(self):
        try:
            spec = Circle(**{field.name: self._number(field.name) for field in fields(Circle)
                             if field.name not in ("clockwise", "radius_y")},
                          radius_y=self._number("radius_y") if self.values["radius_y"].get().strip() else None,
                          clockwise=self.direction.get() == "Clockwise")
            self.result = (*shot_commands.create_circle(self.project, spec), spec)
        except ValueError as exc:
            self.error.set(str(exc))
            return False
        return True


def ask_circle(parent, project, start, *, pose=None, initial=None):
    """Open the tool with the initial camera position on the orbit."""
    if initial is not None:
        with restoring_grab(parent):
            return _CircleDialog(parent, project, initial).result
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
        return _CircleDialog(parent, project, initial).result
