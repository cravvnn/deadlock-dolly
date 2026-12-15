"""Direct EXE entry point, startup logging and no-game bundle smoke check."""
from __future__ import annotations

import argparse
from contextlib import redirect_stderr, redirect_stdout
import ctypes
import hashlib
import json
from pathlib import Path
import struct
import sys
import traceback

from . import __version__
from .runtime import application_root, resource_root, is_frozen


def _message(text: str, *, error: bool = False) -> None:
    if sys.platform == "win32":
        try:
            from .ui.scale import enable_dpi_awareness
            enable_dpi_awareness()  # a sharp message box on scaled displays
            api = ctypes.WinDLL("user32", use_last_error=True)
            function = api.MessageBoxW
            function.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint]
            function.restype = ctypes.c_int
            function(None, text, "Deadlock Dolly", 0x10 if error else 0x40)
            return
        except (OSError, AttributeError):
            pass
    if sys.stderr is not None:
        print(text, file=sys.stderr)


def bundle_self_test(report_path: Path, *, hidden: bool = False) -> int:
    """Exercise the actual frozen GUI/runtime without starting or editing a game.

    ``hidden`` keeps the smoke-test window off the screen (withdrawn) so the
    updater's post-install check never flashes a window over the update progress.
    """
    report = {"version": __version__, "frozen": is_frozen(), "platform": sys.platform,
              "pointer_bits": struct.calcsize("P") * 8, "checks": {}, "game_launched": False}
    root = None
    try:
        from . import launcher, branding, controller, gui
        import tkinter as tk
        app = application_root()
        resources = resource_root()
        report["checks"]["paths"] = {
            "app": str(app), "resources": str(resources), "logs": str(controller.ROOT / "logs")}
        assert controller.ROOT == launcher.PACKAGE_ROOT == app, "Log/recovery roots disagree"
        assert branding.ASSETS == resources / "assets", "Icon resource root mismatch"
        if is_frozen():
            assert app != resources, "Portable data must be outside the bundled runtime"
        if sys.platform == "win32":
            assert struct.calcsize("P") == 8, "The Windows bundle must be x64"
        dll = launcher._verified_unlocker()
        report["checks"]["unlocker_sha256"] = hashlib.sha256(dll.read_bytes()).hexdigest()
        # Use the real application, not just a mock Tk root. This imports the
        # camera editor, creates its widgets, exercises its icon and closes it.
        # DPI aware like the editor, so the minimum-size checks see its real layout.
        branding.set_taskbar_identity()
        from .ui.scale import enable_dpi_awareness
        enable_dpi_awareness()
        root = tk.Tk()
        if hidden:
            root.withdraw()
        app_ui = gui.DollyApp(root)
        from .update_ui import UpdateUI
        app_ui.update_manager = UpdateUI(app_ui, skip_startup=True)
        root.update_idletasks()
        root.update()
        # Exercise the sidebar tab-switch path (_select_page) as well as minimum-size
        # export controls on the actual frozen Windows GUI without a game.
        root.geometry(app_ui._main_size(1000, 700))
        app_ui._select_page(app_ui.export_tab)
        root.update()
        if not hidden and (str(root.wm_state()) != "normal" or not root.winfo_ismapped()):
            raise RuntimeError("Switching to Export hid or unmapped the main window")
        def visible(name):
            widget = getattr(app_ui, name)
            root.update_idletasks()
            if hidden:
                # Geometry is still laid out while withdrawn; the mapped flag is
                # not meaningful off-screen, so only the size checks apply.
                if widget.winfo_width() <= 1 or widget.winfo_height() <= 1:
                    raise RuntimeError(f"Layout collapses {name} at the minimum window size")
                return
            x = widget.winfo_rootx() - root.winfo_rootx()
            y = widget.winfo_rooty() - root.winfo_rooty()
            if (not widget.winfo_ismapped() or x < 0 or y < 0
                    or x + widget.winfo_width() > root.winfo_width()
                    or y + widget.winfo_height() > root.winfo_height()):
                raise RuntimeError(f"Layout clips {name} at the minimum window size")
        # Recording is the page's last card: each action scrolls into view and fits there.
        names = ["video_path_entry", "video_start_button", "video_stop_button", "video_cancel_button"]
        if getattr(app_ui, "renderlock_card", None) is not None:
            names[1:1] = ["renderlock_export_button", "renderlock_cancel_button"]
        for name in names:
            app_ui.export_page.reveal(getattr(app_ui, name))
            visible(name)
        app_ui.notebook.select(app_ui.settings_tab)
        root.update()
        for name in ("reshade_path_entry", "reshade_configure_button", "reshade_disable_button", "reshade_forget_button"):
            app_ui.settings_page.reveal(getattr(app_ui, name))
            visible(name)
        app_ui.notebook.select(app_ui.setup_tab)
        app_ui.full_editor.set(False)
        app_ui._apply_editor_mode()
        root.update()
        # Replay Library and its match fetcher remain reachable beside always-available pages.
        app_ui.library_page.reveal(app_ui.replay_tree)
        visible("replay_tree")
        visible("fetch_match_button")
        report["checks"]["library_replay_view"] = True
        app_ui.full_editor.set(True)
        app_ui._apply_editor_mode()
        app_ui._select_page(app_ui.camera_tab)
        root.update()
        if not hidden and (str(root.wm_state()) != "normal" or not root.winfo_ismapped()):
            raise RuntimeError("Switching to Camera hid or unmapped the main window")
        visible("slider")
        # Citadel DOF lives on Look; widgets on a page stay mapped while scrolled away.
        app_ui._select_page(app_ui.cvar_tab)
        root.update()
        if not hidden and (str(root.wm_state()) != "normal" or not root.winfo_ismapped()):
            raise RuntimeError("Switching to Look hid or unmapped the main window")
        app_ui.look_page.reveal(app_ui.citadel_dof_checkbox)
        root.update_idletasks()
        report["checks"]["citadel_dof_card"] = bool(app_ui.citadel_dof_checkbox.winfo_ismapped())
        app_ui.notebook.select(app_ui.camera_tab)
        app_ui.full_editor.set(False)
        app_ui._apply_editor_mode()
        assert app_ui.notebook.select() == str(app_ui.camera_tab)
        assert app_ui.notebook.tab(app_ui.camera_tab, "state") == "normal"
        assert app_ui.notebook.tab(app_ui.cvar_tab, "state") == "normal"
        report["checks"]["all_editor_pages_available"] = True
        from .discord_presence import APPLICATION_ID
        assert APPLICATION_ID.isascii() and APPLICATION_ID.isdecimal()
        assert app_ui._discord_presence is None, "Bundle checks must not publish Discord activity"
        assert app_ui.discord_presence.get() == app_ui.app_settings.discord_presence
        report["checks"]["discord_presence"] = "configured; settings available; no activity published"
        report["checks"]["export_layout"] = "minimum_window_controls_visible"
        if sys.platform == "win32":
            root.iconbitmap(str(branding.ASSETS / "dolly.ico"))  # No silent PNG fallback in this gate.
        else:
            branding.apply_window_icon(root)
        report["checks"]["tk"] = str(root.tk.call("info", "patchlevel"))
        report["checks"]["gui"] = "created_and_updated"
        app_ui._destroy()
        root = None
        report["passed"] = True
    except Exception:
        report.update(passed=False, error=traceback.format_exc())
    finally:
        if root is not None:
            try:
                root.destroy()
            except Exception:
                # The window can already be gone when a user closes the smoke
                # window early; the report above still records the outcome.
                pass
    report_path = Path(report_path)
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 0 if report["passed"] else 1


def _run(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Deadlock Dolly portable desktop editor")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--recover", action="store_true", help="Restore pending game configuration; close Deadlock first")
    group.add_argument("--self-test", metavar="REPORT_JSON", type=Path, help="Check this bundle without launching a game")
    group.add_argument("--self-test-hidden", metavar="REPORT_JSON", type=Path,
                       help=argparse.SUPPRESS)
    group.add_argument("--cleanup-session", nargs="+", metavar="SESSION_AND_HANDLES", help=argparse.SUPPRESS)
    group.add_argument("--updated", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("shot", nargs="?", type=Path,
                        help="Optional saved Dolly shot/scene .json file to open on startup")
    options = parser.parse_args(argv)
    if options.cleanup_session:
        from .session_cleanup import wait_and_cleanup
        if len(options.cleanup_session) not in (2, 3):
            parser.error("--cleanup-session takes a session folder and one or two handles")
        directory, *handles = options.cleanup_session
        return wait_and_cleanup(Path(directory), *(int(handle) for handle in handles))
    if options.self_test:
        return bundle_self_test(options.self_test)
    if options.self_test_hidden:
        return bundle_self_test(options.self_test_hidden, hidden=True)
    if options.recover:
        from .launcher import recover_pending
        restored = recover_pending()
        _message(f"Recovered or cleaned {len(restored)} session(s)." if restored else
                 "No pending recovery or temporary-folder cleanup is needed.")
        return 0
    from .update_ui import recover_pending
    if recover_pending():
        return 0
    from .__main__ import main as gui_main
    return gui_main(initial_shot=options.shot)


def main(argv: list[str] | None = None) -> int:
    arguments = list(sys.argv[1:] if argv is None else argv)
    if len(arguments) == 2 and arguments[0] == '--player-encode-worker':
        from .player_encode import worker_main
        return worker_main(Path(arguments[1]))
    log = application_root() / "logs" / "Dolly_startup.log"
    try:
        log.parent.mkdir(parents=True, exist_ok=True)
        with log.open("a", encoding="utf-8", buffering=1) as output:
            # PyInstaller --windowed sets stdout/stderr to None. Own the log
            # inside this process instead of relaunching the EXE as Python.
            with redirect_stdout(output), redirect_stderr(output):
                print(f"Deadlock Dolly {__version__}; frozen={is_frozen()}")
                try:
                    return _run(arguments)
                except Exception:
                    traceback.print_exc()
                    raise
    except Exception as exc:
        _message(f"Dolly could not start: {exc}\n\nStartup log: {log}\n"
                 "Extract the entire package to a writable folder.", error=True)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
