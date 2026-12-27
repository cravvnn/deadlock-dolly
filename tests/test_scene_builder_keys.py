"""Scene Builder viewport keys: their own duplicate scope, settings defaults
for older files, and the DLYSCNK1 wire block the native viewport reads."""
from __future__ import annotations

import json
from pathlib import Path
import struct
import tempfile
import unittest

from dolly import editor_wire
from dolly.editor_actions import (
    ACTION_IDS, ACTION_LABELS, ACTION_ORDER, BINDABLE_ORDER, SCENE_BUILDER_ACTIONS,
    EditorBinding, default_action_bindings, validate_action_bindings,
)
from dolly.settings import AppSettings, load_settings, save_settings


class SceneBuilderBindingTests(unittest.TestCase):
    def test_defaults_labels_and_stable_action_table(self):
        defaults = default_action_bindings()
        self.assertEqual([defaults[name].label for name in SCENE_BUILDER_ACTIONS],
                         ["G", "R", "S", "X", "Y", "Z", "O", "T", "Ctrl+Alt+K", "Shift+D", "U", "Ctrl+Comma",
                          "V"])
        self.assertEqual([ACTION_LABELS[name] for name in SCENE_BUILDER_ACTIONS],
                         ["Move object", "Rotate object", "Scale object",
                          "Lock X axis", "Lock Y axis", "Lock Z axis",
                          "Toggle Scene Outliner", "Collapse / expand timeline",
                          "Quick search palette", "Drop object to surface",
                          "Toggle Studio / Classic layout", "In-game settings",
                          "Toggle FX filter"])
        # The 26-entry wire action table (an ABI) is untouched.
        self.assertEqual(len(ACTION_ORDER), 26)
        self.assertEqual(len(ACTION_IDS), 26)
        self.assertTrue(all(name in BINDABLE_ORDER for name in SCENE_BUILDER_ACTIONS))
        self.assertFalse(any(name in ACTION_IDS for name in SCENE_BUILDER_ACTIONS))

    def test_viewport_scope_never_collides_with_replay_keys(self):
        # Plain R is Level view and S is Move backward; the defaults coexist.
        bindings = validate_action_bindings({})
        self.assertEqual(bindings["level_view"], EditorBinding("R"))
        self.assertEqual(bindings["move_back"], EditorBinding("S"))
        self.assertEqual(bindings["scene_rotate"], EditorBinding("R"))
        # A Scene Builder key may reuse a Replay key...
        bindings = validate_action_bindings({"scene_move": EditorBinding("P")})
        self.assertEqual(bindings["scene_move"], EditorBinding("P"))

    def test_duplicates_inside_the_scene_scope_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "Move object and Rotate object"):
            validate_action_bindings({"scene_rotate": EditorBinding("G")})
        with self.assertRaises(ValueError):
            validate_action_bindings({"scene_axis_y": EditorBinding("X")})
        with self.assertRaisesRegex(ValueError, "Quick search palette"):
            validate_action_bindings({"scene_outliner": EditorBinding("K", ctrl=True, alt=True)})
        with self.assertRaisesRegex(ValueError, "Toggle Studio / Classic layout"):
            validate_action_bindings({"scene_whisper": EditorBinding("U")})
        # Scene Studio keys also reject overlaps with Replay shortcuts in both directions.
        with self.assertRaisesRegex(ValueError, "Pause / resume replay and Quick search palette"):
            validate_action_bindings({"scene_search": EditorBinding("P")})
        with self.assertRaisesRegex(ValueError, "Pause / resume replay and Quick search palette"):
            validate_action_bindings({"play_pause": EditorBinding("K", ctrl=True, alt=True)})
        # Clearing one frees its key for another.
        bindings = validate_action_bindings({"scene_move": None, "scene_rotate": EditorBinding("G")})
        self.assertIsNone(bindings["scene_move"])

    def test_record_and_clear_all_cameras_defaults_migration_and_wire(self):
        defaults = default_action_bindings()
        self.assertEqual(defaults["record_video"], EditorBinding("F4"))
        self.assertEqual(defaults["clear_camera_path"],
                         EditorBinding("Backspace", ctrl=True, alt=True))
        self.assertEqual(ACTION_LABELS["record_video"], "Start / stop recording")
        self.assertEqual(ACTION_LABELS["clear_camera_path"], "Clear all cameras")
        # Wire block DLYXKEY1 packs vk | (modifiers << 16) and 0 when unbound.
        packed = editor_wire.pack_extra_keys(
            2, defaults["record_video"], defaults["clear_camera_path"]
        )
        magic, seq, abi, rec_slot, clr_slot, r0, r1 = editor_wire.EXTRA_KEYS.unpack(packed)
        self.assertEqual((magic, seq, abi, r0, r1), (b"DLYXKEY1", 2, 1, 0, 0))
        self.assertEqual((rec_slot & 0xFFFF, rec_slot >> 16), (0x73, 0))
        self.assertEqual((clr_slot & 0xFFFF, clr_slot >> 16), (0x08, 3))
        unbound = editor_wire.pack_extra_keys(4, None, None)
        self.assertEqual(editor_wire.EXTRA_KEYS.unpack(unbound)[3:5], (0, 0))
        # Migration from older settings.json preserves conflicting user binds.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "settings.json"
            base = AppSettings()
            save_settings(base, path)
            raw = json.loads(path.read_text(encoding="utf-8"))
            raw["action_bindings"].pop("record_video")
            raw["action_bindings"].pop("clear_camera_path")
            raw["action_bindings"]["play_path"] = EditorBinding("F4").to_dict()
            path.write_text(json.dumps(raw), encoding="utf-8")
            loaded = load_settings(path)
            self.assertEqual(loaded.action_bindings["play_path"], EditorBinding("F4"))
            self.assertIsNone(loaded.action_bindings["record_video"])
            self.assertEqual(loaded.action_bindings["clear_camera_path"],
                             EditorBinding("Backspace", ctrl=True, alt=True))
            self.assertTrue(any("Start / stop recording" in w for w in loaded.migration_warnings))

    def test_reserved_and_invalid_keys_are_rejected(self):
        for key in ("Enter", "Escape", "MiddleMouse"):
            with self.assertRaises(ValueError):
                validate_action_bindings({"scene_move": EditorBinding(key)})
        with self.assertRaises(ValueError):
            validate_action_bindings({"scene_scale": EditorBinding("Shift")})
        with self.assertRaises(ValueError):
            EditorBinding("F7")

    def test_older_settings_files_receive_the_defaults(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "settings.json"
            save_settings(AppSettings(), path)
            raw = json.loads(path.read_text(encoding="utf-8"))
            for name in SCENE_BUILDER_ACTIONS:
                raw["action_bindings"].pop(name)
            path.write_text(json.dumps(raw), encoding="utf-8")
            loaded = load_settings(path)
            self.assertEqual([loaded.action_bindings[name].label for name in SCENE_BUILDER_ACTIONS],
                             ["G", "R", "S", "X", "Y", "Z", "O", "T", "Ctrl+Alt+K", "Shift+D", "U", "Ctrl+Comma",
                          "V"])
            # A rebinding round-trips.
            changed = dict(loaded.action_bindings)
            changed["scene_move"] = EditorBinding("T", ctrl=True)
            save_settings(loaded.with_action_bindings(changed), path)
            self.assertEqual(load_settings(path).action_bindings["scene_move"],
                             EditorBinding("T", ctrl=True))

    def test_existing_user_bindings_are_never_overwritten_by_new_defaults(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "settings.json"
            # Case 1: User already has saved bindings (previous defaults or custom binds).
            save_settings(AppSettings(), path)
            raw = json.loads(path.read_text(encoding="utf-8"))
            raw["capture_binding"] = {"key": "K", "ctrl": True, "alt": True, "shift": False}
            raw["action_bindings"]["capture"] = {"key": "K", "ctrl": True, "alt": True, "shift": False}
            raw["action_bindings"]["scene_search"] = {"key": "K", "ctrl": False, "alt": False, "shift": False}
            path.write_text(json.dumps(raw), encoding="utf-8")
            loaded = load_settings(path)
            self.assertEqual(loaded.capture_binding.label, "Ctrl+Alt+K")
            self.assertEqual(loaded.action_bindings["capture"].label, "Ctrl+Alt+K")
            self.assertEqual(loaded.action_bindings["scene_search"].label, "K")

            # Case 2: Older settings file with capture=Ctrl+Alt+K and no scene_search entry yet.
            raw["action_bindings"].pop("scene_search")
            raw["action_bindings"].pop("capture")
            path.write_text(json.dumps(raw), encoding="utf-8")
            legacy = load_settings(path)
            self.assertEqual(legacy.capture_binding.label, "Ctrl+Alt+K")
            self.assertEqual(legacy.action_bindings["capture"].label, "Ctrl+Alt+K")
            self.assertIsNone(legacy.action_bindings["scene_search"])


class SceneKeysWireTests(unittest.TestCase):
    def test_layout_follows_the_debug_view_block(self):
        self.assertEqual(editor_wire.SCENE_KEYS_OFFSET, 2 * 1024 * 1024 + 60064)
        self.assertEqual(editor_wire.SCENE_KEYS.size, 64)
        self.assertGreaterEqual(editor_wire.SCENE_KEYS_OFFSET,
                                editor_wire.DEBUG_VIEW_OFFSET + editor_wire.DEBUG_VIEW_CONFIG.size)
        self.assertLessEqual(editor_wire.SCENE_KEYS_OFFSET + editor_wire.SCENE_KEYS.size,
                             2 * 1024 * 1024 + 61440)

    def test_pack_carries_vk_and_modifiers(self):
        bindings = {name: binding for name, binding in default_action_bindings().items()
                    if name in SCENE_BUILDER_ACTIONS}
        bindings["scene_rotate"] = EditorBinding("R", ctrl=True, shift=True)
        bindings["scene_scale"] = None
        packed = editor_wire.pack_scene_keys(6, bindings)
        magic, sequence, abi, *keys = editor_wire.SCENE_KEYS.unpack(packed)
        self.assertEqual((magic, sequence, abi), (b"DLYSCNK1", 6, 1))
        self.assertEqual(keys, [ord("G"), 0, ord("R"), 5, 0, 0,
                                ord("X"), 0, ord("Y"), 0, ord("Z"), 0,
                                ord("O"), 0, ord("T"), 0, ord("K"), 3,
                                ord("D"), 4, ord("U"), 0, 0xBC, 1])
        with self.assertRaises(ValueError):
            editor_wire.pack_scene_keys(2, {"scene_move": "G"})

    def test_native_header_matches(self):
        header = (Path(__file__).resolve().parents[1] / "native" / "include" / "dolly_editor.hpp")
        text = header.read_text(encoding="utf-8")
        self.assertIn("kEditorSceneKeysOffset = 2 * 1024 * 1024 + 60064", text)
        self.assertIn("sizeof(EditorSceneKeysConfig) == 64", text)
        self.assertEqual(struct.calcsize("<8s2I24H"), 64)


if __name__ == "__main__":
    unittest.main()
