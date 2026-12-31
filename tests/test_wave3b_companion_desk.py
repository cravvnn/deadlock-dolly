"""Regression tests for Wave 3B: Slim Kara Out-of-Game Companion Desk.

Verifies the 5-tab default layout, lazy deferral of legacy Camera/Look/Scene
desktop editors, safe operation when opening projects and polling status with
legacy editors deferred, and live ON -> OFF -> ON toggling with persistence.
"""
from __future__ import annotations

import os
from pathlib import Path
import tempfile
import tkinter as tk
import unittest
from unittest.mock import patch

from dolly import gui, settings as prefs
from dolly.object_model import PlacedObject
from dolly.path import CvarTrack, Keyframe, Project, TrackKey
from dolly.ui import library_page, settings_page


def _cleanup_app(app, root):
    try:
        if app is not None:
            app.closed = True
        for job in root.tk.splitlist(root.tk.call("after", "info")):
            try:
                root.after_cancel(job)
            except tk.TclError:
                pass
        root.destroy()
    except tk.TclError:
        pass


def _sample_project() -> Project:
    proj = Project(
        name="Wave3BShot",
        keyframes=[
            Keyframe(time=0.0, x=0.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=16 / 9),
            Keyframe(time=2.5, x=120.0, y=40.0, z=130.0, pitch=-8.0, yaw=45.0, roll=2.0, aspect_ratio=2.0),
        ],
        tracks=[
            CvarTrack("fov_cs_debug", [TrackKey(0.0, 90.0), TrackKey(2.5, 70.0)], "smooth"),
        ],
        setup_values={"r_drawviewmodel": 0.0},
        objects=[
            PlacedObject(
                library_id="stock_prop",
                model="models/heroes/atlas/atlas.vmdl_c",
                position=[10.0, 20.0, 0.0],
                angles=[0.0, 90.0, 0.0],
                uid=1,
                name="Atlas",
            )
        ],
    )
    proj.validate()
    return proj


class Wave3BCompanionDeskTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.env = patch.dict(os.environ, {"APPDATA": self.temp.name})
        self.env.start()

    def tearDown(self):
        self.env.stop()
        self.temp.cleanup()

    def _make_app(self):
        root = tk.Tk()
        root.withdraw()
        with patch.object(gui.DollyApp, "_submit", return_value=False):
            app = gui.DollyApp(root)
        root.update_idletasks()
        return root, app

    def test_default_startup_shows_five_tabs_and_defers_legacy_editors(self):
        root, app = self._make_app()
        try:
            # Default preference is OFF and aliased cleanly to full_editor.
            self.assertFalse(app.show_legacy_desktop_editors.get())
            self.assertIs(app.full_editor, app.show_legacy_desktop_editors)

            # Exactly 5 visible Kara tabs in exact order, stacked contiguously.
            visible = app.sidebar.visible_items()
            self.assertEqual([item.title for item in visible], ["Home", "Export", "Tools", "Controls", "Settings"])
            tops = [item.top for item in visible]
            self.assertEqual(tops, sorted(tops))
            for i in range(1, len(tops)):
                self.assertEqual(tops[i] - tops[i - 1], app.sidebar._row)

            # Legacy tabs are hidden in notebook and not eagerly constructed.
            for tab in (app.camera_tab, app.cvar_tab, app.scene_tab):
                self.assertEqual(app.notebook.tab(tab, "state"), "hidden")
            for tab in (app.setup_tab, app.export_tab, app.tools_tab, app.controls_tab, app.settings_tab):
                self.assertEqual(app.notebook.tab(tab, "state"), "normal")

            self.assertEqual(app._legacy_tabs_built, set())
            self.assertIsNone(app.camera_view)
            self.assertIsNone(app.look_view)
            self.assertIsNone(app.scene_view)
            self.assertIsNone(app.camera_page)
            self.assertIsNone(app.look_page)
            self.assertIsNone(app.scene_page)
            self.assertIsNone(app.camera_curve_workspace)
            self.assertIsNone(app.fixed_dialog)

            # Calm Kara F8 guidance note present on Home (Replay and Stage).
            self.assertEqual(str(app.library_view.replay_f8_note.cget("text")), library_page.IN_GAME_EDITOR_NOTE)
            self.assertEqual(str(app.library_view.stage_f8_note.cget("text")), library_page.IN_GAME_EDITOR_NOTE)
            self.assertIn("inside Deadlock with F8", library_page.IN_GAME_EDITOR_NOTE)

            # Settings opt-in toggle exists and defaults OFF.
            self.assertEqual(
                str(app.settings_view.legacy_editors_checkbox.cget("text")),
                settings_page.LEGACY_EDITORS_LABEL,
            )
            self.assertFalse(app.settings_view.show_legacy_desktop_editors.get())
        finally:
            _cleanup_app(app, root)

    def test_five_tab_navigation_open_project_and_status_poll_with_deferred_legacy(self):
        root, app = self._make_app()
        try:
            # Switch through all 5 core tabs (plus Home Stage mode) cleanly.
            app.library_view.set_mode("stage")
            root.update_idletasks()
            app.library_view.set_mode("replay")
            for tab in (app.export_tab, app.tools_tab, app.controls_tab, app.settings_tab, app.setup_tab):
                app._select_page(tab)
                root.update_idletasks()
                self.assertEqual(app.notebook.select(), str(tab))
                self.assertEqual(app.sidebar.selected, str(tab))

            # Open a full saved shot file while legacy tabs are deferred.
            shot_file = Path(self.temp.name) / "wave3b_test.dolly.json"
            _sample_project().save(shot_file)
            with patch.object(app, "_offer_replay_tick_rate"):
                app.open_path(shot_file)
            root.update_idletasks()

            # Must remain on Home (never force-switch to hidden Camera tab) and stay deferred.
            self.assertEqual(app.notebook.select(), str(app.setup_tab))
            self.assertEqual(app._legacy_tabs_built, set())
            self.assertEqual(len(app.project.keyframes), 2)
            self.assertEqual(len(app.camera_tree.get_children()), 2)
            self.assertEqual(len(app.track_tree.get_children()), 1)

            # Headless selection, scrubbing, capture mode, roster, and live poll work cleanly.
            app.camera_tree.selection_set("1")
            app._select_key()
            self.assertEqual(app._selection_index(app.camera_tree), 1)
            app._set_time(1.25)
            app._slide(1.5)
            app.capture_mode.set("Timed shot")
            app._capture_mode_changed()
            app._refresh_weather()
            app._refresh_citadel_dof()
            app._attach_roster_changed({"available": True, "players": []})
            app._attach_bones_changed({"handle": 1, "model": "", "names": ("head",)})

            live_status = {
                "connected": True,
                "game_running": True,
                "unlocker_ready": True,
                "playing": False,
                "startup_stage": "editing_ready",
                "camera_backend": "native",
                "debug_view": "normal",
                "message": "Replay ready.",
            }
            with patch.object(app.controller, "status", return_value=live_status), \
                 patch.object(app, "_refresh_video"), \
                 patch.object(app, "_refresh_discord_presence"), \
                 patch.object(app, "_check_paused_memory"), \
                 patch.object(app, "_refresh_renderer_pressure"), \
                 patch.object(app, "_check_capture_listener"), \
                 patch("dolly.editor_session.poll"):
                app._poll_once()

            self.assertEqual(app._legacy_tabs_built, set())
            self.assertIsNone(app.camera_view)
        finally:
            _cleanup_app(app, root)

    def test_toggle_legacy_editors_on_off_on_and_persistence(self):
        root, app = self._make_app()
        try:
            # Load a shot and select keyframe 1 while legacy editors are deferred.
            shot_file = Path(self.temp.name) / "toggle_test.dolly.json"
            _sample_project().save(shot_file)
            with patch.object(app, "_offer_replay_tick_rate"):
                app.open_path(shot_file)
            app.camera_tree.selection_set("1")

            # Navigate to Settings and toggle legacy editors ON.
            app._select_page(app.settings_tab)
            app.show_legacy_desktop_editors.set(True)
            app._save_legacy_editors_preference()
            root.update_idletasks()

            self.assertTrue(prefs.load_settings().full_editor)
            self.assertEqual(
                [item.title for item in app.sidebar.visible_items()],
                ["Home", "Camera", "Look", "Scene", "Export", "Tools", "Controls", "Settings"],
            )
            self.assertEqual(app.sidebar.selected, str(app.settings_tab))
            self.assertIsNotNone(app.camera_view)
            self.assertIsNotNone(app.look_view)
            self.assertIsNotNone(app.scene_view)
            self.assertIsNotNone(app.camera_curve_workspace)
            self.assertEqual(app._selection_index(app.camera_tree), 1)
            for tab in (app.camera_tab, app.cvar_tab, app.scene_tab):
                self.assertEqual(app.notebook.tab(tab, "state"), "normal")

            first_views = (app.camera_view, app.look_view, app.scene_view)

            # Visit every legacy tab to confirm layout and playback dock adoption work.
            for tab in (app.camera_tab, app.cvar_tab, app.scene_tab):
                app._select_page(tab)
                root.update_idletasks()
                self.assertEqual(app.notebook.select(), str(tab))
                self.assertEqual(app.sidebar.selected, str(tab))

            # Toggle legacy editors OFF while currently viewing Camera -> switches back to Home!
            app._select_page(app.camera_tab)
            app.show_legacy_desktop_editors.set(False)
            app._save_legacy_editors_preference()
            root.update_idletasks()

            self.assertFalse(prefs.load_settings().full_editor)
            self.assertEqual(app.notebook.select(), str(app.setup_tab))
            self.assertEqual(app.sidebar.selected, str(app.setup_tab))
            visible = app.sidebar.visible_items()
            self.assertEqual([item.title for item in visible], ["Home", "Export", "Tools", "Controls", "Settings"])
            for i in range(1, len(visible)):
                self.assertEqual(visible[i].top - visible[i - 1].top, app.sidebar._row)
            for tab in (app.camera_tab, app.cvar_tab, app.scene_tab):
                self.assertEqual(app.notebook.tab(tab, "state"), "hidden")

            # Toggle ON a second time -> reuses existing views without rebuilding duplicates.
            app.show_legacy_desktop_editors.set(True)
            app._save_legacy_editors_preference()
            root.update_idletasks()

            self.assertEqual(
                [item.title for item in app.sidebar.visible_items()],
                ["Home", "Camera", "Look", "Scene", "Export", "Tools", "Controls", "Settings"],
            )
            self.assertEqual((app.camera_view, app.look_view, app.scene_view), first_views)
            self.assertTrue(prefs.load_settings().full_editor)
        finally:
            _cleanup_app(app, root)

        # Fresh restart respects persisted opt-in = True.
        root2, app2 = self._make_app()
        try:
            self.assertTrue(app2.show_legacy_desktop_editors.get())
            self.assertEqual(
                [item.title for item in app2.sidebar.visible_items()],
                ["Home", "Camera", "Look", "Scene", "Export", "Tools", "Controls", "Settings"],
            )
            self.assertIsNotNone(app2.camera_view)
            self.assertIsNotNone(app2.look_view)
            self.assertIsNotNone(app2.scene_view)
        finally:
            _cleanup_app(app2, root2)


if __name__ == "__main__":
    unittest.main()
