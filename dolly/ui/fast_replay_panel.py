"""Live replay controls: entity filters, loop region and tick stepping.

A small window opened from the Replay page while a replay runs on the stream. Every action
goes through the explicit callables in :class:`FastReplayActions`; the window only shows the
state ``refresh`` hands it, so it has no controller dependency.

The window wears the page kit: a ``bg`` backdrop, a page-title header with a live status
dot, and two rounded ``panel`` cards (Playback & filters, Workspace) holding ``Kit.*``
fields and checkboxes and canvas-drawn :class:`~dolly.ui.kit_controls.KitButton` s.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
import tkinter as tk
from tkinter import ttk

from .. import ui_theme
from ..fast_replay import FILTERS
from . import art, fonts, kit_fields, kit_styles
from .chrome import style_title_bar
from .kit_controls import KitButton
from .scale import hairline, px, ui_scale

TITLE = "Replay Controls"
INACTIVE = "Open a replay in Native mode to use live replay controls."
# After F9 on the stream hands the replay to Deadlock's own timeline (classic mode).
CLASSIC_F9 = "Native F9 session: the real replay runs classically for Deadlock's own timeline."
RETURN_TO_STREAM = "Return to Fast Stream"

CARD_RADIUS = 8       # design px: the kit's card corner
FIELD_RADIUS = 6      # design px: recessed list / notes plates
CARD_PAD = 18         # design px inside a card
OUTER_PAD = 20        # design px around the window content
CARD_GAP = 12         # design px between cards
CONTENT_WIDTH = 452   # design px: the cards' minimum outer width


@dataclass(frozen=True)
class FastReplayActions:
    set_filter: Callable[[int], object]
    set_loop: Callable[[bool, int, int], object]
    step: Callable[[int], object]
    play_pause: Callable[[], object]
    current_tick: Callable[[], object]
    seek_tick: "Callable[[int], object] | None" = None
    add_marker: "Callable[[int, str], object] | None" = None
    remove_marker: "Callable[[int], object] | None" = None
    save_notes: "Callable[[str], object] | None" = None
    # Leaves a Native F9 session for the stream again at the current tick.
    return_to_fast_stream: "Callable[[], object] | None" = None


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


def _grouped(value) -> str:
    """``112181`` -> ``"112,181"``; anything not a whole number is shown as is."""
    try:
        return f"{int(value):,}"
    except (TypeError, ValueError):
        return str(value)


class _Plate(tk.Canvas):
    """A rounded plate (``fill`` with an optional 1 px ``outline``) drawn on a canvas over ``surface``.

    ``body`` is a ``tk.Frame`` in ``fill`` held ``pad`` px inside the plate; the plate
    follows the canvas size and :meth:`fit` sizes the canvas to the body's request.
    The anti-aliased corners are :func:`art.corner_rgba` stamps; straight edges and
    the fill are native canvas rectangles, so nothing is ever tiled or stretched.
    """

    def __init__(self, parent, *, fill, outline=None, surface, radius, pad):
        super().__init__(parent, background=surface, highlightthickness=0, borderwidth=0, takefocus=0,
                         width=1, height=1)
        self.fill, self.outline = fill, outline
        self.radius, self.pad = max(1, radius), pad
        self.line = 1
        self.body = tk.Frame(self, background=fill, borderwidth=0, highlightthickness=0, takefocus=0)
        self._window = self.create_window(pad, pad, window=self.body, anchor="nw")
        self._size = None
        self.bind("<Configure>", self._configured, add="+")

    def fit(self, width=None) -> None:
        self.body.update_idletasks()
        w = max(width or 0, self.body.winfo_reqwidth() + 2 * self.pad)
        h = self.body.winfo_reqheight() + 2 * self.pad
        self.configure(width=w, height=h)

    def _configured(self, event):
        size = (event.width, event.height)
        if size == self._size:
            return
        self._size = size
        w, h = size
        self.itemconfigure(self._window, width=max(1, w - 2 * self.pad), height=max(1, h - 2 * self.pad))
        self._draw(w, h)

    def _draw(self, w, h):
        self.delete("plate")
        r, line, fill, edge = min(self.radius, w // 2, h // 2), self.line, self.fill, self.outline
        if r < 1:
            return
        self.create_rectangle(0, r, w, h - r, fill=fill, outline="", width=0, tags="plate")
        self.create_rectangle(r, 0, w - r, h, fill=fill, outline="", width=0, tags="plate")
        if edge:
            for box in ((r, 0, w - r, line), (r, h - line, w - r, h),
                        (0, r, line, h - r), (w - line, r, w, h - r)):
                self.create_rectangle(*box, fill=edge, outline="", width=0, tags="plate")
        for which, x, y in (("nw", 0, 0), ("ne", w - r, 0), ("sw", 0, h - r), ("se", w - r, h - r)):
            image = art.corner_rgba(self, r, fill, edge, which)
            self.create_image(x, y, image=image, anchor="nw", tags="plate")
        self.tag_lower("plate")


class FastReplayPanel:
    def __init__(self, master, actions: FastReplayActions, *, on_error=None):
        self.actions = actions
        self.on_error = on_error or (lambda title, exc: None)
        t = ui_theme.TOKENS
        bg, panel, field = t["bg"], t["panel"], t["field"]
        window = self.window = tk.Toplevel(master)
        window.title(TITLE)
        window.resizable(False, False)
        window.configure(bg=bg)
        style_title_bar(window)
        try:
            kit_styles.install(window.winfo_toplevel())   # the Kit.* styles, inside DollyApp or standalone
        except tk.TclError:
            pass
        # Closing from the title bar flushes unsaved notes first.
        window.protocol("WM_DELETE_WINDOW", self._on_close)
        s = self.scale = ui_scale(window)
        dp = lambda value: px(s, value)  # noqa: E731
        title_font = fonts.font(window, "page_title")
        card_font = fonts.font(window, "card_title")
        body_font = fonts.font(window, "body")
        small_font = fonts.font(window, "small")

        def label(parent, text="", *, tone="muted", font=body_font, surface=panel, **options):
            return tk.Label(parent, text=text, font=font, foreground=t[tone], background=surface,
                            borderwidth=0, highlightthickness=0, padx=0, pady=0, **options)

        def hairline_rule(parent):
            return tk.Frame(parent, background=t["edge"], height=hairline(s), borderwidth=0, highlightthickness=0)

        content = tk.Frame(window, background=bg, borderwidth=0, highlightthickness=0)
        content.pack(fill="both", expand=True, padx=dp(OUTER_PAD), pady=dp(OUTER_PAD))
        content.columnconfigure(0, weight=1)

        # Header: the page title, and beneath it a status dot + the live status line.
        label(content, TITLE, tone="text", font=title_font, surface=bg).grid(row=0, column=0, sticky="w")
        status_row = tk.Frame(content, background=bg, borderwidth=0, highlightthickness=0)
        status_row.grid(row=1, column=0, sticky="ew", pady=(dp(6), dp(16)))
        dot = dp(8)
        self._dot = tk.Canvas(status_row, width=dot, height=dot, background=bg, highlightthickness=0,
                              borderwidth=0, takefocus=0)
        self._dot.pack(side="left", padx=(0, dp(8)))
        self._dot_item = self._dot.create_image(0, 0, anchor="nw")
        self._dot_tone = None
        self.status = tk.StringVar(window, value=INACTIVE)
        self._status_label = label(status_row, textvariable=self.status, surface=bg, justify="left", anchor="w")
        self._status_label.pack(side="left", fill="x", expand=True)
        # Shown only in a Native F9 session while the stream is enabled.
        self._return_button = None
        if actions.return_to_fast_stream is not None:
            self._return_button = KitButton(
                status_row, text=RETURN_TO_STREAM, kind="secondary", width=170, surface=bg,
                command=lambda: self._run(RETURN_TO_STREAM, self.actions.return_to_fast_stream))
        self._return_visible = False

        # Card 1: Playback & filters.
        self._playback_card = _Plate(content, fill=panel, outline=t["card_edge"], surface=bg,
                                     radius=dp(CARD_RADIUS), pad=dp(CARD_PAD))
        self._playback_card.grid(row=2, column=0, sticky="ew")
        card = self._playback_card.body
        card.columnconfigure(0, weight=1)
        head = tk.Frame(card, background=panel)
        head.grid(row=0, column=0, sticky="ew")
        label(head, "Playback & filters", tone="text", font=card_font).pack(side="left")
        self._playback_tag = label(head, "Inactive", tone="dim", font=small_font)
        self._playback_tag.pack(side="right")

        self.filters = {}
        self._controls = []
        transport = tk.Frame(card, background=panel)
        transport.grid(row=1, column=0, sticky="w", pady=(dp(14), 0))
        for text, command, kind, width in (
                ("− 1 tick", lambda: self._run("Step replay", self.actions.step, -1), "secondary", 84),
                ("Play / Pause", lambda: self._run("Play or pause replay", self.actions.play_pause), "primary", 124),
                ("+ 1 tick", lambda: self._run("Step replay", self.actions.step, 1), "secondary", 84)):
            button = KitButton(transport, text=text, command=command, kind=kind, width=width, surface=panel)
            button.pack(side="left", padx=(0, dp(8)))
            self._controls.append(button)

        hairline_rule(card).grid(row=2, column=0, sticky="ew", pady=dp(14))

        hide = tk.Frame(card, background=panel)
        hide.grid(row=3, column=0, sticky="w")
        label(hide, "Hide", width=5, anchor="w").pack(side="left")
        for key, _mask, text in FILTERS:
            variable = tk.BooleanVar(window, value=False)
            check = _check(hide, text, variable, self._filters_changed)
            check.pack(side="left", padx=(dp(4), dp(18)))
            self.filters[key] = variable
            self._controls.append(check)
        # The transport and entity filters need the live stream; the loop,
        # bookmarks and notes (the replay workspace) also work on a classic replay.
        self._stream_control_count = len(self._controls)

        self.loop_enabled = tk.BooleanVar(window, value=False)
        # Empty while a loop point is unset.
        self.loop_in = tk.StringVar(window, value="")
        self.loop_out = tk.StringVar(window, value="")
        loop = tk.Frame(card, background=panel)
        loop.grid(row=4, column=0, sticky="w", pady=(dp(12), 0))
        label(loop, "Loop", width=5, anchor="w").pack(side="left")
        check = _check(loop, "On", self.loop_enabled, self._loop_changed)
        check.pack(side="left", padx=(dp(4), dp(18)))
        self._controls.append(check)
        loop_entries = []
        for text, variable, which in (("In", self.loop_in, "in"), ("Out", self.loop_out, "out")):
            label(loop, text).pack(side="left", padx=(0, dp(8)))
            entry = _entry(loop, variable, width=8)
            entry.pack(side="left")
            entry.bind("<Return>", lambda _event: self._loop_changed())
            button = KitButton(loop, text="Set", command=lambda which=which: self._set_mark(which),
                               kind="secondary", width=44, surface=panel)
            button.pack(side="left", padx=(dp(6), dp(16) if which == "in" else 0))
            self._controls += [entry, button]
            loop_entries.append(entry)
        # Only a focused In / Out entry holds off the status sync.
        self._loop_entries = tuple(loop_entries)
        # The last loop In / Out the status reported: a disabled loop syncs
        # only a changed value, so a freshly Set mark survives the refresh.
        self._synced_loop: tuple = (None, None)

        # Card 2: the per-demo workspace sidecar, tick bookmarks & notes (B-12).
        self._workspace_card = _Plate(content, fill=panel, outline=t["card_edge"], surface=bg,
                                      radius=dp(CARD_RADIUS), pad=dp(CARD_PAD))
        self._workspace_card.grid(row=3, column=0, sticky="ew", pady=(dp(CARD_GAP), 0))
        card = self._workspace_card.body
        card.columnconfigure(0, weight=1)
        head = tk.Frame(card, background=panel)
        head.grid(row=0, column=0, sticky="ew")
        label(head, "Workspace", tone="text", font=card_font).pack(side="left")
        label(head, "Saved beside .dem", tone="dim", font=small_font).pack(side="right")

        mark_bar = tk.Frame(card, background=panel)
        mark_bar.grid(row=1, column=0, sticky="ew", pady=(dp(14), 0))
        self.marker_label = tk.StringVar(window, value="")
        mark_entry = _entry(mark_bar, self.marker_label, width=16)
        mark_entry.pack(side="left", fill="x", expand=True)
        mark_entry.bind("<Return>", lambda _event: self._add_marker())
        self._marker_placeholder = None
        try:
            self._marker_placeholder = kit_fields.placeholder(mark_entry, self.marker_label, "Bookmark label…")
        except tk.TclError:
            pass
        self._mark_entry = mark_entry
        add_btn = KitButton(mark_bar, text="+ Mark", command=self._add_marker, kind="primary", width=72,
                            surface=panel)
        add_btn.pack(side="left", padx=(dp(8), 0))
        jump_btn = KitButton(mark_bar, text="Jump", command=self._jump_marker, kind="secondary", width=58,
                             surface=panel)
        jump_btn.pack(side="left", padx=(dp(6), 0))
        del_btn = KitButton(mark_bar, text="Delete", command=self._remove_marker, kind="quiet", surface=panel)
        del_btn.pack(side="left", padx=(dp(12), dp(2)))
        self._controls += [mark_entry, add_btn, jump_btn, del_btn]

        self._markers: list[dict] = []
        selected = t["selected"]
        text_fg = t["text"]
        self._marker_plate = _Plate(card, fill=field, surface=panel, radius=dp(FIELD_RADIUS), pad=dp(8))
        self._marker_plate.grid(row=2, column=0, sticky="ew", pady=(dp(10), 0))
        self.marker_list = tk.Listbox(
            self._marker_plate.body, height=4, width=40, exportselection=False, activestyle="none",
            bg=field, fg=text_fg, selectbackground=selected, selectforeground=text_fg,
            disabledforeground=t["dim"], highlightthickness=0, relief="flat", borderwidth=0, font=body_font,
        )
        self.marker_list.pack(fill="both", expand=True)
        self.marker_list.bind("<Double-Button-1>", lambda _event: self._jump_marker())
        self._marker_hint = tk.Label(self._marker_plate.body, text="No bookmarks yet — + Mark saves the current tick.",
                                     font=body_font, foreground=t["dim"], background=field, borderwidth=0)

        label(card, "Notes").grid(row=3, column=0, sticky="w", pady=(dp(12), dp(6)))
        self._notes_plate = _Plate(card, fill=field, surface=panel, radius=dp(FIELD_RADIUS), pad=dp(10))
        self._notes_plate.grid(row=4, column=0, sticky="ew")
        self.notes_text = tk.Text(
            self._notes_plate.body, height=3, width=40, wrap="word",
            bg=field, fg=text_fg, insertbackground=text_fg,
            selectbackground=selected, selectforeground=text_fg,
            highlightthickness=0, relief="flat", borderwidth=0, font=body_font, padx=0, pady=0,
        )
        self.notes_text.pack(fill="both", expand=True)
        self.notes_text.bind("<FocusOut>", lambda _event: self._save_notes())
        self._last_notes = ""
        self._active = None
        self._editable = None
        self._fit()
        self.refresh({"active": False})

    def _fit(self):
        """Size both cards to one width (the wider request, at least ``CONTENT_WIDTH``)."""
        for plate in (self._marker_plate, self._notes_plate):
            plate.fit()
        self.window.update_idletasks()
        width = max(px(self.scale, CONTENT_WIDTH),
                    *(card.body.winfo_reqwidth() + 2 * card.pad
                      for card in (self._playback_card, self._workspace_card)))
        for card in (self._playback_card, self._workspace_card):
            card.fit(width)
        self._status_label.configure(wraplength=max(1, width - px(self.scale, 16)))

    def _set_dot(self, tone):
        if tone == self._dot_tone:
            return
        self._dot_tone = tone
        image = art.dot_rgba(self._dot, int(self._dot.cget("width")), ui_theme.TOKENS[tone])
        self._dot.itemconfigure(self._dot_item, image=image)

    def _sync_marker_hint(self):
        if self.marker_list.size() == 0:
            self._marker_hint.place(relx=.5, rely=.5, anchor="center")
        else:
            self._marker_hint.place_forget()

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
        def tick(text, label):
            return 0 if not str(text).strip() else parse_tick(text, label)
        return (bool(self.loop_enabled.get()), tick(self.loop_in.get(), "Loop In"),
                tick(self.loop_out.get(), "Loop Out"))

    def _loop_changed(self):
        if not self._editable:
            return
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

    def _add_marker(self):
        if not self._editable or self.actions.add_marker is None:
            return
        tick = self._run("Bookmark", self.actions.current_tick)
        if tick is None:
            return
        label = self.marker_label.get().strip()
        self.marker_label.set("")
        self._run("Bookmark", self.actions.add_marker, int(tick), label)

    def _selected_marker_tick(self):
        sel = self.marker_list.curselection()
        if not sel:
            return None
        idx = int(sel[0])
        if 0 <= idx < len(self._markers):
            return int(self._markers[idx]["tick"])
        return None

    def _jump_marker(self):
        tick = self._selected_marker_tick()
        if tick is None or self.actions.seek_tick is None:
            return
        self._run("Jump to bookmark", self.actions.seek_tick, tick)

    def _remove_marker(self):
        tick = self._selected_marker_tick()
        if tick is None or self.actions.remove_marker is None:
            return
        self._run("Remove bookmark", self.actions.remove_marker, tick)

    def _save_notes(self):
        if self.actions.save_notes is None or not self._editable:
            return
        text = self.notes_text.get("1.0", "end-1c")
        if text != self._last_notes:
            self._last_notes = text
            self._run("Replay notes", self.actions.save_notes, text)

    def _clear_workspace(self):
        """Drop the previous replay's bookmarks and notes from the window."""
        self._markers = []
        self._last_notes = ""
        self._synced_loop = (None, None)
        self.marker_list.configure(state="normal")
        self.marker_list.delete(0, "end")
        self.notes_text.configure(state="normal")
        self.notes_text.delete("1.0", "end")
        self._sync_marker_hint()

    def _focused(self):
        try:
            return self.window.focus_get()
        except (KeyError, tk.TclError):
            return None

    def _on_close(self):
        self.destroy()

    def refresh(self, status: dict) -> None:
        """Show the controller's ``fast_replay_status()``."""
        active = bool(status.get("active"))
        if active:
            tick, total = status.get("tick"), status.get("total_ticks")
            paused, exporting = bool(status.get("paused")), bool(status.get("exporting"))
            if tick is None:
                text = "Starting the replay stream…"
            else:
                text = f"Tick {_grouped(tick)}" + (f" / {_grouped(total)}" if total else "")
                text += " · Paused" if paused else " · Playing"
            if exporting:
                text += " · Lock-step export running"
            tone = "warn" if paused or exporting else "status_busy"
            tag = "Exporting" if exporting else "Paused" if paused else "Live stream"
        elif status.get("classic_f9"):
            tick = status.get("handoff_tick")
            text = CLASSIC_F9 + (f" Opened at tick {_grouped(tick)}." if tick is not None else "")
            tone, tag = "warn", "Native F9"
        else:
            reason = status.get("reason")
            text = INACTIVE + (f" Last attempt: {reason}" if reason else "")
            tone, tag = "dim", "Inactive"
        self._sync_return_button(bool(status.get("can_return")) and not active)
        if self.status.get() != text:
            self.status.set(text)
        self._set_dot(tone)
        if self._playback_tag.cget("text") != tag:
            self._playback_tag.configure(text=tag)
        editable = active or bool(status.get("workspace"))
        if active != self._active or editable != self._editable:
            if not editable:
                if self._editable:
                    # Flush unsaved notes while the replay still accepts them.
                    self._save_notes()
                self._clear_workspace()
            self._active, self._editable = active, editable
            for index, control in enumerate(self._controls):
                on = active if index < self._stream_control_count else editable
                control.state(["!disabled"] if on else ["disabled"])
            self.marker_list.configure(state="normal" if editable else "disabled")
            self.notes_text.configure(state="normal" if editable else "disabled",
                                      fg=ui_theme.TOKENS["text" if editable else "dim"])
            if self._marker_placeholder is not None:
                if not editable:
                    self._marker_placeholder.place_forget()
                elif not self.marker_label.get() and self._focused() is not self._mark_entry:
                    self._marker_placeholder.place(x=px(self.scale, 13), rely=.5, anchor="w")
        if active:
            mask = int(status.get("hide_mask") or 0)
            for key, bit, _label in FILTERS:
                if self.filters[key].get() != bool(mask & bit):
                    self.filters[key].set(bool(mask & bit))
        if editable:
            if self.loop_enabled.get() != bool(status.get("loop_enabled")):
                self.loop_enabled.set(bool(status.get("loop_enabled")))
            loop_on = bool(status.get("loop_enabled"))
            loop_in = status.get("loop_in")
            loop_out = status.get("loop_out")
            synced_in, synced_out = self._synced_loop
            focused = self._focused()
            shown_in = "" if loop_in is None else str(int(loop_in))
            shown_out = "" if loop_out is None else str(int(loop_out))
            if (shown_in != self.loop_in.get() and focused not in self._loop_entries
                    and (loop_on or loop_in != synced_in)):
                self.loop_in.set(shown_in)
            if (shown_out != self.loop_out.get() and focused not in self._loop_entries
                    and (loop_on or loop_out != synced_out)):
                self.loop_out.set(shown_out)
            self._synced_loop = (loop_in, loop_out)
            markers = list(status.get("markers") or [])
            if markers != self._markers:
                self._markers = markers
                self.marker_list.delete(0, "end")
                for m in markers:
                    label = m.get("label", "") or "Untitled"
                    self.marker_list.insert("end", f"  {int(m['tick']):>9,d}    {label}")
                self._sync_marker_hint()
            notes = str(status.get("notes") or "")
            if notes != self._last_notes and focused is not self.notes_text:
                self._last_notes = notes
                self.notes_text.delete("1.0", "end")
                if notes:
                    self.notes_text.insert("1.0", notes)

    def _sync_return_button(self, visible: bool) -> None:
        if self._return_button is None or visible == self._return_visible:
            return
        self._return_visible = visible
        if visible:
            self._return_button.pack(side="right", padx=(px(self.scale, 8), 0))
        else:
            self._return_button.pack_forget()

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
            self._save_notes()
        except tk.TclError:
            pass
        try:
            self.window.destroy()
        except tk.TclError:
            pass


def _check(parent, text, variable, command):
    return ttk.Checkbutton(parent, text=text, variable=variable, command=command, style="Kit.TCheckbutton",
                           takefocus=1)


def _entry(parent, variable, *, width):
    return ttk.Entry(parent, textvariable=variable, width=width, style="Kit.TEntry")
