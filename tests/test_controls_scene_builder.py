"""Controls page: the Replay | Scene Builder tabs, cross-tab search and reveal."""
from __future__ import annotations

import unittest

import tkinter as tk
from tkinter import ttk

from dolly.editor_actions import ACTION_LABELS, SCENE_BUILDER_ACTIONS, default_action_bindings
from dolly.ui.controls_page import (REFERENCE_ROWS, TAB_REPLAY, TAB_SCENE_BUILDER, ControlsActions,
                                    ControlsPage)

REPLAY_RECORDS = (
    ("capture", ACTION_LABELS["capture"], "Camera"),
    ("level_view", ACTION_LABELS["level_view"], "Camera"),
    ("play_pause", ACTION_LABELS["play_pause"], "Replay"),
    ("panel", ACTION_LABELS["panel"], "Interface"),
    ("move_forward", ACTION_LABELS["move_forward"], "Movement"),
    ("look_left", ACTION_LABELS["look_left"], "Movement"),
)
SCENE_RECORDS = tuple((action, ACTION_LABELS[action], "Object Transforms") for action in SCENE_BUILDER_ACTIONS)
REPLAY_GROUPS = ("Camera", "Replay", "Interface", "Movement")


class ControlsSceneBuilderTests(unittest.TestCase):
    def setUp(self):
        try:
            self.root = tk.Tk()
        except tk.TclError as exc:
            self.skipTest(f"Tk is unavailable: {exc}")
        self.root.withdraw()
        self.calls = []

    def tearDown(self):
        try:
            self.root.destroy()
        except tk.TclError:
            pass

    def build(self, records=REPLAY_RECORDS + SCENE_RECORDS):
        frame = ttk.Frame(self.root)
        frame.pack(fill="both", expand=True)
        commands = ControlsActions(
            change_binding=lambda action: self.calls.append(("change", action)),
            clear_binding=lambda action: self.calls.append(("clear", action)),
            reset_binding=lambda action: self.calls.append(("reset", action)),
            reset_all=lambda: self.calls.append("reset_all"),
            save_movement=lambda: self.calls.append("movement"),
            save_sensitivity=lambda: self.calls.append("sensitivity"))
        view = ControlsPage(frame, records, commands,
                            movement_speed=tk.StringVar(frame, "1.0"),
                            mouse_sensitivity=tk.DoubleVar(frame, 1.0),
                            feedback=tk.StringVar(frame, ""))
        view.refresh(default_action_bindings())
        self.root.update_idletasks()
        return view

    def replay_cards(self, view):
        return [view.groups[name] for name in REPLAY_GROUPS] + [view.feel_card, view.movement_card]

    def test_default_tab_is_replay(self):
        view = self.build()
        self.assertEqual(view.active_tab, TAB_REPLAY)
        self.assertEqual(str(view.tab_buttons[TAB_REPLAY].cget("style")), "Kit.Tab.Selected.TButton")
        self.assertEqual(str(view.tab_buttons[TAB_SCENE_BUILDER].cget("style")), "Kit.Tab.TButton")
        for card in self.replay_cards(view):
            self.assertTrue(card.visible, card.title)
        self.assertFalse(view.groups["Object Transforms"].visible)
        self.assertFalse(view.reference_card.visible)
        self.assertIn("carry over", view.tab_hint.get())

    def test_scene_builder_tab_shows_its_cards_only(self):
        view = self.build()
        view.select_tab(TAB_SCENE_BUILDER)
        self.assertEqual(view.active_tab, TAB_SCENE_BUILDER)
        self.assertEqual(str(view.tab_buttons[TAB_SCENE_BUILDER].cget("style")), "Kit.Tab.Selected.TButton")
        self.assertTrue(view.groups["Object Transforms"].visible)
        self.assertEqual(view.groups["Object Transforms"].title, "Object Transforms")
        self.assertTrue(view.reference_card.visible)
        self.assertEqual(view.reference_card.title, "Viewport & Timeline")
        for card in self.replay_cards(view):
            self.assertFalse(card.visible, card.title)
        for action in SCENE_BUILDER_ACTIONS:
            self.assertTrue(view.rows[action].visible, action)
        self.assertEqual(view.binding_buttons["scene_move"].cget("text"), "G")
        self.assertEqual(len(view.reference_rows), len(REFERENCE_ROWS))
        self.assertIn("Scene viewport", view.tab_hint.get())
        self.assertTrue(view.tab_card.visible)

    def test_scene_builder_rows_use_the_binding_commands(self):
        view = self.build()
        view.select_tab(TAB_SCENE_BUILDER)
        view.page.layout_now()
        view.binding_buttons["scene_rotate"].invoke()
        view.rows["scene_rotate"].reset_button.invoke()
        view.rows["scene_rotate"].clear_button.invoke()
        self.assertEqual(self.calls, [("change", "scene_rotate"), ("reset", "scene_rotate"),
                                      ("clear", "scene_rotate")])

    def test_reference_tags_are_read_only_and_fit_their_text(self):
        view = self.build()
        view.select_tab(TAB_SCENE_BUILDER)
        view.page.update()
        style = ttk.Style(view.page)
        for label, keys in REFERENCE_ROWS:
            tag = view.reference_tags[label]
            self.assertEqual(tag.cget("text"), keys)
            self.assertFalse(str(tag.cget("command")))
            self.assertIn(str(tag.cget("takefocus")), ("0", "False"))
            font = style.lookup(tag.cget("style"), "font") or "TkDefaultFont"
            needed = int(view.page.tk.call("font", "measure", font, keys))
            self.assertGreaterEqual(tag.winfo_width(), needed, keys)

    def test_search_spans_both_tabs_and_clearing_returns_to_active_tab(self):
        view = self.build()
        self.assertEqual(view.active_tab, TAB_REPLAY)
        view.search.set("rotate")
        self.assertTrue(view.groups["Object Transforms"].visible)
        self.assertTrue(view.rows["scene_rotate"].visible)
        self.assertFalse(view.rows["scene_move"].visible)
        self.assertFalse(view.groups["Camera"].visible)
        self.assertFalse(view.empty_label.visible)
        self.assertFalse(view.tab_card.visible)
        view.search.set("orbit")
        self.assertTrue(view.reference_card.visible)
        self.assertTrue(view.reference_rows["Orbit camera"].visible)
        self.assertFalse(view.reference_rows["Pan camera"].visible)
        self.assertFalse(view.groups["Object Transforms"].visible)
        view.search.set("middle-drag")   # key text of the reference rows
        self.assertTrue(view.reference_rows["Pan camera"].visible)
        view.search.set("")
        self.assertEqual(view.active_tab, TAB_REPLAY)
        self.assertTrue(view.tab_card.visible)
        self.assertTrue(view.groups["Camera"].visible)
        self.assertFalse(view.reference_card.visible)
        self.assertFalse(view.groups["Object Transforms"].visible)
        view.select_tab(TAB_SCENE_BUILDER)
        view.search.set("capture")
        self.assertTrue(view.groups["Camera"].visible)
        self.assertFalse(view.reference_card.visible)
        view.search.set("")
        self.assertFalse(view.groups["Camera"].visible)
        self.assertTrue(view.reference_card.visible)

    def test_search_without_matches_shows_the_empty_state(self):
        view = self.build()
        view.search.set("no such control at all")
        self.assertTrue(view.empty_label.visible)
        self.assertFalse(view.reference_card.visible)
        view.search.set("")
        self.assertFalse(view.empty_label.visible)

    def test_reveal_action_switches_to_the_owning_tab(self):
        view = self.build()
        view.search.set("capture")
        view.reveal_action("scene_axis_x")
        self.assertEqual(view.search.get(), "")
        self.assertEqual(view.active_tab, TAB_SCENE_BUILDER)
        self.assertTrue(view.rows["scene_axis_x"].visible)
        view.reveal_action("capture")
        self.assertEqual(view.active_tab, TAB_REPLAY)
        self.assertTrue(view.groups["Camera"].visible)

    def test_unknown_tab_is_rejected(self):
        view = self.build()
        with self.assertRaises(ValueError):
            view.select_tab("weather")

    def test_replay_only_records_still_build(self):
        view = self.build(REPLAY_RECORDS)
        self.assertEqual(view.active_tab, TAB_REPLAY)
        self.assertNotIn("Object Transforms", view.groups)
        self.assertTrue(view.groups["Camera"].visible)
        view.select_tab(TAB_SCENE_BUILDER)
        self.assertTrue(view.reference_card.visible)
        self.assertFalse(view.groups["Camera"].visible)
        view.reveal_action("capture")
        self.assertEqual(view.active_tab, TAB_REPLAY)

    def test_scene_builder_actions_land_on_their_card_whatever_their_group(self):
        view = self.build(REPLAY_RECORDS + (("scene_scale", ACTION_LABELS["scene_scale"], "Camera"),
                                            ("scene_search", ACTION_LABELS["scene_search"], "Camera")))
        self.assertIn("Object Transforms", view.groups)
        self.assertIn("Scene Studio", view.groups)
        view.select_tab(TAB_SCENE_BUILDER)
        self.assertTrue(view.rows["scene_scale"].visible)
        self.assertTrue(view.rows["scene_search"].visible)
        self.assertEqual(view.binding_buttons["scene_search"].cget("text"), "Ctrl+Alt+K")
        self.assertFalse(view.groups["Camera"].visible)

    def test_conflict_banner_ignores_cross_tab_defaults_and_flags_same_scope_duplicates(self):
        from dolly.ui.controls_page import find_binding_conflicts
        view = self.build()
        self.assertFalse(view.conflict_card.visible)
        self.assertEqual(find_binding_conflicts(view.records, default_action_bindings()), [])

        # Bind capture and level_view (both in Replay tab) to the exact same key.
        dup = dict(default_action_bindings())
        dup["level_view"] = dup["capture"]
        conflicts = find_binding_conflicts(view.records, dup)
        self.assertEqual(len(conflicts), 1)
        self.assertEqual(set(conflicts[0]["actions"]), {"capture", "level_view"})
        view.refresh(dup)
        self.assertTrue(view.conflict_card.visible)
        self.assertIn("1 shortcut conflict", view.conflict_summary.get())

        # Restoring defaults hides the conflict banner again.
        view.refresh(default_action_bindings())
        self.assertFalse(view.conflict_card.visible)

    def test_keyboard_map_toggles_and_filters_search(self):
        view = self.build()
        self.assertFalse(view.keyboard_section.visible)
        view.toggle_keyboard_map(True)
        self.assertTrue(view.keyboard_section.visible)
        self.assertGreater(len(view._keyboard_hits), 40)
        view.toggle_keyboard_map(False)
        self.assertFalse(view.keyboard_section.visible)
        labels = [label for label, _keys in REFERENCE_ROWS]
        self.assertIn("Hold-to-fly free cam", labels)
        self.assertIn("Jump to camera key 1-20", labels)


if __name__ == "__main__":
    unittest.main()
