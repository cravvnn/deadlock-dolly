"""Scene page: the Weather / Objects and lights switch, catalog and inspector wiring."""
from __future__ import annotations

import unittest

import tkinter as tk
from tkinter import ttk

from dolly import vpk_models
from dolly.object_model import PlacedObject
from dolly.ui.scene_page import Control, SceneActions, ScenePage, SceneState

WEATHER_KEYS = ("intensity", "build_up", "gusts", "flake_size", "density",
                "wind_direction", "wind_speed", "coating", "height_ceiling",
                "lens_amount", "lens_size", "lens_slide", "lens_trails",
                "lens_refraction", "lens_softness")


def row(model_id=0, model="models/props_street/citi_crate_01.vmdl_c"):
    return vpk_models.ModelRow(model_id, "Street", True, "Citi Crate 01", model,
                               vpk_models.thumb_relpath(model))


class SceneSandboxUiTests(unittest.TestCase):
    def setUp(self):
        try:
            self.root = tk.Tk()
        except tk.TclError as exc:
            self.skipTest(f"Tk is unavailable: {exc}")
        self.root.withdraw()
        self.frame = ttk.Frame(self.root)
        self.frame.pack(fill="both", expand=True)
        self.calls = []
        self.confirm_clear = False
        values = {name: tk.DoubleVar(master=self.frame, value=1.0) for name in WEATHER_KEYS}
        controls = {name: (Control(WEATHER_KEYS[0], "Value", 0.0, 1.0, "{:.2f}"),)
                    for name in ("Weather", "Precipitation", "Wind", "Ground and Haze", "Lens")}
        self.state = SceneState(
            preset=tk.StringVar(master=self.frame, value="Off"),
            values=values,
            include_in_effects=tk.BooleanVar(master=self.frame),
            hero_wakes=tk.BooleanVar(master=self.frame),
            lens_rain=tk.BooleanVar(master=self.frame),
            preset_labels=("Off",),
            controls=controls,
            mode=tk.StringVar(master=self.frame, value="weather"),
            category=tk.StringVar(master=self.frame, value="All"),
            object_vars={},
        )
        actions = SceneActions(
            weather_changed=lambda: self.calls.append("weather"),
            mode_changed=lambda mode: self.calls.append(("mode", mode)),
            catalog_changed=lambda: self.calls.append("catalog"),
            add_prop=lambda *args: self.calls.append(("add_prop",) + args),
            add_light=lambda label: self.calls.append(("add_light", label)),
            select_object=lambda index: self.calls.append(("select", index)),
            delete_object=lambda: self.calls.append("delete"),
            duplicate_object=lambda: self.calls.append("duplicate"),
            clear_objects=lambda: self.calls.append("clear"),
            confirm_clear=lambda: self.confirm_clear,
            toggle_favorite=lambda selected: self.calls.append(("favorite", selected.id)),
            focus_camera=lambda: self.calls.append("focus"),
            aim_from_camera=lambda: self.calls.append("aim"),
            object_changed=lambda field: self.calls.append(("changed", field)),
            key_object=lambda field: self.calls.append(("key", field)),
            request_thumbnails=lambda rows: self.calls.append(("thumbs", len(rows))),
            thumbnail_file=lambda _model, _category="": "",
        )
        self.view = ScenePage(self.frame, self.state, actions)
        self.root.update_idletasks()

    def tearDown(self):
        try:
            self.root.destroy()
        except tk.TclError:
            pass

    def test_mode_switch_hides_weather_and_shows_objects(self):
        self.view.set_mode("objects")
        self.assertFalse(self.view.weather_card.visible)
        self.assertFalse(self.view.wind_card.visible)
        self.assertTrue(self.view.catalog_card.visible)
        self.assertTrue(self.view.placed_card.visible)
        self.view.set_mode("weather")
        self.assertTrue(self.view.weather_card.visible)
        self.assertFalse(self.view.catalog_card.visible)
        self.view.objects_tab.invoke()
        self.assertIn(("mode", "objects"), self.calls)

    def test_category_chips_set_the_filter(self):
        self.view.set_mode("objects")
        self.view._filter_var.set("Foliage")
        self.view._filter_combo_selected()
        self.assertEqual(self.state.category.get(), "Foliage")
        self.assertIn("catalog", self.calls)
        self.assertEqual(self.view.catalog_source(), "props")

    def test_catalog_rows_and_placed_selection_do_not_refire(self):
        self.view.set_mode("objects")
        self.view.refresh_catalog([row()], 1234)
        self.assertEqual(len(self.view._tile_rows), 1)
        self.assertIn(("thumbs", 1), self.calls)
        self.assertIn("1,234 models", self.view._catalog_status.get())

        placed = PlacedObject(library_id="stock_prop",
                              model="models/props_street/citi_crate_01.vmdl_c",
                              name="Crate", uid=4)
        self.view.refresh_objects([placed], 0)
        self.root.update()
        self.assertEqual(self.view.placed_tree.selection(), ("0",))
        self.assertNotIn(("select", 0), self.calls)
        self.assertEqual(self.state.object_vars["name"].get(), "Crate")
        self.assertEqual(self.state.object_vars["pos_x"].get(), "0")
        self.assertFalse(self.view.light_card.visible)

    def test_add_prop_and_add_light_buttons_call_through(self):
        self.view.set_mode("objects")
        self.view.refresh_catalog([row()], 1)
        self.root.update()
        self.view.add_prop_button.invoke()
        self.assertIn(("add_prop",), self.calls)
        self.view.source_buttons["lights"].invoke()
        self.view._selected_light_label = "Omni"
        self.view.add_prop_button.invoke()
        self.assertIn(("add_light", "Omni"), self.calls)

    def test_favorite_button_tracks_the_selected_catalog_row(self):
        self.view.set_mode("objects")
        self.assertEqual(str(self.view.favorite_button.cget("state")), "disabled")
        self.view.refresh_catalog([row()], 1)
        self.root.update()
        self.view.select_catalog(0)
        self.root.update()
        self.assertEqual(str(self.view.favorite_button.cget("state")), "normal")
        self.assertEqual(str(self.view.favorite_button.cget("text")), "★ Favorited")
        self.view.favorite_button.invoke()
        self.assertIn(("favorite", 0), self.calls)

        plain = vpk_models.ModelRow(
            1, "Foliage", False, "Fir Tree 01", "models/foliage/fir_tree_01.vmdl_c",
            vpk_models.thumb_relpath("models/foliage/fir_tree_01.vmdl_c"))
        self.view.refresh_catalog([plain], 1)
        self.root.update()
        self.view.select_catalog(1)
        self.root.update()
        self.assertEqual(str(self.view.favorite_button.cget("text")), "☆ Favorite")

    def test_duplicate_and_confirmed_clear_call_through(self):
        self.view.set_mode("objects")
        placed = PlacedObject(library_id="spot_light", kind="light", light_type="spot",
                              name="Key Spot", uid=3)
        self.view.refresh_objects([placed], 0)
        self.root.update()
        self.view.duplicate_object_button.invoke()
        self.assertIn("duplicate", self.calls)

        self.confirm_clear = False
        self.view.clear_objects_button.invoke()
        self.assertNotIn("clear", self.calls)
        self.confirm_clear = True
        self.view.clear_objects_button.invoke()
        self.assertIn("clear", self.calls)

    def test_camera_buttons_and_name_field_use_the_selected_object(self):
        self.view.set_mode("objects")
        placed = PlacedObject(library_id="spot_light", kind="light", light_type="spot",
                              name="Key Spot", uid=3)
        self.view.refresh_objects([placed], 0)
        self.root.update()
        self.view.focus_camera_button.invoke()
        self.view.aim_from_camera_button.invoke()
        self.assertIn("focus", self.calls)
        self.assertIn("aim", self.calls)

        self.state.object_vars["name"].set("Renamed light")
        self.root.deiconify()
        self.root.update()
        self.view.name_entry.focus_force()
        self.root.update()
        self.view.name_entry.event_generate("<KeyPress-Return>", when="now")
        self.root.update()
        self.assertIn(("changed", "transform"), self.calls)
        self.assertEqual(str(self.view.name_entry.get()), "Renamed light")

    def test_category_chips_match_the_stock_catalog(self):
        self.assertEqual(SceneState.__dataclass_fields__["category_labels"].default,
                         vpk_models.CATEGORY_FILTERS)
        self.view.set_mode("objects")
        self.assertEqual(tuple(self.view.category_combo.cget("values")),
                         vpk_models.PROP_CATEGORY_FILTERS)
        self.view.source_buttons["characters"].invoke()
        self.assertEqual(self.view.catalog_source(), "characters")
        self.assertEqual(self.view.character_subcategory(), "Heroes")
        self.assertEqual(tuple(self.view.category_combo.cget("values")),
                         vpk_models.CHARACTER_SUBCATEGORIES)

    def _light_states(self):
        view = self.view
        light = {"light_combo": view.light_combo, "soft_reflection": view.soft_reflection_button,
                 "softness_key": view.softness_key_button,
                 **{key: view._entries[key] for key in ("color_r", "color_g", "color_b")}}
        states = {name: str(widget.cget("state")) for name, widget in light.items()}
        states.update({f"slider{index}": str(slider.cget("state"))
                       for index, slider in enumerate(view._inspector_sliders)})
        return states

    def test_light_controls_are_gated_to_lights(self):
        self.view.set_mode("objects")
        prop = PlacedObject(library_id="stock_prop",
                            model="models/props_street/citi_crate_01.vmdl_c", name="Crate", uid=4)
        hero = PlacedObject(library_id="stock_prop",
                            model="models/heroes_staging/bebop/bebop.vmdl_c", name="Bebop", uid=5)
        spot = PlacedObject(library_id="spot_light", kind="light", light_type="spot",
                            name="Key Spot", uid=6)
        sun = PlacedObject(library_id="directional_light", kind="light",
                           light_type="directional", name="Sun", uid=7)
        objects = [prop, hero, spot, sun]
        shared = (self.view.name_entry, self.view.visible_checkbox, self.view.shadows_checkbox,
                  self.view.players_checkbox, self.view._entries["pos_x"],
                  self.view._entries["scale"], self.view.focus_camera_button)
        for index in (0, 1):
            with self.subTest(selected=objects[index].name):
                self.view.refresh_objects(objects, index)
                self.root.update()
                self.assertEqual(set(self._light_states().values()), {"disabled"})
                for widget in shared:
                    self.assertEqual(str(widget.cget("state")), "normal")
        self.view.refresh_objects(objects, 2)
        self.root.update()
        states = self._light_states()
        self.assertEqual(states.pop("light_combo"), "readonly")
        self.assertEqual(set(states.values()), {"normal"})
        # A sun has no Soft reflection look, but keeps the other light controls.
        self.view.refresh_objects(objects, 3)
        self.root.update()
        states = self._light_states()
        self.assertEqual(states.pop("soft_reflection"), "disabled")
        self.assertEqual(states.pop("light_combo"), "readonly")
        self.assertEqual(set(states.values()), {"normal"})
        # Nothing selected: everything is off again.
        self.view.refresh_objects(objects, -1)
        self.root.update()
        self.assertEqual(set(self._light_states().values()), {"disabled"})
        self.assertEqual(str(self.view.name_entry.cget("state")), "disabled")

    def test_light_softness_slider_and_key_diamond(self):
        self.view.set_mode("objects")
        placed = PlacedObject(library_id="spot_light", kind="light", light_type="spot",
                              name="Soft Spot", uid=4, softness=0.35)
        self.view.refresh_objects([placed], 0)
        self.root.update()
        # The slider shows percent.
        self.assertAlmostEqual(float(self.state.object_vars["softness"].get()), 35.0)
        slider = self.view.softness_slider
        self.assertEqual((float(slider.cget("from")), float(slider.cget("to"))), (0.0, 100.0))
        self.assertIn(slider, self.view._inspector_sliders)
        self.root.deiconify()
        self.root.update()
        slider.event_generate("<ButtonRelease-1>", when="now")
        self.root.update()
        self.assertIn(("changed", "softness"), self.calls)
        self.assertEqual(self.view.softness_key_button.cget("text"), "\u25c6")
        self.view.softness_key_button.invoke()
        self.assertIn(("key", "softness"), self.calls)


if __name__ == "__main__":
    unittest.main()
