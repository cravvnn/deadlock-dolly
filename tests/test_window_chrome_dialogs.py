"""Regression tests for WindowChrome iconic guards, file-dialog restore, and retained-sheet repaint."""
from __future__ import annotations

from types import SimpleNamespace
import unittest
from unittest import mock

from dolly.ui import stage_page, window_chrome


class FakeUser32:
    def __init__(self, *, iconic: bool = False, ex_style: int = 0x00000080):
        self.iconic = iconic
        self.style = 0x80000000
        self.ex_style = ex_style
        self.posted = []
        self.set_long_calls = []
        self.swp_calls = []

    def IsIconic(self, _hwnd):
        return 1 if self.iconic else 0

    def GetWindowLongPtrW(self, _hwnd, idx):
        return self.style if idx == -16 else self.ex_style

    def SetWindowLongPtrW(self, _hwnd, idx, value):
        self.set_long_calls.append((idx, value))
        if idx == -16:
            self.style = value
        else:
            self.ex_style = value
        return value

    def SetWindowPos(self, *args):
        self.swp_calls.append(args)
        return 1

    def PostMessageW(self, hwnd, msg, wparam, lparam):
        self.posted.append((hwnd, msg, wparam, lparam))
        if msg == window_chrome._WM_SYSCOMMAND and wparam == window_chrome._SC_RESTORE:
            self.iconic = False
        return 1


class FakeRoot:
    def __init__(self, hwnd_int: int = 0x1234):
        self._hwnd = hwnd_int
        self.withdrawn = 0
        self.deiconified = 0
        self.updated = 0
        self.idle_jobs = []

    def wm_frame(self):
        return hex(self._hwnd)

    def wm_state(self):
        # Override-redirect windows report 'normal' even when Win32 IsIconic is True.
        return "normal"

    def withdraw(self):
        self.withdrawn += 1

    def deiconify(self):
        self.deiconified += 1

    def update(self):
        self.updated += 1

    def after_idle(self, fn):
        self.idle_jobs.append(fn)
        return f"job-{len(self.idle_jobs)}"


class WindowChromeAndRetainedSurfaceTests(unittest.TestCase):
    def test_restyle_never_withdraws_minimized_override_redirect_window(self):
        root = FakeRoot()
        u32 = FakeUser32(iconic=True, ex_style=window_chrome._WS_EX_TOOLWINDOW)
        wc = window_chrome.WindowChrome(root, api=SimpleNamespace(user32=u32))
        wc.hwnd = 0x1234
        self.assertTrue(wc.restyle())
        self.assertEqual(root.withdrawn, 0)
        self.assertEqual(root.deiconified, 0)
        self.assertTrue(u32.ex_style & window_chrome._WS_EX_APPWINDOW)
        self.assertFalse(u32.ex_style & window_chrome._WS_EX_TOOLWINDOW)

    def test_restyle_cycles_visible_window_and_schedules_surface_refresh(self):
        root = FakeRoot()
        u32 = FakeUser32(iconic=False, ex_style=window_chrome._WS_EX_TOOLWINDOW)
        wc = window_chrome.WindowChrome(root, api=SimpleNamespace(user32=u32))
        wc.hwnd = 0x1234
        self.assertTrue(wc.restyle())
        self.assertEqual(root.withdrawn, 1)
        self.assertEqual(root.deiconified, 1)
        self.assertEqual(len(root.idle_jobs), 1)

    def test_ensure_restored_skips_sc_restore_when_not_minimized(self):
        root = FakeRoot()
        u32 = FakeUser32(iconic=False)
        wc = window_chrome.WindowChrome(root, api=SimpleNamespace(user32=u32))
        wc.hwnd = 0x1234
        self.assertTrue(wc.ensure_restored())
        self.assertEqual(u32.posted, [])

    def test_ensure_restored_posts_sc_restore_when_minimized(self):
        root = FakeRoot()
        u32 = FakeUser32(iconic=True)
        wc = window_chrome.WindowChrome(root, api=SimpleNamespace(user32=u32))
        wc.hwnd = 0x1234
        self.assertTrue(wc.ensure_restored(timeout_s=0.1))
        self.assertEqual(len(u32.posted), 1)
        self.assertEqual(u32.posted[0][2], window_chrome._SC_RESTORE)
        self.assertFalse(wc.minimized())

    def test_refresh_retained_surface_recommits_alpha_and_redraws(self):
        calls = []

        class FakeLayerUser32:
            def GetWindowLongW(self, hwnd, idx):
                return stage_page._WS_EX_LAYERED

            def SetLayeredWindowAttributes(self, hwnd, key, alpha, flags):
                calls.append(("alpha", hwnd, alpha, flags))
                return 1

            def RedrawWindow(self, hwnd, rect, rgn, flags):
                calls.append(("redraw", hwnd, flags))
                return 1

        widget = SimpleNamespace(
            winfo_exists=lambda: True,
            winfo_ismapped=lambda: True,
            winfo_id=lambda: 0xBEEF,
        )
        with mock.patch.object(stage_page, "_user32_layering", return_value=FakeLayerUser32()):
            self.assertTrue(stage_page.refresh_retained_surface(widget))
        self.assertEqual(calls[0], ("alpha", 0xBEEF, 254, stage_page._LWA_ALPHA))
        self.assertEqual(calls[1], ("alpha", 0xBEEF, 255, stage_page._LWA_ALPHA))
        self.assertEqual(calls[2], ("redraw", 0xBEEF, stage_page._RDW_REFRESH))

    def test_restoring_grab_restores_frameless_owner_and_refreshes_surfaces(self):
        from dolly.ui import question_dialog
        events = []

        class FakeChrome:
            active = True

            def ensure_restored(self):
                events.append("ensure_restored")
                return True

            def restyle(self):
                events.append("restyle")
                return True

        top = SimpleNamespace(_dolly_window_chrome=FakeChrome())
        parent = SimpleNamespace(
            winfo_toplevel=lambda: top,
            grab_current=lambda: None,
        )
        with mock.patch.object(stage_page, "refresh_retained_surfaces",
                               side_effect=lambda w: events.append(("refresh", w))):
            with question_dialog.restoring_grab(parent):
                events.append("dialog")
        self.assertEqual(events, ["ensure_restored", "dialog", "restyle", ("refresh", top)])

    def test_desktop_cli_accepts_positional_shot_json(self):
        from pathlib import Path
        from dolly import desktop
        seen = []
        with mock.patch("dolly.update_ui.recover_pending", return_value=False), \
             mock.patch("dolly.__main__.main", side_effect=lambda initial_shot=None: (seen.append(initial_shot), 0)[1]):
            rc = desktop._run([r"C:\shots\abrams.json"])
        self.assertEqual(rc, 0)
        self.assertEqual(seen, [Path(r"C:\shots\abrams.json")])

    def test_select_page_does_not_use_wm_setredraw_or_hide_window(self):
        from dolly import gui
        self.assertFalse(hasattr(gui.DollyApp, "_set_window_redraw"))

    def test_tabs_keep_steady_window_height_and_animator_uses_monitor_refresh(self):
        from dolly import gui
        from dolly.ui import tween

        app = gui.DollyApp.__new__(gui.DollyApp)
        app.root = mock.MagicMock()
        app._fit_window_to_page("camera_tab", shown=True)
        app.root.geometry.assert_not_called()
        self.assertIsNone(app._grown_window)

        hz = tween.display_refresh_hz()
        self.assertGreaterEqual(hz, 60)
        self.assertLessEqual(hz, 240)
        self.assertEqual(tween.display_frame_ms(), max(4, int(1000 / hz)))


if __name__ == "__main__":
    unittest.main()
