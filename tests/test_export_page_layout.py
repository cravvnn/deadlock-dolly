"""Desktop Export page: the two-column bento, its folded disclosures, the app's
widget contract and the EXR / Clean World plate rows that follow their pass.
Every DollyApp here uses a scratch APPDATA."""
from __future__ import annotations

import os
import tempfile
import time
import tkinter as tk
import unittest
from unittest.mock import patch

from dolly.ui import export_page

# Every attribute dolly/gui_layout.py:build_export copies from the page onto the app.
APP_WIDGETS = (
    "export_camera_note", "export_capture_card", "export_page", "export_passes_card",
    "camera_source_card", "encoder_card", "screenshot_card", "ffmpeg_card", "recording_card",
    "ffmpeg_browse_button", "ffmpeg_path_entry", "video_bitrate_combo", "video_browse_button",
    "video_cancel_button", "video_codec_combo", "video_format_combo", "player_processing_combo",
    "players_scratch_entry", "players_scratch_browse", "video_depth_checkbox", "video_depth_exr_checkbox",
    "video_fixed_checkbox", "video_fps_combo", "video_game_audio_check", "video_audio_info",
    "video_layer_checkboxes", "video_clean_world_checkbox", "video_path_entry", "video_pov_controls",
    "video_pov_hint", "video_camera_options", "video_pov_duration_combo", "video_reconstructed_audio_check",
    "video_ae_camera_check", "video_usd_camera_check", "video_sfx_ref_check", "video_source_combo",
    "video_speed_combo", "video_start_button", "video_stop_button", "blender_card",
    "blender_export_button", "blender_cancel_button", "blender_status_text",
    "video_blur_combo", "video_shutter_combo",
)


def pump(root, seconds=0.3):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        root.update()
        time.sleep(0.01)


class ExportPageLayoutTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.env = patch.dict(os.environ, {"APPDATA": self.temp.name})
        self.env.start()
        from dolly import gui
        self.root = tk.Tk()
        self.root.withdraw()
        with patch.object(gui.DollyApp, "_submit", return_value=False):
            self.app = gui.DollyApp(self.root)
        self.root.geometry("1200x810+0+0")
        self.app._select_page(self.app.export_tab)
        self.view = self.app.export_view
        pump(self.root)

    def tearDown(self):
        try:
            self.app.closed = True
            for job in self.root.tk.splitlist(self.root.tk.call("after", "info")):
                self.root.after_cancel(job)
            self.root.destroy()
        except tk.TclError:
            pass
        self.env.stop()
        self.temp.cleanup()

    def test_app_keeps_every_export_widget(self):
        for name in APP_WIDGETS:
            self.assertTrue(hasattr(self.app, name), name)
            self.assertIsNotNone(getattr(self.app, name), name)
        view = self.view
        self.assertIs(view.camera_source_card, view.video_export_card)
        self.assertIs(view.video_destination_card, view.video_export_card)
        self.assertIs(view.export_capture_card, view.video_export_card)
        self.assertIs(view.encoder_card, view.advanced_card)
        self.assertIs(view.ffmpeg_card, view.advanced_card)
        self.assertEqual(export_page.EXPORT_COLUMNS.main, 613)
        self.assertEqual(export_page.EXPORT_COLUMNS.side, 297)

    def test_bento_columns_and_folded_disclosures(self):
        view = self.view
        page = view.export_page
        # Size the page explicitly so CI's 1024x768 virtual display cannot clamp
        # the window below EXPORT_COLUMNS' two-column minimum.
        with patch.object(page, "winfo_width", return_value=960):
            page.layout_now()
        self.assertTrue(page.two_columns)
        self.assertIsNotNone(view.blender_card)
        recording, video = view.recording_card.rect, view.video_export_card.rect
        passes, advanced = view.export_passes_card.rect, view.advanced_card.rect
        blender = view.blender_card.rect
        self.assertLess(recording[3], video[1])                       # Recording sits above Video Export
        self.assertGreater(passes[0], recording[2])                   # Output Passes beside Recording/Video Export
        self.assertEqual(recording[1], passes[1])
        self.assertGreater(advanced[0], video[2])                     # Advanced sits in side column
        self.assertLess(passes[3], advanced[1])                       # Advanced right below Output Passes
        self.assertGreater(blender[0], video[2])                      # Blender Scene sits in side column
        self.assertLess(advanced[3], blender[1])                      # Blender Scene right below Advanced
        self.assertLessEqual(advanced[3], 640)                        # above the fold at 1200x810
        for disclosure in (view.video_files_disclosure, view.encoder_disclosure, view.ffmpeg_disclosure):
            self.assertFalse(disclosure.opened)
        # Audio export checkboxes are promoted right onto Video Export (not hidden
        # inside the folded camera/project disclosure).
        page.reveal(self.app.video_game_audio_check)
        self.assertFalse(view.video_files_disclosure.opened)
        page.reveal(self.app.video_reconstructed_audio_check)
        self.assertFalse(view.video_files_disclosure.opened)
        # Reveal opens the disclosure that holds a control.
        page.reveal(self.app.video_ae_camera_check)
        self.assertTrue(view.video_files_disclosure.opened)
        page.reveal(self.app.ffmpeg_path_entry)
        self.assertTrue(view.ffmpeg_disclosure.opened)
        page.reveal(self.app.video_codec_combo)
        self.assertTrue(view.encoder_disclosure.opened)

    def test_pass_options_follow_their_pass(self):
        view, app = self.view, self.app
        app.video_depth.set(False)
        app.video_layer_world.set(False)
        app._layer_toggled()
        self.assertFalse(view.video_depth_exr_row.visible)
        self.assertFalse(view.video_clean_world_row.visible)
        # From the desktop checkboxes' commands or the in-game panel: the variable decides.
        app.video_depth.set(True)
        self.assertTrue(view.video_depth_exr_row.visible)
        self.assertEqual(str(app.video_depth_exr_checkbox.cget("state")), "normal")
        app.video_layer_world.set(True)
        self.assertTrue(view.video_clean_world_row.visible)
        self.assertEqual(str(app.video_clean_world_checkbox.cget("state")), "normal")
        app.video_depth.set(False)
        app.video_layer_world.set(False)
        app._layer_toggled()
        self.assertFalse(view.video_depth_exr_row.visible)
        self.assertFalse(view.video_clean_world_row.visible)
        self.assertFalse(app.video_depth_exr.get())
        self.assertFalse(app.video_clean_world_plate.get())

    def test_motion_blur_row_follows_fixed_step_players_and_the_cap(self):
        view, app = self.view, self.app
        self.assertEqual(tuple(view.video_blur_combo.cget("values")), export_page.BLUR_CHOICES)
        self.assertEqual(tuple(view.video_shutter_combo.cget("values")), export_page.SHUTTER_CHOICES)
        app.video_fixed_step.set(True)
        app.video_layer_players.set(False)
        app.video_shutter_samples.set("Off")
        self.assertEqual(str(app.video_blur_combo.cget("state")), "readonly")
        self.assertEqual(str(app.video_shutter_combo.cget("state")), "disabled")  # angle once on
        app.video_shutter_samples.set("8×")
        self.assertEqual(str(app.video_shutter_combo.cget("state")), "readonly")
        self.assertFalse(view.video_blur_limit.visible)
        # 120 FPS at 0.5x: 32x at 180 degrees asks for 15360, 8x fits (3840).
        app.video_fps.set("120")
        app.video_export_speed.set("0.5")
        app.video_shutter_samples.set("32×")
        self.assertTrue(view.video_blur_limit.visible)
        self.assertEqual(view.video_blur_limit_text.get(), "Limited to 8× at 120 FPS, 0.5× speed")
        # Inert without Fixed-step; with the Players layer, shows the honest 600 Hz cap.
        app.video_fixed_step.set(False)
        self.assertEqual(str(app.video_blur_combo.cget("state")), "disabled")
        self.assertEqual(view.video_blur_note_text.get(), export_page.BLUR_NEEDS_FIXED)
        self.assertFalse(view.video_blur_limit.visible)
        app.video_fixed_step.set(True)
        app.video_fps.set("60")
        app.video_export_speed.set("1")
        app.video_shutter_samples.set("8×")
        app.video_layer_players.set(True)
        self.assertEqual(view.video_blur_note_text.get(), "")
        self.assertEqual(str(app.video_shutter_combo.cget("state")), "readonly")
        self.assertIn("Players 600 Hz cap", view.video_blur_limit_text.get())
        app.video_layer_players.set(False)
        self.assertEqual(view.video_blur_note_text.get(), "")

    def test_pov_rows_show_for_player_pov_only(self):
        app = self.app
        app.video_source.set("Player POV")
        app._video_source_changed()
        self.assertTrue(app.video_pov_controls.visible and app.video_pov_hint.visible)
        self.assertFalse(self.view.video_pov_range_row.visible)
        app.video_source.set("Camera path")
        app._video_source_changed()
        self.assertFalse(app.video_pov_controls.visible or app.video_pov_hint.visible)

    def test_pov_auto_uses_timeline_range_and_hides_duration_dropdown(self):
        app = self.app
        status = {
            "available": True, "loop_complete": True, "tick_rate": 64.0,
            "in_tick": 640, "out_tick": 1280, "loop_enabled": False,
            "export_range": False,
        }
        with patch.object(app.controller, "demo_workspace_status", return_value=status):
            app.video_source.set("Player POV")
            app._video_source_changed()
            self.assertFalse(app.video_pov_controls.visible)
            self.assertFalse(self.view.video_range_row.visible)
            self.assertTrue(self.view.video_pov_range_row.visible)
            self.assertIn("10.0 s", self.view.video_range_text.get())
            # Updating the camera note must not re-show the duration dropdown.
            app._update_export_camera_note()
            self.assertFalse(app.video_pov_controls.visible)
            # Switching back to Camera path restores the manual checkbox row.
            app.video_source.set("Camera path")
            app._video_source_changed()
            self.assertTrue(self.view.video_range_row.visible)
            self.assertFalse(self.view.video_pov_range_row.visible)

    def test_narrow_fallback_and_destroy_trace_cleanup(self):
        page = self.view.export_page
        with patch.object(page, "winfo_width", return_value=620):
            page.layout_now()
        self.assertFalse(page.two_columns)
        video = page.rect_of(self.view.camera_source_card)
        passes = page.rect_of(self.view.export_passes_card)
        self.assertEqual(video[0], passes[0])
        self.assertLess(video[3], passes[1])
        # Destroying ExportPage detaches variable traces so later variable writes never raise TclError.
        page.destroy()
        self.root.update()
        self.assertEqual(self.view._traces, [])
        self.app.video_depth.set(True)
        self.app.video_layer_world.set(True)


if __name__ == "__main__":
    unittest.main()
