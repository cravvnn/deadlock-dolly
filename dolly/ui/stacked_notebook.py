"""Zero-flicker, instant-switching stacked page host compatible with ttk.Notebook.

Tk's ``ttk.Notebook`` unmaps every child HWND of the outgoing page and maps
every child HWND of the incoming page on every tab click (~100-180 ms on
Windows with 100+ widgets and DWM ``WS_EX_LAYERED`` surfaces). Because Dolly's
sidebar already owns tab navigation (``Navigation.TNotebook`` hides all native
tab strips), keeping each page mapped and shifting inactive pages offscreen
inside the clipped host frame cuts tab switches from ~105 ms to ~4 ms while
preserving warm DWM redirection surfaces and preventing Z-order bleed-through.
"""
from __future__ import annotations

import tkinter as tk
from tkinter import ttk

_OFFSCREEN_X = -100000


def is_in_active_tab(widget) -> bool:
    """True unless ``widget`` lives inside an inactive tab of a StackedNotebook."""
    cur = widget
    prev = None
    while cur is not None:
        if isinstance(cur, StackedNotebook):
            if prev is None:
                return True
            return cur._current_widget is prev
        prev = cur
        cur = getattr(cur, "master", None)
    return True


class StackedNotebook(ttk.Frame):
    """Drop-in replacement for a tabless ``ttk.Notebook`` using clipped offscreen stacking."""

    def __init__(self, master=None, **kwargs):
        # Accept and ignore ttk.Notebook-only options like style="Navigation.TNotebook".
        kwargs.pop("style", None)
        super().__init__(master, style="TFrame", **kwargs)
        self._tabs: list[tk.Widget] = []
        self._meta: dict[str, dict[str, object]] = {}
        self._current_widget: tk.Widget | None = None
        self._placed: set[str] = set()
        self.bind("<Configure>", self._on_configure, add="+")

    def add(self, child: tk.Widget, **kw) -> None:
        key = str(child)
        meta = {"text": kw.get("text", ""), "state": kw.get("state", "normal")}
        if child not in self._tabs:
            self._tabs.append(child)
        self._meta[key] = meta
        if self._current_widget is None:
            self._current_widget = child
            child.place(x=0, y=0, relwidth=1.0, relheight=1.0)
            child.tkraise()
            self._placed.add(key)
        # Inactive tabs stay unplaced until first selected so startup only
        # creates/paints the initial page's HWNDs; once visited, they move
        # offscreen instead of unmapping so repeat switches stay instant.

    def tabs(self) -> tuple[str, ...]:
        return tuple(str(w) for w in self._tabs)

    def _resolve(self, tab_id) -> tk.Widget:
        if isinstance(tab_id, int):
            return self._tabs[tab_id]
        if tab_id == "current":
            if self._current_widget is None:
                raise tk.TclError("No current tab")
            return self._current_widget
        if isinstance(tab_id, tk.Widget):
            if tab_id in self._tabs:
                return tab_id
        s = str(tab_id)
        for w in self._tabs:
            if str(w) == s:
                return w
        raise tk.TclError(f"Tab not found: {tab_id!r}")

    def index(self, tab_id) -> int:
        if tab_id == "end":
            return len(self._tabs)
        target = self._resolve(tab_id)
        return self._tabs.index(target)

    def tab(self, tab_id, option=None, **kw):
        target = self._resolve(tab_id)
        key = str(target)
        meta = self._meta.setdefault(key, {"text": "", "state": "normal"})
        if kw:
            meta.update(kw)
            return None
        if option is not None:
            opt = str(option).lstrip("-")
            return meta.get(opt, "")
        return dict(meta)

    def select(self, tab_id=None):
        if tab_id is None:
            return str(self._current_widget) if self._current_widget is not None else ""
        target = self._resolve(tab_id)
        if target is self._current_widget:
            return str(target)
        prev = self._current_widget
        self._current_widget = target
        if prev is not None:
            try:
                prev.place(x=_OFFSCREEN_X, y=0, relwidth=1.0, relheight=1.0)
            except tk.TclError:
                pass
            self._notify_visibility(prev, False)
        try:
            target.place(x=0, y=0, relwidth=1.0, relheight=1.0)
            target.tkraise()
            self._placed.add(str(target))
        except tk.TclError:
            pass
        self._notify_visibility(target, True)
        # Clear focus if it remained inside the hidden tab so Tab traversal stays onscreen.
        try:
            focused = self.focus_get()
            if focused is not None and not is_in_active_tab(focused):
                self.winfo_toplevel().focus_set()
        except (KeyError, tk.TclError):
            pass
        try:
            self.event_generate("<<NotebookTabChanged>>")
        except tk.TclError:
            pass
        return str(target)

    @staticmethod
    def _notify_visibility(tab_frame: tk.Widget, active: bool) -> None:
        # Notify KitPage / StagePage / fade controllers inside the tab so
        # background tabs hide layered scroll-edge fades and incoming tabs
        # flush any deferred layout once.
        try:
            children = tab_frame.winfo_children()
        except tk.TclError:
            return
        for child in children:
            hook = getattr(child, "_on_tab_visibility", None)
            if callable(hook):
                try:
                    hook(active)
                except Exception:
                    pass
            fader = getattr(child, "fade", None) or getattr(child, "_fade", None)
            if fader is not None:
                try:
                    if active:
                        fader.update()
                    else:
                        fader.hide()
                except Exception:
                    pass

    def _on_configure(self, _event=None) -> None:
        # Active tab tracks host size via relwidth=1/relheight=1 automatically.
        pass
