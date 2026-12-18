"""Dolly-styled Yes/No prompts using Tk's modal window lifecycle."""
from __future__ import annotations

from contextlib import contextmanager
import tkinter as tk
from tkinter import messagebox as _system, simpledialog, ttk

from .. import ui_theme
from . import fonts
from .chrome import style_title_bar
from .scale import px, ui_scale

# Side padding of every Dolly prompt, in design px: the window edge to the status icon on the left
# and to the text and the last button on the right, the same on both sides (the icon is content,
# not padding). simpledialog.Dialog packs body() with padx=5 raw px and the button row straight into
# the window, so the body's own side padding is that much smaller.
SIDE = 24
BODY_PADX = 5
ICON = 22
ICON_GAP = 14


def body_padding(dp, top, bottom):
    """``ttk.Frame`` padding inside body() that puts its content :data:`SIDE` from both window edges."""
    side = max(0, dp(SIDE) - BODY_PADX)
    return (side, dp(top), side, dp(bottom))


def first_line_inset(label, line_font, height):
    """Top offset that centres an item ``height`` px tall on the first text line of ``label``.

    A wrapped title keeps its icon on the first line, not the middle of the block.
    """
    inset = sum(label.winfo_pixels(label.cget(option)) for option in ("borderwidth", "highlightthickness", "pady"))
    return max(0, inset + (line_font.metrics("linespace") - height + 1) // 2)


class _QuestionDialog(simpledialog.Dialog):
    def __init__(self, parent, title, message, *, cancel, kind="question", labels=("Yes", "No")):
        self.message = message
        self.has_cancel = cancel
        self.kind = kind
        self.labels = labels
        super().__init__(parent, title)

    def body(self, master):
        dp = lambda value: px(ui_scale(self), value)  # noqa: E731
        bg = ui_theme.TOKENS["bg"]
        self.configure(bg=bg)
        master.configure(bg=bg)
        style_title_bar(self)
        content = ttk.Frame(master, padding=body_padding(dp, 17, 19))
        content.grid(row=0, column=0, sticky="nsew")
        text_width = 438 if (self.title() == "Native DOF support" or len(self.labels) >= 3) else 318
        content.columnconfigure(1, minsize=dp(text_width), weight=1)
        title_font = fonts.font(self, "page_title")
        title = tk.Label(content, text=self.title(), bg=bg, fg=ui_theme.TOKENS["text"],
                         font=title_font, anchor="w", justify="left", wraplength=dp(text_width))
        title.grid(row=0, column=1, sticky="ew", pady=dp((0, 15)))
        icon = tk.Canvas(content, width=dp(ICON), height=dp(ICON), bg=bg,
                         highlightthickness=0, borderwidth=0, takefocus=0)
        # Centred on the title's first line (it used to hang at the row's top, above the words).
        icon.grid(row=0, column=0, sticky="nw", padx=dp((0, ICON_GAP)),
                  pady=(first_line_inset(title, title_font, dp(ICON)), 0))
        ink = ui_theme.TOKENS["warn"] if self.kind == "warning" else ui_theme.TOKENS["accent"]
        if self.kind == "warning":
            icon.create_polygon(dp(11), dp(1), dp(21), dp(19), dp(1), dp(19),
                                fill=bg, outline=ink, width=max(1, dp(1)))
        else:
            icon.create_oval(dp(1), dp(1), dp(21), dp(21), outline=ink, width=max(1, dp(1)))
        icon.create_text(dp(11), dp(11), text={"question": "?", "info": "i", "warning": "!"}[self.kind], fill=ink,
                         font=(ui_theme.FONT_FAMILY, -dp(13)))
        if len(self.message) > 400 or self.message.count("\n") > 8:
            # Reports can be much longer than a screen; retain all text and
            # make it scrollable instead of clipping diagnostic details.
            area = tk.Frame(content, bg=bg)
            area.grid(row=1, column=1, sticky="ew")
            view = tk.Text(area, width=1, height=12, wrap="word", bg=bg, fg=ui_theme.TOKENS["text"],
                           relief="flat", borderwidth=0, highlightthickness=0,
                           font=fonts.font(self, "body"))
            scroll = ttk.Scrollbar(area, orient="vertical", command=view.yview)
            view.configure(yscrollcommand=scroll.set)
            scroll.pack(side="right", fill="y")
            view.pack(side="left", fill="both", expand=True)
            view.insert("1.0", self.message)
            view.configure(state="disabled")
        elif self.kind == "warning" and self.title() == "Dolly preferences" and "\n\n" in self.message:
            explanation, detail = self.message.split("\n\n", 1)
            tk.Label(content, text=explanation, bg=bg, fg=ui_theme.TOKENS["text"],
                     font=fonts.font(self, "body"), anchor="w", justify="left", wraplength=dp(text_width)).grid(
                         row=1, column=1, sticky="ew")
            tk.Label(content, text=detail, bg=ui_theme.TOKENS["field"], fg=ui_theme.TOKENS["muted"],
                     font=fonts.font(self, "small"), anchor="w", justify="left", wraplength=dp(text_width - 24),
                     padx=dp(12), pady=dp(10)).grid(row=2, column=1, sticky="ew", pady=dp((10, 0)))
        else:
            tk.Label(content, text=self.message, bg=bg, fg=ui_theme.TOKENS["text"],
                     font=fonts.font(self, "body"), anchor="w", justify="left", wraplength=dp(text_width)).grid(
                         row=1, column=1, sticky="ew")
        self.after_idle(self._bring_to_front)
        return self

    def _bring_to_front(self) -> None:
        """Keep modal prompts above frameless owners so grab_set never locks an invisible dialog."""
        try:
            if not self.winfo_exists():
                return
            self.lift()
            self.focus_force()
        except tk.TclError:
            pass

    def buttonbox(self):
        dp = lambda value: px(ui_scale(self), value)  # noqa: E731
        actions = ttk.Frame(self, padding=(dp(SIDE), 0, dp(SIDE), dp(20)))
        actions.pack(fill="x")
        ttk.Button(actions, text=self.labels[0], style="Primary.TButton", command=self.yes).pack(side="right")
        ttk.Button(actions, text=self.labels[1], command=self.no).pack(side="right", padx=dp((0, 10)))
        if self.has_cancel:
            ttk.Button(actions, text="Cancel", style="Quiet.TButton", command=self.cancel).pack(
                side="right", padx=dp((0, 10)))
        self.bind("<Return>", self.yes)
        self.bind("<Escape>", self.cancel)

    def yes(self, _event=None):
        self.result = True
        self.cancel()

    def no(self, _event=None):
        self.result = False
        self.cancel()


@contextmanager
def restoring_grab(parent):
    """Give the parent window's grab back once a modal dialog closes, and keep frameless owners healthy."""
    from .stage_page import refresh_retained_surfaces
    top = None
    chrome = None
    if parent is not None:
        try:
            top = parent.winfo_toplevel()
            chrome = getattr(top, "_dolly_window_chrome", None)
            if chrome is not None and getattr(chrome, "active", False):
                ensure = getattr(chrome, "ensure_restored", None)
                if callable(ensure):
                    ensure()
        except (tk.TclError, AttributeError):
            top = None
            chrome = None
    previous = parent.grab_current() if parent is not None else None
    status = previous.grab_status() if previous is not None else None
    try:
        yield
    finally:
        if previous is not None:
            try:
                if previous.winfo_exists():
                    if status == "global":
                        previous.grab_set_global()
                    else:
                        previous.grab_set()
            except tk.TclError:
                pass
        if top is not None:
            try:
                if chrome is not None and getattr(chrome, "active", False):
                    restyle = getattr(chrome, "restyle", None)
                    if callable(restyle):
                        restyle()
                refresh_retained_surfaces(top)
            except (tk.TclError, AttributeError):
                pass


def _ask(title, message, *, parent, cancel):
    with restoring_grab(parent):
        return _QuestionDialog(parent, title, str(message), cancel=cancel).result


class _ThreeChoiceDialog(_QuestionDialog):
    def __init__(self, parent, title, message, labels):
        super().__init__(parent, title, message, cancel=False, kind="question", labels=labels)

    def buttonbox(self):
        dp = lambda value: px(ui_scale(self), value)  # noqa: E731
        # The quiet third choice starts under the text column, the other two end at the right side.
        actions = ttk.Frame(self, padding=(dp(SIDE) + dp(ICON) + dp(ICON_GAP), dp(6), dp(SIDE), dp(22)))
        actions.pack(fill="x")
        pad = dp((14, 6))
        b3 = ttk.Button(actions, text=self.labels[2], style="Quiet.TButton",
                        padding=pad, command=self._choose_third)
        b3.pack(side="left")
        b1 = ttk.Button(actions, text=self.labels[0], style="Primary.TButton",
                        padding=pad, command=self._choose_first)
        b1.pack(side="right")
        b2 = ttk.Button(actions, text=self.labels[1], padding=pad,
                        command=self._choose_second)
        b2.pack(side="right", padx=dp((0, 12)))
        self._choice_buttons = (b1, b2, b3)
        self.bind("<Return>", self._activate_focused)
        self.bind("<Escape>", self.cancel)

    def _activate_focused(self, _event=None):
        focused = self.focus_get()
        if focused in getattr(self, "_choice_buttons", ()):
            focused.invoke()
            return
        self._choose_first()

    def _choose_first(self, _event=None):
        self.result = "first"
        self.cancel()

    def _choose_second(self, _event=None):
        self.result = "second"
        self.cancel()

    def _choose_third(self, _event=None):
        self.result = "third"
        self.cancel()


def askthreechoice(title, message, first, second, third, *, parent=None):
    """Return 'first', 'second', 'third', or None if dismissed / Escape."""
    with restoring_grab(parent):
        try:
            return _ThreeChoiceDialog(parent, title, str(message), (first, second, third)).result
        except tk.TclError:
            raw = _system.askyesnocancel(
                title, f"{message}\n\nYes: {first}\nNo: {second}\nCancel: Cancel", parent=parent)
            if raw is True:
                return "first"
            if raw is False:
                return "second"
            return None


def askchoice(title, message, first, second, *, parent=None):
    """Return True for the first choice, False for the second, None if cancelled."""
    with restoring_grab(parent):
        try:
            return _QuestionDialog(parent, title, str(message), cancel=True, labels=(first, second)).result
        except tk.TclError:
            return _system.askyesnocancel(title, f"{message}\n\nYes: {first}\nNo: {second}", parent=parent)


def askyesno(title, message, *, parent=None):
    """Return True only when Yes is chosen; close or Escape means No."""
    try:
        return bool(_ask(title, message, parent=parent, cancel=False))
    except tk.TclError:
        return bool(_system.askyesno(title, message, parent=parent))


def askyesnocancel(title, message, *, parent=None):
    """Return True, False or None for Yes, No or cancellation."""
    try:
        return _ask(title, message, parent=parent, cancel=True)
    except tk.TclError:
        return _system.askyesnocancel(title, message, parent=parent)


class _NoticeDialog(_QuestionDialog):
    def __init__(self, parent, title, message, kind):
        super().__init__(parent, title, message, cancel=False, kind=kind)

    def buttonbox(self):
        dp = lambda value: px(ui_scale(self), value)  # noqa: E731
        actions = ttk.Frame(self, padding=(dp(SIDE), 0, dp(SIDE), dp(20)))
        actions.pack(fill="x")
        ttk.Button(actions, text="OK", style="Primary.TButton", command=self.ok).pack(side="right")
        self.bind("<Return>", self.ok)
        self.bind("<Escape>", self.cancel)


def _notice(title, message, *, parent, kind):
    with restoring_grab(parent):
        _NoticeDialog(parent, title, str(message), kind)
        return "ok"


def showinfo(title, message, *, parent=None):
    try:
        return _notice(title, message, parent=parent, kind="info")
    except tk.TclError:
        return _system.showinfo(title, message, parent=parent)


def showwarning(title, message, *, parent=None):
    try:
        return _notice(title, message, parent=parent, kind="warning")
    except tk.TclError:
        return _system.showwarning(title, message, parent=parent)
