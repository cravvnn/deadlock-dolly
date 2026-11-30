"""Desktop controls for the Circle camera tool."""
from __future__ import annotations

import math
import tkinter as tk
from dataclasses import fields
from time import monotonic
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
        self.preview_spec = None
        self.animation_job = None
        self.preview_started = monotonic()
        self.syncing_slider = False
        self.undo_job = None
        self.dragging_slider = False
        self.restoring = False
        self.updating_radii = False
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
        self.link_radii = tk.BooleanVar(self, value=True)
        self.radius_ratio = (self.initial.radius_y or self.initial.radius) / self.initial.radius
        self.entries = {}
        self.sliders = {}
        span = max(1000, self.initial.radius, self.initial.radius_y or 0)
        time_end = max(30, self.project.duration, self.initial.end + 15)
        bounds = {
            "start": (0, time_end), "end": (0, time_end),
            "turns": (.01, max(10, self.initial.turns)),
            "speed": (.01, max(4, self.initial.turns / (self.initial.end - self.initial.start))),
            "radius": (1, max(1000, self.initial.radius * 2)),
            "radius_y": (1, max(1000, (self.initial.radius_y or self.initial.radius) * 2)),
        }
        for name in ("center_x", "center_y", "center_z", "height"):
            reference = getattr(self.initial, name)
            bounds[name] = (reference - span, reference + span)
        form.columnconfigure((1, 4), weight=1, minsize=px(scale, 85))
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
                column *= 3
                ttk.Label(form, text=label).grid(row=row, column=column, sticky="w",
                                                padx=px(scale, (8, 8)), pady=px(scale, 4))
                low, high = bounds.get(name, (-180, 180))
                slider = self.sliders[name] = ttk.Scale(form, from_=low, to=high,
                    command=lambda value, name=name: self._slide(name, value))
                slider.grid(row=row, column=column + 1, sticky="ew", padx=px(scale, (0, 5)))
                slider.bind("<ButtonPress-1>", self._begin_drag, add="+")
                slider.bind("<ButtonRelease-1>", self._end_drag, add="+")
                entry = self.entries[name] = ttk.Entry(form, textvariable=self.values[name], width=10)
                entry.grid(row=row, column=column + 2, sticky="ew")
                self.values[name].trace_add("write", lambda *_, name=name, slider=slider:
                                            self._sync_slider(name, slider))
        ttk.Checkbutton(form, text="Link Radius X/Y", variable=self.link_radii).grid(
            row=7, column=3, columnspan=3, sticky="w", padx=px(scale, 8))
        for column, label, variable, choices in (
            (0, "Set by", self.mode, ("Turns", "Speed")),
            (3, "Direction", self.direction, ("Counterclockwise", "Clockwise")),
        ):
            ttk.Label(form, text=label).grid(row=8, column=column, sticky="w",
                                            padx=px(scale, (8, 8)), pady=px(scale, 4))
            ttk.Combobox(form, textvariable=variable, values=choices, state="readonly", width=14).grid(
                row=8, column=column + 1, columnspan=2, sticky="ew")
        ttk.Label(form, text="Blank Radius Y uses Radius X. Camera angles are offsets from center-facing aim.",
                  style="Muted.TLabel", wraplength=px(scale, 400)).grid(
                      row=9, column=0, columnspan=6, sticky="w", pady=px(scale, (10, 0)))
        self.error = tk.StringVar(self)
        ttk.Label(form, textvariable=self.error, foreground=ui_theme.TOKENS["warn"],
                  wraplength=px(scale, 400)).grid(row=10, column=0, columnspan=6, sticky="w")

        for name in ("start", "end", "turns", "speed"):
            self.values[name].trace_add("write", lambda *_, name=name: self._sync_speed(name))
        self.mode.trace_add("write", lambda *_: self._sync_speed())
        self.view = tk.Canvas(form, height=px(scale, 132), highlightthickness=0, bg=ui_theme.TOKENS["field"])
        self.view.grid(row=11, column=0, columnspan=6, sticky="ew", pady=px(scale, (8, 0)))
        self.view.bind("<Configure>", self._queue_preview)
        self.values["radius"].trace_add("write", lambda *_: self._sync_slider("radius_y", self.sliders["radius_y"]))
        for name, slider in self.sliders.items():
            self._sync_slider(name, slider)
        self._sync_speed()
        self.direction.trace_add("write", self._queue_preview)
        self.link_radii.trace_add("write", self._remember_radius_ratio)
        for name in ("radius", "radius_y"):
            self.values[name].trace_add("write", lambda *_, name=name: self._match_radius(name))
        self.undo_states = [self._draft_state()]
        for variable in self._draft_variables():
            variable.trace_add("write", self._queue_undo)
        self.entries["start"].selection_range(0, tk.END)
        return self.entries["start"]

    def _draft_variables(self):
        return (*self.values.values(), self.mode, self.direction, self.link_radii)

    def _draft_state(self):
        return (*[variable.get() for variable in self._draft_variables()], self.radius_ratio)

    def _remember_radius_ratio(self, *_):
        if self.restoring:
            return
        if not self.link_radii.get():
            if not self.values["radius_y"].get().strip():
                self.values["radius_y"].set(self.values["radius"].get())
            return
        try:
            x = self._number("radius")
            y = self._number("radius_y") if self.values["radius_y"].get().strip() else x
            if x > 0 and y > 0 and math.isfinite(y / x) and y / x > 0:
                self.radius_ratio = y / x
        except ValueError:
            pass

    def _match_radius(self, name):
        if self.restoring or self.updating_radii or not self.link_radii.get():
            return
        if not self.values["radius_y"].get().strip():
            if name == "radius_y":
                self.radius_ratio = 1.0
            return
        try:
            amount = self._number(name)
            target, value = (("radius_y", amount * self.radius_ratio) if name == "radius"
                             else ("radius", amount / self.radius_ratio))
            if value <= 0 or not math.isfinite(value):
                return
            self.updating_radii = True
            self.values[target].set(format(value, ".12g"))
        except ValueError:
            pass
        finally:
            self.updating_radii = False

    def _begin_drag(self, _event):
        self._record_undo()
        self.dragging_slider = True

    def _end_drag(self, _event):
        self.dragging_slider = False
        self._queue_undo()

    def _queue_undo(self, *_):
        if not self.restoring and not self.dragging_slider and self.undo_job is None:
            self.undo_job = self.after_idle(self._record_undo)

    def _record_undo(self):
        if self.undo_job is not None:
            self.after_cancel(self.undo_job)
            self.undo_job = None
        state = self._draft_state()
        if state != self.undo_states[-1]:
            self.undo_states.append(state)
            del self.undo_states[:-100]

    def _undo(self, _event=None):
        self._record_undo()
        if len(self.undo_states) > 1:
            self.undo_states.pop()
            self.restoring = True
            try:
                *values, self.radius_ratio = self.undo_states[-1]
                for variable, value in zip(self._draft_variables(), values):
                    variable.set(value)
                self.restoring = False
                self._sync_speed()
                self.error.set("")
                self._queue_preview()
            finally:
                self.restoring = False
        return "break"

    def _undo_shortcut(self, event):
        # Windows reports the physical Z key even when the active layout is Cyrillic.
        if event.keysym.lower() == "z" or (event.keycode == 90 and self.tk.call("tk", "windowingsystem") == "win32"):
            return self._undo(event)
        return None

    def _slide(self, name, value):
        if not self.syncing_slider and not self.sliders[name].instate(("disabled",)):
            self.values[name].set(str(round(float(value), 2 if name in ("turns", "speed") else 1)))

    def _sync_slider(self, name, slider):
        try:
            value = self._number("radius" if name == "radius_y" and not self.values[name].get().strip() else name)
            self.syncing_slider = True
            if name in ("radius", "radius_y") and float(slider.cget("to")) < value <= AUTHORED_POSITION_LIMIT:
                slider.configure(to=value)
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
        if self.animation_job is not None:
            self.after_cancel(self.animation_job)
            self.animation_job = None
        try:
            spec = self._spec()
            duration = circle_duration(spec.start, spec.end)
            (ux, uy), (vx, vy) = spec._axes()
            cx, cy, z = spec.center_x, spec.center_y, spec.center_z + spec.height
            if max(abs(cx) + math.hypot(ux, vx), abs(cy) + math.hypot(uy, vy),
                   abs(z)) > AUTHORED_POSITION_LIMIT or not 0 < spec.turns <= 57:
                raise ValueError("Invalid preview geometry")
        except ValueError:
            self.view.delete("all")
            if self.preview is not None and self.preview_spec is not None:
                self.preview(None)
            self.preview_spec = None
            return
        angle = math.remainder(spec.angle, 360)
        sweep = (-1 if spec.clockwise else 1) * 360 * spec.turns
        rotation = math.remainder(spec.rotation, 360)
        points, keys = [], []
        publish = self.preview is not None and self.preview_spec != spec
        def at(phase):
            theta = math.radians(phase)
            cosine, sine = math.cos(theta), math.sin(theta)
            return ux * cosine + vx * sine, uy * cosine + vy * sine

        # Consecutive laps overlap on screen. Publish one lap of geometry;
        # the animated marker still follows the full authored duration and sweep.
        guide_turns = min(1.0, spec.turns)
        guide_duration = duration * guide_turns / spec.turns
        guide_sweep = math.copysign(360 * guide_turns, sweep)
        segments = max(4, math.ceil(72 * guide_turns))
        for i in range(segments + 1):
            fraction = i / segments
            phase = angle + guide_sweep * fraction
            x, y = at(phase)
            points.append((x, y))
            if publish:
                pitch, yaw = spec.camera_angles(x, y, yaw_reference=phase + rotation + 180)
                key_time = spec.end if i == segments and spec.turns <= 1 else spec.start + guide_duration * fraction
                keys.append(Keyframe(key_time, cx + x, cy + y, z, pitch, yaw, spec.camera_roll))
        mid_x, mid_y = self.view.winfo_width() / 2, self.view.winfo_height() / 2
        scale = max(0, min(mid_x - 7, mid_y - 7)) / max(self.initial.radius, spec.radius, spec.radius_y or 0)
        self.view.delete("all")
        self.view.create_line(*(coordinate for x, y in points for coordinate in
                                (mid_x + x * scale, mid_y - y * scale)), fill=ui_theme.TOKENS["accent"], width=2)
        self.view.create_oval(mid_x-2, mid_y-2, mid_x+2, mid_y+2, fill=ui_theme.TOKENS["text"], outline="")
        first_x, first_y = points[0]
        _, yaw = spec.camera_angles(first_x, first_y, yaw_reference=angle + rotation + 180)
        aim = math.radians(yaw)
        x, y = mid_x + first_x * scale, mid_y - first_y * scale
        self.view.create_line(x, y, x + 20 * math.cos(aim), y - 20 * math.sin(aim),
                              fill=ui_theme.TOKENS["text"], arrow=tk.LAST)
        marker = self.view.create_oval(0, 0, 0, 0, fill=ui_theme.TOKENS["accent"], outline="")

        def animate():
            # Use the dialog clock so changing a slider doesn't stop the marker.
            fraction = ((monotonic() - self.preview_started) % duration) / duration
            x, y = at(angle + sweep * fraction)
            px_x, px_y = mid_x + x * scale, mid_y - y * scale
            self.view.coords(marker, px_x - 4, px_y - 4, px_x + 4, px_y + 4)
            self.animation_job = self.after(33, animate)

        animate()
        if publish:
            self.preview(Project(interpolation="linear", keyframes=keys))
        self.preview_spec = spec

    def destroy(self):
        if self.preview_job is not None:
            self.after_cancel(self.preview_job)
        if self.animation_job is not None:
            self.after_cancel(self.animation_job)
        if self.undo_job is not None:
            self.after_cancel(self.undo_job)
        super().destroy()

    def buttonbox(self):
        dp = px(ui_scale(self), (18, 0, 18, 14))
        actions = ttk.Frame(self, padding=dp)
        actions.pack(fill="x")
        ttk.Button(actions, text="Create Circle", command=self.ok, style="Primary.TButton").pack(side="right")
        ttk.Button(actions, text="Cancel", command=self.cancel).pack(side="right", padx=(0, 8))
        ttk.Button(actions, text="Undo (Ctrl+Z)", command=self._undo).pack(side="left")
        self.bind("<Return>", self.ok)
        self.bind("<Escape>", self.cancel)
        self.bind("<Control-z>", self._undo)
        self.bind("<Control-KeyPress>", self._undo_shortcut)

    def _number(self, name):
        try:
            value = float(self.values[name].get())
            if math.isfinite(value):
                return value
        except ValueError:
            pass
        raise ValueError(f"Enter a finite number for {name.replace('_', ' ')}.")

    def _sync_speed(self, changed=None):
        if self.restoring:
            return
        by_turns = self.mode.get() == "Turns"
        derived = "speed" if by_turns else "turns"
        source = "turns" if by_turns else "speed"
        if changed == derived:
            return
        self.entries[derived].state(("readonly",))
        self.entries[source].state(("!readonly",))
        self.sliders[derived].state(("disabled",))
        self.sliders[source].state(("!disabled",))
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
