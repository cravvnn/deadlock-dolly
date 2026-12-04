"""Stage FX: stock particle cues on the Anim timeline (dolly/stage_fx.py), the
Browse FX catalog (dolly/vpk_particles.py), the DLYFX001 wire, the project
format and editor actions 192..193."""
import os
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from dolly import anim_timeline, editor_wire, object_wire, stage_fx, vpk_particles
from dolly.path import (CINEMA_FORMAT_VERSION, LATEST_FORMAT_VERSION, STAGE_FX_FORMAT_VERSION,
                        Project)

import test_rig_appearance as appearance

ROOT = Path(__file__).resolve().parents[1]
FIRE = "particles/world/fire/fire_large.vpcf"
DYNAMO = "particles/abilities/dynamo/dynamo_singularity.vpcf"


def cue(path=FIRE, **fields):
    cues, index = stage_fx.add_cue([], path, **fields)
    return cues[index]


class ModelTests(unittest.TestCase):
    def test_paths_and_names(self):
        self.assertTrue(stage_fx.valid_path(DYNAMO))
        for bad in ("", "models/x.vmdl", "particles/x.vmdl", "particles/../x.vpcf",
                    "particles//x.vpcf", "particles\\x.vpcf", "particles/a b.vpcf",
                    "particles/.vpcf", None, 3,
                    "particles/" + "a" * 169 + ".vpcf"):
            with self.subTest(path=bad):
                self.assertFalse(stage_fx.valid_path(bad))
        self.assertTrue(stage_fx.valid_path("particles/" + "a" * 168 + ".vpcf"))
        self.assertEqual(stage_fx.display_name(DYNAMO), "Dynamo Singularity")
        self.assertEqual(stage_fx.display_name("particles/ui/hud_aoe_fx.vpcf"), "HUD AOE FX")

    def test_cue_defaults_and_limits(self):
        world = cue()
        self.assertEqual((world["id"], world["uid"], world["anchor"]), (1, 0, "origin"))
        self.assertEqual(world["duration_s"], stage_fx.DURATION_DEFAULT)
        self.assertEqual((world["scale"], world["cp1_radius"]), (1.0, 0.0))
        self.assertEqual(world["name"], "Fire Large")
        # A world cue rides no body anchor; an attached one keeps its own.
        self.assertEqual(cue(anchor="head")["anchor"], "origin")
        self.assertEqual(cue(uid=7, anchor="hand_r")["anchor"], "hand_r")
        # World positions reach across a map, attached offsets stay near.
        self.assertEqual(cue(position=(50000, 0, 0))["position"][0], 50000.0)
        for fields in ({"uid": 7, "position": (1001, 0, 0)}, {"duration_s": 0.05},
                       {"start_s": 301}, {"scale": 11}, {"cp1_radius": 2001},
                       {"anchor": "tail"}, {"angles": (0, 4000, 0)}, {"uid": -1}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                cue(**fields)
        with self.assertRaises(ValueError):
            stage_fx.validate([world, dict(world)])  # a repeated id

    def test_add_update_delete_prune_and_retime(self):
        cues = []
        for start in range(stage_fx.MAX_FX_CUES):
            cues, index = stage_fx.add_cue(cues, FIRE, start_s=float(start))
            self.assertEqual(index, start)
        self.assertEqual([c["id"] for c in cues[:3]], [1, 2, 3])
        with self.assertRaises(ValueError):
            stage_fx.add_cue(cues, FIRE)
        cues = stage_fx.delete_cue(cues, 0)
        cues, index = stage_fx.add_cue(cues, DYNAMO, uid=5, anchor="chest")
        self.assertEqual(cues[index]["id"], stage_fx.MAX_FX_CUES + 1)
        moved = stage_fx.update_cue(cues, index, start_s=2.5, duration_s=1.25)
        self.assertEqual((moved[index]["start_s"], moved[index]["duration_s"]), (2.5, 1.25))
        with self.assertRaises(ValueError):
            stage_fx.update_cue(cues, index, id=9)
        with self.assertRaises(ValueError):
            stage_fx.update_cue(cues, len(cues), start_s=1)
        self.assertEqual(len(stage_fx.prune(cues, [])), len(cues) - 1)
        self.assertEqual(len(stage_fx.prune(cues, [5])), len(cues))
        scaled = stage_fx.retime([cue(start_s=2.0, duration_s=3.0)], 0.5)
        self.assertEqual((scaled[0]["start_s"], scaled[0]["duration_s"]), (1.0, 1.5))
        with self.assertRaises(ValueError):
            stage_fx.retime([cue(start_s=200.0)], 2.0)

    def test_evaluator(self):
        cues = [cue(start_s=1.0, duration_s=2.0), cue(DYNAMO, start_s=2.5, duration_s=0.5)]
        cues[1]["id"] = 2
        self.assertEqual(stage_fx.active(cues, 0.99), [])
        self.assertEqual(stage_fx.active(cues, 1.0), [0])
        self.assertEqual(stage_fx.active(cues, 2.75), [0, 1])
        self.assertEqual(stage_fx.active(cues, 3.0), [])
        self.assertEqual(stage_fx.content_end(cues), 3.0)
        self.assertEqual(stage_fx.content_end([]), 0.0)


class WireTests(unittest.TestCase):
    def test_layout_matches_native(self):
        self.assertEqual((stage_fx.HEADER.size, stage_fx.CUE.size, stage_fx.BLOCK_BYTES),
                         (24, 240, 7704))
        self.assertEqual(stage_fx.FX_OFFSET, object_wire.SCENE_ANIM_OFFSET + stage_fx.PAGE_OFFSET)
        self.assertLessEqual(stage_fx.PAGE_OFFSET + stage_fx.BLOCK_BYTES, 65536)
        self.assertGreaterEqual(stage_fx.PAGE_OFFSET, 56624)  # DLYANM01 ends there
        header = (ROOT / "native" / "include" / "dolly_stage_fx.hpp").read_text(encoding="utf-8")
        for text in ("{'D', 'L', 'Y', 'F', 'X', '0', '0', '1'}", "kWireAbi = 1",
                     "kMaxCues = 32", "kPathBytes = 184", "kPageOffset = 57344",
                     "sizeof(WireCue) == 240", "sizeof(WireBlock) == 7704"):
            self.assertIn(text, header)
        editor = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorStageFxOffset = kEditorSceneAnimOffset + 57344", editor)

    def test_pack_unpack_roundtrip(self):
        cues = [cue(start_s=0.5, position=(100, -20, 64)),
                cue(DYNAMO, uid=42, anchor="hand_l", start_s=1.5, duration_s=2.0,
                    position=(0, 0, 8), scale=1.5, cp1_radius=250)]
        cues[1]["id"] = 9
        data = stage_fx.pack(6, cues)
        self.assertEqual(len(data), stage_fx.BLOCK_BYTES)
        self.assertEqual(data[:8], b"DLYFX001")
        self.assertEqual(struct.unpack_from("<4I", data, 8), (6, 1, 0, 2))
        first = stage_fx.HEADER.size
        self.assertEqual(struct.unpack_from("<4I", data, first + stage_fx.CUE.size), (9, 42, 5, 0))
        self.assertEqual(data[first + 56:first + 56 + len(FIRE)], FIRE.encode())
        back = stage_fx.unpack(data)
        self.assertEqual(back["sequence"], 6)
        self.assertEqual([(c["id"], c["uid"], c["anchor"], c["path"]) for c in back["cues"]],
                         [(1, 0, "origin", FIRE), (9, 42, "hand_l", DYNAMO)])
        self.assertAlmostEqual(back["cues"][1]["cp1_radius"], 250.0)
        self.assertIsNone(stage_fx.unpack(bytes(stage_fx.BLOCK_BYTES)))
        empty = stage_fx.pack(2, [])
        self.assertEqual(stage_fx.unpack(empty)["cues"], [])
        with self.assertRaises(ValueError):
            stage_fx.pack(-1, [])
        # World cue (uid 0) with a non-origin body anchor is rejected, matching native decode.
        bad_world = bytearray(stage_fx.pack(4, [cue()]))
        struct.pack_into("<I", bad_world, stage_fx.HEADER.size + 8, 2)
        with self.assertRaises(ValueError):
            stage_fx.unpack(bytes(bad_world))
        # Explicit FX track (0..7) round-trips through DLYFX001 flags bits 8..10.
        layered = stage_fx.unpack(stage_fx.pack(8, [cue(), {**cue(), "id": 2, "track": 2}]))
        self.assertNotIn("track", layered["cues"][0])
        self.assertEqual(layered["cues"][1]["track"], 2)

    def test_actions_mirror_native_validation(self):
        add = [
            (True, 12, [0, 0, 1.5, 3, 50000, -20, 64]),
            (True, 12, [4242, 4, 0, 3, 0, 0, 8]),
            (True, stage_fx.ADD_SENTINEL, [0, 0, 0, 3, 0, 0, 0]),
            (False, 12, [4242, 4, 0, 3, 1500, 0, 0]),
            (False, 12, [4242, 6, 0, 3, 0, 0, 0]),
            (False, 12, [0, 0, 0, 0.05, 0, 0, 0]),
            (False, 1.5, [0, 0, 0, 3, 0, 0, 0]),
            (False, -1, [0, 0, 0, 3, 0, 0, 0]),
        ]
        for ok, value, pose in add:
            with self.subTest(add=(value, pose)):
                self.assertEqual(stage_fx.valid_action(0, value, pose), ok)
        edit = [
            (True, 0, [0, 2.0, 1.5, 0, 0, 0, 0]),
            (True, 31, [1, 0, 0, 0, 0, 0, 0]),
            (True, 3, [2, 4242, 3, 1.5, 120, 0, 0]),
            (True, 3, [2, 4242, 3, 1.5, 120, 2, 0]),
            (False, 3, [2, 4242, 3, 1.5, 120, 8, 0]),
            (False, 32, [1, 0, 0, 0, 0, 0, 0]),
            (False, 0, [0, 2.0, 1.5, 1, 0, 0, 0]),
            (False, 0, [1, 1, 0, 0, 0, 0, 0]),
            (False, 0, [3, 0, 0, 0, 0, 0, 0]),
            (False, 0, [2, 0, 0, 20, 0, 0, 0]),
            (False, 0, [1, 0, 0, 0, 0, 0, float("nan")]),
        ]
        for ok, value, pose in edit:
            with self.subTest(edit=(value, pose)):
                self.assertEqual(stage_fx.valid_action(1, value, pose), ok)
        self.assertFalse(stage_fx.valid_action(2, 0, [1, 0, 0, 0, 0, 0, 0]))

    def test_action_ids_are_appended_after_the_cinematography_pack(self):
        self.assertEqual(editor_wire.STAGE_FX_ACTIONS, ("scene_anim_fx_add", "scene_anim_fx_edit"))
        names = editor_wire.EXTRA_ACTIONS
        self.assertEqual(names[-6:-4], editor_wire.STAGE_FX_ACTIONS)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("EditorAction::SceneAnimFxAdd) == 192", header)
        self.assertIn("EditorAction::SceneAnimFxEdit) == 193", header)
        self.assertIn("kEditorActionLast) == 197", header)
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("stage_fx::valid_action", source)
        doc = (ROOT / "docs" / "internal" / "SCENE_SANDBOX_WIRE.md").read_text(encoding="utf-8")
        for text in ("DLYFX001", "DLYVPIDX", "`scene_anim_fx_add`", "`scene_anim_fx_edit`",
                     "kEditorStageFxOffset"):
            self.assertIn(text, doc)


class TimelineAndProjectTests(unittest.TestCase):
    def test_timeline_validate_prune_retime_and_end(self):
        timeline = anim_timeline.set_fx(anim_timeline.validate({}), [cue(start_s=8.0,
                                                                         duration_s=4.5)])
        self.assertEqual(timeline["fx"][0]["path"], FIRE)
        self.assertGreaterEqual(timeline["duration_s"], 12.5)
        self.assertEqual(anim_timeline.end_time(timeline), 12.5)
        attached, _ = stage_fx.add_cue(timeline["fx"], DYNAMO, uid=77)
        timeline = anim_timeline.set_fx(timeline, attached)

        class Gone:
            uid = 5
        pruned = anim_timeline.prune(timeline, [Gone()])
        self.assertEqual([c["path"] for c in pruned["fx"]], [FIRE])
        # A cue attached to a body anchor resets to origin if the object stops being a character.
        body_cues, _ = stage_fx.add_cue([], DYNAMO, uid=77, anchor="hand_r")
        body_tl = anim_timeline.set_fx(anim_timeline.validate({}), body_cues)

        class StaticProp:
            uid = 77
            is_character = False

        prop_pruned = anim_timeline.prune(body_tl, [StaticProp()])
        self.assertEqual(prop_pruned["fx"][0]["anchor"], "origin")
        # object_picker.set_model and remove prune anim_timeline FX cues directly.
        from dolly import object_picker
        proj = Project(name="Prune FX")
        proj = object_picker.place_stock_prop(
            proj, "models/heroes_staging/haze/haze.vmdl_c", [0, 0, 0])
        uid = proj.objects[0].uid
        proj.anim_timeline = anim_timeline.set_fx(
            anim_timeline.validate({}), stage_fx.add_cue([], DYNAMO, uid=uid, anchor="head")[0])
        swapped = object_picker.set_model(proj, 0, "models/props_gameplay/crate_01.vmdl_c")
        self.assertEqual(swapped.anim_timeline["fx"][0]["anchor"], "origin")
        cleared = object_picker.clear_objects(swapped)
        self.assertEqual(cleared.anim_timeline.get("fx", []), [])
        retimed = anim_timeline.retime(timeline, 0.5)
        self.assertEqual(retimed["fx"][0]["start_s"], 4.0)
        with self.assertRaises(ValueError):
            anim_timeline.validate({"fx": [{"path": "models/x.vmdl"}]})

    def test_project_version_19_only_with_cues(self):
        self.assertEqual(STAGE_FX_FORMAT_VERSION, 19)
        # The multi-camera cut switcher (version 20) followed Stage FX.
        self.assertEqual(LATEST_FORMAT_VERSION, STAGE_FX_FORMAT_VERSION + 1)
        self.assertGreater(STAGE_FX_FORMAT_VERSION, CINEMA_FORMAT_VERSION)
        project = Project(name="Stage FX")
        self.assertLess(project.to_dict()["version"], STAGE_FX_FORMAT_VERSION)
        project.anim_timeline = anim_timeline.set_fx(anim_timeline.validate({}), [cue()])
        data = project.to_dict()
        self.assertEqual(data["version"], STAGE_FX_FORMAT_VERSION)
        back = Project.from_dict(data)
        self.assertEqual(back.anim_timeline["fx"][0]["path"], FIRE)
        data["version"] = CINEMA_FORMAT_VERSION
        with self.assertRaisesRegex(ValueError, "version 19"):
            Project.from_dict(data)


class CatalogTests(unittest.TestCase):
    def catalog(self):
        rows = (vpk_particles.ParticleRow(0, "Abilities", True, "Dynamo Singularity", DYNAMO),
                vpk_particles.ParticleRow(1, "Environment", False, "Fire Large", FIRE),
                vpk_particles.ParticleRow(2, "Weapons", False, "Tracer\tHeavy",
                                          "particles/weapons/tracer_heavy.vpcf"))
        return vpk_particles.ParticleCatalog("C:/game/citadel/pak01_dir.vpk", 4096, 17, rows)

    def test_index_roundtrip_and_strict_reader(self):
        with tempfile.TemporaryDirectory() as folder:
            path = vpk_particles.write_index(self.catalog(), folder)
            self.assertEqual(path.name, "vpk_particles.idx")
            text = path.read_bytes().decode("utf-8")
            self.assertTrue(text.startswith(
                "DLYVPIDX\t1\t4096\t17\t3\tC:/game/citadel/pak01_dir.vpk\n"))
            self.assertNotIn("\r", text)
            back = vpk_particles.read_index(folder)
            self.assertEqual([row.path for row in back.rows], [r.path for r in self.catalog().rows])
            self.assertEqual(back.rows[2].name, "Tracer Heavy")  # tabs never split a row
            self.assertEqual(back.by_id(1).name, "Fire Large")
            with self.assertRaises(ValueError):
                back.by_id(3)
            for bad in (text.replace("\n", "\r\n"), text.replace("\t1\t", "\t2\t", 1),
                        text.replace("Environment", "Props"), text.rstrip("\n"),
                        text.replace(FIRE, "models/x.vmdl"),
                        text.replace("\t4096\t", "\t-1\t", 1),
                        text.replace("\t17\t", "\t-5\t", 1),
                        text.replace("C:/game/citadel/pak01_dir.vpk", "", 1)):
                path.write_bytes(bad.encode("utf-8"))
                self.assertIsNone(vpk_particles.read_index(folder))
            self.assertIsNone(vpk_particles.read_index(Path(folder) / "missing"))
            # Control characters in names or VPK paths are stripped to spaces.
            self.assertEqual(vpk_particles._field("a\x00b\x1fc\x7fd"), "a b c d")

    def test_env_override_search_and_collapse(self):
        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.dict(os.environ, {vpk_particles.CATALOG_DIR_ENV: folder}):
            self.assertEqual(vpk_particles.default_cache_dir(), Path(folder))
        catalog = self.catalog()
        self.assertEqual([r.id for r in vpk_particles.search(catalog, "", "Favorites")], [0])
        self.assertEqual([r.id for r in vpk_particles.search(catalog, "FIRE large")], [1])
        self.assertEqual([r.id for r in vpk_particles.search(catalog, "world")], [1])
        self.assertEqual(vpk_particles.search(catalog, "fire", "Abilities"), [])
        with self.assertRaises(ValueError):
            vpk_particles.search(catalog, "", "Props")
        entries = ["particles/abilities/x/x_beam.vpcf_c", "particles/abilities/x/x_beam_glow.vpcf_c",
                   "particles/abilities/x/x_ring.vpcf_c", "models/a.vmdl_c",
                   "particles/abilities/y/y.vpcf_c", "particles/abilities/y/y_trail.vpcf_c",
                   # Non-stageable parent never suppresses a stageable child.
                   "particles/abilities/z/.vpcf_c", "particles/abilities/z/_burst.vpcf_c",
                   # Curated favorites survive even when a shorter prefix sibling exists.
                   "particles/abilities/dynamo/dynamo.vpcf_c",
                   "particles/abilities/dynamo/dynamo_singularity.vpcf_c"]
        self.assertEqual(vpk_particles.standalone(entries),
                         ["particles/abilities/x/x_beam.vpcf_c",
                          "particles/abilities/x/x_ring.vpcf_c",
                          "particles/abilities/y/y.vpcf_c",
                          "particles/abilities/z/_burst.vpcf_c",
                          "particles/abilities/dynamo/dynamo.vpcf_c",
                          "particles/abilities/dynamo/dynamo_singularity.vpcf_c"])
        self.assertEqual(vpk_particles.category_for("particles/abilities/a.vpcf"), "Abilities")
        self.assertEqual(len(vpk_particles.FAVORITES), len(set(vpk_particles.FAVORITES)))
        for path in vpk_particles.FAVORITES:
            self.assertTrue(stage_fx.valid_path(path), path)


class DispatchTests(unittest.TestCase):
    make_app = appearance.AppearanceDispatchTests.make_app
    dispatch = appearance.AppearanceDispatchTests.dispatch
    event = staticmethod(appearance.AppearanceDispatchTests.event)

    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        patcher = mock.patch.dict(os.environ, {vpk_particles.CATALOG_DIR_ENV: self.folder.name})
        patcher.start()
        self.addCleanup(patcher.stop)
        rows = (vpk_particles.ParticleRow(0, "Environment", True, "Fire Large", FIRE),
                vpk_particles.ParticleRow(1, "Abilities", True, "Dynamo Singularity", DYNAMO))
        vpk_particles.write_index(
            vpk_particles.ParticleCatalog("C:/game/citadel/pak01_dir.vpk", 1, 2, rows))

    def place_character(self, app):
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.assertTrue(app.project.objects[-1].is_character)
        return app.project.objects[-1]

    def fx(self, app):
        return app.project.anim_timeline.get("fx", [])

    def test_add_world_and_attached_with_undo(self):
        app = self.make_app()
        hero = self.place_character(app)
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_fx_add", 0, [0, 0, 1.5, 3, 100, -20, 64])
        self.dispatch(app, "scene_anim_fx_add", 1, [hero.uid, 4, 0.5, 2, 0, 0, 8])
        cues = self.fx(app)
        self.assertEqual([(c["path"], c["uid"], c["anchor"]) for c in cues],
                         [(FIRE, 0, "origin"), (DYNAMO, hero.uid, "hand_r")])
        self.assertEqual(cues[0]["position"], [100.0, -20.0, 64.0])
        self.assertEqual(cues[1]["name"], "Dynamo Singularity")
        self.assertEqual(len(app.history_keys) - steps, 2)
        state = app.shot_history.move()
        self.assertEqual(len(state.project.anim_timeline.get("fx", [])), 1)
        for value, pose in ((stage_fx.ADD_SENTINEL, [0, 0, 0, 3, 0, 0, 0]),
                            (5, [0, 0, 0, 3, 0, 0, 0]),
                            (0, [999, 0, 0, 3, 0, 0, 0]),
                            (0, [0, 0, 0, 0.01, 0, 0, 0])):
            with self.subTest(value=value, pose=pose), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_fx_add", value, pose)

    def test_move_trim_retarget_tune_and_delete(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_fx_add", 0, [0, 0, 1.0, 3, 100, 0, 0])
        self.dispatch(app, "scene_anim_fx_edit", 0, [0, 2.0, 1.5, 0, 0, 0, 0])
        self.assertEqual((self.fx(app)[0]["start_s"], self.fx(app)[0]["duration_s"]), (2.0, 1.5))
        # Attach: the offset starts at the anchor.
        self.dispatch(app, "scene_anim_fx_edit", 0, [2, hero.uid, 3, 1.0, 0, 0, 0])
        attached = self.fx(app)[0]
        self.assertEqual((attached["uid"], attached["anchor"], attached["position"]),
                         (hero.uid, "head", [0.0, 0.0, 0.0]))
        # Tuning scale and CP1 merges into one Undo step per cue.
        steps = len(app.history_keys)
        for scale in (1.5, 2.0, 2.5):
            self.dispatch(app, "scene_anim_fx_edit", 0, [2, hero.uid, 3, scale, 200, 0, 0])
        self.assertEqual(self.fx(app)[0]["scale"], 2.5)
        self.assertEqual(len(set(app.history_keys[steps:])), 1)
        # Detach keeps the effect where the character shows it.
        self.dispatch(app, "scene_anim_fx_edit", 0, [2, 0, 0, 2.5, 200, 0, 0])
        world = self.fx(app)[0]
        self.assertEqual((world["uid"], world["anchor"]), (0, "origin"))
        self.assertEqual(world["position"], [float(v) for v in hero.position])
        self.dispatch(app, "scene_anim_fx_edit", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(self.fx(app), [])
        for value, pose in ((0, [1, 0, 0, 0, 0, 0, 0]), (0, [3, 0, 0, 0, 0, 0, 0]),
                            (32, [1, 0, 0, 0, 0, 0, 0])):
            with self.subTest(value=value, pose=pose), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_fx_edit", value, pose)

    def test_deleting_the_object_drops_its_cues(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_fx_add", 0, [0, 0, 0, 3, 0, 0, 0])
        self.dispatch(app, "scene_anim_fx_add", 1, [hero.uid, 2, 0, 3, 0, 0, 0])
        index = app.project.objects.index(hero)
        self.dispatch(app, "scene_sandbox_delete", index)
        self.assertEqual([c["path"] for c in self.fx(app)], [FIRE])


if __name__ == "__main__":
    unittest.main()
