"""The main window without the Windows caption, still behaving like a Windows window.

USER-ADDITIONS UPDATE 20 (Figma Frame 79, [design reference]): Dolly draws its own title bar
(:mod:`.window_bars`). Windows keeps the native behaviour: dragging the bar runs Windows' own
move loop (Aero snap, double-click maximize, dragging a maximized window restores it), the
edges resize, and the taskbar button, Alt+Tab, Alt+F4, Win+arrow keys, the minimize and
maximize animations and the window shadow keep working.

How (the recipe RenderLock ships): Tk is told the window has no frame (override-redirect,
:meth:`WindowChrome.prepare`, before the window first maps), so Tk's own idea of the client
area is exactly the window and every ``winfo_rootx``/``rooty``, ``wm geometry``, menu post
and popup position stays right. Once mapped (:meth:`WindowChrome.finish`) the real frame
*styles* are put back with ctypes (caption, system menu, minimize/maximize boxes, sizing
frame, a taskbar button) and a small window procedure tells Windows the frame has zero size.
Restyling a framed Tk window from outside instead would leave Tk computing its geometry from
its own cached frame, off by the caption height.

Never on a window that is withdrawn, already mapped, or marked ``-toolwindow`` (the hidden
test and capture harnesses): those keep the native frame and nothing here touches them.
``DOLLY_UI_CUSTOM_CHROME=0`` keeps the native caption. Off Windows nothing changes; the
bars' buttons then fall back to Tk's own iconify/zoom.

Rules for code that runs later on this window:
- never call a Win32 function from Python that makes Tk handle the window's state change on
  the spot (``ShowWindow``, a moving/resizing/showing ``SetWindowPos``, ``SendMessage`` of a
  move loop): Tk then runs Python bindings (``<Map>``, ``<Unmap>``, ``<Configure>``) inside the
  ctypes call, where Python has no thread state, and the process aborts. Hide, show and resize
  through Tk (``withdraw``, ``deiconify``, ``geometry``); post everything else to Windows;
- minimize through :meth:`WindowChrome.minimize` and bring the window back from the taskbar
  through :meth:`WindowChrome.restore` (``root.iconify()`` raises on an override-redirect
  window, and ``root.deiconify()`` shows it without activating it);
- never call ``root.overrideredirect`` (or anything else that makes Tk re-create the wrapper
  window) on the main window after :meth:`WindowChrome.finish`: Tk builds a new wrapper and
  destroys the old one, and with it the window procedure, the restored styles and the taskbar
  button. :meth:`WindowChrome.restyle` cannot repair that (it returns False);
- ``root.attributes(-alpha/-topmost/-toolwindow)`` and ``wm resizable`` make Tk rewrite the
  window's styles (the taskbar button goes): avoid them on the main window; if one is ever
  unavoidable, call :meth:`WindowChrome.restyle` right after it.

Portions adapted from RenderLock 0.3.0b16 (agr/gui_chrome.py), Copyright (c) 2026 Cravvnn, MIT License
"""
from __future__ import annotations

import logging
import os
import sys
import time
import tkinter as tk

from .. import ui_theme
from .scale import px, ui_scale
from .stage_page import refresh_retained_surfaces

LOG = logging.getLogger(__name__)
ENV = "DOLLY_UI_CUSTOM_CHROME"
EDGE = 5
CORNER = 14
BORDER_TOKEN = "card_edge"

_GWL_STYLE, _GWL_EXSTYLE, _GWLP_WNDPROC = -16, -20, -4
_WS_POPUP = 0x80000000
_WS_CAPTION, _WS_THICKFRAME, _WS_SYSMENU = 0x00C00000, 0x00040000, 0x00080000
_WS_MINIMIZEBOX, _WS_MAXIMIZEBOX = 0x00020000, 0x00010000
_WS_EX_TOOLWINDOW, _WS_EX_APPWINDOW, _WS_EX_LAYERED = 0x00000080, 0x00040000, 0x00080000
_WM_CLOSE, _WM_GETMINMAXINFO, _WM_WINDOWPOSCHANGING, _WM_NCCALCSIZE = 0x0010, 0x0024, 0x0046, 0x0083
_WM_NCDESTROY = 0x0082
_WM_NCLBUTTONDOWN, _WM_SYSCOMMAND, _WM_POPUPSYSTEMMENU = 0x00A1, 0x0112, 0x0313
_WM_ENTERSIZEMOVE, _WM_EXITSIZEMOVE = 0x0231, 0x0232
_SC_RESTORE, _SC_MAXIMIZE, _SC_MINIMIZE, _SC_KEYMENU = 0xF120, 0xF030, 0xF020, 0xF100
_SWP_NOSIZE, _SWP_NOMOVE, _SWP_NOCOPYBITS = 0x0001, 0x0002, 0x0100
_ABM_GETAUTOHIDEBAREX = 0x0000000B
_ABE_LEFT, _ABE_TOP, _ABE_RIGHT, _ABE_BOTTOM = 0, 1, 2, 3
_HT = {"caption": 2, "w": 10, "e": 11, "n": 12, "nw": 13, "ne": 14, "s": 15, "sw": 16, "se": 17}
_CURSORS = {"w": "size_we", "e": "size_we", "n": "size_ns", "s": "size_ns",
            "nw": "size_nw_se", "se": "size_nw_se", "ne": "size_ne_sw", "sw": "size_ne_sw"}
_BUTTONS_HELD = 0x100 | 0x200 | 0x400
_SWALLOWED_MENU_KEYS = frozenset((0, ord("f"), ord("F"), ord("e"), ord("E")))


def _colorref(color: str) -> int:
    red, green, blue = ui_theme.rgb(color)
    return red | green << 8 | blue << 16


def window_tag(top) -> str:
    tag = "DollyWindow" + str(top)
    tags = top.bindtags()
    if tag not in tags:
        top.bindtags((tag,) + tuple(tags))
    return tag


def maximized_rect(work, screen, autohide) -> tuple[int, int, int, int]:
    left, top, right, bottom = work
    screen_left, screen_top, screen_right, screen_bottom = screen
    if left == screen_left and autohide(_ABE_LEFT):
        left += 1
    if top == screen_top and autohide(_ABE_TOP):
        top += 1
    if right == screen_right and autohide(_ABE_RIGHT):
        right -= 1
    if bottom == screen_bottom and autohide(_ABE_BOTTOM):
        bottom -= 1
    return left, top, right - left, bottom - top


class _Win32:

    def __init__(self):
        import ctypes
        from ctypes import wintypes
        self.ctypes, self.wintypes = ctypes, wintypes
        user32 = ctypes.WinDLL("user32", use_last_error=True)
        self.user32 = user32
        self.LRESULT = ctypes.c_ssize_t
        self.WNDPROC = ctypes.WINFUNCTYPE(self.LRESULT, wintypes.HWND, wintypes.UINT,
                                          wintypes.WPARAM, wintypes.LPARAM)
        for name, args, res in (
                ("GetWindowLongPtrW", (wintypes.HWND, ctypes.c_int), ctypes.c_ssize_t),
                ("SetWindowLongPtrW", (wintypes.HWND, ctypes.c_int, ctypes.c_ssize_t), ctypes.c_ssize_t),
                ("CallWindowProcW", (ctypes.c_void_p, wintypes.HWND, wintypes.UINT, wintypes.WPARAM,
                                     wintypes.LPARAM), self.LRESULT),
                ("SetWindowPos", (wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                  ctypes.c_int, wintypes.UINT), wintypes.BOOL),
                ("ShowWindow", (wintypes.HWND, ctypes.c_int), wintypes.BOOL),
                ("IsZoomed", (wintypes.HWND,), wintypes.BOOL),
                ("IsIconic", (wintypes.HWND,), wintypes.BOOL),
                ("ReleaseCapture", (), wintypes.BOOL),
                ("BringWindowToTop", (wintypes.HWND,), wintypes.BOOL),
                ("SetForegroundWindow", (wintypes.HWND,), wintypes.BOOL),
                ("PostMessageW", (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM), wintypes.BOOL),
                ("MonitorFromWindow", (wintypes.HWND, wintypes.DWORD), wintypes.HMONITOR),
                ("MonitorFromRect", (ctypes.POINTER(wintypes.RECT), wintypes.DWORD), wintypes.HMONITOR),
                ("GetMonitorInfoW", (wintypes.HMONITOR, ctypes.c_void_p), wintypes.BOOL),
                ("GetCursorPos", (ctypes.POINTER(wintypes.POINT),), wintypes.BOOL)):
            function = getattr(user32, name)
            function.argtypes, function.restype = args, res
        self.dwm = ctypes.WinDLL("dwmapi")
        self.dwm.DwmSetWindowAttribute.argtypes = (wintypes.HWND, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD)
        self.dwm.DwmSetWindowAttribute.restype = ctypes.c_long

        class MONITORINFO(ctypes.Structure):
            _fields_ = [("cbSize", wintypes.DWORD), ("rcMonitor", wintypes.RECT),
                        ("rcWork", wintypes.RECT), ("dwFlags", wintypes.DWORD)]

        class WINDOWPOS(ctypes.Structure):
            _fields_ = [("hwnd", wintypes.HWND), ("hwndInsertAfter", wintypes.HWND), ("x", ctypes.c_int),
                        ("y", ctypes.c_int), ("cx", ctypes.c_int), ("cy", ctypes.c_int), ("flags", wintypes.UINT)]

        class MINMAXINFO(ctypes.Structure):
            _fields_ = [("ptReserved", wintypes.POINT), ("ptMaxSize", wintypes.POINT),
                        ("ptMaxPosition", wintypes.POINT), ("ptMinTrackSize", wintypes.POINT),
                        ("ptMaxTrackSize", wintypes.POINT)]

        class APPBARDATA(ctypes.Structure):
            _fields_ = [("cbSize", wintypes.DWORD), ("hWnd", wintypes.HWND), ("uCallbackMessage", wintypes.UINT),
                        ("uEdge", wintypes.UINT), ("rc", wintypes.RECT), ("lParam", wintypes.LPARAM)]

        self.MONITORINFO, self.WINDOWPOS, self.MINMAXINFO, self.APPBARDATA = (
            MONITORINFO, WINDOWPOS, MINMAXINFO, APPBARDATA)
        self.shell32 = ctypes.WinDLL("shell32")
        self.shell32.SHAppBarMessage.argtypes = (wintypes.DWORD, ctypes.c_void_p)
        self.shell32.SHAppBarMessage.restype = ctypes.c_size_t

    def hwnd(self, value: int):
        return self.wintypes.HWND(value)

    def maximized_area(self, hwnd, rect=None):
        info = self.MONITORINFO()
        info.cbSize = self.ctypes.sizeof(info)
        if rect is not None:
            x, y, width, height = rect
            monitor = self.user32.MonitorFromRect(self.wintypes.RECT(x, y, x + width, y + height), 2)
        else:
            monitor = self.user32.MonitorFromWindow(hwnd, 2)
        if not monitor or not self.user32.GetMonitorInfoW(monitor, self.ctypes.addressof(info)):
            return None
        work, screen = info.rcWork, info.rcMonitor
        screen = (screen.left, screen.top, screen.right, screen.bottom)
        return maximized_rect((work.left, work.top, work.right, work.bottom), screen,
                              lambda edge: self.autohide_bar(edge, screen))

    def autohide_bar(self, edge: int, screen) -> bool:
        bar = self.APPBARDATA()
        bar.cbSize = self.ctypes.sizeof(bar)
        bar.uEdge = edge
        bar.rc.left, bar.rc.top, bar.rc.right, bar.rc.bottom = screen
        return bool(self.shell32.SHAppBarMessage(_ABM_GETAUTOHIDEBAREX, self.ctypes.addressof(bar)))

    def set_dwm(self, hwnd, attribute: int, value: int) -> bool:
        data = self.ctypes.c_int(value)
        return self.dwm.DwmSetWindowAttribute(hwnd, attribute, self.ctypes.byref(data),
                                              self.ctypes.sizeof(data)) == 0

    def cursor(self):
        point = self.wintypes.POINT()
        self.user32.GetCursorPos(self.ctypes.byref(point))
        return point.x, point.y

    def window_proc(self, function):
        proc = self.WNDPROC(function)
        return proc, self.ctypes.cast(proc, self.ctypes.c_void_p).value


class WindowChrome:

    def __init__(self, root, *, api=None):
        self.root = root
        self.api = api
        self.hwnd = None
        self.frameless = False
        self.sizing = False
        self.native_border = False
        self.skipped = None
        self._proc = None
        self._old_proc = None
        self._refresh_job = None
        self._min_size: tuple[int, int] | None = None
        self._last_size: tuple[int, int] | None = None
        self._surface_bindings: list[tuple[str, str, str]] = []
        root._dolly_window_chrome = self


    def skip_reason(self) -> str | None:
        if os.environ.get(ENV, "1").strip() == "0":
            return "disabled"
        if sys.platform != "win32" and self.api is None:
            return "platform"
        root = self.root
        try:
            if root.tk.getboolean(root.tk.call("wm", "attributes", root._w, "-toolwindow")):
                return "quiet"
            if str(root.wm_state()) == "withdrawn":
                return "withdrawn"
            if root.winfo_ismapped() or int(root.wm_frame(), 16) != root.winfo_id():
                return "mapped"
        except (tk.TclError, ValueError):
            return "unavailable"
        return None

    def prepare(self) -> bool:
        self.skipped = self.skip_reason()
        if self.skipped is not None:
            return False
        if self.api is None:
            try:
                self.api = _Win32()
            except (OSError, AttributeError, ImportError):
                self.skipped = "unavailable"
                return False
        try:
            self.root.overrideredirect(True)
            self.root.attributes("-alpha", 0.0)
        except tk.TclError:
            self.skipped = "unavailable"
            self._release()
            return False
        self.frameless = True
        return True

    def finish(self) -> bool:
        """Once mapped: restore the frame styles, hook the window procedure, show the window.

        False when the window keeps (or got back) the native frame; ``frameless`` is then False.
        """
        if self.active:
            return True
        if not self.frameless:
            return False
        api, root = self.api, self.root
        user32 = api.user32
        hidden = done = False
        try:
            hwnd = api.hwnd(int(root.wm_frame(), 16))
            root.withdraw()
            hidden = True
            root.attributes("-alpha", 1.0)
            style = user32.GetWindowLongPtrW(hwnd, _GWL_STYLE)
            style = (style & ~_WS_POPUP) | _WS_CAPTION | _WS_SYSMENU | _WS_MINIMIZEBOX | _WS_THICKFRAME | _WS_MAXIMIZEBOX
            ex_style = user32.GetWindowLongPtrW(hwnd, _GWL_EXSTYLE)
            ex_style = (ex_style & ~(_WS_EX_TOOLWINDOW | _WS_EX_LAYERED)) | _WS_EX_APPWINDOW
            old = user32.GetWindowLongPtrW(hwnd, _GWLP_WNDPROC)
            if not old:
                raise OSError("no window procedure")
            self._old_proc = old & 0xFFFFFFFFFFFFFFFF
            self._proc, address = api.window_proc(self._window_proc)
            user32.SetWindowLongPtrW(hwnd, _GWL_STYLE, style)
            user32.SetWindowLongPtrW(hwnd, _GWL_EXSTYLE, ex_style)
            user32.SetWindowLongPtrW(hwnd, _GWLP_WNDPROC, address)
            self.hwnd = hwnd
            user32.SetWindowPos(hwnd, None, 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0004 | 0x0010 | 0x0020)
            api.set_dwm(hwnd, 20, 1)
            api.set_dwm(hwnd, 33, 2)
            self.native_border = api.set_dwm(hwnd, 34, _colorref(ui_theme.TOKENS[BORDER_TOKEN]))
            root.deiconify()
            hidden = False
            done = True
        except Exception:  # noqa: BLE001 - whatever failed, the window gets its native frame back (below)
            LOG.exception("Dolly's own window frame failed; the window keeps the Windows frame")
        finally:
            if not done:
                self.fall_back(show=hidden)
        if not done:
            return False
        try:
            root.lift()
            root.focus_force()
        except tk.TclError:
            pass
        try:
            bring = getattr(user32, "BringWindowToTop", None)
            if bring is not None:
                bring(self.hwnd)
            foreground = getattr(user32, "SetForegroundWindow", None)
            if foreground is not None:
                foreground(self.hwnd)
        except Exception:  # noqa: BLE001 - best-effort foreground activation on startup
            pass
        self._watch_surface_refresh()
        self._schedule_surface_refresh()
        return True

    def set_min_size(self, width: int, height: int) -> None:
        self._min_size = (max(320, int(width)), max(240, int(height)))

    def _watch_surface_refresh(self) -> None:
        if self._surface_bindings:
            return
        try:
            tag = window_tag(self.root)
            for seq in ("<Map>", "<Activate>", "<FocusIn>"):
                bid = self.root.bind_class(tag, seq, self._schedule_surface_refresh, add="+")
                self._surface_bindings.append((tag, seq, bid))
            bid = self.root.bind_class(tag, "<Configure>", self._on_root_configure, add="+")
            self._surface_bindings.append((tag, "<Configure>", bid))
        except (tk.TclError, AttributeError):
            pass

    def _on_root_configure(self, event=None) -> None:
        if event is None or event.widget is not self.root:
            return
        size = (int(getattr(event, "width", 0)), int(getattr(event, "height", 0)))
        if size[0] > 1 and size[1] > 1 and size != self._last_size:
            self._last_size = size
            self._schedule_surface_refresh()

    def _schedule_surface_refresh(self, _event=None) -> None:
        if self._refresh_job is not None:
            return
        try:
            self._refresh_job = self.root.after_idle(self._run_surface_refresh)
        except (tk.TclError, AttributeError):
            self._refresh_job = None

    def _run_surface_refresh(self) -> None:
        self._refresh_job = None
        if not self.active or self.minimized():
            return
        refresh_retained_surfaces(self.root)

    def fall_back(self, *, show: bool = False) -> None:
        self._undo()
        try:
            self.root.attributes("-alpha", 1.0)
        except tk.TclError:
            pass
        if show:
            try:
                self.root.deiconify()
            except tk.TclError:
                pass

    def detach(self) -> None:
        hwnd, self.hwnd = self.hwnd, None
        if hwnd is not None and self._old_proc:
            try:
                self.api.user32.SetWindowLongPtrW(hwnd, _GWLP_WNDPROC, self._old_proc)
            except Exception:  # noqa: BLE001 - shutting down: nothing more to do
                pass

    def restyle(self) -> bool:
        if not self.active:
            return False
        user32 = self.api.user32
        try:
            if int(self.root.wm_frame(), 16) != getattr(self.hwnd, "value", self.hwnd):
                return False
            style = user32.GetWindowLongPtrW(self.hwnd, _GWL_STYLE)
            style = (style & ~_WS_POPUP) | _WS_CAPTION | _WS_SYSMENU | _WS_MINIMIZEBOX | _WS_THICKFRAME | _WS_MAXIMIZEBOX
            old_ex = user32.GetWindowLongPtrW(self.hwnd, _GWL_EXSTYLE)
            ex_style = (old_ex & ~(_WS_EX_TOOLWINDOW | _WS_EX_LAYERED)) | _WS_EX_APPWINDOW
            is_iconic = getattr(user32, "IsIconic", None)
            iconic = bool(is_iconic(self.hwnd)) if callable(is_iconic) else False
            lost_taskbar = bool(old_ex & _WS_EX_TOOLWINDOW) or not bool(old_ex & _WS_EX_APPWINDOW)
            was_visible = lost_taskbar and not iconic and str(self.root.wm_state()) not in ("withdrawn", "iconic")
            if was_visible:
                self.root.withdraw()
            user32.SetWindowLongPtrW(self.hwnd, _GWL_STYLE, style)
            user32.SetWindowLongPtrW(self.hwnd, _GWL_EXSTYLE, ex_style)
            user32.SetWindowPos(self.hwnd, None, 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0004 | 0x0010 | 0x0020)
            if was_visible:
                self.root.deiconify()
                try:
                    self.root.update_idletasks()
                except (tk.TclError, AttributeError):
                    pass
                bring = getattr(user32, "BringWindowToTop", None)
                if callable(bring):
                    bring(self.hwnd)
                foreground = getattr(user32, "SetForegroundWindow", None)
                if callable(foreground):
                    foreground(self.hwnd)
                self._schedule_surface_refresh()
        except (OSError, AttributeError, ValueError, TypeError, tk.TclError):
            return False
        return True

    def _undo(self) -> None:
        self.detach()
        self._release()

    def _release(self) -> None:
        self.frameless = False
        try:
            self.root.overrideredirect(False)
        except tk.TclError:
            pass

    def _window_proc(self, hwnd, msg, wparam, lparam):
        # Runs inside Windows' message dispatch, possibly while Tk itself is mid-call: it must not
        # call tkinter (that corrupts tkinter's interpreter-lock bookkeeping and aborts Python).
        api = self.api
        try:
            if msg == _WM_NCCALCSIZE:
                return 0
            if msg == _WM_GETMINMAXINFO and self._min_size is not None:
                mmi = api.MINMAXINFO.from_address(lparam)
                min_w, min_h = self._min_size
                area = api.maximized_area(hwnd)
                if area:
                    min_w = min(min_w, max(320, area[2]))
                    min_h = min(min_h, max(240, area[3]))
                mmi.ptMinTrackSize.x = max(mmi.ptMinTrackSize.x, min_w)
                mmi.ptMinTrackSize.y = max(mmi.ptMinTrackSize.y, min_h)
                return 0
            if msg in (_WM_ENTERSIZEMOVE, _WM_EXITSIZEMOVE):
                self.sizing = msg == _WM_ENTERSIZEMOVE
            if msg == _WM_SYSCOMMAND and (wparam & 0xFFF0) == _SC_KEYMENU and lparam in _SWALLOWED_MENU_KEYS:
                return 0
            if msg == _WM_WINDOWPOSCHANGING:
                pos = api.WINDOWPOS.from_address(lparam)
                if not (pos.flags & _SWP_NOSIZE):
                    pos.flags |= _SWP_NOCOPYBITS
                    if api.user32.IsZoomed(hwnd):
                        moving = not (pos.flags & _SWP_NOMOVE)
                        area = api.maximized_area(hwnd, (pos.x, pos.y, pos.cx, pos.cy) if moving else None)
                        if area:
                            pos.x, pos.y, pos.cx, pos.cy = area
                            pos.flags &= ~_SWP_NOMOVE
            if msg == _WM_NCDESTROY:
                self.detach()
        except Exception:  # noqa: BLE001 - never let a Python error break the window's messages
            pass
        return api.user32.CallWindowProcW(self._old_proc, hwnd, msg, wparam, lparam)


    @property
    def active(self) -> bool:
        return self.hwnd is not None

    def zoomed(self) -> bool:
        if self.active:
            try:
                return bool(self.api.user32.IsZoomed(self.hwnd))
            except (OSError, AttributeError):
                return False
        try:
            return str(self.root.wm_state()) == "zoomed"
        except tk.TclError:
            return False

    def _native(self, hit: str) -> None:
        api = self.api
        x, y = api.cursor()
        api.user32.ReleaseCapture()
        api.user32.PostMessageW(self.hwnd, _WM_NCLBUTTONDOWN, _HT[hit], (x & 0xFFFF) | ((y & 0xFFFF) << 16))

    def start_move(self) -> bool:
        if not self.active:
            return False
        self._native("caption")
        return True

    def start_resize(self, edge: str) -> bool:
        if not self.active:
            return False
        self._native(edge)
        return True

    def minimized(self) -> bool:
        if self.active and self.hwnd:
            try:
                return bool(self.api.user32.IsIconic(self.hwnd))
            except Exception:
                return False
        try:
            return str(self.root.state()) == "iconic"
        except tk.TclError:
            return False

    def minimize(self) -> None:
        if self.active:
            self.api.user32.PostMessageW(self.hwnd, _WM_SYSCOMMAND, _SC_MINIMIZE, 0)
            return
        try:
            self.root.iconify()
        except tk.TclError:
            pass

    def toggle_maximize(self) -> None:
        if self.active:
            command = _SC_RESTORE if self.zoomed() else _SC_MAXIMIZE
            self.api.user32.PostMessageW(self.hwnd, _WM_SYSCOMMAND, command, 0)
            return
        try:
            self.root.state("normal" if self.zoomed() else "zoomed")
        except tk.TclError:
            pass

    def restore(self) -> None:
        if self.active:
            self.api.user32.PostMessageW(self.hwnd, _WM_SYSCOMMAND, _SC_RESTORE, 0)
            self._schedule_surface_refresh()
            return
        try:
            self.root.deiconify()
        except tk.TclError:
            pass

    def ensure_restored(self, timeout_s: float = 0.25) -> bool:
        if not self.active:
            return True
        if not self.minimized():
            return True
        self.restore()
        deadline = time.monotonic() + max(0.0, float(timeout_s))
        while self.minimized() and time.monotonic() < deadline:
            try:
                self.root.update()
            except (tk.TclError, AttributeError):
                break
            if not self.minimized():
                break
            time.sleep(0.015)
        self._schedule_surface_refresh()
        return not self.minimized()

    def system_menu(self, x_root: int, y_root: int) -> None:
        """The window menu (Restore, Move, Size, Minimize, Maximize, Close) at the pointer.

        Posted to Windows (WM_POPUPSYSTEMMENU), which enables the right items; its modal loop,
        like the drag loop, must not start inside a Tk event handler.
        """
        if self.active:
            self.api.user32.PostMessageW(self.hwnd, _WM_POPUPSYSTEMMENU, 0,
                                         (x_root & 0xFFFF) | ((y_root & 0xFFFF) << 16))


def release(root) -> None:
    chrome = getattr(root, "_dolly_window_chrome", None)
    if not isinstance(chrome, WindowChrome):
        return
    try:
        alive = bool(root.winfo_exists())
    except tk.TclError:
        alive = False
    if alive and chrome.frameless:
        chrome.fall_back(show=True)
    chrome.detach()


class EdgeResizer:

    TAG = "DollyWindowEdge"

    def __init__(self, root, chrome: WindowChrome):
        self.root = root
        self.chrome = chrome
        self.cursors: dict = {}
        self.scale = ui_scale(root)
        self._box = None
        self._swallow_release = False
        root.bind_class(self.TAG, "<Motion>", self._on_motion)
        root.bind_class(self.TAG, "<Leave>", self._on_leave)
        root.bind_class(self.TAG, "<ButtonPress-1>", self._on_press)
        root.bind_class(self.TAG, "<ButtonRelease-1>", self._on_release)
        root.bind_class(window_tag(root), "<Configure>", self._forget_box, add="+")
        tag, path = self.TAG, str(root)
        root.bind("<Map>", "+if {[winfo exists %W] && [winfo toplevel %W] eq {" + path + "}"
                  " && [lsearch -exact [bindtags %W] " + tag + "] < 0} {bindtags %W [linsert [bindtags %W] 0 " + tag + "]}")

    def attach(self, widget=None) -> None:
        widget = widget or self.root
        tags = widget.bindtags()
        if self.TAG not in tags:
            widget.bindtags((self.TAG,) + tuple(tags))
        for child in widget.winfo_children():
            if child.winfo_toplevel() is self.root:
                self.attach(child)

    def _forget_box(self, _event=None) -> None:
        self._box = None

    def _window_box(self):
        box = self._box
        if box is None:
            root = self.root
            box = self._box = (root.winfo_rootx(), root.winfo_rooty(), root.winfo_width(), root.winfo_height())
        return box

    def edge(self, x: int, y: int) -> str | None:
        if not self.chrome.active:
            return None
        _x0, _y0, w, h = self._window_box()
        if not (0 <= x < w and 0 <= y < h):
            return None
        scale = self.scale
        edge, corner = max(3, px(scale, EDGE)), px(scale, CORNER)

        def near(value, size, reach):
            return value < reach, value >= size - reach
        left, right = near(x, w, edge)
        top, bottom = near(y, h, edge)
        if not (left or right or top or bottom) or self.chrome.zoomed():
            return None
        left_c, right_c = near(x, w, corner)
        top_c, bottom_c = near(y, h, corner)
        if (top and left_c) or (left and top_c):
            return "nw"
        if (top and right_c) or (right and top_c):
            return "ne"
        if (bottom and left_c) or (left and bottom_c):
            return "sw"
        if (bottom and right_c) or (right and bottom_c):
            return "se"
        return "n" if top else "s" if bottom else "w" if left else "e" if right else None

    def _event_edge(self, event):
        try:
            x0, y0, _w, _h = self._window_box()
            return self.edge(event.x_root - x0, event.y_root - y0)
        except tk.TclError:
            return None

    def _on_motion(self, event):
        if event.state & _BUTTONS_HELD:
            return None
        widget, edge = event.widget, self._event_edge(event)
        try:
            if edge:
                if widget not in self.cursors:
                    drop = getattr(widget, "drop_hover", None)
                    if drop is not None:
                        drop()
                    self.cursors[widget] = widget.cget("cursor")
                widget.configure(cursor=_CURSORS[edge])
                return "break"   # the widget's own hover handling must not replace the resize cursor
            if widget in self.cursors:
                widget.configure(cursor=self.cursors.pop(widget))
        except (tk.TclError, AttributeError):
            self.cursors.pop(widget, None)
        return None

    def _on_leave(self, event):
        widget = event.widget
        if widget in self.cursors:
            try:
                widget.configure(cursor=self.cursors.pop(widget))
            except (tk.TclError, AttributeError):
                self.cursors.pop(widget, None)

    def _on_press(self, event):
        edge = self._event_edge(event)
        self._swallow_release = edge is not None
        if edge is None:
            return None
        self._on_leave(event)
        self.chrome.start_resize(edge)
        return "break"

    def _on_release(self, _event):
        if self._swallow_release:
            # Tk sends the release once Windows' resize loop ends; the widget never saw the press,
            # so a control that acts on release must not act on it.
            self._swallow_release = False
            return "break"
        return None
