"""Riggable characters: pose record, DLYRIG01 wire, project round trip, dispatch."""
from __future__ import annotations

from pathlib import Path
import re
import struct
import unittest

from dolly import editor_wire, object_picker as picks, object_wire, rig_pose, vpk_models
from dolly.object_model import PlacedObject, is_character_model
from dolly.path import Project
import test_scene_sandbox_wire as sandbox_cases

ROOT = Path(__file__).resolve().parents[1]
HAZE = "models/heroes_staging/haze/haze.vmdl_c"


def hero_project():
    project = picks.place_stock_prop(Project(name="Rig"), HAZE, [10.0, 20.0, 30.0])
    return picks.place_stock_prop(project, "models/props_street/citi_crate_01.vmdl_c",
                                  [0.0, 0.0, 0.0])


class PoseRecordTests(unittest.TestCase):
    def test_bone_key_matches_the_native_hash(self):
        # dolly_rig_pose.cpp: FNV-1a 32 over the lowercased name, bit 31 set.
        self.assertEqual(rig_pose.bone_key("head"), 0xB2694BC3)
        self.assertEqual(rig_pose.bone_key("HEAD"), rig_pose.bone_key("head"))
        self.assertTrue(rig_pose.bone_key("leg_lower_L") & rig_pose.BONE_KEY_BIT)
        with self.assertRaises(ValueError):
            rig_pose.bone_key("")

    def test_controls_match_the_native_table(self):
        source = (ROOT / "native" / "src" / "dolly_rig_pose.cpp").read_text(encoding="utf-8")
        native = re.findall(r'\{"(\w+)", "([^"]+)", (-?[\d.]+)f, (-?[\d.]+)f\}', source)
        self.assertEqual([(name, label, float(low), float(high))
                          for name, label, low, high in native], list(rig_pose.CONTROLS))
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn(f"kWireMaxRows = {rig_pose.MAX_WIRE_ROWS};", header)

    def test_validate_drops_zero_entries_and_rejects_bad_input(self):
        key = f"{rig_pose.bone_key('head'):08x}"
        pose = rig_pose.validate({"controls": {"head_yaw": 30, "elbow_l": 0},
                                  "bones": {key: [0, 0, 0]}})
        self.assertEqual(pose, {"controls": {"head_yaw": 30.0}})
        self.assertEqual(rig_pose.validate(None), {})
        for bad in ({"controls": {"tail_wag": 1}}, {"controls": {"head_yaw": 200}},
                    {"bones": {"0000abcd": [1, 0, 0]}}, {"bones": {key: [1, 0]}},
                    {"bones": {key: [181, 0, 0]}}, {"bones": {key: [float("nan"), 0, 0]}},
                    {"extra": {}}, []):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate(bad)

    def test_editing_helpers_clamp_and_remove(self):
        key = rig_pose.bone_key("arm_upper_L")
        pose = rig_pose.with_control({}, "arm_l_raise", 500)
        self.assertEqual(pose["controls"]["arm_l_raise"], 160.0)
        pose = rig_pose.with_bone(pose, key, (10, -400, 5))
        self.assertEqual(pose["bones"][f"{key:08x}"], [10.0, -180.0, 5.0])
        self.assertEqual(rig_pose.row_count(pose), 2)
        pose = rig_pose.without_bone(rig_pose.with_control(pose, "arm_l_raise", 0), key)
        self.assertEqual(pose, {})

    def test_bone_override_cap(self):
        pose = {}
        for index in range(rig_pose.MAX_BONES_PER_OBJECT):
            pose = rig_pose.with_bone(pose, rig_pose.bone_key(f"bone_{index}"), (1, 0, 0))
        with self.assertRaises(ValueError):
            rig_pose.with_bone(pose, rig_pose.bone_key("one_more"), (1, 0, 0))


class CharacterModelTests(unittest.TestCase):
    def test_character_paths_and_category(self):
        self.assertTrue(is_character_model(HAZE))
        self.assertTrue(is_character_model("models/heroes/abrams/abrams.vmdl_c"))
        self.assertTrue(is_character_model("models/npc/trooper/trooper.vmdl_c"))
        self.assertFalse(is_character_model("models/props_street/citi_crate_01.vmdl_c"))
        self.assertEqual(vpk_models.category_for(HAZE), "Characters")
        self.assertIn("Characters", vpk_models.CATEGORIES)
        header = (ROOT / "native" / "include" / "dolly_sandbox_catalog.hpp").read_text(
            encoding="utf-8")
        self.assertIn('"Characters"', header)
        self.assertIn(f"kFormatMax = {vpk_models.CACHE_FORMAT};", header)

    def test_only_a_character_holds_a_pose(self):
        project = hero_project()
        pose = {"controls": {"head_yaw": 20.0}}
        posed = picks.set_rig_pose(project, 0, pose)
        self.assertEqual(posed.objects[0].rig_pose, pose)
        self.assertTrue(posed.objects[0].is_character)
        with self.assertRaises(ValueError):
            picks.set_rig_pose(project, 1, pose)
        crate = PlacedObject(library_id="stock_prop", model="models/props_street/x.vmdl_c",
                             position=[0.0, 0.0, 0.0], rig_pose=pose)
        with self.assertRaises(ValueError):
            crate.validate()

    def test_changing_the_model_clears_the_pose(self):
        project = picks.set_rig_pose(hero_project(), 0, {"controls": {"knee_l": 40.0}})
        changed = picks.set_model(project, 0, "models/heroes/abrams/abrams.vmdl_c")
        self.assertEqual(changed.objects[0].rig_pose, {})

    def test_project_round_trip_and_back_compat(self):
        key = f"{rig_pose.bone_key('head'):08x}"
        pose = {"controls": {"spine_bend": 15.0}, "bones": {key: [0.0, 25.0, 0.0]}}
        project = picks.set_rig_pose(hero_project(), 0, pose)
        data = project.to_dict()
        self.assertEqual(data["objects"][0]["rig_pose"], pose)
        # An unposed object writes no rig_pose key, so older builds still load it.
        self.assertNotIn("rig_pose", data["objects"][1])
        loaded = Project.from_dict(data)
        self.assertEqual(loaded.objects[0].rig_pose, pose)
        self.assertEqual(loaded.to_dict(), data)
        legacy = dict(data["objects"][0])
        legacy.pop("rig_pose")
        self.assertEqual(PlacedObject.from_dict(legacy).rig_pose, {})

    def test_duplicate_keeps_the_pose(self):
        project = picks.set_rig_pose(hero_project(), 0, {"controls": {"elbow_r": 90.0}})
        project = picks.duplicate(project, 0)
        self.assertEqual(project.objects[-1].rig_pose, {"controls": {"elbow_r": 90.0}})
        self.assertNotEqual(project.objects[-1].uid, project.objects[0].uid)


class RigWireTests(unittest.TestCase):
    def test_layout_is_pinned(self):
        self.assertEqual(object_wire.SCENE_RIG.size, 3064)
        self.assertEqual(object_wire.SCENE_RIG_OFFSET, object_wire.SCENE_SANDBOX_OFFSET + 25600)
        self.assertLessEqual(object_wire.SCENE_RIG_OFFSET + object_wire.SCENE_RIG.size,
                             object_wire.SCENE_SANDBOX_STATUS_OFFSET)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorSceneRigOffset = kEditorSceneSandboxOffset + 25600", header)
        self.assertEqual(object_wire.SCENE_SANDBOX_ROW_FLAG_RIG, 16)

    def test_row_flags_mark_characters_only(self):
        project = hero_project()
        self.assertTrue(object_wire.scene_row_flags(project.objects[0])
                        & object_wire.SCENE_SANDBOX_ROW_FLAG_RIG)
        self.assertFalse(object_wire.scene_row_flags(project.objects[1])
                         & object_wire.SCENE_SANDBOX_ROW_FLAG_RIG)

    def test_pack_and_unpack_round_trip(self):
        key = rig_pose.bone_key("leg_lower_L")
        project = picks.set_rig_pose(
            hero_project(), 0,
            {"controls": {"head_yaw": 45.0, "arm_l_raise": 120.0},
             "bones": {f"{key:08x}": [-40.0, 0.0, 0.0]}})
        data = object_wire.pack_rig(6, project.objects)
        magic, sequence, abi, count, reserved = struct.unpack_from("<8s4I", data)
        self.assertEqual((magic, sequence, abi, count, reserved), (b"DLYRIG01", 6, 1, 3, 0))
        uid, row_key, v0, _v1, _v2 = struct.unpack_from("<2I3f", data, 24)
        self.assertEqual((uid, row_key, v0), (project.objects[0].uid, 1, 45.0))
        unpacked = object_wire.unpack_rig(data)
        self.assertEqual(unpacked["poses"][project.objects[0].uid],
                         project.objects[0].rig_pose)
        self.assertIsNone(object_wire.unpack_rig(bytes(object_wire.SCENE_RIG.size)))

    def test_pack_rejects_a_pose_on_a_prop(self):
        project = hero_project()
        crate = project.objects[1]
        bogus = {"model": crate.model, "kind": "prop", "uid": 9, "library_id": crate.library_id,
                 "rig_pose": {"controls": {"head_yaw": 10.0}}}
        with self.assertRaises(ValueError):
            object_wire.pack_rig(2, [bogus])

    def test_capacity_is_shared_across_characters(self):
        project = Project(name="Crowd")
        for index in range(3):
            project = picks.place_stock_prop(project, HAZE, [float(index), 0.0, 0.0])
        for index in range(2):
            pose = {}
            for bone in range(rig_pose.MAX_BONES_PER_OBJECT):
                pose = rig_pose.with_bone(pose, rig_pose.bone_key(f"b{bone}"), (1, 0, 0))
            project = picks.set_rig_pose(project, index, pose)
        big = {}
        for bone in range(rig_pose.MAX_WIRE_ROWS - 2 * rig_pose.MAX_BONES_PER_OBJECT + 1):
            big = rig_pose.with_bone(big, rig_pose.bone_key(f"c{bone}"), (1, 0, 0))
        with self.assertRaises(ValueError):
            picks.set_rig_pose(project, 2, big)

    def test_validate_objects_enforces_global_rig_row_budget(self):
        project = Project(name="Crowd")
        for index in range(3):
            project = picks.place_stock_prop(project, HAZE, [float(index), 0.0, 0.0])
        data = project.to_dict()
        for index, count in enumerate((60, 60, 33)):
            bones = {f"{rig_pose.bone_key(f'b{index}_{bone}'):08x}": [1.0, 0.0, 0.0]
                     for bone in range(count)}
            data["objects"][index]["rig_pose"] = {"bones": bones}
        with self.assertRaises(ValueError):
            Project.from_dict(data)

    def test_editor_publication_republishes_on_rig_pose_changes(self):
        from types import SimpleNamespace
        from dolly import editor_publication
        from dolly.settings import AppSettings

        published = []
        bridge = SimpleNamespace(
            configure_editor=lambda *args, **kwargs: None,
            configure_scene_sandbox=lambda objects, **kwargs: published.append(
                [dict(obj.rig_pose) for obj in objects]),
        )
        project = hero_project()
        app = SimpleNamespace(
            project=project,
            app_settings=AppSettings(),
            camera_tree=SimpleNamespace(),
            busy=False,
            closed=False,
            native_editor_active=True,
            _selection_index=lambda _tree: 0,
            scene_mode=SimpleNamespace(get=lambda: "objects"),
            _scene_selected=0,
            _vpk_thumbs_warmed=False,
            controller=SimpleNamespace(
                status=lambda: {"game_running": True, "connected": True,
                                "native_editor_active": True},
                _native_bridge=lambda: bridge,
                _follow_settings=None,
                _startup_evidence={},
            ),
        )
        editor_publication.configure(app)
        self.assertEqual(len(published), 1)
        # No-op configure stays cached.
        editor_publication.configure(app)
        self.assertEqual(len(published), 1)
        # Quick-control edit must invalidate the sandbox signature and republish.
        app.project = picks.set_rig_pose(app.project, 0, {"controls": {"head_yaw": 45.0}})
        editor_publication.configure(app)
        self.assertEqual(len(published), 2)
        self.assertEqual(published[-1][0], {"controls": {"head_yaw": 45.0}})
        # Bone edit and reset must also republish.
        key = rig_pose.bone_key("head")
        app.project = picks.set_rig_pose(
            app.project, 0, rig_pose.with_bone(app.project.objects[0].rig_pose, key, (10, 0, 0)))
        editor_publication.configure(app)
        self.assertEqual(len(published), 3)
        app.project = picks.set_rig_pose(app.project, 0, {})
        editor_publication.configure(app)
        self.assertEqual(len(published), 4)
        self.assertEqual(published[-1][0], {})

    def test_status_reports_rigged_characters(self):
        source = (ROOT / "dolly" / "object_wire.py").read_text(encoding="utf-8")
        self.assertIn('"rigged_characters": fields[16]', source)
        self.assertIn("SANDBOX_RIG_ACTIONS", (ROOT / "dolly" / "editor_wire.py").read_text(
            encoding="utf-8"))
        self.assertEqual(editor_wire.SANDBOX_RIG_ACTIONS,
                         ("scene_sandbox_rig_control", "scene_sandbox_rig_bone",
                          "scene_sandbox_rig_reset"))


class RigDispatchTests(unittest.TestCase):
    def make_app(self):
        app = sandbox_cases.DispatchTests.make_app(self, history=True)
        rows = app._vpk_catalog.rows + (
            vpk_models.ModelRow(2, "Characters", False, "Haze", HAZE,
                                vpk_models.thumb_relpath(HAZE)),)
        app._vpk_catalog = vpk_models.Catalog("pak01_dir.vpk", 10, 20, rows)
        return app

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_control_bone_and_reset_with_undo(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.assertTrue(app.project.objects[0].is_character)
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 35, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"controls": {"head_yaw": 35.0}})
        # Successive drags of one control merge into a single undo step.
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 50, 0, 0, 0, 0, 0])
        self.assertEqual(app.history_keys[-1], app.history_keys[-2])
        key = rig_pose.bone_key("head")
        self.dispatch(app, "scene_sandbox_rig_bone", 0, [key, 10, 20, 30, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["bones"], {f"{key:08x}": [10.0, 20.0,
                                                                                   30.0]})
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [key, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"controls": {"head_yaw": 50.0}})
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose, {"controls": {"head_yaw": 50.0}})
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].rig_pose, {})

    def test_bad_rig_events_are_rejected(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 0, [0, 0, 0, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_place_prop", 2, [0, 0, 0, 0, 0, 0, 1])
        for action, value, pose in (
                ("scene_sandbox_rig_control", 1, [99, 10, 0, 0, 0, 0, 0]),
                ("scene_sandbox_rig_control", 1, [1.5, 10, 0, 0, 0, 0, 0]),
                ("scene_sandbox_rig_bone", 1, [12, 1, 0, 0, 0, 0, 0]),
                ("scene_sandbox_rig_reset", 1, [5, 0, 0, 0, 0, 0, 0]),
                ("scene_sandbox_rig_control", 0, [1, 10, 0, 0, 0, 0, 0]),
                ("scene_sandbox_rig_control", 7, [1, 10, 0, 0, 0, 0, 0])):
            with self.subTest(action=action, value=value, pose=pose), \
                    self.assertRaises(ValueError):
                self.dispatch(app, action, value, pose)


if __name__ == "__main__":
    unittest.main()
