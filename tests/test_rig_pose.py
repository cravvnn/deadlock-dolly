"""Riggable characters: pose record, DLYRIG01 wire, project round trip, dispatch."""
from __future__ import annotations

import contextlib
import io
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
NAN_VALUE = float("nan")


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
        # The edits go; the new model starts Posed like any new character.
        self.assertEqual(changed.objects[0].rig_pose, {"preset": "idle"})

    def test_project_round_trip_and_back_compat(self):
        key = f"{rig_pose.bone_key('head'):08x}"
        pose = {"controls": {"spine_bend": 15.0}, "bones": {key: [0.0, 25.0, 0.0]}}
        project = picks.set_rig_pose(hero_project(), 0, pose)
        data = project.to_dict()
        self.assertEqual(data["objects"][0]["rig_pose"], pose)
        # An unposed object writes no rig_pose key, so older builds still load it.
        self.assertNotIn("rig_pose", data["objects"][1])
        # Saved without a preset (the pre-Posed | Bind format) but posed: it
        # loads as Posed, never as a raw T-pose, and saves that way after.
        loaded = Project.from_dict(data)
        self.assertEqual(loaded.objects[0].rig_pose, {"preset": "idle", **pose})
        resaved = loaded.to_dict()
        self.assertEqual(resaved["objects"][0]["rig_pose"], {"preset": "idle", **pose})
        self.assertEqual(Project.from_dict(resaved).to_dict(), resaved)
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
        # ABI 2: 512 rows in a 12 KiB rig page right after the sandbox page.
        self.assertEqual(object_wire.SCENE_RIG.size, 24 + 512 * 20)
        self.assertEqual(object_wire.SCENE_RIG_ABI, 2)
        self.assertEqual(rig_pose.MAX_WIRE_ROWS, 512)
        self.assertEqual(object_wire.SCENE_RIG_OFFSET, object_wire.SCENE_SANDBOX_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_RIG_OFFSET, 2191360)
        self.assertLessEqual(object_wire.SCENE_RIG.size, object_wire.SCENE_RIG_PAGE_BYTES)
        self.assertEqual(object_wire.SCENE_RIG_MAPPING_BYTES, 2203648)
        protocol = (ROOT / "native" / "include" / "dolly_protocol.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorSceneRigOffset = kEditorSceneSandboxOffset + kEditorSceneSandboxPageBytes",
                      protocol)
        self.assertIn("kEditorSceneRigPageBytes = 12288", protocol)
        # The Anim page (DLYANM01), Anim wave page (DLYWAV01), Stage Collab
        # page (DLYPER01), live FX filter page (DLYFXF01), Stage FX multi-CP
        # page (DLYFX002), and Stage Constraints page (DLYCON01) follow.
        self.assertIn("kMappingBytes == 2400256", protocol)
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn("kWireAbi = 2;", header)
        self.assertIn("sizeof(RigWireBlock) == 10264", header)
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
        self.assertEqual((magic, sequence, abi, count, reserved), (b"DLYRIG01", 6, 2, 3, 0))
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
        # Nine idle characters; seven carry 64 bones and the eighth 63, so the
        # scene sits exactly at 512 rows. One more row anywhere is refused.
        project = Project(name="Crowd")
        for index in range(9):
            project = picks.place_stock_prop(project, HAZE, [float(index), 0.0, 0.0])
        full = {}
        for bone in range(rig_pose.MAX_BONES_PER_OBJECT):
            full = rig_pose.with_bone(full, rig_pose.bone_key(f"b{bone}"), (1, 0, 0))
        for index in range(7):
            project = picks.set_rig_pose(project, index, full)
        project = picks.set_rig_pose(project, 7, rig_pose.without_bone(full, rig_pose.bone_key("b0")))
        self.assertEqual(sum(rig_pose.row_count(obj.rig_pose) for obj in project.objects),
                         rig_pose.MAX_WIRE_ROWS)
        data = object_wire.pack_rig(2, project.objects)
        self.assertEqual(struct.unpack_from("<8s4I", data)[3], rig_pose.MAX_WIRE_ROWS)
        unpacked = object_wire.unpack_rig(data)
        self.assertEqual(len(unpacked["poses"]), 9)
        with self.assertRaises(ValueError):
            picks.set_rig_pose(project, 8, {"preset": "idle", "bones": {
                f"{rig_pose.bone_key('c0'):08x}": [1.0, 0.0, 0.0]}})
        with self.assertRaises(ValueError):
            picks.set_rig_pose(project, 8, rig_pose.with_pelvis({"preset": "idle"}, -8))

    def test_validate_objects_enforces_global_rig_row_budget(self):
        project = Project(name="Crowd")
        for index in range(3):
            project = picks.place_stock_prop(project, HAZE, [float(index), 0.0, 0.0])
        data = project.to_dict()
        for _ in range(6):
            project = picks.place_stock_prop(project, HAZE, [9.0, 0.0, 0.0])
        data = project.to_dict()
        for index, count in enumerate((57,) * 9):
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
                          "scene_sandbox_rig_reset", "scene_sandbox_rig_preset"))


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
        # A placed hero spawns in its natural Idle pose.
        self.assertEqual(app.project.objects[0].rig_pose, {"preset": "idle"})
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 35, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose,
                         {"preset": "idle", "controls": {"head_yaw": 35.0}})
        # Successive drags of one control merge into a single undo step.
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 50, 0, 0, 0, 0, 0])
        self.assertEqual(app.history_keys[-1], app.history_keys[-2])
        key = rig_pose.bone_key("head")
        self.dispatch(app, "scene_sandbox_rig_bone", 0, [key, 10, 20, 30, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["bones"], {f"{key:08x}": [10.0, 20.0,
                                                                                   30.0]})
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [key, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose,
                         {"preset": "idle", "controls": {"head_yaw": 50.0}})
        # Reset pose clears the edits and keeps the Idle base.
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"preset": "idle"})
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose,
                         {"preset": "idle", "controls": {"head_yaw": 50.0}})
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].rig_pose, {"preset": "idle"})
        # One click on Bind pose still gives Valve's raw bind pose.
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})

    def test_idle_preset_with_undo_and_reset_keeps_the_base(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"preset": "idle"})
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 20, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose,
                         {"preset": "idle", "controls": {"head_yaw": 20.0}})
        # Reset pose clears the sliders on top and keeps the idle base.
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"preset": "idle"})
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose, {"preset": "idle"})
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].rig_pose, {})
        for bad in ([2, 0, 0, 0, 0, 0, 0], [0.5, 0, 0, 0, 0, 0, 0], [-1, 0, 0, 0, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_preset", 0, bad)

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
                ("scene_sandbox_rig_control", 7, [1, 10, 0, 0, 0, 0, 0]),
                ("scene_sandbox_rig_preset", 0, [1, 0, 0, 0, 0, 0, 0]),
                ("scene_sandbox_rig_preset", 7, [1, 0, 0, 0, 0, 0, 0])):
            with self.subTest(action=action, value=value, pose=pose), \
                    self.assertRaises(ValueError):
                self.dispatch(app, action, value, pose)


ABRAMS_IDLE = "models/heroes_wip/abrams/clips/hideout_stand_idle.vnmclip_c"
HAZE_RUN = "models/heroes_staging/haze/clips/out_of_combat_run_n.vnmclip_c"


class ClipRecordTests(unittest.TestCase):
    """The optional ``clip`` of a rig pose: record, NaN-proof wire row, JSON."""

    def test_clip_id_matches_the_native_hash(self):
        # dolly_vnmclip.cpp clip_id: FNV-1a 32 of the lowercase path, no key bit.
        self.assertEqual(rig_pose.clip_id(ABRAMS_IDLE), 2746886248)
        self.assertEqual(rig_pose.clip_id(ABRAMS_IDLE.upper()), rig_pose.clip_id(ABRAMS_IDLE))
        source = (ROOT / "native" / "src" / "dolly_vnmclip.cpp").read_text(encoding="utf-8")
        self.assertIn("std::uint32_t clip_id(std::string_view path) noexcept", source)
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn(f"kClipKey = 0x{rig_pose.CLIP_KEY:x};", header)
        self.assertIn("kClipFlagLoop = 1, kClipFlagInPlace = 2, kClipFlagPaused = 4;", header)

    def test_validate_clip_normalizes_and_rejects(self):
        clip = rig_pose.validate_clip({"path": "Models\\Heroes_WIP\\Abrams\\Clips\\"
                                               "hideout_stand_idle.vnmclip_c",
                                       "time": -2, "speed": 5, "loop": False})
        self.assertEqual(clip, {"path": ABRAMS_IDLE, "clip_id": rig_pose.clip_id(ABRAMS_IDLE),
                                "time": 0.0, "speed": 2.0, "loop": False, "in_place": True,
                                "paused": False})
        # A stored id that disagrees with its path is re-derived from the path.
        self.assertEqual(rig_pose.validate_clip({"path": ABRAMS_IDLE, "clip_id": 5})["clip_id"],
                         rig_pose.clip_id(ABRAMS_IDLE))
        self.assertEqual(rig_pose.validate_clip({"clip_id": 7, "speed": 0.333})["speed"], 0.33)
        self.assertEqual(rig_pose.validate_clip({"clip_id": 7, "time": 1e9})["time"], 3600.0)
        for bad in ({}, {"clip_id": 0}, {"clip_id": True}, {"clip_id": 1 << 32},
                    {"path": "models/x.vmdl_c"}, {"path": "../x.vnmclip_c"},
                    {"clip_id": 7, "time": float("nan")}, {"clip_id": 7, "speed": float("inf")},
                    {"clip_id": 7, "loop": 1}, {"clip_id": 7, "extra": 1}, []):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate_clip(bad)

    def test_wire_row_is_nan_proof_for_every_id(self):
        # Ids whose raw bits are NaN or infinity patterns still travel as two
        # exact small integers, and survive a float32 round trip unchanged.
        for identity in (1, 0x7F800000, 0x7FC00001, 0x7FFFFFFF, 0xFF800000, 0xFFFFFFFF,
                         rig_pose.clip_id(HAZE_RUN)):
            for speed, flags in ((0.25, (True, True, False)), (2.0, (False, False, True)),
                                 (1.37, (True, False, True))):
                clip = {"clip_id": identity, "time": 12.5, "speed": speed,
                        "loop": flags[0], "in_place": flags[1], "paused": flags[2]}
                row = rig_pose.encode_clip_row(clip)
                packed = struct.unpack("<3f", struct.pack("<3f", *row))
                self.assertEqual(packed, row)
                for value in packed:
                    self.assertTrue(0 <= value < 1 << 24 and value == value)
                self.assertEqual(rig_pose.decode_clip_row(*packed),
                                 rig_pose.validate_clip(clip))
        for bad in ((0.5, 6553600.0, 0.0), (0.0, 6553600.0, 0.0), (1 << 19, 6553600.0, 0.0),
                    (1.0, float(24 << 16), 0.0), (1.0, float(201 << 16), 0.0),
                    (1.0, 6553600.0, -1.0), (1.0, 6553600.0, float("nan"))):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.decode_clip_row(*bad)

    def test_clip_costs_one_row_and_round_trips(self):
        pose = rig_pose.with_clip({"preset": "idle", "controls": {"head_yaw": 10.0}},
                                  {"path": HAZE_RUN, "time": 0.5, "speed": 1.5})
        self.assertEqual(list(pose), ["preset", "clip", "controls"])
        self.assertEqual(rig_pose.row_count(pose), 3)
        rows = rig_pose.wire_rows(pose)
        self.assertEqual([row[0] for row in rows], [rig_pose.PRESET_KEY, rig_pose.CLIP_KEY, 1])
        project = picks.set_rig_pose(hero_project(), 0, pose)
        unpacked = object_wire.unpack_rig(object_wire.pack_rig(6, project.objects))
        wire_pose = unpacked["poses"][project.objects[0].uid]
        expected = dict(pose["clip"])
        expected.pop("path")
        self.assertEqual(wire_pose["clip"], expected)
        self.assertEqual(wire_pose["preset"], "idle")
        self.assertEqual(rig_pose.with_clip(pose, None),
                         {"preset": "idle", "controls": {"head_yaw": 10.0}})
        self.assertEqual(rig_pose.clip_of(pose), pose["clip"])
        self.assertEqual(rig_pose.clip_of({}), {})
        # A second clip row for the same character is malformed.
        data = bytearray(object_wire.pack_rig(6, project.objects))
        struct.pack_into("<2I3f", data, 24 + 3 * 20, project.objects[0].uid, rig_pose.CLIP_KEY,
                         *rig_pose.wire_rows(pose)[1][1:])
        struct.pack_into("<I", data, 20, 4)
        with self.assertRaises(ValueError):
            object_wire.unpack_rig(bytes(data))

    def test_json_is_backward_compatible(self):
        project = picks.set_rig_pose(hero_project(), 0, {"preset": "idle"})
        data = project.to_dict()
        # No clip: the saved record is exactly what older builds wrote.
        self.assertEqual(data["objects"][0]["rig_pose"], {"preset": "idle"})
        playing = picks.set_rig_pose(project, 0, rig_pose.with_clip(
            {"preset": "idle"}, {"path": ABRAMS_IDLE, "paused": True, "time": 0.75}))
        saved = playing.to_dict()["objects"][0]["rig_pose"]
        self.assertEqual(saved["clip"]["path"], ABRAMS_IDLE)
        self.assertEqual(saved["clip"]["clip_id"], rig_pose.clip_id(ABRAMS_IDLE))
        self.assertEqual(Project.from_dict(playing.to_dict()).objects[0].rig_pose,
                         playing.objects[0].rig_pose)

    def test_frozen_keeps_the_base_and_drops_clip_and_controls(self):
        head = rig_pose.bone_key("head")
        pose = rig_pose.with_clip({"preset": "idle", "controls": {"knee_l": 20.0}},
                                  {"clip_id": 9})
        frozen = rig_pose.frozen(pose, {f"{head:08x}": [5.0, 0.0, 0.0],
                                        rig_pose.bone_key("pelvis"): [0.0, 0.0, 0.0]})
        self.assertEqual(frozen, {"preset": "idle", "bones": {f"{head:08x}": [5.0, 0.0, 0.0]}})
        with self.assertRaises(ValueError):
            rig_pose.frozen(pose, {f"{0x80000000 + i:08x}": [1, 0, 0] for i in range(65)})

    def test_editor_publication_republishes_on_every_clip_change(self):
        from types import SimpleNamespace
        from dolly import editor_publication
        from dolly.settings import AppSettings

        published = []
        bridge = SimpleNamespace(
            configure_editor=lambda *args, **kwargs: None,
            configure_scene_sandbox=lambda objects, **kwargs: published.append(
                [dict(obj.rig_pose) for obj in objects]),
        )
        app = SimpleNamespace(
            project=hero_project(), app_settings=AppSettings(), camera_tree=SimpleNamespace(),
            busy=False, closed=False, native_editor_active=True,
            _selection_index=lambda _tree: 0,
            scene_mode=SimpleNamespace(get=lambda: "objects"), _scene_selected=0,
            _vpk_thumbs_warmed=False,
            controller=SimpleNamespace(
                status=lambda: {"game_running": True, "connected": True,
                                "native_editor_active": True},
                _native_bridge=lambda: bridge, _follow_settings=None, _startup_evidence={}),
        )
        editor_publication.configure(app)
        self.assertEqual(len(published), 1)
        steps = ({"path": HAZE_RUN}, {"path": HAZE_RUN, "time": 0.25, "paused": True},
                 {"path": HAZE_RUN, "time": 0.25, "paused": True, "speed": 0.5},
                 {"path": HAZE_RUN, "time": 0.25, "paused": True, "speed": 0.5,
                  "in_place": False})
        for count, clip in enumerate(steps, start=2):
            app.project = picks.set_rig_pose(app.project, 0,
                                             rig_pose.with_clip({"preset": "idle"}, clip))
            editor_publication.configure(app)
            self.assertEqual(len(published), count)
            editor_publication.configure(app)
            self.assertEqual(len(published), count)
        app.project = picks.set_rig_pose(app.project, 0, {"preset": "idle"})
        editor_publication.configure(app)
        self.assertEqual(published[-1][0], {"preset": "idle"})


class ClipDispatchTests(unittest.TestCase):
    def make_app(self):
        return RigDispatchTests.make_app(self)

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_clip_scrub_merge_clear_with_undo(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        identity = rig_pose.clip_id(HAZE_RUN)
        original = vpk_models.clip_paths
        vpk_models.clip_paths = lambda _vpk: {identity: HAZE_RUN}
        try:
            self.dispatch(app, "scene_sandbox_rig_clip", 0, [identity, 0, 1, 3, 0, 0, 0])
        finally:
            vpk_models.clip_paths = original
        clip = app.project.objects[0].rig_pose["clip"]
        self.assertEqual(clip["path"], HAZE_RUN)
        self.assertEqual((clip["loop"], clip["in_place"], clip["paused"]), (True, True, False))
        self.assertIn("Out Of Combat Run N", app.status)
        applied = len(app.history_keys)
        # Two scrub releases and a speed change merge into one undo step, and a
        # known clip keeps its path without another VPK lookup.
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [identity, 0.4, 1, 7, 1, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [identity, 0.6, 1, 7, 1, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [identity, 0.6, 0.5, 7, 1, 0, 0])
        self.assertEqual(len(set(app.history_keys[applied:])), 1)
        self.assertIsNotNone(app.history_keys[-1])
        clip = app.project.objects[0].rig_pose["clip"]
        self.assertEqual((clip["time"], clip["speed"], clip["paused"]), (0.6, 0.5, True))
        self.assertEqual(clip["path"], HAZE_RUN)
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose["clip"]["time"], 0.0)
        self.assertFalse(state.project.objects[0].rig_pose["clip"]["paused"])
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].rig_pose["clip"]["time"], 0.6)
        # Clear is its own step; clearing again is a no-op.
        before = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [0, 0, 1, 0, 0, 0, 0])
        self.assertNotIn("clip", app.project.objects[0].rig_pose)
        self.assertEqual(len(app.history_keys), before + 1)
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [0, 0, 1, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), before + 1)
        # An id the VPK cannot name still plays by id.
        vpk_models.clip_paths = lambda _vpk: {}
        try:
            self.dispatch(app, "scene_sandbox_rig_clip", 0, [12345, 0, 1, 3, 0, 0, 0])
        finally:
            vpk_models.clip_paths = original
        self.assertEqual(app.project.objects[0].rig_pose["clip"]["clip_id"], 12345)
        self.assertNotIn("path", app.project.objects[0].rig_pose["clip"])
        for bad in ([1.5, 0, 1, 3, 0, 0, 0], [-1, 0, 1, 3, 0, 0, 0], [7, 0, 1, 9, 0, 0, 0],
                    [7, 0, 1, 3, 2, 0, 0], [7, float("nan"), 1, 3, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_clip", 0, bad)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_clip", 5, [7, 0, 1, 3, 0, 0, 0])

    def test_freeze_streams_into_one_undo_step(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 35, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 7, 0, 0, 0])
        before = len(app.history_keys)
        keys = [rig_pose.bone_key(name) for name in ("head", "spine_1", "hand_R")]
        for slot, key in enumerate(keys):
            self.dispatch(app, "scene_sandbox_rig_freeze", 0,
                          [42, slot, len(keys), key, slot + 1.0, -2.0, 3.0])
            if slot < len(keys) - 1:
                # Nothing changes and no step is recorded until the last bone.
                self.assertIn("clip", app.project.objects[0].rig_pose)
                self.assertEqual(len(app.history_keys), before)
        pose = app.project.objects[0].rig_pose
        self.assertEqual(len(app.history_keys), before + 1)
        self.assertEqual(pose["preset"], "idle")
        self.assertEqual(pose["bones"], {f"{key:08x}": [slot + 1.0, -2.0, 3.0]
                                         for slot, key in enumerate(keys)})
        self.assertEqual(set(pose), {"preset", "bones"})
        self.assertIn("3 bones", app.status)
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose["clip"]["clip_id"], 77)
        self.assertEqual(state.project.objects[0].rig_pose["controls"], {"head_yaw": 35.0})
        state = app.shot_history.move(redo=True)
        self.assertNotIn("clip", state.project.objects[0].rig_pose)
        # An empty freeze (the frame equals the base) still stops the clip.
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 7, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_freeze", 0, [43, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"preset": "idle"})
        # A missing or out-of-order slot drops the stream without an edit.
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 7, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_freeze", 0, [44, 0, 3, keys[0], 1, 0, 0])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_freeze", 0, [44, 2, 3, keys[2], 1, 0, 0])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_freeze", 0, [44, 1, 3, keys[1], 1, 0, 0])
        self.assertIn("clip", app.project.objects[0].rig_pose)
        for bad in ([0, 0, 1, keys[0], 0, 0, 0], [45, 0, 65, keys[0], 0, 0, 0],
                    [45, 0, 1, 12, 0, 0, 0], [45, 1, 1, keys[0], 0, 0, 0],
                    [45, 0, 0, keys[0], 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_freeze", 0, bad)

    def test_native_clip_actions_are_validated(self):
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("action == EditorAction::SceneSandboxRigClip", source)
        self.assertIn("action == EditorAction::SceneSandboxRigFreeze", source)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxRigClip) == 173", header)
        self.assertIn("SceneSandboxRigFreeze) == 174", header)
        self.assertEqual(editor_wire.SANDBOX_CLIP_ACTIONS,
                         ("scene_sandbox_rig_clip", "scene_sandbox_rig_freeze"))

    def test_stock_clip_paths_fold_variants(self):
        vpk = Path(r"B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk")
        if not vpk.is_file():
            self.skipTest("Deadlock is not installed here")
        paths = vpk_models.clip_paths(vpk)
        self.assertEqual(paths.get(rig_pose.clip_id(ABRAMS_IDLE)), ABRAMS_IDLE)
        visible = set(paths.values())
        for path in visible:
            if "+non_additive" in path:
                self.assertNotIn(path.replace(".vnmclip+non_additive", ""), visible)
        self.assertIs(vpk_models.clip_paths(vpk), paths)


class IdlePresetTests(unittest.TestCase):
    """Bundled hero / NPC idle poses: the record field, the one-row wire cost,
    Undo / Redo, the publication cache and the bundled asset / native table."""

    def test_new_characters_spawn_in_their_idle_pose(self):
        abrams = "models/heroes_wip/abrams/abrams.vmdl_c"
        project = picks.place_stock_prop(Project(name="Spawn"), abrams, [0.0, 0.0, 0.0])
        project = picks.place_stock_prop(project, HAZE, [1.0, 0.0, 0.0])
        self.assertEqual([obj.rig_pose for obj in project.objects],
                         [{"preset": "idle"}, {"preset": "idle"}])
        # A prop has no pose; a character model without a bundled idle still
        # starts Posed (its bind skeleton carries every edit), never in the
        # Bind preview.
        project = picks.place_stock_prop(project, "models/props_street/citi_crate_01.vmdl_c",
                                         [2.0, 0.0, 0.0])
        project = picks.place_stock_prop(project, "models/heroes_wip/abrams/abrams_alt.vmdl_c",
                                         [3.0, 0.0, 0.0])
        self.assertEqual(project.objects[2].rig_pose, {})
        self.assertEqual(project.objects[3].rig_pose, {"preset": "idle"})
        self.assertTrue(project.objects[3].is_character)
        # Swapping a character's model starts the new one in its own spawn pose.
        posed = picks.set_rig_pose(project, 0, {"preset": "idle", "controls": {"elbow_l": 33.0}})
        swapped = picks.set_model(posed, 0, HAZE)
        self.assertEqual(swapped.objects[0].rig_pose, {"preset": "idle"})
        swapped = picks.set_model(posed, 0, "models/heroes_wip/abrams/abrams_alt.vmdl_c")
        self.assertEqual(swapped.objects[0].rig_pose, {"preset": "idle"})
        self.assertEqual(rig_pose.default_pose("models/heroes_wip/abrams/abrams_alt.vmdl_c"),
                         {"preset": "idle"})
        # Path matching follows the native table: either slash, any case.
        self.assertTrue(rig_pose.has_idle_preset("MODELS\\Heroes_WIP\\Abrams\\abrams.vmdl"))
        self.assertFalse(rig_pose.has_idle_preset(None))
        self.assertEqual(rig_pose.default_pose(abrams), {"preset": "idle"})
        self.assertEqual(rig_pose.default_pose("models/props_street/citi_crate_01.vmdl_c"), {})

    def test_saved_shots_keep_their_pose_on_load(self):
        project = picks.place_stock_prop(Project(name="Old"), HAZE, [0.0, 0.0, 0.0])
        data = project.to_dict()
        # An idle character saves its one preset field.
        self.assertEqual(data["objects"][0]["rig_pose"], {"preset": "idle"})
        self.assertEqual(Project.from_dict(data).objects[0].rig_pose, {"preset": "idle"})
        # A shot saved before the Idle default (no rig_pose key) still loads in
        # the bind pose, and a saved explicit bind pose stays bind.
        legacy = dict(data)
        legacy["objects"] = [dict(data["objects"][0])]
        legacy["objects"][0].pop("rig_pose")
        self.assertEqual(Project.from_dict(legacy).objects[0].rig_pose, {})
        bind = picks.set_rig_pose(project, 0, {})
        self.assertNotIn("rig_pose", bind.to_dict()["objects"][0])
        self.assertEqual(Project.from_dict(bind.to_dict()).objects[0].rig_pose, {})

    def test_generated_model_list_matches_the_presets(self):
        import json
        document = json.loads((ROOT / "assets" / "rig_presets" / "idle_poses.json")
                              .read_text(encoding="utf-8"))
        self.assertEqual(rig_pose.IDLE_PRESET_MODELS,
                         frozenset(preset["model"] for preset in document["presets"]))
        # Held accessories: Abrams' revolver rides his right hand.
        abrams = next(p for p in document["presets"] if p["slug"] == "abrams")
        self.assertEqual(abrams["attach"], {"weapon": "hand_R"})
        pairs = sum(len(p.get("attach", {})) for p in document["presets"])
        self.assertEqual(pairs, 27)
        for preset in document["presets"]:
            for bone, carrier in preset.get("attach", {}).items():
                self.assertIn(carrier, ("hand_R", "hand_L", "pelvis"), preset["slug"])
                self.assertNotRegex(bone, r"(?i)coat|cape|hair|cloth|tail|ik")
                self.assertFalse(bone.startswith("$"), preset["slug"])

    def test_preset_is_optional_and_back_compatible(self):
        self.assertEqual(rig_pose.PRESETS, ("bind", "idle"))
        self.assertEqual(rig_pose.validate({"preset": "bind"}), {})
        self.assertEqual(rig_pose.validate({"preset": "idle"}), {"preset": "idle"})
        pose = rig_pose.validate({"preset": "idle", "controls": {"head_yaw": 10}})
        self.assertEqual(list(pose), ["preset", "controls"])
        for bad in ({"preset": "tpose"}, {"preset": 1}, {"preset": None}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate(bad)
        self.assertEqual(rig_pose.preset_of({}), "bind")
        self.assertEqual(rig_pose.preset_of({"preset": "idle"}), "idle")
        kept = rig_pose.with_preset({"controls": {"knee_l": 20.0}}, "idle")
        self.assertEqual(kept, {"preset": "idle", "controls": {"knee_l": 20.0}})
        # Bind is stated explicitly once the pose holds anything else.
        self.assertEqual(rig_pose.with_preset(kept, "bind"),
                         {"preset": "bind", "controls": {"knee_l": 20.0}})
        self.assertEqual(rig_pose.with_preset({}, "bind"), {})
        with self.assertRaises(ValueError):
            rig_pose.with_preset({}, "tpose")

    def test_idle_costs_one_wire_row(self):
        self.assertEqual(rig_pose.row_count({"preset": "idle"}), 1)
        self.assertEqual(rig_pose.wire_rows({"preset": "idle"}),
                         [(rig_pose.PRESET_KEY, 1.0, 0.0, 0.0)])
        self.assertEqual(rig_pose.wire_rows({}), [])
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn(f"kPresetKey = 0x{rig_pose.PRESET_KEY:x};", header)
        self.assertIn("enum class Preset : std::uint8_t { Bind = 0, Idle = 1, Count };", header)
        # Every hero in a full scene can stand idle and still leave the budget
        # for posing: 64 idle characters use 64 of the 512 rows.
        project = Project(name="Crowd")
        for index in range(3):
            project = picks.place_stock_prop(project, HAZE, [float(index), 0.0, 0.0])
            project = picks.set_rig_pose(project, index, {"preset": "idle"})
        data = object_wire.pack_rig(8, project.objects)
        self.assertEqual(struct.unpack_from("<8s4I", data)[3], 3)
        unpacked = object_wire.unpack_rig(data)
        for obj in project.objects:
            self.assertEqual(unpacked["poses"][obj.uid], {"preset": "idle"})
        # The preset row leads, then controls, then bones.
        key = rig_pose.bone_key("head")
        project = picks.set_rig_pose(
            project, 0, {"preset": "idle", "controls": {"head_yaw": 30.0},
                         "bones": {f"{key:08x}": [5.0, 0.0, 0.0]}})
        rows = rig_pose.wire_rows(project.objects[0].rig_pose)
        self.assertEqual([row[0] for row in rows], [rig_pose.PRESET_KEY, 1, key])
        self.assertEqual(object_wire.unpack_rig(object_wire.pack_rig(10, project.objects))[
            "poses"][project.objects[0].uid], project.objects[0].rig_pose)

    def test_unpack_rejects_a_bad_preset_row(self):
        project = picks.set_rig_pose(hero_project(), 0, {"preset": "idle"})
        data = bytearray(object_wire.pack_rig(4, project.objects))
        struct.pack_into("<3f", data, 24 + 8, 7.0, 0.0, 0.0)
        with self.assertRaises(ValueError):
            object_wire.unpack_rig(bytes(data))

    def test_project_round_trip_keeps_and_omits_the_preset(self):
        project = picks.set_rig_pose(hero_project(), 0, {"preset": "idle"})
        data = project.to_dict()
        self.assertEqual(data["objects"][0]["rig_pose"], {"preset": "idle"})
        self.assertEqual(Project.from_dict(data).objects[0].rig_pose, {"preset": "idle"})
        bind = picks.set_rig_pose(project, 0, {"preset": "bind"})
        self.assertNotIn("rig_pose", bind.to_dict()["objects"][0])

    def test_editor_publication_republishes_when_the_preset_toggles(self):
        from types import SimpleNamespace
        from dolly import editor_publication
        from dolly.settings import AppSettings

        published = []
        bridge = SimpleNamespace(
            configure_editor=lambda *args, **kwargs: None,
            configure_scene_sandbox=lambda objects, **kwargs: published.append(
                [dict(obj.rig_pose) for obj in objects]),
        )
        app = SimpleNamespace(
            project=hero_project(), app_settings=AppSettings(), camera_tree=SimpleNamespace(),
            busy=False, closed=False, native_editor_active=True,
            _selection_index=lambda _tree: 0,
            scene_mode=SimpleNamespace(get=lambda: "objects"), _scene_selected=0,
            _vpk_thumbs_warmed=False,
            controller=SimpleNamespace(
                status=lambda: {"game_running": True, "connected": True,
                                "native_editor_active": True},
                _native_bridge=lambda: bridge, _follow_settings=None, _startup_evidence={}),
        )
        editor_publication.configure(app)
        editor_publication.configure(app)
        self.assertEqual(len(published), 1)
        self.assertEqual(published[-1][0], {"preset": "idle"})
        app.project = picks.set_rig_pose(app.project, 0, {})
        editor_publication.configure(app)
        self.assertEqual(len(published), 2)
        self.assertEqual(published[-1][0], {})
        app.project = picks.set_rig_pose(app.project, 0, {"preset": "idle"})
        editor_publication.configure(app)
        self.assertEqual(len(published), 3)
        self.assertEqual(published[-1][0], {"preset": "idle"})
        editor_publication.configure(app)
        self.assertEqual(len(published), 3)

    def test_native_action_172_is_validated(self):
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("action == EditorAction::SceneSandboxRigPreset", source)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxRigPreset) == 172", header)
        drawer = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        self.assertIn('k::Segmented("##rig-base-seg"', drawer)
        self.assertIn('kBaseLabels[2]{"Idle", "Bind"}', drawer)
        self.assertIn("Open Rig##sandbox-open-rig", drawer)
        self.assertIn("EditorAction::SceneSandboxRigPreset", drawer)


class IdlePresetAssetTests(unittest.TestCase):
    ASSET = ROOT / "assets" / "rig_presets" / "idle_poses.json"

    @staticmethod
    def tool():
        import sys
        sys.path.insert(0, str(ROOT / "tools"))
        try:
            import rig_presets
        finally:
            sys.path.remove(str(ROOT / "tools"))
        return rig_presets

    def test_asset_shape_and_provenance(self):
        import json
        import math
        text = self.ASSET.read_text(encoding="utf-8")
        document = json.loads(text)
        self.assertEqual(document["format"], 1)
        self.assertIn("pak01_dir.vpk", document["source"])
        self.assertRegex(document["game_build"], r"^\d+$")
        self.assertNotIn("commit", document)
        presets = document["presets"]
        self.assertGreaterEqual(len(presets), 50)
        models = [preset["model"] for preset in presets]
        self.assertEqual(len(set(models)), len(models))
        slugs = {preset["slug"]: preset["model"] for preset in presets}
        self.assertEqual(slugs["haze"], "models/heroes_staging/haze/haze.vmdl")
        self.assertEqual(slugs["lash"], "models/heroes_wip/lash/lash.vmdl")
        for preset in presets:
            with self.subTest(slug=preset["slug"]):
                self.assertTrue(is_character_model(preset["model"]))
                self.assertTrue(preset["model"].endswith(".vmdl"))
                self.assertEqual(preset["model"], preset["model"].lower())
                self.assertRegex(preset["clip"], r"^[a-z0-9_]+$")
                self.assertTrue(0 < len(preset["bones"]) <= 400)
                keys = {rig_pose.bone_key(name) for name in preset["bones"]}
                self.assertEqual(len(keys), len(preset["bones"]))
                for name, values in preset["bones"].items():
                    self.assertFalse(name.startswith("$"))
                    self.assertEqual(len(values), 7)
                    self.assertTrue(all(math.isfinite(v) for v in values))
                    self.assertGreaterEqual(values[3], 0.0)
                    self.assertAlmostEqual(math.sqrt(sum(v * v for v in values[:4])), 1.0,
                                           places=3)
        # The presets come from the game's own clips: no third-party rig data,
        # converter or credit anywhere in the pipeline. (The names are split so
        # this guard does not match a repository-wide search for them.)
        banned = ("sirs" + "yor", "deadlock" + "rigs", "elag" + "rimm", "rig" + "data",
                  "heroes" + ".json")
        for path in (self.ASSET, ROOT / "CREDITS.md", ROOT / "tools" / "rig_presets.py",
                     ROOT / "native" / "src" / "dolly_rig_presets_generated.hpp",
                     ROOT / "assets" / "rig_presets" / "README.md"):
            lowered = path.read_text(encoding="utf-8").lower()
            for word in banned:
                self.assertNotIn(word, lowered, f"{path.name}: {word}")

    def test_native_table_is_generated_from_the_asset(self):
        rig_presets = self.tool()
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(rig_presets.main(["header", "--check"]), 0)
        self.assertEqual(rig_presets.bone_key("head"), rig_pose.bone_key("head"))

    def test_transform_helpers(self):
        import math
        rp = self.tool()
        half = math.sqrt(0.5)
        turn = (0.0, 0.0, half, half)  # 90 degrees about Z
        for got, want in zip(rp.qrot(turn, (1.0, 0.0, 0.0)), (0.0, 1.0, 0.0)):
            self.assertAlmostEqual(got, want, places=9)
        for got, want in zip(rp.qmul(turn, rp.qconj(turn)), (0.0, 0.0, 0.0, 1.0)):
            self.assertAlmostEqual(got, want, places=9)
        skeleton = {"names": ["root", "arm"], "parents": [-1, 0],
                    "positions": [(1.0, 2.0, 3.0), (4.0, 0.0, 0.0)],
                    "rotations": [turn, (0.0, 0.0, 0.0, 1.0)], "scales": [1.0, 1.0]}
        model = rp.model_transforms(skeleton, {})
        for got, want in zip(model[1][1], (1.0, 6.0, 3.0)):
            self.assertAlmostEqual(got, want, places=9)
        self.assertEqual(rp.qcanon((0.0, 0.0, 0.0, -2.0)), (-0.0, -0.0, -0.0, 1.0))
        self.assertEqual(rp.stored((0.0, 0.0, -half, -half), (1.23456, -0.0, 2.0)),
                         [0.0, 0.0, 0.70711, 0.70711, 1.235, 0.0, 2.0])
        with self.assertRaises(ValueError):
            rp.qnorm((0.0, 0.0, 0.0, 0.0))

    @staticmethod
    def frame(model="models/heroes_wip/test/test.vmdl"):
        """An extractor record: a still clip root (root_motion, bind turned
        like the game's), the pelvis and an arm under it, a head with a face
        bone, a cloth bone, an undriven helper on the root, a weapon chain and a
        driven bone the clip leaves at its bind."""
        import math
        half = math.sqrt(0.5)
        third = (0.5, 0.5, 0.5, 0.5)
        ident = (0.0, 0.0, 0.0, 1.0)

        def row(name, parent, bind, posed=None, driven=True, moves=True, clip_root=False):
            b = list(bind[0]) + list(bind[1]) + [1.0]
            p = b if posed is None else list(posed[0]) + list(posed[1]) + [1.0]
            return [name, parent, b, p, driven, moves, clip_root, p, ""]

        # The clip poses root_motion at identity (its model space) and the
        # pelvis in that space; the model's bind turns root_motion by `third`.
        return {"slug": "test", "model": model, "clip": "weapon_stand_idle", "bones": [
            row("root_motion", -1, (third, (0, 0, 0)), (ident, (0, 0, 0)), moves=False,
                clip_root=True),
            row("pelvis", 0, (third, (0.0, 40.0, 0.0)), ((0.0, 0.0, half, half), (0, 0, 40))),
            row("head", 1, (ident, (20.0, 0.0, 0.0)), ((0.0, 0.0, 0.1, 0.995), (20, 0, 0))),
            row("eye_L", 2, (ident, (3.0, 1.0, 0.0)), ((0.1, 0.0, 0.0, 0.995), (3, 1, 0))),
            row("$cloth_0", 1, (ident, (1.0, 0.0, 0.0)), ((0.2, 0.0, 0.0, 0.98), (1, 0, 0))),
            row("hand_R", 1, (ident, (10.0, -8.0, 0.0)), ((0.0, 0.3, 0.0, 0.954), (10, -8, 0))),
            row("hand_L", 1, (ident, (10.0, 8.0, 0.0)), ((0.0, -0.3, 0.0, 0.954), (10, 8, 0))),
            row("attachWorld", 0, (ident, (0.0, 0.0, 0.0)), driven=False),
            row("weaponPivot", 0, (ident, (0.0, 0.0, 0.0)), (ident, (0.0, 0.0, 0.0))),
            row("weapon", 8, (ident, (0.0, 0.0, 0.0)), (ident, (8.0, 10.0, 43.0))),
            row("still", 1, (ident, (5.0, 0.0, 0.0)), (ident, (5.0, 0.0, 0.00001))),
        ]}

    def test_idle_bones_from_the_clip_frame(self):
        rp = self.tool()
        frame = self.frame()
        skeleton, posed, driven = rp.posed_locals(frame)
        model_clip = rp.model_transforms(skeleton, {
            name: (tuple(b[3][:4]), tuple(b[3][4:7])) for name, b in
            zip(skeleton["names"], frame["bones"]) if b[4]})
        bones = rp.idle_bones(frame)
        # Every driven bone but the face and cloth, in the clip player's
        # conventions (root_motion at the clip's identity).
        self.assertEqual(set(bones), {"root_motion", "pelvis", "head", "hand_R", "hand_L",
                                      "weaponPivot", "weapon", "still"})
        self.assertEqual(bones["root_motion"], [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0])
        model_idle = rp.model_transforms(skeleton, rp._absolute(bones))
        index = {name: i for i, name in enumerate(skeleton["names"])}
        for name in ("pelvis", "head", "hand_R", "weapon"):
            for got, want in zip(model_idle[index[name]][1], model_clip[index[name]][1]):
                self.assertAlmostEqual(got, want, places=2)
        self.assertEqual(model_idle[index["attachWorld"]][1], (0.0, 0.0, 0.0))
        self.assertEqual(posed[0], ((0.0, 0.0, 0.0, 1.0), (0.0, 0.0, 0.0)))
        self.assertFalse(driven[index["attachWorld"]])
        # An NPC keeps its head subtree from the clip.
        npc = rp.idle_bones(self.frame("models/npc/test/test.vmdl"))
        self.assertIn("eye_L", npc)
        self.assertNotIn("$cloth_0", npc)

    def test_attachments_from_geometry_alone(self):
        rp = self.tool()
        frame = self.frame()
        skeleton = rp.skeleton_of(frame)
        bones = rp.moved_bones(skeleton, rp.idle_bones(frame))
        self.assertNotIn("still", bones)
        attach = rp.derive_attachments(skeleton, rp._absolute(bones))
        # The weapon sits in the right hand (nearest; no grip socket).
        self.assertEqual(attach, {"weapon": "hand_R"})
        # Out of both hands' reach it rests on the body: pelvis.
        far = dict(bones, weapon=bones["weapon"][:4] + [8.0, 10.0, 160.0])
        self.assertEqual(rp.derive_attachments(skeleton, rp._absolute(far)),
                         {"weapon": "pelvis"})
        # A grip socket names the hand.
        socket = dict(frame, bones=frame["bones"] + [
            ["weapon_hand_L", 9, [0, 0, 0, 1, 0, 0, 0, 1], [0, 0, 0, 1, 0, 0, 0, 1], False,
             False, False, None, ""]])
        self.assertEqual(rp.derive_attachments(rp.skeleton_of(socket), rp._absolute(bones)),
                         {"weapon": "hand_L"})
        # No hands, nothing to carry.
        self.assertEqual(rp.derive_attachments({"names": ["root"], "parents": [-1],
                                                "positions": [(0, 0, 0)],
                                                "rotations": [(0, 0, 0, 1)],
                                                "scales": [1.0]}, {}), {})

    def test_clip_candidates_and_header_render(self):
        rp = self.tool()
        self.assertEqual(rp.clip_candidates("game_primary_stand_idle")[:3],
                         ["game_primary_stand_idle", "primary_stand_idle", "weapon_stand_idle"])
        self.assertEqual(rp.clip_candidates("weapon_stand_idle")[0], "weapon_stand_idle")
        self.assertEqual(len(set(rp.clip_candidates("idle"))), len(rp.clip_candidates("idle")))
        document = {"format": 1, "presets": [
            {"slug": "b", "model": "models/npc/b/b.vmdl", "clip": "idle",
             "bones": {"head": [0, 0, 0, 1, 1, 2, 3]}},
            {"slug": "a", "model": "models/npc/a/a.vmdl", "clip": "idle",
             "bones": {"pelvis": [0, 0, 0.70711, 0.70711, 0, 0, 40]},
             "attach": {"weapon": "hand_R"}},
        ]}
        rp.check_document(document)
        text = rp.render_header(document)
        self.assertIn("kIdlePresetCount = 2;", text)
        self.assertIn("kIdleAttachCount = 1;", text)
        self.assertLess(text.index('"models/npc/a/a.vmdl", "a", 1u, 1u, 0u, 1u'),
                        text.index('"models/npc/b/b.vmdl", "b", 0u, 1u, 0u, 0u'))
        self.assertIn(f"{{0x{rp.bone_key('weapon'):08x}u, 0x{rp.bone_key('hand_R'):08x}u}}",
                      text)
        bad = {"format": 1, "presets": [dict(document["presets"][0],
                                             attach={"hand_R": "hand_R"})]}
        with self.assertRaises(ValueError):
            rp.check_document(bad)
        with self.assertRaises(ValueError):
            rp.check_document({"format": 2, "presets": []})


class ClothTests(unittest.TestCase):
    """Secondary motion settings: the record field, its one DLYRIG01 row
    (0x102), the drawer action 175 with merged slider drags, and Reset pose /
    Freeze keeping them."""

    def make_app(self):
        return RigDispatchTests.make_app(self)

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_defaults_are_omitted_and_values_normalize(self):
        self.assertEqual(rig_pose.cloth_of({}), rig_pose.CLOTH_DEFAULTS)
        self.assertEqual(rig_pose.with_cloth({"preset": "idle"}, rig_pose.CLOTH_DEFAULTS),
                         {"preset": "idle"})
        self.assertEqual(rig_pose.validate({"preset": "idle",
                                            "cloth": dict(rig_pose.CLOTH_DEFAULTS)}),
                         {"preset": "idle"})
        pose = rig_pose.with_cloth({"preset": "idle"}, {"wind": 1.234, "gravity": 9})
        self.assertEqual(pose["cloth"]["wind"], 1.23)
        self.assertEqual(pose["cloth"]["gravity"], 2.0)
        self.assertEqual(pose["cloth"]["stiffness"], 0.45)
        for bad in ({"wind": float("nan")}, {"enabled": 1}, {"colour": 1}, [1, 2],
                    {"stiffness": True}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate_cloth(bad)

    def test_cloth_costs_one_row_and_round_trips(self):
        cloth = {"enabled": True, "freeze": True, "tails": False, "stiffness": 0.8,
                 "damping": 0.1, "gravity": 1.75, "wind": 2.0}
        pose = rig_pose.with_cloth({"preset": "idle", "controls": {"head_yaw": 10.0}}, cloth)
        self.assertEqual(rig_pose.row_count(pose), 3)
        rows = rig_pose.wire_rows(pose)
        self.assertIn(rig_pose.CLOTH_KEY, [row[0] for row in rows])
        row = next(row for row in rows if row[0] == rig_pose.CLOTH_KEY)
        self.assertEqual(row[1:], (3.0, float(80 | 10 << 8), float(175 | 200 << 8)))
        self.assertEqual(rig_pose.decode_cloth_row(*row[1:]), cloth)
        project = picks.set_rig_pose(hero_project(), 0, pose)
        unpacked = object_wire.unpack_rig(object_wire.pack_rig(6, project.objects))
        self.assertEqual(unpacked["poses"][project.objects[0].uid]["cloth"], cloth)
        self.assertEqual(Project.from_dict(project.to_dict()).objects[0].rig_pose, pose)
        tailed = dict(cloth, tails=True)
        self.assertEqual(rig_pose.encode_cloth_row(tailed)[0], 7.0)
        self.assertEqual(rig_pose.decode_cloth_row(*rig_pose.encode_cloth_row(tailed)), tailed)
        for bad in ((8.0, 0.0, 0.0), (1.0, float(101), 0.0), (1.0, 0.0, float(201 << 8)),
                    (1.5, 0.0, 0.0), (1.0, float(1 << 16), 0.0), (-1.0, 0.0, 0.0)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.decode_cloth_row(*bad)
        # A second cloth row for the same character is malformed.
        data = bytearray(object_wire.pack_rig(6, project.objects))
        struct.pack_into("<2I3f", data, 24 + 3 * 20, project.objects[0].uid,
                         rig_pose.CLOTH_KEY, *row[1:])
        struct.pack_into("<I", data, 20, 4)
        with self.assertRaises(ValueError):
            object_wire.unpack_rig(bytes(data))

    def test_toggles_and_merged_slider_drag_with_undo(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        before = len(app.history_keys)
        # Simulate cloth off: its own step and a status line.
        self.dispatch(app, "scene_sandbox_rig_cloth", 0, [0, 0.45, 0.65, 0.55, 0.5, 0])
        self.assertFalse(app.project.objects[0].rig_pose["cloth"]["enabled"])
        self.assertIn("Cloth simulation off", app.status)
        self.assertEqual(len(app.history_keys), before + 1)
        # The same settings again record nothing.
        self.dispatch(app, "scene_sandbox_rig_cloth", 0, [0, 0.45, 0.65, 0.55, 0.5, 0])
        self.assertEqual(len(app.history_keys), before + 1)
        self.dispatch(app, "scene_sandbox_rig_cloth", 0, [1, 0.45, 0.65, 0.55, 0.5, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"preset": "idle"})
        toggled = len(app.history_keys)
        # A Wind drag streams merged updates: one undo step.
        for wind in (0.6, 0.9, 1.4, 1.8):
            self.dispatch(app, "scene_sandbox_rig_cloth", 0, [1, 0.45, 0.65, 0.55, wind, 1])
        self.assertEqual(len(set(app.history_keys[toggled:])), 1)
        self.assertIsNotNone(app.history_keys[-1])
        self.assertEqual(app.project.objects[0].rig_pose["cloth"]["wind"], 1.8)
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose, {"preset": "idle"})
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].rig_pose["cloth"]["wind"], 1.8)
        # Freeze drape, then Reset pose and Freeze to pose keep the settings.
        self.dispatch(app, "scene_sandbox_rig_cloth", 0, [3, 0.45, 0.65, 0.55, 1.8, 0])
        self.assertIn("Froze the drape", app.status)
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 35, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [0, 0, 0, 0, 0, 0, 0])
        cloth = app.project.objects[0].rig_pose["cloth"]
        self.assertEqual((cloth["freeze"], cloth["wind"]), (True, 1.8))
        self.assertNotIn("controls", app.project.objects[0].rig_pose)
        key = rig_pose.bone_key("head")
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 7, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_freeze", 0, [42, 0, 1, key, 1.0, 2.0, 3.0])
        self.assertEqual(app.project.objects[0].rig_pose["cloth"], cloth)
        self.dispatch(app, "scene_sandbox_rig_cloth", 0, [7, 0.45, 0.65, 0.55, 1.8, 0])
        self.assertTrue(app.project.objects[0].rig_pose["cloth"]["tails"])
        self.assertIn("Tail physics on", app.status)
        for bad in ([8, 0.5, 0.5, 0.5, 0.5, 0], [1.5, 0.5, 0.5, 0.5, 0.5, 0],
                    [1, 1.5, 0.5, 0.5, 0.5, 0], [1, 0.5, -0.1, 0.5, 0.5, 0],
                    [1, 0.5, 0.5, 2.5, 0.5, 0], [1, 0.5, 0.5, 0.5, 0.5, 2]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_cloth", 0, bad)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_cloth", 5, [1, 0.5, 0.5, 0.5, 0.5, 0])

    def test_native_cloth_action_and_row_are_declared(self):
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxRigCloth) == 175", header)
        self.assertIn("kEditorActionLast) == 276", header)
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("action == EditorAction::SceneSandboxRigCloth", source)
        pose_header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(
            encoding="utf-8")
        self.assertIn("kClothKey = 0x102", pose_header)
        self.assertEqual(rig_pose.CLOTH_KEY, 0x102)
        self.assertEqual(editor_wire.SANDBOX_CLOTH_ACTIONS, ("scene_sandbox_rig_cloth",))


def packed(values):
    """Action 176 pose[1] / pose[2]: four controls as bytes biased by 128."""
    words = []
    for half in (values[:4], values[4:]):
        bits = 0
        for at, value in enumerate(half):
            bits |= (value + rig_pose.DETAIL_BIAS) << (8 * at)
        words.append(float(bits))
    return words


class DetailTests(unittest.TestCase):
    """Hands, face and extras: the JSON blocks, their DLYRIG01 rows (0x103),
    the drawer action 176 with merged slider drags, Reset pose clearing them
    and Freeze to pose keeping them."""

    def make_app(self):
        return RigDispatchTests.make_app(self)

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_tables_match_native(self):
        source = (ROOT / "native" / "src" / "dolly_rig_pose.cpp").read_text(encoding="utf-8")
        native = re.findall(r'\{"([a-z_]+)", "[^"]+", (-?\d+), '
                            r'(-?\d+|int\((?:Hand|Face)Preset::Count\) - 1), (?:true|false)\}',
                            source)
        self.assertEqual(len(native), len(rig_pose.DETAILS))
        self.assertEqual(len(native), 40)
        for (name, _group, low, high), (n_name, n_low, n_high) in zip(rig_pose.DETAILS, native):
            with self.subTest(detail=name):
                self.assertEqual(name, n_name)
                if n_high.startswith("int(Hand"):
                    self.assertEqual((low, high), (int(n_low), len(rig_pose.HAND_PRESETS) - 1))
                elif n_high.startswith("int(Face"):
                    self.assertEqual((low, high), (int(n_low), len(rig_pose.FACE_PRESETS) - 1))
                else:
                    self.assertEqual((low, high), (int(n_low), int(n_high)))
        self.assertEqual([row[1] for row in rig_pose.DETAILS[24:32]], ["face_expr"] * 8)
        self.assertEqual([row[1] for row in rig_pose.DETAILS[32:]], ["face_lr"] * 8)
        self.assertEqual(rig_pose.DETAIL_GROUPS,
                         ("hands", "face", "extras", "face_expr", "face_lr"))
        self.assertEqual(len(rig_pose.HAND_PRESETS), 6)
        for name, (curl, spread, thumb) in rig_pose.HAND_PRESET_SHAPES.items():
            with self.subTest(preset=name):
                self.assertIn(f"return {{{curl}, {spread}, {thumb}}};", source)
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        ids = re.search(r'kFacePresetIds\[\] = \{([^}]*)\}', header).group(1)
        self.assertEqual(tuple(re.findall(r'"([a-z]+)"', ids)), rig_pose.FACE_PRESETS)
        labels = re.search(r'kFacePresetLabels\[\] = \{([^}]*)\}', header).group(1)
        self.assertEqual(tuple(re.findall(r'"([A-Za-z]*)"', labels)), rig_pose.FACE_PRESET_LABELS)
        self.assertIn("kDetailKey = 0x103", header)
        self.assertIn("kDetailBias = 128", header)
        self.assertIn("kIkKey = 0x104", header)
        self.assertIn("kMeshGroupKey = 0x105", header)

    def test_blocks_normalize_and_defaults_are_omitted(self):
        self.assertEqual(rig_pose.validate({"preset": "idle", "hands": {}, "face": {"smile": 0},
                                            "extras": None}), {"preset": "idle"})
        pose = rig_pose.validate({"face": {"smile": 40, "look_at": True, "jaw": 0},
                                  "hands": {"thumb_r": 90, "preset_r": "fist", "curl_r": 100}})
        self.assertEqual(pose, {"hands": {"preset_r": "fist", "curl_r": 100, "thumb_r": 90},
                                "face": {"look_at": True, "smile": 40}})
        self.assertEqual(list(pose["hands"]), ["preset_r", "curl_r", "thumb_r"])
        self.assertEqual(rig_pose.validate({"hands": {"preset_l": 2}}),
                         {"hands": {"preset_l": "fist"}})
        self.assertEqual(rig_pose.validate({"face": {"look_at": 1}}), {"face": {"look_at": True}})
        for bad in ({"hands": {"curl_r": 101}}, {"hands": {"curl_r": 2.5}},
                    {"hands": {"preset_r": "wave"}}, {"hands": {"smile": 10}},
                    {"face": {"eye_yaw": 41}}, {"face": {"look_at": 2}},
                    {"extras": {"wing_fold": -1}}, {"extras": {"tail_curl": float("nan")}},
                    {"extras": [1, 2]}, {"face": {"blink": True}}, {"body": {}}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate(bad)

    def test_each_group_costs_one_row_and_round_trips(self):
        pose = rig_pose.validate({
            "preset": "idle", "controls": {"head_yaw": 10.0},
            "hands": {"preset_l": "point", "curl_l": 100, "thumb_l": 85, "spread_r": -30},
            "face": {"look_at": True, "head_follow": 60, "eye_yaw": -40, "eye_pitch": 30,
                     "blink": 100, "smile": -100, "brows": 100, "jaw": 100},
            "extras": {"krill_yaw": -60, "krill_pitch": 45, "wing_fold": 100, "tail_sway": -100},
            "face_expr": {"preset": "surprised", "strength": 100, "squint": -100, "sneer": 100,
                          "pucker": 100, "brow_tilt": -100, "jaw_side": 100, "tongue": 100},
            "face_lr": {"blink_delta": -100, "cheek_r": 100, "lower_lip": 100}})
        self.assertEqual(rig_pose.row_count(pose), 7)
        rows = [row for row in rig_pose.wire_rows(pose) if row[0] == rig_pose.DETAIL_KEY]
        self.assertEqual(len(rows), 5)
        # FaceExpr is group 3: preset 4 and strength 100 in its first word.
        self.assertEqual(rows[3][1], float(3 | 132 << 8 | 228 << 16))
        hands = rows[0][1:]
        self.assertEqual(hands, (float(0 | 132 << 8 | 228 << 16), float(128 | 213 << 8 | 128 << 16),
                                 float(128 | 98 << 8 | 128 << 16)))
        for row in rows:
            for value in row[1:]:
                self.assertEqual(value, int(value))
                self.assertLess(value, 1 << 24)
        decoded = dict(rig_pose.decode_detail_row(*row[1:]) for row in rows)
        self.assertEqual(decoded, {group: pose[group] for group in rig_pose.DETAIL_GROUPS})
        project = picks.set_rig_pose(hero_project(), 0, pose)
        unpacked = object_wire.unpack_rig(object_wire.pack_rig(6, project.objects))
        for group in rig_pose.DETAIL_GROUPS:
            self.assertEqual(unpacked["poses"][project.objects[0].uid][group], pose[group])
        self.assertEqual(Project.from_dict(project.to_dict()).objects[0].rig_pose, pose)
        self.assertEqual(project.to_dict()["objects"][0]["rig_pose"]["hands"]["preset_l"], "point")
        # Rows native rejects: a bad group, a control out of range, all at rest,
        # a fraction, a negative or an oversized value.
        rest = float(128 << 8 | 128 << 16)
        rest_word = float(128 | 128 << 8 | 128 << 16)
        for bad in ((4.0 + rest, rest_word, rest_word), (3.0 + rest, rest_word, rest_word),
                    (float(3 | 137 << 8 | 128 << 16), rest_word, rest_word),
                    (rest, rest_word, rest_word),
                    (float(1 | 130 << 8 | 128 << 16), rest_word, rest_word),
                    (rest + 0.5, rest_word, rest_word), (-1.0, rest_word, rest_word),
                    (float(1 << 24), rest_word, rest_word),
                    (float(2 | 128 << 8 | 128 << 16), rest_word, float(127 | 128 << 8 | 128 << 16))):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.decode_detail_row(*bad)
        # A second row for the same group of one character is malformed.
        data = bytearray(object_wire.pack_rig(6, project.objects))
        count = struct.unpack_from("<I", data, 20)[0]
        struct.pack_into("<2I3f", data, 24 + count * 20, project.objects[0].uid,
                         rig_pose.DETAIL_KEY, *rows[1][1:])
        struct.pack_into("<I", data, 20, count + 1)
        with self.assertRaises(ValueError):
            object_wire.unpack_rig(bytes(data))

    def test_presets_toggles_merged_drags_reset_and_freeze_with_undo(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        base = app.project.objects[0].rig_pose
        before = len(app.history_keys)
        # Fist on the right hand: one unmerged step.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [0, *packed([0, 0, 0, 0, 2, 100, 0, 90]), 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["hands"],
                         {"preset_r": "fist", "curl_r": 100, "thumb_r": 90})
        self.assertEqual(len(app.history_keys), before + 1)
        self.assertIsNone(app.history_keys[-1])
        # The same group again records nothing.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [0, *packed([0, 0, 0, 0, 2, 100, 0, 90]), 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), before + 1)
        # Look at camera: its own step and a status line.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [1, *packed([1, 0, 0, 0, 0, 0, 0, 0]), 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["face"], {"look_at": True})
        self.assertIn("looks at the camera", app.status)
        toggled = len(app.history_keys)
        # A Smile drag streams merged updates: one undo step.
        for smile in (10, 25, 40, 55):
            self.dispatch(app, "scene_sandbox_rig_detail", 0,
                          [1, *packed([1, 0, 0, 0, 0, smile, 0, 0]), 1, 0, 0, 0])
        self.assertEqual(len(set(app.history_keys[toggled:])), 1)
        self.assertIsNotNone(app.history_keys[-1])
        self.assertEqual(app.project.objects[0].rig_pose["face"]["smile"], 55)
        # A drag in another group never merges into the face drag.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [2, *packed([0, 0, 0, 0, 30, 0, 0, 0]), 1, 0, 0, 0])
        self.assertNotEqual(app.history_keys[-1], app.history_keys[-2])
        state = app.shot_history.move()
        self.assertNotIn("extras", state.project.objects[0].rig_pose)
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose["face"], {"look_at": True})
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].rig_pose["face"]["smile"], 55)
        app.project = state.project
        # A section Reset clears just that group.
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [1, *packed([0] * 8), 0, 0, 0, 0])
        self.assertNotIn("face", app.project.objects[0].rig_pose)
        self.assertIn("hands", app.project.objects[0].rig_pose)
        self.assertIn("Reset the face", app.status)
        # Freeze to pose keeps hands; the sticky Reset pose clears everything.
        key = rig_pose.bone_key("head")
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 7, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_freeze", 0, [42, 0, 1, key, 1.0, 2.0, 3.0])
        self.assertEqual(app.project.objects[0].rig_pose["hands"]["preset_r"], "fist")
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, base)
        rest = packed([0] * 8)
        for bad in ([4, *rest, 0, 0, 0, 0], [0.5, *rest, 0, 0, 0, 0], [0, *rest, 2, 0, 0, 0],
                    [3, *packed([9, 100, 0, 0, 0, 0, 0, 0]), 0, 0, 0, 0],
                    [3, *packed([0, 0, 0, -1, 0, 0, 0, 0]), 0, 0, 0, 0],
                    [0, *rest, 0, 1, 0, 0], [0, 1.5, rest[1], 0, 0, 0, 0],
                    [0, *packed([6, 0, 0, 0, 0, 0, 0, 0]), 0, 0, 0, 0],
                    [1, *packed([0, 61, 0, 0, 0, 0, 0, 0]), 0, 0, 0, 0],
                    [0, float(1 << 32), rest[1], 0, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_detail", 0, bad)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_detail", 5, [0, *rest, 0, 0, 0, 0])

    def test_face_lr_block_wire_and_mirror(self):
        """face_lr (group 4) rides its own DLYRIG01 row after the older four
        (their group ids never move) and mirrors by flipping the L-R deltas
        and swapping the sided cheeks."""
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn("FaceExpr, FaceLR }", header)
        self.assertEqual(rig_pose.DETAIL_GROUPS.index("face_expr"), 3)
        self.assertEqual(rig_pose.DETAIL_GROUPS.index("face_lr"), 4)
        block = {"blink_delta": 50, "smile_delta": -40, "brows_delta": 100, "squint_delta": -100,
                 "cheek_l": 70, "cheek_r": 10, "upper_lip": -30, "lower_lip": 25}
        pose = rig_pose.validate({"face": {"blink": 50}, "face_lr": block})
        self.assertEqual(pose["face_lr"], block)
        row = rig_pose.encode_detail_row("face_lr", rig_pose.detail_values(pose, "face_lr"))
        self.assertEqual(int(row[0]) & 0xFF, 4)
        self.assertEqual(rig_pose.decode_detail_row(*row), ("face_lr", block))
        self.assertIn((rig_pose.DETAIL_KEY, *row), rig_pose.wire_rows(pose))
        for bad in ({"face_lr": {"cheek_l": -1}}, {"face_lr": {"blink_delta": 101}},
                    {"face_lr": {"blink": 10}}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate(bad)
        mirrored = rig_pose.mirror_pose(pose)["face_lr"]
        self.assertEqual(mirrored, {"blink_delta": -50, "smile_delta": 40, "brows_delta": -100,
                                    "squint_delta": 100, "cheek_l": 10, "cheek_r": 70,
                                    "upper_lip": -30, "lower_lip": 25})
        self.assertEqual(rig_pose.mirror_pose(rig_pose.mirror_pose(pose)), pose)
        self.assertNotIn("face_lr", rig_pose.validate({"face_lr": {"cheek_l": 0}}))

    def test_face_expression_block(self):
        # Presets by name (ids accepted), zeros omitted, an empty block dropped.
        self.assertEqual(rig_pose.validate({"face_expr": {"preset": "none", "strength": 0}}), {})
        self.assertEqual(rig_pose.validate({"face_expr": {"tongue": 30, "preset": 1,
                                                          "strength": 100, "sneer": 0}}),
                         {"face_expr": {"preset": "happy", "strength": 100, "tongue": 30}})
        self.assertEqual(rig_pose.FACE_PRESETS, ("none", "happy", "angry", "sad", "surprised",
                                                 "smirk", "focused", "shout", "wink"))
        for bad in ({"face_expr": {"preset": "grin"}}, {"face_expr": {"preset": 9}},
                    {"face_expr": {"strength": 101}}, {"face_expr": {"sneer": -1}},
                    {"face_expr": {"tongue": True}}, {"face_expr": {"squint": 1.5}},
                    {"face_expr": {"smile": 10}}, {"face": {"preset": "happy"}}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate(bad)
        # Older shots without the block load unchanged and cost no extra row.
        old = rig_pose.validate({"face": {"smile": 40}, "hands": {"curl_r": 50}})
        self.assertNotIn("face_expr", old)
        self.assertEqual(rig_pose.row_count(old), 2)
        self.assertEqual([r[1:] for r in rig_pose.wire_rows(old)
                          if r[0] == rig_pose.DETAIL_KEY][1],
                         (float(1 | 128 << 8 | 128 << 16), float(128 | 128 << 8 | 128 << 16),
                          float(168 | 128 << 8 | 128 << 16)))
        # The DLYRIG01 row round trips.
        block = {"preset": "wink", "strength": 80, "squint": -40, "sneer": 30, "pucker": -100,
                 "brow_tilt": 55, "jaw_side": -12, "tongue": 100}
        row = rig_pose.encode_detail_row("face_expr", rig_pose.detail_values(
            {"face_expr": block}, "face_expr"))
        self.assertEqual(rig_pose.decode_detail_row(*row), ("face_expr", block))
        self.assertEqual(int(row[0]) & 0xFF, 3)
        # Reset pose clears it; Freeze to pose keeps it.
        pose = rig_pose.validate({"preset": "idle", "face_expr": block})
        self.assertNotIn("face_expr", rig_pose.reset_pose(pose))
        self.assertEqual(rig_pose.frozen(pose, {})["face_expr"], block)
        self.assertEqual(rig_pose.with_details(pose, "face_expr", [0] * 8), {"preset": "idle"})

    def test_face_preset_actions_with_undo(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        before = len(app.history_keys)
        # A preset pill: Happy at full Strength, its own step and a status line.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [3, *packed([1, 100, 0, 0, 0, 0, 0, 0]), 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["face_expr"],
                         {"preset": "happy", "strength": 100})
        self.assertIn("Happy expression", app.status)
        self.assertEqual(len(app.history_keys), before + 1)
        # A Strength drag merges into one step.
        picked = len(app.history_keys)
        for strength in (90, 70, 55):
            self.dispatch(app, "scene_sandbox_rig_detail", 0,
                          [3, *packed([1, strength, 0, 0, 0, 0, 0, 0]), 1, 0, 0, 0])
        self.assertEqual(len(set(app.history_keys[picked:])), 1)
        self.assertEqual(app.project.objects[0].rig_pose["face_expr"]["strength"], 55)
        # Another pill swaps the expression.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [3, *packed([8, 100, 0, 0, 0, 0, 0, 0]), 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["face_expr"]["preset"], "wink")
        self.assertIn("Wink expression", app.status)
        # The lit pill again clears it.
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [3, *packed([0] * 8), 0, 0, 0, 0])
        self.assertNotIn("face_expr", app.project.objects[0].rig_pose)
        self.assertIn("Cleared the expression", app.status)
        # Undo walks back through wink and the merged Strength drag; redo returns.
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose["face_expr"]["preset"], "wink")
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose["face_expr"],
                         {"preset": "happy", "strength": 55})
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].rig_pose["face_expr"]["preset"], "wink")
        app.project = state.project
        # Sliders alone (no preset) reset with their own message.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [3, *packed([0, 0, 20, 0, 0, 0, 0, 0]), 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [3, *packed([0] * 8), 0, 0, 0, 0])
        self.assertIn("Reset the expression", app.status)
        # Paired Face + FaceExpr section Reset (merge == 2) is ONE undo step.
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [1, *packed([1, 20, 0, 0, 0, 50, 0, 0]), 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_detail", 0,
                      [3, *packed([1, 100, 0, 0, 0, 0, 0, 0]), 0, 0, 0, 0])
        reset_at = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [1, *packed([0] * 8), 2, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [3, *packed([0] * 8), 2, 0, 0, 0])
        self.assertNotIn("face", app.project.objects[0].rig_pose)
        self.assertNotIn("face_expr", app.project.objects[0].rig_pose)
        self.assertIn("Reset the face", app.status)
        self.assertEqual(len(set(app.history_keys[reset_at:])), 1)
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose["face"],
                         {"look_at": True, "head_follow": 20, "smile": 50})
        self.assertEqual(state.project.objects[0].rig_pose["face_expr"],
                         {"preset": "happy", "strength": 100})
        state = app.shot_history.move(redo=True)
        app.project = state.project

    def test_native_detail_action_is_declared_and_validated(self):
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxRigDetail) == 176", header)
        self.assertIn("kEditorActionLast) == 276", header)
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("action == EditorAction::SceneSandboxRigDetail", source)
        self.assertEqual(editor_wire.SANDBOX_DETAIL_ACTIONS, ("scene_sandbox_rig_detail",))
        drawer = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        for label in ("Hands##rig-section-hands", "Face##rig-section-face",
                      "Extras##rig-section-extras", "Look at camera##rig-face-look"):
            self.assertIn(label, drawer)


class LimbIkTests(unittest.TestCase):
    """Limb IK: the ``ik`` JSON block, its DLYRIG01 rows (0x104), the drawer
    action 177 (limb on / off, merged drags, Pin feet, pelvis, Off's baked
    bones in one undo step, Reset), Reset pose clearing it and Freeze to pose
    keeping it."""

    def make_app(self):
        return RigDispatchTests.make_app(self)

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_block_normalizes_and_defaults_are_omitted(self):
        self.assertEqual(rig_pose.validate({"ik": {}}), {})
        self.assertEqual(rig_pose.validate({"ik": {"pelvis_z": 0}}), {})
        pose = rig_pose.validate({"ik": {
            "pelvis_z": -16.04, "leg_r": {"target": [1, -6, 4.123456]},
            "arm_l": {"target": [3, 16, 38], "roll": 12.345}}})
        self.assertEqual(pose, {"ik": {"arm_l": {"target": [3.0, 16.0, 38.0], "roll": 12.3},
                                       "leg_r": {"target": [1.0, -6.0, 4.1235], "roll": 0.0},
                                       "pelvis_z": -16.0}})
        self.assertEqual(list(pose["ik"]), ["arm_l", "leg_r", "pelvis_z"])
        self.assertEqual(rig_pose.ik_roll(500), 120.0)
        self.assertEqual(rig_pose.ik_pelvis(-99), -40.0)
        for bad in ({"ik": {"leg_x": {"target": [0, 0, 0]}}}, {"ik": {"arm_l": {"roll": 4}}},
                    {"ik": {"arm_l": {"target": [0, 0]}}},
                    {"ik": {"arm_l": {"target": [0, 0, 4097]}}},
                    {"ik": {"arm_l": {"target": [0, float("nan"), 0]}}},
                    {"ik": {"arm_l": {"target": [0, 0, 0], "pole": 1}}},
                    {"ik": {"pelvis_z": True}}, {"ik": [1, 2]}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate(bad)

    def test_rows_round_trip_and_native_rejects_match(self):
        ik = {"arm_r": {"target": [12.3614, -25.4253, 52.3886], "roll": 34.1},
              "leg_l": {"target": [-10.8061, 8.61, 8.7787], "roll": -3.7},
              "leg_r": {"target": [-0.8558, -10.9472, 8.7774], "roll": 120.0},
              "pelvis_z": -16.0}
        pose = rig_pose.validate({"preset": "idle", "ik": ik})
        self.assertEqual(rig_pose.row_count(pose), 5)
        rows = rig_pose.encode_ik_rows(ik)
        self.assertEqual([row[0] & 0x7FFFF for row in rows],
                         [0x104 | 1 << 16, 0x104 | 2 << 16, 0x104 | 3 << 16, 0x104 | 4 << 16])
        self.assertEqual([row[0] >> 19 for row in rows], [1541, 1163, 2400, 0])
        for row in rows:
            self.assertTrue(rig_pose.is_ik_key(row[0]))
            self.assertLess(row[0], 1 << 31)
        self.assertFalse(rig_pose.is_ik_key(rig_pose.bone_key("pelvis")))
        self.assertFalse(rig_pose.is_ik_key(rig_pose.DETAIL_KEY))
        decoded = {}
        for row in rows:
            rig_pose.decode_ik_row(*row, into=decoded)
        self.assertEqual(decoded, pose["ik"])
        project = picks.set_rig_pose(hero_project(), 0, pose)
        unpacked = object_wire.unpack_rig(object_wire.pack_rig(8, project.objects))
        self.assertEqual(unpacked["poses"][project.objects[0].uid], pose)
        self.assertEqual(Project.from_dict(project.to_dict()).objects[0].rig_pose, pose)
        self.assertEqual(project.to_dict()["objects"][0]["rig_pose"]["ik"]["pelvis_z"], -16.0)
        # Rows native rejects: a repeated limb, an unknown part, a roll past
        # 120, an off-grid / zero / oversized pelvis or stray pelvis values,
        # a target past 4096 and non-finite values.
        arm = 0x104 | 1 << 16 | 1200 << 19
        for bad in ([(arm, 1.0, 2.0, 3.0), (arm, 1.0, 2.0, 3.0)],
                    [(0x104 | 5 << 16, 0.0, 0.0, 0.0)],
                    [(0x104 | 1 << 16 | 2401 << 19, 0.0, 0.0, 0.0)],
                    [(0x104 | 4 << 16, -16.05, 0.0, 0.0)], [(0x104 | 4 << 16, 0.0, 0.0, 0.0)],
                    [(0x104 | 4 << 16, 41.0, 0.0, 0.0)], [(0x104 | 4 << 16, 4.0, 1.0, 0.0)],
                    [(0x104 | 4 << 16 | 1 << 19, 4.0, 0.0, 0.0)],
                    [(arm, 4097.0, 0.0, 0.0)], [(arm, float("inf"), 0.0, 0.0)]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                into = {}
                for row in bad:
                    rig_pose.decode_ik_row(*row, into=into)
        # A second row for the same limb of one character is malformed on the wire.
        data = bytearray(object_wire.pack_rig(8, project.objects))
        count = struct.unpack_from("<I", data, 20)[0]
        struct.pack_into("<2I3f", data, 24 + count * 20, project.objects[0].uid, *rows[0])
        struct.pack_into("<I", data, 20, count + 1)
        with self.assertRaises(ValueError):
            object_wire.unpack_rig(bytes(data))

    def test_a_crowd_of_more_than_200_rows_round_trips(self):
        # Nine heroes, each with four pinned limbs, a crouch and 25 bones:
        # 9 x 31 = 279 rows, past the old 200-row block.
        project = Project(name="Crowd")
        for index in range(9):
            project = picks.place_stock_prop(project, HAZE, [float(index) * 40, 0.0, 0.0])
        for index in range(9):
            pose = {"preset": "idle"}
            for bone in range(25):
                pose = rig_pose.with_bone(pose, rig_pose.bone_key(f"b{index}_{bone}"),
                                          (bone - 12.5, 0.5 * index, 0.0))
            for part, limb in enumerate(rig_pose.IK_LIMBS):
                pose = rig_pose.with_ik_limb(pose, limb, (part * 1.5, -index * 2.25, 40.125),
                                             part * 10 - 15)
            pose = rig_pose.with_pelvis(pose, -16 + index * 0.1)
            project = picks.set_rig_pose(project, index, pose)
        total = sum(rig_pose.row_count(obj.rig_pose) for obj in project.objects)
        self.assertEqual(total, 9 * 31)
        self.assertGreater(total, 200)
        data = object_wire.pack_rig(12, project.objects)
        self.assertEqual(struct.unpack_from("<8s4I", data)[2:4], (2, total))
        unpacked = object_wire.unpack_rig(data)
        for obj in project.objects:
            self.assertEqual(unpacked["poses"][obj.uid], obj.rig_pose)

    def test_limbs_drags_pin_feet_bake_reset_and_freeze_with_undo(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        base = app.project.objects[0].rig_pose
        before = len(app.history_keys)
        # L Leg on where the pose holds it: one unmerged step and a status line.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, -10.8061, 8.61, 8.7787, -3.7, 1, 0])
        self.assertEqual(rig_pose.ik_of(app.project.objects[0].rig_pose),
                         {"leg_l": {"target": [-10.8061, 8.61, 8.7787], "roll": -3.7}})
        self.assertEqual(len(app.history_keys), before + 1)
        self.assertIsNone(app.history_keys[-1])
        self.assertIn("L Leg IK on", app.status)
        # The same event again records nothing.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, -10.8061, 8.61, 8.7787, -3.7, 1, 0])
        self.assertEqual(len(app.history_keys), before + 1)
        # Pin feet adds the right ankle under its own batch token: one step.
        # A pelvis drag then streams merged updates as one more step.
        toggled = len(app.history_keys)
        index = app.shot_history._index
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [3, -0.8558, -10.9472, 8.7774, 10.1, 1, 2])
        self.assertEqual(app.shot_history._index, index + 1)
        for z in (-2, -6.5, -11, -16):
            self.dispatch(app, "scene_sandbox_rig_ik", 0, [4, z, 0, 0, 0, 0, 1])
        self.assertEqual(len(set(app.history_keys[toggled + 1:])), 1)
        self.assertEqual(app.shot_history._index, index + 2)
        self.assertEqual(rig_pose.ik_of(app.project.objects[0].rig_pose)["pelvis_z"], -16.0)
        # A diamond drag release: its own unmerged step.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, -4, 8.61, 20.5, -3.7, 1, 0])
        self.assertEqual(rig_pose.ik_of(app.project.objects[0].rig_pose)["leg_l"]["target"],
                         [-4.0, 8.61, 20.5])
        state = app.shot_history.move()
        self.assertEqual(rig_pose.ik_of(state.project.objects[0].rig_pose)["leg_l"]["target"],
                         [-10.8061, 8.61, 8.7787])
        state = app.shot_history.move(redo=True)
        app.project = state.project
        # Off bakes the solved leg: three bone events and the limb off, merged
        # into one undo step that brings the IK back as a whole.
        steps = len(app.history_keys)
        keys = [rig_pose.bone_key(name) for name in ("leg_upper_L", "leg_lower_L", "ankle_L")]
        for key, angles in zip(keys, ((5, -2, 0.5), (-12, 0, 0), (7, 2, 0))):
            self.dispatch(app, "scene_sandbox_rig_ik", 0, [6, key, *angles, 0, 3])
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, 0, 0, 0, 0, 0, 3])
        pose = app.project.objects[0].rig_pose
        self.assertNotIn("leg_l", rig_pose.ik_of(pose))
        self.assertEqual(pose["bones"][f"{keys[1]:08x}"], [-12.0, 0.0, 0.0])
        self.assertEqual(len(set(app.history_keys[steps:])), 1)
        self.assertIn("L Leg IK off", app.status)
        state = app.shot_history.move()
        self.assertIn("leg_l", rig_pose.ik_of(state.project.objects[0].rig_pose))
        self.assertNotIn("bones", state.project.objects[0].rig_pose)
        state = app.shot_history.move(redo=True)
        app.project = state.project
        # Freeze to pose keeps the pinned right ankle and the crouch.
        key = rig_pose.bone_key("head")
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 7, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_freeze", 0, [42, 0, 1, key, 1.0, 2.0, 3.0])
        frozen = rig_pose.ik_of(app.project.objects[0].rig_pose)
        self.assertEqual(set(frozen), {"leg_r", "pelvis_z"})
        # The section Reset clears every limb and the pelvis in one step.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [5, 0, 0, 0, 0, 0, 0])
        self.assertNotIn("ik", app.project.objects[0].rig_pose)
        self.assertIn("Reset the limb IK", app.status)
        self.assertIsNone(app.history_keys[-1])
        # The header Reset pose clears IK too.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [1, 12, -25, 52, 34, 1, 0])
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, base)
        for bad in ([8, 0, 0, 0, 0, 0, 0], [0.5, 0, 0, 0, 0, 1, 0], [0, 0, 0, 0, 0, 1, 2.5],
                    [0, 0, 0, 0, 0, 1, -1], [0, 0, 0, 0, 0, 1, 0x80000000],
                    [0, 4097, 0, 0, 0, 1, 0], [0, 0, 0, 0, 121, 1, 0], [0, 0, 0, 0, 0, 2, 0],
                    [4, 41, 0, 0, 0, 0, 0], [4, 4, 1, 0, 0, 0, 0], [5, 1, 0, 0, 0, 0, 0],
                    [6, key, 0, 0, 0, 1, 0], [7, 2, 0, 0, 0, 0, 0], [7, 1, 1, 0, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_ik", 0, bad)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_ik", 5, [0, 0, 0, 0, 0, 1, 0])

    def test_pin_feet_and_off_batches_are_one_undo_step_each(self):
        # Every event of one Pin feet or Off click carries the same batch token
        # (pose[6] >= 2): exactly one undo step that neither merges into the
        # step before it nor absorbs the drag after it.
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        history = app.shot_history
        left = [-10.8061, 8.61, 8.7787, -3.7]
        right = [-0.8558, -10.9472, 8.7774, 10.1]
        bones = [rig_pose.bone_key(name) for name in ("leg_upper_L", "leg_lower_L", "ankle_L")]
        rbones = [rig_pose.bone_key(name) for name in ("leg_upper_R", "leg_lower_R", "ankle_R")]
        # A pelvis drag first, so a merge into it would show.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [4, -2, 0, 0, 0, 0, 1])
        start = history._index
        # Pin feet ON: both legs under token 2, then a pelvis drag.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, *left, 1, 2])
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [3, *right, 1, 2])
        self.assertEqual(history._index, start + 1)
        self.assertEqual(set(rig_pose.ik_of(app.project.objects[0].rig_pose)),
                         {"leg_l", "leg_r", "pelvis_z"})
        for z in (-4, -8):
            self.dispatch(app, "scene_sandbox_rig_ik", 0, [4, z, 0, 0, 0, 0, 1])
        self.assertEqual(history._index, start + 2)
        # Pin feet OFF: both legs bake and go off under token 3.
        for keys, limb in ((bones, 2), (rbones, 3)):
            for key, angles in zip(keys, ((5, -2, 0.5), (-12, 0, 0), (7, 2, 0))):
                self.dispatch(app, "scene_sandbox_rig_ik", 0, [6, key, *angles, 0, 3])
            self.dispatch(app, "scene_sandbox_rig_ik", 0, [limb, 0, 0, 0, 0, 0, 3])
        self.assertEqual(history._index, start + 3)
        ik = rig_pose.ik_of(app.project.objects[0].rig_pose)
        self.assertNotIn("leg_l", ik)
        self.assertNotIn("leg_r", ik)
        # A drag after it is its own step.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [4, -10, 0, 0, 0, 0, 1])
        self.assertEqual(history._index, start + 4)
        # A single limb on (standalone), then Off with bakes under token 4.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, *left, 1, 0])
        self.assertEqual(history._index, start + 5)
        for key, angles in zip(bones, ((9, -1, 0.5), (-20, 0, 0), (3, 1, 0))):
            self.dispatch(app, "scene_sandbox_rig_ik", 0, [6, key, *angles, 0, 4])
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, 0, 0, 0, 0, 0, 4])
        self.assertEqual(history._index, start + 6)
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [4, -12, 0, 0, 0, 0, 1])
        self.assertEqual(history._index, start + 7)
        # Undo walks back one whole click at a time.
        state = history.move()  # the drag
        state = history.move()  # Off: the leg comes back, its bakes go
        self.assertIn("leg_l", rig_pose.ik_of(state.project.objects[0].rig_pose))
        self.assertEqual(state.project.objects[0].rig_pose["bones"][f"{bones[1]:08x}"],
                         [-12.0, 0.0, 0.0])
        history.move()  # the single limb on
        history.move()  # the drag after Pin feet OFF
        state = history.move()  # Pin feet OFF: both legs come back at once
        self.assertTrue({"leg_l", "leg_r"} <= set(
            rig_pose.ik_of(state.project.objects[0].rig_pose)))
        self.assertNotIn("bones", state.project.objects[0].rig_pose)
        history.move()  # the drag after Pin feet ON
        state = history.move()  # Pin feet ON: both legs go at once
        ik = rig_pose.ik_of(state.project.objects[0].rig_pose)
        self.assertNotIn("leg_l", ik)
        self.assertNotIn("leg_r", ik)
        self.assertEqual(ik.get("pelvis_z"), -2.0)
        self.assertEqual(history._index, start)

    def test_leg_stretch_flag(self):
        # Omitted while false (Lock to limit); "stretch": true otherwise.
        self.assertEqual(rig_pose.validate({"ik": {"stretch": False}}), {})
        pose = rig_pose.validate({"ik": {"stretch": True, "pelvis_z": -8,
                                         "leg_l": {"target": [1, 2, 3]}}})
        self.assertEqual(list(pose["ik"]), ["leg_l", "pelvis_z", "stretch"])
        with self.assertRaises(ValueError):
            rig_pose.validate({"ik": {"stretch": 1}})
        # The meta row carries the flag in value[2], alone or with a pelvis.
        self.assertEqual(rig_pose.encode_ik_rows({"stretch": True}),
                         [(0x104 | 4 << 16, 0.0, 0.0, float(rig_pose.IK_FLAG_STRETCH))])
        rows = rig_pose.encode_ik_rows(pose["ik"])
        self.assertEqual(rows[-1], (0x104 | 4 << 16, -8.0, 0.0, 1.0))
        decoded = {}
        for row in rows:
            rig_pose.decode_ik_row(*row, into=decoded)
        self.assertEqual(decoded, pose["ik"])
        self.assertEqual(rig_pose.decode_ik_row(0x104 | 4 << 16, 0.0, 0.0, 1.0, {}),
                         {"stretch": True})
        for bad in ((0x104 | 4 << 16, 0.0, 0.0, 2.0), (0x104 | 4 << 16, 0.0, 0.0, 0.5)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.decode_ik_row(*bad, into={})
        with self.assertRaises(ValueError):
            rig_pose.decode_ik_row(0x104 | 4 << 16, 4.0, 0.0, 0.0, into={"stretch": True})
        # Saved shots and the DLYRIG01 wire round-trip it.
        stretched = rig_pose.validate({"preset": "idle", "ik": {"stretch": True}})
        project = picks.set_rig_pose(hero_project(), 0, stretched)
        unpacked = object_wire.unpack_rig(object_wire.pack_rig(8, project.objects))
        self.assertEqual(unpacked["poses"][project.objects[0].uid], stretched)
        self.assertEqual(Project.from_dict(project.to_dict()).objects[0].rig_pose, stretched)
        # A shot without the flag saves exactly as before.
        plain = rig_pose.validate({"preset": "idle", "ik": {"pelvis_z": -8}})
        self.assertNotIn("stretch", plain["ik"])
        self.assertEqual(rig_pose.encode_ik_rows(plain["ik"]),
                         [(0x104 | 4 << 16, -8.0, 0.0, 0.0)])

    def test_leg_stretch_toggle_is_one_undo_step(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [2, -10.8061, 8.61, 8.7787, -3.7, 1, 0])
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [7, 1, 0, 0, 0, 0, 0])
        self.assertTrue(rig_pose.ik_of(app.project.objects[0].rig_pose)["stretch"])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertIn("stretch", app.status)
        # The same setting again records nothing; Limit removes the flag.
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [7, 1, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [7, 0, 0, 0, 0, 0, 0])
        self.assertNotIn("stretch", rig_pose.ik_of(app.project.objects[0].rig_pose))
        self.assertEqual(len(app.history_keys), steps + 2)
        state = app.shot_history.move()
        self.assertTrue(rig_pose.ik_of(state.project.objects[0].rig_pose)["stretch"])
        source = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        self.assertIn("Limit clamps legs at natural length", source)
        self.assertIn("Stretch extends up to 1.35x", source)

    def test_native_ik_action_section_and_rows_are_declared(self):
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxRigIk) == 177", header)
        self.assertIn("kEditorActionLast) == 276", header)
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("action == EditorAction::SceneSandboxRigIk", source)
        self.assertEqual(editor_wire.SANDBOX_IK_ACTIONS, ("scene_sandbox_rig_ik",))
        # The appearance actions (178, 179), the Anim timeline (180..183), light
        # softness (184), the filmmaker pack (185..187) and the cinematography
        # pack (188..191), Stage FX (192, 193), prop attachment (194), the
        # camera cut switcher (195, 196) and the Stage settings (197, 198) follow.
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-100], "scene_sandbox_rig_ik")
        pose_header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(
            encoding="utf-8")
        self.assertIn('{"L Arm", "R Arm", "L Leg", "R Leg"}', pose_header)
        self.assertIn("kIkRollMax = 120.0f", pose_header)
        self.assertIn("kPelvisMax = 40.0f", pose_header)
        self.assertIn("kIkTargetLimit = 4096.0f", pose_header)
        self.assertEqual(rig_pose.IK_LIMB_LABELS, ("L Arm", "R Arm", "L Leg", "R Leg"))
        drawer = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        for label in ("Limb IK##rig-section-ik", "Pin feet##rig-ik-pin",
                      "Pelvis height###rig-ik-pelvis", "Snap to pose##rig-ik-snap",
                      "Off##rig-ik-off", "Reset##rig-ik-reset", "Knee roll", "Elbow roll"):
            self.assertIn(label, drawer)
        self.assertIn('"Enable a limb to drag its diamond handle in 3D. Pin feet locks both ankles "\n'
                      '                  "while lowering Pelvis height (switch Legs to Stretch to lift past natural "\n'
                      '                  "reach)."',
                      drawer)
        # A playing clip that owns the legs disables Pin feet with a calm note.
        self.assertIn('"Playing clip owns the legs. Pause or stop it to pin feet."', drawer)
        self.assertIn('"Bind pose preview is active. Switch to Posed to see IK."', drawer)


class LookTargetTests(unittest.TestCase):
    """Look at's target: the JSON field, its DLYRIG01 rows (0x107 / 0x108),
    the drawer action 176 group 4, pruning on delete and native parity."""

    def make_app(self):
        return RigDispatchTests.make_app(self)

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_validate_and_rows(self):
        self.assertEqual(rig_pose.LOOK_TARGET_KEY, 0x107)
        self.assertEqual(rig_pose.LOOK_POINT_KEY, 0x108)
        self.assertEqual(rig_pose.validate_look_target(None), {})
        self.assertEqual(rig_pose.validate_look_target({"mode": "camera"}), {})
        self.assertEqual(rig_pose.validate_look_target({"mode": "object", "uid": 7}),
                         {"mode": "object", "uid": 7})
        self.assertEqual(rig_pose.validate_look_target({"mode": "point", "pos": [1, 2, 3]}),
                         {"mode": "point", "pos": [1.0, 2.0, 3.0]})
        for bad in ({"mode": "object", "uid": 0}, {"mode": "object", "uid": True},
                    {"mode": "object"}, {"mode": "point", "pos": [1, 2]},
                    {"mode": "point", "pos": [2e6, 0, 0]}, {"mode": "camera", "uid": 1},
                    {"mode": "sun"}, "camera", {"mode": "point", "pos": [float("nan"), 0, 0]}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate_look_target(bad)
        self.assertEqual(rig_pose.encode_look_rows({}), [])
        self.assertEqual(rig_pose.encode_look_rows({"mode": "object", "uid": 0x12345}),
                         [(0x107, 1.0, float(0x2345), 1.0)])
        rows = rig_pose.encode_look_rows({"mode": "point", "pos": [5.5, -6, 7]})
        self.assertEqual(rows, [(0x107, 2.0, 0.0, 0.0), (0x108, 5.5, -6.0, 7.0)])
        self.assertEqual(rig_pose.decode_look_target_row(1, 0x2345, 1),
                         {"mode": "object", "uid": 0x12345})
        self.assertEqual(rig_pose.decode_look_target_row(2, 0, 0), {"mode": "point"})
        self.assertEqual(rig_pose.decode_look_point_row(5.5, -6, 7), [5.5, -6.0, 7.0])
        for bad in ((3, 0, 0), (1, 0, 0), (2, 1, 0), (1.5, 0, 0), (1, 0x10000, 0)):
            with self.subTest(row=bad), self.assertRaises(ValueError):
                rig_pose.decode_look_target_row(*bad)
        with self.assertRaises(ValueError):
            rig_pose.decode_look_point_row(2e6, 0, 0)

    def test_json_wire_round_trip_and_camera_default(self):
        project = hero_project()
        crate_uid = project.objects[1].uid
        pose = rig_pose.with_look_target(project.objects[0].rig_pose or {},
                                         {"mode": "object", "uid": crate_uid})
        project = picks.set_rig_pose(project, 0, pose)
        data = project.to_dict()
        self.assertEqual(data["objects"][0]["rig_pose"]["look_target"],
                         {"mode": "object", "uid": crate_uid})
        loaded = Project.from_dict(data)
        self.assertEqual(rig_pose.look_target_of(loaded.objects[0].rig_pose),
                         {"mode": "object", "uid": crate_uid})
        decoded = object_wire.unpack_rig(object_wire.pack_rig(4, project.objects))
        self.assertEqual(decoded["poses"][project.objects[0].uid]["look_target"],
                         {"mode": "object", "uid": crate_uid})
        point = rig_pose.with_look_target(pose, {"mode": "point", "pos": [10.5, -20, 30]})
        project = picks.set_rig_pose(project, 0, point)
        decoded = object_wire.unpack_rig(object_wire.pack_rig(6, project.objects))
        self.assertEqual(decoded["poses"][project.objects[0].uid]["look_target"],
                         {"mode": "point", "pos": [10.5, -20.0, 30.0]})
        # The camera (the default) is omitted from JSON and the wire.
        camera = rig_pose.with_look_target(point, None)
        self.assertNotIn("look_target", camera)
        self.assertEqual(rig_pose.look_target_of(camera), {})
        # A target object must exist and never be the character itself.
        with self.assertRaises(ValueError):
            picks.set_rig_pose(project, 0, rig_pose.with_look_target(
                camera, {"mode": "object", "uid": project.objects[0].uid}))
        with self.assertRaises(ValueError):
            picks.set_rig_pose(project, 0, rig_pose.with_look_target(
                camera, {"mode": "object", "uid": 9999}))

    def test_deleting_the_target_falls_back_to_the_camera(self):
        project = hero_project()
        pose = rig_pose.with_look_target(project.objects[0].rig_pose or {},
                                         {"mode": "object", "uid": project.objects[1].uid})
        project = picks.set_rig_pose(project, 0, pose)
        project = picks.remove(project, 1)
        self.assertEqual(rig_pose.look_target_of(project.objects[0].rig_pose or {}), {})

    def test_drawer_action_sets_merges_and_undoes(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_place_prop", 0, [50, 20, 30, 0, 0, 0, 1])
        crate = app.project.objects[1].uid
        before = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [4, 1, crate, 0, 0, 0, 0])
        self.assertEqual(rig_pose.look_target_of(app.project.objects[0].rig_pose),
                         {"mode": "object", "uid": crate})
        self.assertEqual(len(app.history_keys), before + 1)
        self.assertIn("looks at", app.status)
        # Point drags merge into one step.
        for x in (1.0, 2.0, 3.0):
            self.dispatch(app, "scene_sandbox_rig_detail", 0, [4, 2, x, 5, 6, 1, 0])
        self.assertEqual(rig_pose.look_target_of(app.project.objects[0].rig_pose),
                         {"mode": "point", "pos": [3.0, 5.0, 6.0]})
        self.assertEqual(len(set(app.history_keys[before + 1:])), 1)
        # Back to the camera; the same target again records nothing.
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [4, 0, 0, 0, 0, 0, 0])
        self.assertEqual(rig_pose.look_target_of(app.project.objects[0].rig_pose), {})
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [4, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps)
        for bad in ([4, 0, 1, 0, 0, 0, 0], [4, 1, app.project.objects[0].uid, 0, 0, 0, 0],
                    [4, 1, 999, 0, 0, 0, 0], [4, 3, 0, 0, 0, 0, 0], [4, 2, 0, 0, 0, 2, 0],
                    [4, 2, 0, 0, 0, 0, 1]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_detail", 0, bad)
            self.assertEqual(rig_pose.look_target_of(app.project.objects[0].rig_pose), {})

    def test_native_mirrors_the_keys_and_the_request(self):
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn("kLookTargetKey = 0x107;", header)
        self.assertIn("kLookPointKey = 0x108;", header)
        self.assertIn("kDetailLookTarget = 4", header)
        drawers = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        for text in ('"##rig-look-target"', '"World point"', '"Viewport camera"',
                     '"From camera##rig-look-from"', "rig::kDetailLookTarget"):
            self.assertIn(text, drawers)

    def test_face_lr_wire_op_7_and_pair_reset(self):
        """B09: FaceLR uses wire op 7 (never colliding with LookTarget == 4) and clears on Face Reset."""
        from dolly import editor_dispatch

        self.assertEqual(editor_dispatch.SCENE_RIG_DETAIL_FACE_LR, 7)
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])

        def _pack(vals):
            words = [0, 0]
            for i, v in enumerate(vals):
                words[i // 4] |= ((v + rig_pose.DETAIL_BIAS) & 0xFF) << (8 * (i % 4))
            return words

        # Set FaceLR blink_delta = +40 via wire op 7
        lo, hi = _pack([40, 0, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [7, lo, hi, 0, 0, 0, 0])
        self.assertEqual(rig_pose.details_of(app.project.objects[0].rig_pose, "face_lr"),
                         {"blink_delta": 40})
        # Pair-reset (merge == 2) on wire op 7 clears FaceLR cleanly
        z_lo, z_hi = _pack([0] * 8)
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [7, z_lo, z_hi, 2, 0, 0, 0])
        self.assertEqual(rig_pose.details_of(app.project.objects[0].rig_pose, "face_lr"), {})


if __name__ == "__main__":
    unittest.main()


class PosedBindAndRootTests(unittest.TestCase):
    """Posed | Bind (a non-destructive mode), the animator-only Root and Pin
    feet giving way to a playing clip."""

    def make_app(self):
        return RigDispatchTests.make_app(self)

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_mode_labels_and_defaults(self):
        self.assertEqual(rig_pose.PRESET_LABELS, {"bind": "Bind", "idle": "Posed"})
        self.assertEqual(rig_pose.POSED, "idle")
        self.assertEqual(rig_pose.mode_label({"preset": "idle"}), "Posed")
        self.assertEqual(rig_pose.mode_label({}), "Bind")
        # Every new character starts Posed; a prop has no pose at all.
        self.assertEqual(rig_pose.default_pose(HAZE), {"preset": "idle"})
        self.assertEqual(rig_pose.default_pose("models/props_street/citi_crate_01.vmdl"), {})
        # The saved names never move: "idle" / 1 is Posed, "bind" / 0 is Bind.
        rows = rig_pose.wire_rows({"preset": "idle"})
        self.assertIn((rig_pose.PRESET_KEY, 1.0, 0.0, 0.0), rows)
        self.assertEqual(rig_pose.wire_rows({}), [])

    def test_root_record_wire_rows_and_limits(self):
        pose = rig_pose.with_root({"preset": "idle"}, [12.5, -3, 0], [0, 90, -15])
        self.assertEqual(pose, {"preset": "idle", "root_pos": [12.5, -3.0, 0.0],
                                "root_rot": [0.0, 90.0, -15.0]})
        self.assertEqual(rig_pose.root_of(pose), ([12.5, -3.0, 0.0], [0.0, 90.0, -15.0]))
        rows = rig_pose.wire_rows(pose)
        self.assertIn((rig_pose.ROOT_POS_KEY, 12.5, -3.0, 0.0), rows)
        self.assertIn((rig_pose.ROOT_ROT_KEY, 0.0, 90.0, -15.0), rows)
        self.assertEqual(rig_pose.row_count(pose), len(rows))
        self.assertEqual((rig_pose.ROOT_POS_KEY, rig_pose.ROOT_ROT_KEY), (0x109, 0x10A))
        # Only the moved part writes a row; an unmoved Root writes none.
        turned = rig_pose.with_root({}, None, [0, 30, 0])
        self.assertNotIn("root_pos", turned)
        self.assertEqual([row[0] for row in rig_pose.wire_rows(turned)],
                         [rig_pose.ROOT_ROT_KEY])
        self.assertEqual(rig_pose.without_root(pose), {"preset": "idle"})
        self.assertEqual(rig_pose.validate({"root_pos": [0, 0, 0]}), {})
        # with_root clamps; validate rejects what a hand-edited file overflows.
        clamped = rig_pose.with_root({}, [5000, 0, 0], [0, -400, 0])
        self.assertEqual(rig_pose.root_of(clamped),
                         ([rig_pose.ROOT_POS_LIMIT, 0.0, 0.0], [0.0, -rig_pose.ROOT_ROT_LIMIT, 0.0]))
        for bad in ({"root_pos": [3000, 0, 0]}, {"root_rot": [0, 181, 0]},
                    {"root_pos": [1, 2]}, {"root_rot": [0, NAN_VALUE, 0]},
                    {"root_pos": "up"}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rig_pose.validate(bad)
        with self.assertRaises(ValueError):
            rig_pose.with_root({}, [1, 2])

    def test_bind_keeps_the_pose_reset_clears_root_and_freeze_keeps_it(self):
        pose = rig_pose.with_control({"preset": "idle"}, "head_yaw", 20)
        pose = rig_pose.with_root(pose, [10, 0, 0], [0, 45, 0])
        bind = rig_pose.with_preset(pose, "bind")
        self.assertEqual(bind["controls"], {"head_yaw": 20.0})
        self.assertEqual(rig_pose.root_of(bind), ([10.0, 0.0, 0.0], [0.0, 45.0, 0.0]))
        self.assertEqual(rig_pose.with_preset(bind, "idle"), pose)
        # Reset pose clears the Root and keeps the mode.
        self.assertEqual(rig_pose.reset_pose(pose), {"preset": "idle"})
        self.assertEqual(rig_pose.reset_pose(bind), {})
        # Freeze to pose bakes bones and keeps the animator's Root.
        key = f"{rig_pose.bone_key('head'):08x}"
        frozen = rig_pose.frozen(pose, {key: [1, 2, 3]})
        self.assertEqual(rig_pose.root_of(frozen), ([10.0, 0.0, 0.0], [0.0, 45.0, 0.0]))

    def test_without_leg_pins_keeps_arms_and_their_pelvis_lock(self):
        legs = {"preset": "idle", "ik": {"leg_l": {"target": [1, 2, 3]},
                                          "leg_r": {"target": [4, 5, 6]}, "pelvis_z": -8}}
        self.assertEqual(rig_pose.without_leg_pins(legs), {"preset": "idle"})
        armed = {"ik": {"leg_l": {"target": [1, 2, 3]}, "arm_r": {"target": [7, 8, 9]},
                        "pelvis_z": -8}}
        self.assertEqual(rig_pose.ik_of(rig_pose.without_leg_pins(armed)),
                         rig_pose.ik_of({"ik": {"arm_r": {"target": [7, 8, 9]},
                                                "pelvis_z": -8}}))
        plain = {"preset": "idle", "controls": {"head_yaw": 5.0}}
        self.assertEqual(rig_pose.without_leg_pins(plain), plain)

    def test_root_dispatch_merges_a_drag_and_reset_is_one_step(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        before = len(app.history_keys)
        for yaw in (5, 15, 30):
            self.dispatch(app, "scene_sandbox_rig_detail", 0, [6, 4, 0, 0, 0, yaw, 0])
        self.assertEqual(app.project.objects[0].rig_pose,
                         {"preset": "idle", "root_pos": [4.0, 0.0, 0.0],
                          "root_rot": [0.0, 30.0, 0.0]})
        self.assertEqual(len(set(app.history_keys[before:])), 1)
        self.assertIsNotNone(app.history_keys[-1])
        # The same values again record nothing.
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [6, 4, 0, 0, 0, 30, 0])
        self.assertEqual(len(app.history_keys), steps)
        # Reset Root: its own unmerged step with a status line.
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [5, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {"preset": "idle"})
        self.assertIsNone(app.history_keys[-1])
        self.assertIn("Reset the Root", app.status)
        state = app.shot_history.move()
        self.assertEqual(rig_pose.root_of(state.project.objects[0].rig_pose),
                         ([4.0, 0.0, 0.0], [0.0, 30.0, 0.0]))
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose, {"preset": "idle"})
        app.project = app.shot_history.move(redo=True).project
        # Out of range, or a prop: refused.
        for bad in ([5, 3000, 0, 0, 0, 0, 0], [5, 0, 0, 0, 0, 200, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_detail", 0, bad)
        self.dispatch(app, "scene_sandbox_place_prop", 0, [0, 0, 0, 0, 0, 0, 1])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_detail", 1, [5, 1, 0, 0, 0, 0, 0])

    def test_bind_toggle_is_non_destructive_with_status(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 35, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [5, 0, 0, 0, 0, 90, 0])
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [0, 0, 0, 0, 0, 0, 0])
        pose = app.project.objects[0].rig_pose
        # Bind is stored explicitly so it survives save and reload.
        self.assertEqual(pose["preset"], "bind")
        self.assertEqual(rig_pose.mode_label(pose), "Bind")
        self.assertEqual(pose["controls"], {"head_yaw": 35.0})
        self.assertEqual(pose["root_rot"], [0.0, 90.0, 0.0])
        self.assertIn("previews its bind pose; the pose is kept.", app.status)
        reloaded = Project.from_dict(app.project.to_dict()).objects[0].rig_pose
        self.assertEqual(reloaded, pose)
        self.assertEqual(rig_pose.wire_rows(reloaded)[0][0], rig_pose.ROOT_ROT_KEY)
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["preset"], "idle")
        self.assertEqual(app.project.objects[0].rig_pose["controls"], {"head_yaw": 35.0})
        self.assertIn("shows its pose.", app.status)

    def test_legacy_posed_shots_load_posed_and_explicit_bind_round_trips(self):
        key = f"{rig_pose.bone_key('head'):08x}"
        clip = rig_pose.validate_clip({"clip_id": 77, "time": 0.5, "speed": 1.0})
        # (a) A pre-Posed | Bind shot: authored layers, no "preset" key.
        for legacy in ({"controls": {"head_yaw": 20.0}, "clip": clip},
                       {"bones": {key: [0.0, 25.0, 0.0]}},
                       {"ik": {"leg_l": {"target": [1.0, 2.0, 3.0]}}},
                       {"hands": {"preset_r": "fist"}},
                       {"cloth": {"enabled": False}},
                       {"root_pos": [4.0, 0.0, 0.0]}):
            with self.subTest(legacy=legacy):
                upgraded = rig_pose.upgrade_legacy(legacy)
                self.assertEqual(upgraded["preset"], "idle")
                self.assertEqual(rig_pose.mode_label(upgraded), "Posed")
                self.assertEqual({k: v for k, v in upgraded.items() if k != "preset"},
                                 rig_pose.validate(legacy))
                data = hero_project().to_dict()
                data["objects"][0]["rig_pose"] = legacy
                self.assertEqual(Project.from_dict(data).objects[0].rig_pose, upgraded)
        # Nothing authored, or an explicit preset: kept as stated.
        self.assertEqual(rig_pose.upgrade_legacy({}), {})
        self.assertEqual(rig_pose.upgrade_legacy({"mesh_group_mask": 1}),
                         {"mesh_group_mask": 1})
        explicit = {"preset": "bind", "controls": {"head_yaw": 20.0}}
        self.assertEqual(rig_pose.upgrade_legacy(explicit), explicit)
        self.assertEqual(rig_pose.upgrade_legacy(rig_pose.upgrade_legacy(explicit)), explicit)
        # (b) A newly placed hero starts Posed.
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.assertEqual(rig_pose.mode_label(app.project.objects[0].rig_pose), "Posed")
        # (c) Bind on a posed hero keeps every edit, saves and reloads as
        # Bind, and Posed brings everything back.
        self.dispatch(app, "scene_sandbox_rig_control", 0, [1, 35, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [5, 4, 0, 0, 0, 30, 0])
        posed = app.project.objects[0].rig_pose
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [0, 0, 0, 0, 0, 0, 0])
        bind = app.project.objects[0].rig_pose
        self.assertEqual(rig_pose.mode_label(bind), "Bind")
        self.assertEqual({k: v for k, v in bind.items() if k != "preset"},
                         {k: v for k, v in posed.items() if k != "preset"})
        reloaded = Project.from_dict(app.project.to_dict())
        self.assertEqual(reloaded.objects[0].rig_pose, bind)
        self.assertEqual(rig_pose.with_preset(reloaded.objects[0].rig_pose, "idle"), posed)
        app.project = reloaded
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, posed)
        # Reset keeps the stated mode, and a legacy implicit Bind stays implicit.
        self.assertEqual(rig_pose.reset_pose(bind), {})
        self.assertEqual(rig_pose.reset_pose({"controls": {"knee_l": 20.0}}), {})
        self.assertEqual(rig_pose.reset_pose({"preset": "bind", "cloth": {"wind": 1.5}}),
                         rig_pose.validate({"preset": "bind", "cloth": {"wind": 1.5}}))

    def test_mirror_flips_the_root_sideways(self):
        pose = rig_pose.with_root({"preset": "idle"}, [12.0, 5.0, -3.0], [10.0, 30.0, -15.0])
        mirrored = rig_pose.mirror_pose(pose)
        # +Y is the character's left (as for IK targets): the sideways
        # offset, yaw and roll flip; forward, height and pitch stay.
        self.assertEqual(rig_pose.root_of(mirrored), ([12.0, -5.0, -3.0], [10.0, -30.0, 15.0]))
        self.assertEqual(rig_pose.mirror_pose(mirrored), pose)
        root_only = rig_pose.with_root({}, [0.0, 7.0, 0.0], None)
        self.assertEqual(rig_pose.root_of(rig_pose.mirror_pose(root_only))[0], [0.0, -7.0, 0.0])

    def test_public_exports_cover_posed_bind_and_root(self):
        for name in ("PRESET_LABELS", "POSED", "ROOT_POS_KEY", "ROOT_ROT_KEY", "ROOT_POS_LIMIT",
                     "ROOT_ROT_LIMIT", "ROOT_FIELDS", "root_of", "with_root", "without_root",
                     "mode_label", "without_leg_pins", "upgrade_legacy"):
            with self.subTest(name=name):
                self.assertIn(name, rig_pose.__all__)
                self.assertTrue(hasattr(rig_pose, name))
        self.assertEqual(len(rig_pose.__all__), len(set(rig_pose.__all__)))
        self.assertFalse([name for name in rig_pose.__all__ if not hasattr(rig_pose, name)])

    def test_playing_clip_turns_pin_feet_off_and_a_paused_one_keeps_them(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        pin = [2, -10.8061, 8.61, 8.7787, -3.7, 1, 0]
        self.dispatch(app, "scene_sandbox_rig_ik", 0, pin)
        self.dispatch(app, "scene_sandbox_rig_ik", 0, [4, -6, 0, 0, 0, 0, 0])
        self.assertIn("leg_l", rig_pose.ik_of(app.project.objects[0].rig_pose))
        # A paused clip (a held frame to pose on) keeps the pinned feet.
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 7, 0, 0, 0])
        self.assertIn("leg_l", rig_pose.ik_of(app.project.objects[0].rig_pose))
        # Playing it turns Pin feet (and the pelvis lock) off in the same step.
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_clip", 0, [77, 0.5, 1, 3, 0, 0, 0])
        pose = app.project.objects[0].rig_pose
        self.assertEqual(rig_pose.ik_of(pose), {})
        self.assertFalse(rig_pose.clip_of(pose)["paused"])
        self.assertEqual(len(app.history_keys), steps + 1)
        state = app.shot_history.move()
        self.assertIn("leg_l", rig_pose.ik_of(state.project.objects[0].rig_pose))

    def test_native_root_and_mode_wiring(self):
        header = (ROOT / "native/include/dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn("kRootPositionKey = 0x109", header)
        self.assertIn("kRootRotationKey = 0x10A", header)
        self.assertIn("kPosed = Preset::Idle", header)
        drawers = (ROOT / "native/src/dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        self.assertIn('"Root##rig-quick-root"', drawers)
        self.assertIn('k::Segmented("##rig-base-seg"', drawers)
        self.assertIn('int(rig::Preset::Bind) : int(rig::kPosed)', drawers)
        runtime = (ROOT / "native/src/dolly_scene_sandbox_runtime_win.cpp").read_text(
            encoding="utf-8")
        self.assertIn("clipped && clip->playing && clip->drives_legs;", runtime)
        self.assertIn("if (clip_driving_legs && pose && rig::without_leg_pins", runtime)
        self.assertIn("info->clip_driving_legs = clip_driving_legs;", runtime)
        self.assertIn("rig::without_leg_pins(*pose, unpinned)", runtime)
        # Bind with no pose at all (an unedited character sends no row) still
        # previews the rest rig: solve, apply and ghosts all use shows_bind.
        self.assertNotIn("pose && pose->bind_preview()", runtime)
        self.assertGreaterEqual(runtime.count("rig::shows_bind("), 4)
        self.assertIn("info->preset = bind_preview ? rig::Preset::Bind : rig::kPosed;", runtime)
        self.assertIn("root = rig::posed_root(root, &pose);", runtime)
        # Cinema and Stage FX rebase on the object frame, keeping the Root.
        bridge = (ROOT / "native/src/bridge_win.cpp").read_text(encoding="utf-8")
        self.assertIn("info->object_position[i]", bridge)
        fx = (ROOT / "native/src/dolly_stage_fx_runtime_win.cpp").read_text(encoding="utf-8")
        self.assertIn("rebase_frame(info->object_position, root_rotation", fx)
        self.assertIn("info->object_rotation.x", fx)
        # Freeze to pose is refused in Bind (button and runtime).
        self.assertIn("!active || freezing || bind", drawers)
        self.assertIn("== item.uid && bind_preview)", runtime)
        scene_ui = (ROOT / "native/src/dolly_sandbox_scene_ui.cpp").read_text(encoding="utf-8")
        self.assertIn("if (escape || index >= scene_count || !info || info->preset == rig::Preset::Bind ||",
                      scene_ui)

    def test_live_edit_on_unedited_or_reset_bind_hero_stays_bind_after_reload(self):
        from dolly import anim_timeline, editor_dispatch
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        # Switch unedited character to Bind (stored dict collapses to {}).
        self.dispatch(app, "scene_sandbox_rig_preset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        # Editing while in Bind keeps explicit preset="bind" so reload stays Bind.
        ctrl_name = rig_pose.CONTROL_IDS[0]
        self.dispatch(app, "scene_sandbox_rig_control", 0, [0, 25.0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose.get("preset"), "bind")
        reloaded = Project.from_dict(app.project.to_dict())
        self.assertEqual(reloaded.objects[0].rig_pose.get("preset"), "bind")
        self.assertEqual(reloaded.objects[0].rig_pose["controls"][ctrl_name], 25.0)
        # Reset in Bind and edit Root: still stays Bind across reload.
        self.dispatch(app, "scene_sandbox_rig_reset", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        self.dispatch(app, "scene_sandbox_rig_detail", 0, [5, 12.0, 0.0, 0.0, 0.0, 15.0, 0.0])
        self.assertEqual(app.project.objects[0].rig_pose.get("preset"), "bind")
        reloaded2 = Project.from_dict(app.project.to_dict())
        self.assertEqual(reloaded2.objects[0].rig_pose.get("preset"), "bind")
        # _shown_rig_pose with empty rest pose key + non-default cloth keeps Bind.
        uid = app.project.objects[0].uid
        tl = editor_dispatch.anim_idle(app)
        tl, _ = anim_timeline.capture_pose(tl, uid, 0.0, {})
        cloth = rig_pose.with_cloth({}, {"enabled": False})
        tl, _ = anim_timeline.capture_pose(tl, uid, 0.0, cloth, cloth=True)
        app.project.anim_timeline = tl
        shown = editor_dispatch._shown_rig_pose(app, app.project.objects[0], time_s=0.0)
        self.assertEqual(shown.get("preset"), "bind")
        self.assertFalse(rig_pose.cloth_of(shown)["enabled"])
