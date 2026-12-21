"""One display-scale source for the desktop editor.

Layout numbers are written in design pixels (the Figma frame at 100 %) and pass
through :func:`px`. The scale is the same value ``DollyApp.ui_scale`` uses, so
the canvas shell and the ttk pages agree on every size. The app declares
system DPI awareness before its first window (:func:`enable_dpi_awareness`),
so on a 150 % display Tk reports the real 144 DPI, the scale reads 1.5, and
Windows draws the window sharp instead of stretching a 96 DPI bitmap.

Portions adapted from RenderLock 0.3.0b16 (agr/gui_theme.py), Copyright (c) 2026 Cravvnn, MIT License
"""
from __future__ import annotations

import os
import sys

BUCKETS = ("1", "1.5", "2")
DPI_AWARE_ENV = "DOLLY_UI_DPI_AWARE"
UI_SCALE_ENV = "DOLLY_UI_SCALE"
UI_SCALE_CHOICES = (
    ("auto", "Auto (Windows DPI)"),
    ("0.85", "85%"),
    ("1.0", "100%"),
    ("1.15", "115%"),
    ("1.25", "125%"),
    ("1.5", "150%"),
    ("1.75", "175%"),
    ("2.0", "200%"),
)
UI_SCALE_IDS = tuple(code for code, _label in UI_SCALE_CHOICES)
UI_SCALE_LABELS = tuple(label for _code, label in UI_SCALE_CHOICES)
UI_SCALE_ID_TO_LABEL = dict(UI_SCALE_CHOICES)
UI_SCALE_LABEL_TO_ID = {label: code for code, label in UI_SCALE_CHOICES}
_awareness = None


def normalize_ui_scale(value) -> str:
    if value is None:
        return "auto"
    text = str(value).strip().lower()
    if text in UI_SCALE_ID_TO_LABEL:
        return text
    if text in {lbl.lower() for lbl in UI_SCALE_LABELS}:
        for code, label in UI_SCALE_CHOICES:
            if label.lower() == text:
                return code
    return "auto"


def system_dpi_scale(widget=None) -> float | None:
    if sys.platform != "win32" or os.environ.get(DPI_AWARE_ENV, "1") == "0":
        return None
    import ctypes
    from ctypes import wintypes
    dpi = 0
    try:
        shcore = ctypes.windll.shcore
        user32 = ctypes.windll.user32
        hwnd = None
        if widget is not None:
            try:
                hwnd = int(widget.winfo_toplevel().winfo_id())
            except Exception:
                hwnd = None
        if hwnd:
            monitor = user32.MonitorFromWindow(wintypes.HWND(hwnd), 2)
            if monitor:
                dpi_x, dpi_y = ctypes.c_uint(0), ctypes.c_uint(0)
                if shcore.GetDpiForMonitor(wintypes.HMONITOR(monitor), 0,
                                           ctypes.byref(dpi_x), ctypes.byref(dpi_y)) == 0 and dpi_x.value >= 72:
                    dpi = int(dpi_x.value)
        if dpi <= 0 and hasattr(user32, "GetDpiForSystem"):
            dpi = int(user32.GetDpiForSystem())
    except (AttributeError, OSError, ValueError):
        dpi = 0
    if dpi >= 72:
        return max(1.0, round(dpi) / 96.0)
    return None


def apply_ui_scale(widget, preference: str = "auto") -> float:
    top = widget.winfo_toplevel()
    env_override = os.environ.get(UI_SCALE_ENV, "").strip()
    pref = normalize_ui_scale(env_override or preference)
    if pref != "auto":
        factor = float(pref)
    else:
        win_scale = system_dpi_scale(top)
        factor = win_scale if win_scale is not None else display_scale(top.tk)
    factor = max(0.85, min(2.0, float(factor)))
    try:
        top.tk.call("tk", "scaling", factor * 96.0 / 72.0)
    except Exception:
        pass
    top._dolly_ui_scale = factor
    if hasattr(top, "_dolly_char_ratio"):
        delattr(top, "_dolly_char_ratio")
    return factor


def enable_dpi_awareness() -> bool:
    global _awareness
    if _awareness is not None:
        return _awareness
    _awareness = False
    if sys.platform != "win32" or os.environ.get(DPI_AWARE_ENV, "1") == "0":
        return _awareness
    import ctypes
    try:
        shcore = ctypes.windll.shcore
        shcore.SetProcessDpiAwareness(1)
        mode = ctypes.c_int(0)
        _awareness = shcore.GetProcessDpiAwareness(None, ctypes.byref(mode)) == 0 and mode.value > 0
    except (AttributeError, OSError):
        try:
            _awareness = bool(ctypes.windll.user32.SetProcessDPIAware())
        except (AttributeError, OSError):
            _awareness = False
    return _awareness


def display_scale(interpreter) -> float:
    return max(1.0, round(float(interpreter.call("tk", "scaling")) * 72) / 96)


def ui_scale(widget) -> float:
    top = widget.winfo_toplevel()
    cached = getattr(top, "_dolly_ui_scale", None)
    if cached is None:
        cached = top._dolly_ui_scale = display_scale(top.tk)
    return cached


def px(scale: float, value):
    if isinstance(value, (tuple, list)):
        return tuple(px(scale, item) for item in value)
    return int(value * scale + .5)


def even_px(scale: float, value):
    if isinstance(value, (tuple, list)):
        return tuple(even_px(scale, item) for item in value)
    return round(value * scale)


def scaler(widget):
    scale = ui_scale(widget)
    return lambda value: even_px(scale, value)


def chars(widget, count: int) -> int:
    top = widget.winfo_toplevel()
    ratio = getattr(top, "_dolly_char_ratio", None)
    if ratio is None:
        from .. import ui_theme
        scale = ui_scale(top)
        family, points = ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"]
        ratio = 1.0
        if scale != 1.0:
            design = float(top.tk.call("font", "measure", (family, -round(points * 96 / 72)), "0"))
            actual = float(top.tk.call("font", "measure", (family, points), "0"))
            if design > 0 and actual > 0:
                ratio = design * scale / actual
        top._dolly_char_ratio = ratio
    return max(1, int(count * ratio + .5)) if ratio != 1.0 else count


def hairline(scale: float) -> int:
    return max(1, int(scale))


def bucket(scale: float) -> str:
    chosen = BUCKETS[0]
    for name in BUCKETS:
        if float(name) <= scale + .01:
            chosen = name
    return chosen
