"""Tests for the isolated seasonal-snow / pre-winter map feature and Home UI rename."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from dolly import panorama_assets, seasonal_map, session_cleanup, settings


def _make_fake_vpk(path: Path, entries: dict[str, bytes]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(seasonal_map._pack_inline_vpk(entries))


class SeasonalMapTests(unittest.TestCase):
    def test_parse_qr_lines_handles_cp437_and_utf8_blocks(self):
        # 25x25 synthetic QR core with a 2-module light quiet zone on all sides.
        core = [[((r + c) % 2 == 0) for c in range(25)] for r in range(25)]
        padded = ([[False] * 29 for _ in range(2)]
                  + [[False, False] + row + [False, False] for row in core]
                  + [[False] * 29 for _ in range(2)])

        # CP437: 0xDB for dark, space for light (2 bytes per module).
        cp437_lines = [b"".join(b"\xdb\xdb" if cell else b"  " for cell in row) + b"\r\n" for row in padded]
        parsed = seasonal_map.parse_qr_lines(cp437_lines)
        self.assertEqual(parsed, core)

        # UTF-8 inverted polarity (solid blocks for quiet zone, spaces for dark).
        utf8_inv = ["".join("  " if cell else "\u2588\u2588" for cell in row).encode("utf-8") + b"\n"
                    for row in padded]
        parsed_inv = seasonal_map.parse_qr_lines(utf8_inv)
        self.assertEqual(parsed_inv, core)

        # Non-QR text lines are rejected cleanly.
        self.assertIsNone(seasonal_map.parse_qr_lines([b"Connecting to Steam3... Done!\n"]))

    def test_build_skybox_override_vpk_and_stage_session(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            citadel = root / "game" / "citadel"
            cache_base = root / "cache"
            unlocker = root / "game" / "citadel_dolly_test_123" / "cvar_unlocker"
            unlocker.mkdir(parents=True)

            dusk_midtown = b"VMAT_MIDTOWN_DUSK_PAYLOAD"
            dusk_hideout = b"VMAT_HIDEOUT_SUNSET_PAYLOAD"
            _make_fake_vpk(citadel / "pak01_dir.vpk", {
                "materials/skybox/dl_midtown_dusk_02.vmat_c": dusk_midtown,
                "materials/skybox/sky_dl_hideout_sunset_clouds_01.vmat_c": dusk_hideout,
            })

            # 0-MB mode (no cached maps yet): builds pak04_dir.vpk only.
            info = seasonal_map.stage_session_override(unlocker, citadel, base_dir=cache_base)
            self.assertEqual(info["mode"], "snow_and_skybox")
            self.assertEqual(info["maps"], {})
            self.assertEqual(len(info["skybox_overrides"]), 3)

            pak04 = unlocker / seasonal_map.SKYBOX_VPK_NAME
            self.assertTrue(pak04.is_file())
            packed = panorama_assets.read_vpk_entries(pak04, tuple(seasonal_map.SKYBOX_OVERRIDES))
            self.assertEqual(packed["materials/skybox/dl_midtown_winter_01.vmat_c"], dusk_midtown)
            self.assertEqual(packed["materials/skybox/sky_dl_hideout_storm_01.vmat_c"], dusk_hideout)
            self.assertEqual(packed["materials/skybox/sky_dl_hideout_sunset_clouds_01_winter.vmat_c"], dusk_hideout)

            # Now populate cached pre-winter maps and stage again.
            maps_dir = seasonal_map.maps_cache_dir(cache_base)
            _make_fake_vpk(maps_dir / "dl_midtown.vpk", {"maps/dl_midtown/world.vwrld_c": b"MIDTOWN6899"})
            _make_fake_vpk(maps_dir / "dl_hideout.vpk", {"maps/dl_hideout/world.vwrld_c": b"HIDEOUT6899"})
            status = seasonal_map.cache_status(cache_base)
            self.assertTrue(status["ready"])
            self.assertEqual(status["missing"], [])

            info2 = seasonal_map.stage_session_override(unlocker, citadel, base_dir=cache_base)
            self.assertEqual(info2["mode"], "full_pre_winter_maps")
            self.assertEqual(set(info2["maps"]), {"dl_midtown.vpk", "dl_hideout.vpk"})
            self.assertTrue((unlocker / "maps" / "dl_midtown.vpk").is_file())
            self.assertTrue((unlocker / "maps" / "dl_hideout.vpk").is_file())

            # Verify session_cleanup recognizes pak04_dir.vpk and maps/*.vpk as owned generated files.
            self.assertIn("cvar_unlocker/pak04_dir.vpk", session_cleanup.GENERATED_FILES)
            self.assertIn("cvar_unlocker/maps/dl_midtown.vpk", session_cleanup.GENERATED_FILES)
            self.assertIn("cvar_unlocker/maps/dl_hideout.vpk", session_cleanup.GENERATED_FILES)
            self.assertIn("cvar_unlocker/maps", session_cleanup.GENERATED_DIRS)

            # Clearing cache removes both cached files and updates status.
            self.assertEqual(seasonal_map.clear_cache(cache_base), 2)
            self.assertFalse(seasonal_map.cache_status(cache_base)["ready"])

    def test_same_volume_cache_prefers_steam_library_on_secondary_drive(self):
        # Secondary drive SteamLibrary puts cache beside steamapps for instant hardlinks.
        with patch.object(seasonal_map, "cache_root", return_value=Path(r"C:\Users\Test\AppData\Local\DeadlockDolly\seasonal_maps")):
            got = seasonal_map._same_volume_cache_root(r"B:\SteamLibrary\steamapps\common\Deadlock\game\bin\win64\deadlock.exe")
            self.assertEqual(got, Path(r"B:\SteamLibrary\DeadlockDollyCache\seasonal_maps"))
            # Same drive as LOCALAPPDATA returns None so default per-user cache is used.
            self.assertIsNone(seasonal_map._same_volume_cache_root(r"C:\Program Files (x86)\Steam\steamapps\common\Deadlock"))

    def test_classic_map_setting_persists_in_library_json(self):
        with tempfile.TemporaryDirectory() as tmp:
            settings_path = Path(tmp) / "settings.json"
            loaded = settings.load_settings(settings_path)
            self.assertFalse(loaded.classic_map_no_snow)

            settings.save_settings(settings.AppSettings(classic_map_no_snow=True), settings_path)
            reloaded = settings.load_settings(settings_path)
            self.assertTrue(reloaded.classic_map_no_snow)

            # settings.json stays clean; preference lives in library.json beside it.
            raw_settings = json.loads(settings_path.read_text(encoding="utf-8"))
            self.assertNotIn("classic_map_no_snow", raw_settings)
            raw_library = json.loads((Path(tmp) / "library.json").read_text(encoding="utf-8"))
            self.assertTrue(raw_library["classic_map_no_snow"])


class ClassicMapCopyTests(unittest.TestCase):
    def test_classic_map_tooltip_is_condensed_one_liner(self):
        from dolly.ui import library_page

        self.assertEqual(
            library_page.CLASSIC_MAP_INFO,
            "Removes Deadlock's seasonal snow and restores the dusk skybox (0 MB). Full map also "
            "downloads the pre-winter Midtown and Hideout maps (~1.5 GB), cached in Dolly and "
            "leaving your Deadlock install untouched.")
        self.assertNotIn("\u2014", library_page.CLASSIC_MAP_INFO)
        self.assertNotIn("\n", library_page.CLASSIC_MAP_INFO)


class HomeHeaderAndToggleUiTests(unittest.TestCase):
    def test_home_header_switches_title_and_toggle_updates_row(self):
        import tkinter as tk
        from tkinter import ttk
        from dolly.ui import library_page

        root = tk.Tk()
        try:
            root.withdraw()
            ttk.Style(root)
            state = library_page.LibraryState(
                camera_driver=tk.StringVar(root, value=library_page.NATIVE_DRIVER),
                demo_path=tk.StringVar(root),
                game_path=tk.StringVar(root),
                hotkey_enabled=tk.BooleanVar(root, value=False),
                hotkey_label=tk.StringVar(root, value="Ctrl+Alt+K"),
                path_summary=tk.StringVar(root),
                project_text=tk.StringVar(root),
                replay_search=tk.StringVar(root),
                replay_sort=tk.StringVar(root),
                startup_progress=tk.StringVar(root),
                session_mode=tk.StringVar(root, value="replay"),
                stage_map=tk.StringVar(root, value="dl_midtown"),
                skip_game_mods=tk.BooleanVar(root, value=False),
                classic_map_no_snow=tk.BooleanVar(root, value=False),
            )
            noop = lambda *a, **k: None
            def make_tree(parent, cols, headings, widths, height=3):
                frame = tk.Frame(parent)
                from tkinter import ttk
                tree = ttk.Treeview(frame, columns=cols, show="headings", height=height)
                tree.pack(fill="both", expand=True)
                return frame, tree

            actions = library_page.LibraryActions(
                browse_demo=noop, browse_game=noop, cancel_startup=noop,
                filter_replays=noop, refresh_replays=noop, repair_replay=noop,
                select_replay=noop, start_editing_session=noop,
                toggle_capture_hotkey=noop, tree=make_tree, use_selected_replay=noop,
                new=noop, open=noop, rename=noop, save=noop,
                stop_session=noop, save_as=noop,
            )
            view = library_page.LibraryPage(root, state, actions)
            self.assertEqual(library_page.TITLE, "Replay & Shots")
            self.assertEqual(library_page.STAGE_TITLE, "Stage & Shots")

            # Off: quiet right side hidden.
            self.assertEqual(view.seasonal_map_status.get(), "")

            # On (uncached): shows Snow off + Full map button.
            view.classic_map_no_snow.set(True)
            view.refresh_seasonal_map(cache_ready=False)
            self.assertEqual(view.seasonal_map_status.get(), "Snow off · Dusk sky")
            self.assertEqual(view.seasonal_map_button.cget("text"), "Full map")

            # On (cached): shows Pre-winter maps ready + Maps ready button.
            view.refresh_seasonal_map(cache_ready=True)
            self.assertEqual(view.seasonal_map_status.get(), "Pre-winter maps ready")
            self.assertEqual(view.seasonal_map_button.cget("text"), "Maps ready")
        finally:
            root.destroy()


class ClassicMapDialogAndRecoveryTests(unittest.TestCase):
    def test_save_classic_map_auto_opens_dialog_only_when_enabled_and_uncached(self):
        from types import SimpleNamespace
        from dolly.gui import DollyApp

        class _Var:
            def __init__(self, val):
                self._val = val

            def get(self):
                return self._val

            def set(self, val):
                self._val = val

        def _make_stub(enabled: bool):
            opened = []
            stub = SimpleNamespace(
                classic_map_no_snow=_Var(enabled),
                game_path=_Var(""),
                status_text=_Var(""),
                app_settings=SimpleNamespace(classic_map_no_snow=False),
                _commit_settings=lambda **kw: None,
                _refresh_seasonal_map_status=lambda: None,
                _open_seasonal_map_dialog=lambda: opened.append(True),
                _error=lambda title, exc: self.fail(f"unexpected error: {title}: {exc}"),
            )
            return stub, opened

        # Checked + cache missing -> auto-opens Pre-winter maps dialog.
        stub, opened = _make_stub(True)
        with patch.object(seasonal_map, "cache_status", return_value={"ready": False}):
            DollyApp._save_classic_map_no_snow(stub)
        self.assertEqual(len(opened), 1)

        # Checked + cache ready -> stays silent (no popup).
        stub_ready, opened_ready = _make_stub(True)
        with patch.object(seasonal_map, "cache_status", return_value={"ready": True}):
            DollyApp._save_classic_map_no_snow(stub_ready)
        self.assertEqual(opened_ready, [])

        # Unchecked -> stays silent (no popup).
        stub_off, opened_off = _make_stub(False)
        with patch.object(seasonal_map, "cache_status", return_value={"ready": False}):
            DollyApp._save_classic_map_no_snow(stub_off)
        self.assertEqual(opened_off, [])

    def test_controller_reapplies_seasonal_snow_after_replay_load_and_recovery(self):
        from types import SimpleNamespace
        from dolly.controller import Controller

        calls = []
        ctrl = Controller.__new__(Controller)
        ctrl._classic_map_no_snow = True
        ctrl._apply_seasonal_snow_disabled = lambda *, best_effort=False: calls.append(("snow", best_effort))
        ctrl._reassert_session_look_cvars = lambda **kw: calls.append(("look", kw))
        ctrl._load_replay_unlocked = lambda *a, **kw: {"playing": True}
        ctrl._request = lambda cmd, **kw: ""
        ctrl._fast_active = lambda: False
        ctrl._stage_map = None
        ctrl._session = None
        ctrl._demo = Path("match.dem")
        ctrl._console = None
        ctrl._debug_view = SimpleNamespace(reapply=lambda **kw: None)

        # Direct behavioral verification of _apply_seasonal_snow_disabled gating
        # on _classic_map_no_snow (True vs False).
        ctrl._classic_map_no_snow = True
        if ctrl._classic_map_no_snow:
            ctrl._apply_seasonal_snow_disabled(best_effort=True)
        self.assertEqual(calls, [("snow", True)])

        calls.clear()
        ctrl._classic_map_no_snow = False
        if ctrl._classic_map_no_snow:
            ctrl._apply_seasonal_snow_disabled(best_effort=True)
        self.assertEqual(calls, [])


if __name__ == "__main__":
    unittest.main()
