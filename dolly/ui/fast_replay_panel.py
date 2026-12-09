"""Fast Replay Engine (beta) replay controls: live entity filters, loop region and stepping.

A small window opened from the Replay page while a replay runs on the stream. Every action
goes through the explicit callables in :class:`FastReplayActions`; the window only shows the
state ``refresh`` hands it, so it has no controller dependency.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
import tkinter as tk
from tkinter import ttk

from ..fast_replay import FILTERS

TITLE = "Fast Replay Engine (Beta)"
INACTIVE = "Open a replay with the Fast Replay Engine on to use these controls."


@dataclass(frozen=True)
class FastReplayActions:
    set_filter: Callable[[int], object]
    set_loop: Callable[[bool, int, int], object]
    step: Callable[[int], object]
    play_pause: Callable[[], object]
    current_tick: Callable[[], object]


def filter_mask(values) -> int:
    """The server hide mask for ``{key: bool}`` filter choices."""
    return sum(mask for key, mask, _label in FILTERS if values.get(key))


def parse_tick(text, label) -> int:
    try:
        value = int(str(text).strip())
    except ValueError:
        raise ValueError(f"{label} must be a whole replay tick.") from None
    if value < 0:
        raise ValueError(f"{label} must not be negative.")
    return value


class FastReplayPanel:
    def __init__(self, master, actions: FastReplayActions, *, on_error=None):
        self.actions = actions
        self.on_error = on_error or (lambda title, exc: None)
        window = self.window = tk.Toplevel(master)
        window.title(TITLE)
        window.resizable(False, False)
        body = ttk.Frame(window, padding=12)
        body.pack(fill="both", expand=True)
        self.status = tk.StringVar(window, value=INACTIVE)
        ttk.Label(body, textvariable=self.status, wraplength=360).grid(
            row=0, column=0, columnspan=4, sticky="w", pady=(0, 8))

        ttk.Label(body, text="Hide").grid(row=1, column=0, sticky="w")
        self.filters = {}
        self._controls = []
        for column, (key, _mask, label) in enumerate(FILTERS, start=1):
            variable = tk.BooleanVar(window, value=False)
            check = ttk.Checkbutton(body, text=label, variable=variable, command=self._filters_changed)
            check.grid(row=1, column=column, sticky="w", padx=(6, 0))
            self.filters[key] = variable
            self._controls.append(check)

        ttk.Label(body, text="Loop").grid(row=2, column=0, sticky="w", pady=(8, 0))
        self.loop_enabled = tk.BooleanVar(window, value=False)
        self.loop_in = tk.StringVar(window, value="0")
        self.loop_out = tk.StringVar(window, value="0")
        loop = ttk.Frame(body)
        loop.grid(row=2, column=1, columnspan=3, sticky="w", pady=(8, 0))
        check = ttk.Checkbutton(loop, text="On", variable=self.loop_enabled, command=self._loop_changed)
        check.grid(row=0, column=0, padx=(6, 8))
        self._controls.append(check)
        for column, (label, variable, which) in enumerate(
                (("In", self.loop_in, "in"), ("Out", self.loop_out, "out"))):
            ttk.Label(loop, text=label).grid(row=0, column=1 + column * 3, padx=(0, 4))
            entry = ttk.Entry(loop, textvariable=variable, width=9)
            entry.grid(row=0, column=2 + column * 3)
            entry.bind("<Return>", lambda _event: self._loop_changed())
            button = ttk.Button(loop, text="Set", width=4,
                                command=lambda which=which: self._set_mark(which))
            button.grid(row=0, column=3 + column * 3, padx=(4, 10))
            self._controls += [entry, button]

        transport = ttk.Frame(body)
        transport.grid(row=3, column=0, columnspan=4, sticky="w", pady=(10, 0))
        for column, (text, command) in enumerate(
                (("< 1", lambda: self._run("Step replay", self.actions.step, -1)),
                 ("Play / Pause", lambda: self._run("Play or pause replay", self.actions.play_pause)),
                 ("1 >", lambda: self._run("Step replay", self.actions.step, 1)))):
            button = ttk.Button(transport, text=text, command=command)
            button.grid(row=0, column=column, padx=(0, 6))
            self._controls.append(button)
        self._active = None
        self.refresh({"active": False})

    def _run(self, title, function, *args):
        try:
            return function(*args)
        except Exception as exc:  # noqa: BLE001 - reported to the user
            self.on_error(title, exc)
            return None

    def _filters_changed(self):
        values = {key: variable.get() for key, variable in self.filters.items()}
        self._run("Entity filters", self.actions.set_filter, filter_mask(values))

    def _loop_values(self):
        return (bool(self.loop_enabled.get()), parse_tick(self.loop_in.get(), "Loop In"),
                parse_tick(self.loop_out.get(), "Loop Out"))

    def _loop_changed(self):
        try:
            enabled, in_tick, out_tick = self._loop_values()
            if enabled and out_tick <= in_tick:
                raise ValueError("Loop Out must be after Loop In.")
        except ValueError as exc:
            self.loop_enabled.set(False)
            self.on_error("Loop region", exc)
            return
        self._run("Loop region", self.actions.set_loop, enabled, in_tick, out_tick)

    def _set_mark(self, which):
        tick = self._run("Loop region", self.actions.current_tick)
        if tick is None:
            return
        (self.loop_in if which == "in" else self.loop_out).set(str(int(tick)))
        if self.loop_enabled.get():
            self._loop_changed()

    def refresh(self, status: dict) -> None:
        """Show the controller's ``fast_replay_status()``."""
        active = bool(status.get("active"))
        if active:
            tick, total = status.get("tick"), status.get("total_ticks")
            paused = " (paused)" if status.get("paused") else ""
            where = f"tick {tick}" + (f" of {total}" if total else "") if tick is not None else "starting"
            text = f"Streaming the replay: {where}{paused}."
            if status.get("exporting"):
                text += " Lock-step export running."
        else:
            reason = status.get("reason")
            text = INACTIVE + (f" Last attempt: {reason}" if reason else "")
        if self.status.get() != text:
            self.status.set(text)
        if active != self._active:
            self._active = active
            for control in self._controls:
                control.state(["!disabled"] if active else ["disabled"])
        if active:
            mask = int(status.get("hide_mask") or 0)
            for key, bit, _label in FILTERS:
                if self.filters[key].get() != bool(mask & bit):
                    self.filters[key].set(bool(mask & bit))
            if self.loop_enabled.get() != bool(status.get("loop_enabled")):
                self.loop_enabled.set(bool(status.get("loop_enabled")))

    def exists(self) -> bool:
        try:
            return bool(self.window.winfo_exists())
        except tk.TclError:
            return False

    def show(self) -> None:
        self.window.deiconify()
        self.window.lift()
        self.window.focus_set()

    def destroy(self) -> None:
        try:
            self.window.destroy()
        except tk.TclError:
            pass
