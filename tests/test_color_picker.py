"""Tests for the Kara HSV colour swatch/popup and 3D Text / Light colour handling."""
from __future__ import annotations

import tkinter as tk
from tkinter import ttk
import unittest

from dolly.gui import DollyApp
from dolly.object_model import PlacedObject
from dolly.ui import color_picker
from dolly.ui.scene_page import Control, SceneActions, ScenePage, SceneState

WEATHER_KEYS = (
    "intensity", "build_up", "gusts", "flake_size", "density",
    "wind_direction", "wind_speed", "coating", "height_ceiling",
    "lens_amount", "lens_size", "lens_slide", "lens_trails",
    "lens_refraction", "lens_softness",
)


class ColorPickerHelperTests(unittest.TestCase):
    def test_hex_roundtrip_and_parsing(self):
        self.assertEqual(color_picker.rgb_to_hex((1.0, 0.0, 0.0)), "#FF0000")
        self.assertEqual(color_picker.rgb_to_hex((0.0, 1.0, 0.5)), "#00FF80")
        self.assertEqual(color_picker.parse_hex_rgb("#FF0000"), (1.0, 0.0, 0.0))
        self.assertEqual(color_picker.parse_hex_rgb("f0a"), (1.0, 0.0, 0xAA / 255.0))
        self.assertIsNone(color_picker.parse_hex_rgb("not-a-color"))

    def test_scene_color_channel_accepts_unit_and_255_inputs(self):
        try:
            root = tk.Tk()
        except tk.TclError as exc:
            self.skipTest(f"Tk is unavailable: {exc}")
        root.withdraw()
        try:
            class DummyApp:
                _scene_color_channel = DollyApp._scene_color_channel

            dummy = DummyApp()
            dummy.scene_object_vars = {
                "r": tk.StringVar(root, "0.75"),
                "g": tk.StringVar(root, "255"),
                "b": tk.StringVar(root, "128"),
                "bad_high": tk.StringVar(root, "300"),
                "bad_neg": tk.StringVar(root, "-1"),
                "bad_nan": tk.StringVar(root, "abc"),
            }
            self.assertAlmostEqual(dummy._scene_color_channel("r", "Red"), 0.75)
            self.assertAlmostEqual(dummy._scene_color_channel("g", "Green"), 1.0)
            self.assertEqual(dummy.scene_object_vars["g"].get(), "1")
            self.assertAlmostEqual(dummy._scene_color_channel("b", "Blue"), round(128 / 255.0, 4))
            with self.assertRaises(ValueError):
                dummy._scene_color_channel("bad_high", "Red")
            with self.assertRaises(ValueError):
                dummy._scene_color_channel("bad_neg", "Red")
            with self.assertRaises(ValueError):
                dummy._scene_color_channel("bad_nan", "Red")
        finally:
            root.destroy()


class ColorPickerWidgetTests(unittest.TestCase):
    def setUp(self):
        try:
            self.root = tk.Tk()
        except tk.TclError as exc:
            self.skipTest(f"Tk is unavailable: {exc}")
        self.root.withdraw()
        self.frame = ttk.Frame(self.root)
        self.frame.pack(fill="both", expand=True)

    def tearDown(self):
        try:
            self.root.destroy()
        except tk.TclError:
            pass

    def test_swatch_presets_popup_hex_and_disabled_state(self):
        r = tk.StringVar(self.frame, "1")
        g = tk.StringVar(self.frame, "1")
        b = tk.StringVar(self.frame, "1")
        commits: list[tuple[float, float, float]] = []
        swatch = color_picker.KaraColorSwatch(
            self.frame, r, g, b,
            on_commit=lambda _e=None: commits.append(swatch.get_rgb()),
        )
        swatch.pack()
        self.root.update_idletasks()

        self.assertEqual(swatch.cget("state"), "normal")
        self.assertEqual(color_picker.rgb_to_hex(swatch.get_rgb()), "#FFFFFF")

        # Programmatic color commit updates RGB StringVars and invokes callback.
        swatch.set_rgb((0.95, 0.28, 0.30), commit=True)
        self.assertEqual(len(commits), 1)
        self.assertGreater(float(r.get()), 0.9)
        self.assertLess(float(g.get()), 0.35)

        # Open pure HSV popup (no extra preset buttons), commit custom hex #22CC88, and close cleanly.
        popup = swatch.open_popup()
        self.assertIsNotNone(popup)
        self.assertEqual(popup._preset_buttons, [])
        popup._hex_var.set("#22CC88")
        popup._commit_hex()
        self.assertEqual(color_picker.rgb_to_hex(swatch.get_rgb()), "#22CC88")
        self.assertEqual(len(commits), 2)
        popup.close()
        self.root.update_idletasks()

        # Disabled swatch ignores popup open and reports disabled state.
        swatch.configure(state="disabled")
        self.assertEqual(swatch.cget("state"), "disabled")
        self.assertIsNone(swatch.open_popup())

    def test_scene_page_wires_text3d_tint_and_emissive_swatches(self):
        calls: list[object] = []
        values = {name: tk.DoubleVar(master=self.frame, value=1.0) for name in WEATHER_KEYS}
        controls = {
            name: (Control(WEATHER_KEYS[0], "Value", 0.0, 1.0, "{:.2f}"),)
            for name in ("Weather", "Precipitation", "Wind", "Ground and Haze", "Lens")
        }
        state = SceneState(
            preset=tk.StringVar(master=self.frame, value="Off"),
            values=values,
            include_in_effects=tk.BooleanVar(master=self.frame),
            hero_wakes=tk.BooleanVar(master=self.frame),
            lens_rain=tk.BooleanVar(master=self.frame),
            preset_labels=("Off",),
            controls=controls,
            mode=tk.StringVar(master=self.frame, value="objects"),
            category=tk.StringVar(master=self.frame, value="All"),
            object_vars={},
        )
        actions = SceneActions(
            weather_changed=lambda: calls.append("weather"),
            mode_changed=lambda m: calls.append(("mode", m)),
            catalog_changed=lambda: calls.append("catalog"),
            add_prop=lambda *a: calls.append(("add_prop",) + a),
            add_light=lambda l: calls.append(("add_light", l)),
            select_object=lambda i: calls.append(("select", i)),
            delete_object=lambda: calls.append("delete"),
            duplicate_object=lambda: calls.append("duplicate"),
            clear_objects=lambda: calls.append("clear"),
            confirm_clear=lambda: True,
            toggle_favorite=lambda s: calls.append(("favorite", s.id)),
            focus_camera=lambda: calls.append("focus"),
            aim_from_camera=lambda: calls.append("aim"),
            object_changed=lambda f: calls.append(("changed", f)),
            key_object=lambda f: calls.append(("key", f)),
            request_thumbnails=lambda rows: calls.append(("thumbs", len(rows))),
            thumbnail_file=lambda _m, _c="": "",
        )
        view = ScenePage(self.frame, state, actions)
        view.set_mode("objects")
        text_obj = PlacedObject(
            library_id="text3d",
            kind="text3d",
            name="Title 3D",
            uid=9,
            color=[0.95, 0.28, 0.30],
            mesh_emissive_color=[1.0, 0.78, 0.25],
            text3d_content="DOLLY",
        )
        view.refresh_objects([text_obj], 0)
        self.root.update_idletasks()

        self.assertTrue(view.custom_mesh_card.visible)
        self.assertEqual(view.mesh_tint_swatch.cget("state"), "normal")
        self.assertEqual(view.mesh_emissive_swatch.cget("state"), "normal")
        self.assertEqual(color_picker.rgb_to_hex(view.mesh_tint_swatch.get_rgb()), "#F2474C")
        self.assertEqual(color_picker.rgb_to_hex(view.mesh_emissive_swatch.get_rgb()), "#FFC740")

        view.mesh_tint_swatch.set_rgb((0.2, 0.6, 1.0), commit=True)
        self.assertIn(("changed", "color"), calls)
        view.mesh_emissive_swatch.set_rgb((1.0, 0.3, 0.2), commit=True)
        self.assertIn(("changed", "mesh_look"), calls)


if __name__ == "__main__":
    unittest.main()
