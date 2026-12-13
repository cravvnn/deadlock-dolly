"""Stage 43 filmmaker pack: Kelvin colour temperature, the one-click 3-point
light rig, the left / right pose mirror and the Pose Library (pure modules,
the editor actions with Undo, and the native declarations)."""
from __future__ import annotations

import json
import math
import os
from pathlib import Path
import re
import struct
import tempfile
import unittest
from unittest import mock

from dolly import editor_wire, object_picker as picks, pose_library, rig_pose
from dolly.object_library import MAX_OBJECTS
from dolly.object_model import KELVIN_MAX, KELVIN_MIN, PlacedObject, kelvin_to_rgb, rgb_to_kelvin
from dolly.path import Project
import test_anim_timeline as anim_cases

ROOT = Path(__file__).resolve().parents[1]
HAZE = "models/heroes_staging/haze/haze.vmdl_c"


def key(name):
    return rig_pose.key_text(rig_pose.bone_key(name))


def character(**values):
    obj = PlacedObject(library_id="stock_prop", model=HAZE, kind="prop",
                       name=values.pop("name", "Haze"), uid=values.pop("uid", 7), **values)
    obj.validate()
    return obj


class KelvinTests(unittest.TestCase):
    def test_bounds_and_clamping(self):
        self.assertEqual((KELVIN_MIN, KELVIN_MAX), (2000.0, 10000.0))
        self.assertEqual(kelvin_to_rgb(1000), kelvin_to_rgb(2000))
        self.assertEqual(kelvin_to_rgb(25000), kelvin_to_rgb(10000))
        self.assertEqual(kelvin_to_rgb(2000), (1.0, 0.5367, 0.0545))
        self.assertEqual(kelvin_to_rgb(5600), (1.0, 0.9384, 0.8835))
        self.assertEqual(kelvin_to_rgb(10000), (0.791, 0.8552, 1.0))
        for bad in (math.nan, math.inf, "5600", True, None):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                kelvin_to_rgb(bad)

    def test_round_trip_and_monotonic(self):
        for kelvin in range(2000, 10001, 200):
            with self.subTest(kelvin=kelvin):
                self.assertLess(abs(rgb_to_kelvin(kelvin_to_rgb(kelvin)) - kelvin), 25.0)
        warm, cool = kelvin_to_rgb(2800), kelvin_to_rgb(7500)
        self.assertGreater(warm[0], cool[0])
        self.assertGreater(cool[2], warm[2])
        reds = [kelvin_to_rgb(k)[0] for k in range(2000, 10001, 500)]
        blues = [kelvin_to_rgb(k)[2] for k in range(2000, 10001, 500)]
        self.assertEqual(reds, sorted(reds, reverse=True))
        self.assertEqual(blues, sorted(blues))
        self.assertEqual(rgb_to_kelvin((0.0, 0.0, 1.0)), 10000.0)
        self.assertEqual(rgb_to_kelvin((1.0, 0.2, 0.0)), 2000.0)
        # Non-finite channels map to 0.0 matching native; bool/non-numeric raise.
        self.assertEqual(rgb_to_kelvin((math.inf, 0.0, 0.0)), rgb_to_kelvin((0.0, 0.0, 0.0)))
        self.assertEqual(rgb_to_kelvin((math.nan, 0.0, 1.0)), 10000.0)
        for bad in ((True, 0.5, 0.5), (1.0, None, 0.0), ("1", 0.0, 0.0)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                rgb_to_kelvin(bad)

    def test_native_twin_is_declared(self):
        header = (ROOT / "native" / "include" / "dolly_scene_sandbox.hpp").read_text(
            encoding="utf-8")
        self.assertIn("void kelvin_to_rgb(double kelvin, double rgb[3])", header)
        self.assertIn("double rgb_to_kelvin(const double rgb[3])", header)
        source = (ROOT / "native" / "src" / "dolly_scene_sandbox.cpp").read_text(
            encoding="utf-8")
        for constant in ("99.4708025861", "161.1195681661", "329.698727446",
                         "-0.1332047592", "288.1221695283", "-0.0755148492",
                         "138.5177312231", "305.0447927307"):
            self.assertIn(constant, source)


class ThreePointRigTests(unittest.TestCase):
    def project(self, **values):
        return Project(name="Rig", objects=[character(**values)])

    def test_geometry_names_and_moods(self):
        project = picks.add_three_point_rig(self.project(position=[100.0, 50.0, 0.0]), 0)
        key_light, fill, rim = project.objects[1:]
        self.assertEqual([o.name for o in (key_light, fill, rim)],
                         ["Haze Key", "Haze Fill", "Haze Rim"])
        self.assertEqual([o.light_type for o in (key_light, fill, rim)], ["barn", "spot", "spot"])
        self.assertEqual([o.softness for o in (key_light, fill, rim)], [0.35, 0.75, 0.25])
        self.assertEqual([o.cast_shadows for o in (key_light, fill, rim)], [True, False, False])
        # Yaw 0: forward +X, left +Y.
        self.assertEqual(key_light.position, [190.0, -35.0, 110.0])
        self.assertEqual(fill.position, [205.0, 150.0, 78.0])
        self.assertEqual(rim.position, [5.0, 105.0, 118.0])
        self.assertEqual((key_light.radius, fill.radius, rim.radius), (640.0, 720.0, 560.0))
        self.assertEqual((key_light.inner_cone, key_light.outer_cone), (18.0, 38.0))
        self.assertEqual((fill.inner_cone, fill.outer_cone), (26.0, 56.0))
        self.assertEqual((rim.inner_cone, rim.outer_cone), (16.0, 34.0))
        self.assertEqual(list(key_light.color), list(kelvin_to_rgb(5600)))
        self.assertEqual(list(rim.color), list(kelvin_to_rgb(7000)))
        self.assertEqual((key_light.intensity, fill.intensity, rim.intensity), (4.5, 1.8, 5.5))
        # Every light points at the character (pitch positive looking down).
        for light, aim in ((key_light, 56.0), (fill, 46.0), (rim, 58.0)):
            pitch, yaw, roll = light.angles
            dx, dy = 100.0 - light.position[0], 50.0 - light.position[1]
            self.assertAlmostEqual(yaw, math.degrees(math.atan2(dy, dx)), places=3)
            down = light.position[2] - aim
            self.assertAlmostEqual(pitch, math.degrees(math.atan2(down, math.hypot(dx, dy))),
                                   places=3)
            self.assertGreater(pitch, 0)
            self.assertEqual(roll, 0.0)
        noir = picks.add_three_point_rig(self.project(), 0, 1).objects[1:]
        self.assertEqual([o.intensity for o in noir], [5.2, 1.2, 6.0])
        self.assertEqual(list(noir[2].color), list(kelvin_to_rgb(2600)))
        cool = picks.add_three_point_rig(self.project(), 0, 2).objects[1:]
        self.assertEqual(list(cool[2].color), list(kelvin_to_rgb(8800)))
        self.assertGreater(cool[2].color[2], noir[2].color[2])

    def test_yaw_and_scale(self):
        project = picks.add_three_point_rig(self.project(angles=[0.0, 90.0, 0.0], scale=2.0), 0)
        key_light = project.objects[1]
        # Yaw 90: forward +Y, left -X; offsets double.
        self.assertAlmostEqual(key_light.position[0], 170.0, places=3)
        self.assertAlmostEqual(key_light.position[1], 180.0, places=3)
        self.assertAlmostEqual(key_light.position[2], 220.0, places=3)
        self.assertEqual(key_light.radius, 1280.0)
        tiny = picks.add_three_point_rig(self.project(scale=0.05), 0).objects[1]
        self.assertEqual(tiny.radius, 160.0)  # scale clamps at 0.25

    def test_rejects_lights_and_a_full_scene(self):
        light = picks.place_light(Project(name="L"), "spot", [0.0, 0.0, 0.0])
        with self.assertRaises(ValueError):
            picks.add_three_point_rig(light, 0)
        with self.assertRaises(ValueError):
            picks.add_three_point_rig(self.project(), 0, 3)
        with self.assertRaises(ValueError):
            picks.add_three_point_rig(self.project(), 4)
        crowded = self.project()
        for at in range(MAX_OBJECTS - 3):
            crowded = picks.place_light(crowded, "omni", [float(at), 0.0, 0.0])
        self.assertEqual(len(crowded.objects), MAX_OBJECTS - 2)
        with self.assertRaises(ValueError):
            picks.add_three_point_rig(crowded, 0)
        fits = picks.remove(crowded, len(crowded.objects) - 1)
        self.assertEqual(len(picks.add_three_point_rig(fits, 0).objects), MAX_OBJECTS)
        # Non-character static props are rejected cleanly.
        crate = PlacedObject(library_id="stock_prop",
                             model="models/props_gameplay/crate.vmdl_c",
                             kind="prop", name="Crate", uid=9)
        with self.assertRaises(ValueError):
            picks.add_three_point_rig(Project(name="P", objects=[crate]), 0)

    def test_repeat_rig_deduplicates_names_and_blank_name_falls_back(self):
        first = picks.add_three_point_rig(self.project(name="   "), 0)
        self.assertEqual([o.name for o in first.objects[1:]],
                         ["Haze Key", "Haze Fill", "Haze Rim"])
        second = picks.add_three_point_rig(first, 0)
        self.assertEqual([o.name for o in second.objects[4:]],
                         ["Haze Key 2", "Haze Fill 2", "Haze Rim 2"])


class MirrorTests(unittest.TestCase):
    def test_controls_hands_face_extras(self):
        pose = {"preset": "idle", "clip": {"clip_id": 5, "time": 0.0, "speed": 1.0},
                "cloth": {"enabled": False}, "mesh_group_mask": 3,
                "controls": {"arm_l_raise": 40.0, "arm_r_swing": 10.0, "elbow_l": 30.0,
                             "leg_r_stride": 20.0, "knee_l": 15.0, "head_yaw": 25.0,
                             "spine_twist": -12.0, "head_pitch": 5.0},
                "hands": {"preset_l": "fist", "curl_l": 100, "spread_r": 20, "thumb_r": -10},
                "face": {"eye_yaw": 12, "eye_pitch": 4, "look_at": True},
                "face_expr": {"preset": "smirk", "strength": 80, "jaw_side": 30},
                "extras": {"krill_yaw": -20, "tail_sway": 40, "wing_fold": 50}}
        mirrored = rig_pose.mirror_pose(pose)
        self.assertEqual(mirrored["preset"], "idle")
        self.assertEqual(mirrored["clip"], rig_pose.validate(pose)["clip"])
        self.assertEqual(mirrored["cloth"], rig_pose.validate(pose)["cloth"])
        self.assertEqual(mirrored["mesh_group_mask"], 3)
        self.assertEqual(mirrored["controls"],
                         {"head_pitch": 5.0, "head_yaw": -25.0, "spine_twist": 12.0,
                          "arm_l_swing": 10.0, "arm_r_raise": 40.0, "elbow_r": 30.0,
                          "leg_l_stride": 20.0, "knee_r": 15.0})
        self.assertEqual(mirrored["hands"],
                         {"preset_r": "fist", "curl_r": 100, "spread_l": 20, "thumb_l": -10})
        self.assertEqual(mirrored["face"], {"look_at": True, "eye_yaw": -12, "eye_pitch": 4})
        self.assertEqual(mirrored["face_expr"]["jaw_side"], -30)
        self.assertEqual(mirrored["face_expr"]["preset"], "smirk")
        self.assertEqual(mirrored["extras"], {"krill_yaw": 20, "wing_fold": 50, "tail_sway": -40})
        self.assertEqual(rig_pose.mirror_pose(mirrored), rig_pose.validate(pose))

    def test_ik_and_deep_bones(self):
        pose = {"ik": {"arm_l": {"target": [10.0, 8.5, 40.0], "roll": 12.0},
                       "leg_r": {"target": [-1.0, -9.0, 8.0], "roll": -3.5}, "pelvis_z": -6.0},
                "bones": {key("arm_upper_L"): [10.0, 20.0, 30.0],
                          key("spine_1"): [5.0, -15.0, 180.0],
                          key("finger_index_1_R"): [0.0, 0.0, 45.0],
                          key("shoulder_left"): [1.0, 2.0, 3.0]}}
        mirrored = rig_pose.mirror_pose(pose, bone_names=["shoulder_left"])
        self.assertEqual(mirrored["ik"],
                         {"arm_r": {"target": [10.0, -8.5, 40.0], "roll": -12.0},
                          "leg_l": {"target": [-1.0, 9.0, 8.0], "roll": 3.5},
                          "pelvis_z": -6.0})
        bones = mirrored["bones"]
        self.assertEqual(bones[key("arm_upper_R")], [10.0, -20.0, -30.0])
        self.assertEqual(bones[key("spine_1")], [5.0, 15.0, -180.0])
        self.assertEqual(bones[key("finger_index_1_L")], [0.0, 0.0, -45.0])
        self.assertEqual(bones[key("shoulder_right")], [1.0, -2.0, -3.0])
        self.assertNotIn(key("arm_upper_L"), bones)
        self.assertEqual(rig_pose.mirror_pose(mirrored, ["shoulder_right"]),
                         rig_pose.validate(pose))

    def test_bone_names_extend_the_lookup(self):
        custom = {key("wingtip_L_custom"): [0.0, 10.0, 0.0]}
        self.assertEqual(rig_pose.mirror_pose({"bones": custom})["bones"],
                         {key("wingtip_L_custom"): [0.0, -10.0, -0.0]})
        mirrored = rig_pose.mirror_pose({"bones": custom}, bone_names=["wingtip_L_custom"])
        self.assertEqual(mirrored["bones"], {key("wingtip_R_custom"): [0.0, -10.0, 0.0]})
        self.assertEqual(rig_pose.mirror_bone_name("Breast_L_0"), "Breast_R_0")
        self.assertEqual(rig_pose.mirror_bone_name("Hand_Left"), "Hand_Right")
        self.assertEqual(rig_pose.mirror_bone_name("spine_2"), "spine_2")
        self.assertEqual(rig_pose.mirror_bone_name("lr_bone"), "lr_bone")
        lookup = rig_pose.mirror_key_map()
        self.assertIs(lookup, rig_pose.mirror_key_map())  # cached
        self.assertEqual(lookup[key("clavicle_L")], key("clavicle_R"))
        self.assertEqual(lookup[key("ankle_R")], key("ankle_L"))
        self.assertGreater(len(lookup), 1000)
        spec = (ROOT / "packaging" / "dolly.spec").read_text(encoding="utf-8")
        self.assertIn("idle_poses.json", spec)

    def test_empty_pose_stays_empty(self):
        self.assertEqual(rig_pose.mirror_pose({}), {})
        self.assertEqual(rig_pose.mirror_pose({"preset": "idle"}), {"preset": "idle"})


class PoseLibraryTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.store = Path(self.folder.name) / "pose_library"

    def test_builtins(self):
        poses = pose_library.list_poses(self.store)
        self.assertEqual([p["name"] for p in poses],
                         ["Heroic Stance", "Action Sprint", "Guard Ready", "Casual Wave",
                          "Dramatic Look Back", "Arms Crossed"])
        self.assertEqual([p["id"] for p in poses], list(range(6)))
        for entry in poses:
            self.assertTrue(entry["builtin"])
            self.assertTrue(entry["pose"])
            self.assertLessEqual(set(entry["pose"]), set(pose_library.POSE_LAYERS))
            self.assertEqual(rig_pose.validate(entry["pose"]), entry["pose"])
        self.assertFalse(self.store.exists())  # listing never writes

    def test_save_load_delete_and_index(self):
        pose = {"preset": "idle", "mesh_group_mask": 1, "cloth": {"enabled": False},
                "clip": {"clip_id": 9, "time": 0.0, "speed": 1.0},
                "controls": {"head_yaw": 20.0}, "bones": {key("arm_upper_L"): [1.0, 2.0, 3.0]}}
        first = pose_library.save_pose("Haze\tPose\n1", pose, self.store)
        self.assertEqual((first["id"], first["name"]), (100, "Haze Pose 1"))
        self.assertEqual(set(first["pose"]), {"controls", "bones"})
        second = pose_library.save_pose("Second", {"hands": {"curl_l": 50}}, self.store)
        self.assertEqual(second["id"], 101)
        stored = json.loads((self.store / "poses.json").read_text(encoding="utf-8"))
        self.assertEqual(stored["format"], pose_library.FORMAT)
        self.assertEqual(stored["format"], 2)
        self.assertEqual([p["id"] for p in stored["poses"]], [100, 101])
        self.assertEqual(pose_library.get_pose(100, self.store)["pose"], first["pose"])
        index = (self.store / "poses.idx").read_bytes().decode("utf-8")
        lines = index.split("\n")
        self.assertEqual(lines[0], "DLYPLIB1\t1\t8")
        self.assertEqual(lines[1], "0\t1\tHeroic Stance")
        self.assertEqual(lines[7], "100\t0\tHaze Pose 1")
        self.assertEqual(lines[8], "101\t0\tSecond")
        self.assertEqual(lines[9], "")
        self.assertNotIn("\r", index)
        self.assertEqual(pose_library.unique_name("Haze Pose", self.store), "Haze Pose 2")
        removed = pose_library.delete_pose(100, self.store)
        self.assertEqual(removed["name"], "Haze Pose 1")
        self.assertEqual([p["id"] for p in pose_library.list_poses(self.store)][6:], [101])
        self.assertIn("DLYPLIB1\t1\t7", (self.store / "poses.idx").read_text(encoding="utf-8"))
        # Ids never reuse a lower free slot while a higher one is stored.
        self.assertEqual(pose_library.save_pose("Third", {"face": {"blink": 10}},
                                                self.store)["id"], 102)
        with self.assertRaises(ValueError):
            pose_library.delete_pose(100, self.store)
        with self.assertRaises(ValueError):
            pose_library.get_pose(999, self.store)

    def test_rejects_builtin_delete_and_bad_poses(self):
        for builtin in range(6):
            with self.subTest(builtin=builtin), self.assertRaises(ValueError):
                pose_library.delete_pose(builtin, self.store)
        for bad in ({}, {"preset": "idle"}, {"controls": {"head_yaw": 999.0}},
                    {"controls": {"nope": 1.0}}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                pose_library.save_pose("Bad", bad, self.store)
        with self.assertRaises(ValueError):
            pose_library.save_pose(" \t ", {"controls": {"head_yaw": 5.0}}, self.store)
        with self.assertRaises(ValueError):
            pose_library.validate_layers({"preset": "idle"})
        # 64 four-byte UTF-8 characters would be 256 bytes; clean_name caps at 255 bytes.
        wide = pose_library.clean_name("\U0001F3AC" * 64)
        self.assertLessEqual(len(wide.encode("utf-8")), 255)
        self.assertEqual(len(wide), 63)

    def test_capacity_and_corrupt_store(self):
        with mock.patch.object(pose_library, "MAX_USER_POSES", 2):
            pose_library.save_pose("A", {"controls": {"head_yaw": 5.0}}, self.store)
            pose_library.save_pose("B", {"controls": {"head_yaw": 6.0}}, self.store)
            with self.assertRaises(ValueError):
                pose_library.save_pose("C", {"controls": {"head_yaw": 7.0}}, self.store)
        (self.store / "poses.json").write_text(json.dumps({"format": 1, "poses": [
            {"id": 100, "name": "Good", "pose": {"controls": {"head_yaw": 5.0}}},
            {"id": 100, "name": "Duplicate", "pose": {"controls": {"head_yaw": 5.0}}},
            {"id": 3, "name": "Builtin id", "pose": {"controls": {"head_yaw": 5.0}}},
            {"id": 101, "name": "Bad", "pose": {"preset": "idle"}},
            "junk"]}), encoding="utf-8")
        self.assertEqual([p["name"] for p in pose_library.list_poses(self.store)][6:], ["Good"])
        (self.store / "poses.json").write_text("{not json", encoding="utf-8")
        self.assertEqual(len(pose_library.list_poses(self.store)), 6)

    def test_atomic_write_and_ensure_index(self):
        path = pose_library.ensure_index(self.store)
        self.assertEqual(path, self.store / "poses.idx")
        stamp = path.stat().st_mtime_ns
        self.assertEqual(pose_library.ensure_index(self.store), path)
        self.assertEqual(path.stat().st_mtime_ns, stamp)  # up to date: untouched
        pose_library.save_pose("Mine", {"controls": {"head_yaw": 5.0}}, self.store)
        self.assertEqual(sorted(p.name for p in self.store.iterdir()), ["poses.idx", "poses.json"])
        with mock.patch("dolly.file_ops.replace_retrying", side_effect=OSError("locked")):
            with self.assertRaises(OSError):
                pose_library.save_pose("Lost", {"controls": {"head_yaw": 9.0}}, self.store)
        # The failed write left the old library and no temporaries behind.
        self.assertEqual([p["name"] for p in pose_library.list_poses(self.store)][6:], ["Mine"])
        self.assertEqual(sorted(p.name for p in self.store.iterdir()), ["poses.idx", "poses.json"])
        with mock.patch.dict(os.environ, {"DOLLY_POSE_LIBRARY_DIR": str(self.store)}):
            self.assertEqual(pose_library.default_store_dir(), self.store)

    def test_apply_keeps_the_look(self):
        current = {"preset": "idle", "mesh_group_mask": 2, "controls": {"knee_l": 40.0},
                   "face": {"blink": 30}}
        applied = pose_library.apply_layers(current, pose_library.get_pose(4, self.store)["pose"])
        self.assertEqual(applied["preset"], "idle")
        self.assertEqual(applied["mesh_group_mask"], 2)
        self.assertNotIn("knee_l", applied["controls"])
        self.assertEqual(applied["controls"]["head_yaw"], 70.0)
        self.assertEqual(applied["face"], {"eye_yaw": 25})


class PoseLibraryV2Tests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.store = Path(self.folder.name) / "pose_library"

    def test_v1_backward_compatibility_and_upgrade_to_v2(self):
        self.store.mkdir(parents=True, exist_ok=True)
        v1_store = {
            "format": 1,
            "poses": [
                {"id": 100, "name": "Legacy Haze", "pose": {"controls": {"head_yaw": 15.0}}},
            ],
        }
        (self.store / "poses.json").write_text(json.dumps(v1_store), encoding="utf-8")
        loaded = pose_library.get_pose(100, self.store)
        self.assertEqual(loaded["name"], "Legacy Haze")
        self.assertEqual(loaded["pose"], {"controls": {"head_yaw": 15.0}})
        self.assertEqual(loaded["hero_tag"], "")
        self.assertEqual(loaded["layer_mask"], "full")
        self.assertEqual(loaded["thumbnail"], "")

        # Saving a new v2 pose upgrades poses.json to format 2 while keeping the v1 entry intact.
        created = pose_library.save_pose(
            "Haze Upper",
            {"controls": {"arm_r_raise": 90.0}},
            self.store,
            hero_tag="Hero_Haze",
            layer_mask="upper",
        )
        self.assertEqual(created["id"], 101)
        self.assertEqual(created["hero_tag"], "hero_haze")
        self.assertEqual(created["layer_mask"], "upper")
        stored = json.loads((self.store / "poses.json").read_text(encoding="utf-8"))
        self.assertEqual(stored["format"], 2)
        self.assertEqual([p["id"] for p in stored["poses"]], [100, 101])
        self.assertEqual(pose_library.get_pose(100, self.store)["name"], "Legacy Haze")

    def test_hero_tag_and_layer_mask_filtering(self):
        pose_library.save_pose("Universal Smile", {"face_expr": {"preset": "happy", "strength": 80}},
                               self.store, hero_tag="", layer_mask="face")
        pose_library.save_pose("Haze Dagger", {"controls": {"arm_r_raise": 120.0}},
                               self.store, hero_tag="hero_haze", layer_mask="upper")
        pose_library.save_pose("Abrams Charge", {"controls": {"spine_bend": 30.0}},
                               self.store, hero_tag="hero_abrams", layer_mask="full")
        pose_library.save_pose("Haze Grip", {"hands": {"preset_r": "grip"}},
                               self.store, hero_tag="hero_haze", layer_mask="hands")

        haze_with_univ = pose_library.list_poses(self.store, hero_tag="hero_haze")
        haze_names = [p["name"] for p in haze_with_univ]
        self.assertIn("Heroic Stance", haze_names)
        self.assertIn("Universal Smile", haze_names)
        self.assertIn("Haze Dagger", haze_names)
        self.assertIn("Haze Grip", haze_names)
        self.assertNotIn("Abrams Charge", haze_names)

        haze_only = pose_library.list_poses(self.store, hero_tag="hero_haze",
                                            include_universal=False)
        self.assertEqual([p["name"] for p in haze_only], ["Haze Dagger", "Haze Grip"])

        face_only = pose_library.list_poses(self.store, layer_mask="face")
        self.assertEqual([p["name"] for p in face_only], ["Universal Smile"])

        with self.assertRaises(ValueError):
            pose_library.list_poses(self.store, layer_mask="legs_only")

    def test_apply_pose_with_all_four_masks(self):
        self.assertEqual(pose_library.MASK_MODES, ("full", "upper", "face", "hands"))
        current = {
            "preset": "idle",
            "mesh_group_mask": 5,
            "cloth": {"enabled": False},
            "controls": {
                "head_yaw": 10.0,
                "spine_bend": 5.0,
                "arm_l_raise": 20.0,
                "leg_l_stride": 45.0,
                "knee_l": 35.0,
            },
            "bones": {
                key("pelvis"): [1.0, 2.0, 3.0],
                key("leg_upper_L"): [10.0, 0.0, 0.0],
                key("spine_1"): [4.0, 5.0, 6.0],
                key("arm_upper_L"): [12.0, 0.0, 0.0],
                key("hand_L"): [7.0, 8.0, 9.0],
                key("finger_index_0_L"): [20.0, 0.0, 0.0],
                key("eye_L"): [0.0, 15.0, 0.0],
            },
            "ik": {
                "arm_l": {"target": [10.0, 5.0, 40.0], "roll": 5.0},
                "leg_l": {"target": [0.0, 8.0, 2.0], "roll": -4.0},
                "pelvis_z": -6.0,
                "stretch": True,
            },
            "hands": {"preset_l": "fist", "curl_l": 90},
            "face": {"blink": 40, "smile": 10},
            "face_expr": {"preset": "focused", "strength": 50},
            "face_lr": {"cheek_l": 20},
            "extras": {"tail_curl": -30},
        }
        saved = {
            "controls": {
                "head_yaw": -35.0,
                "arm_r_raise": 130.0,
                "leg_l_stride": -20.0,
                "knee_r": 80.0,
            },
            "bones": {
                key("pelvis"): [30.0, 0.0, 0.0],
                key("leg_upper_L"): [-25.0, 0.0, 0.0],
                key("spine_2"): [15.0, -10.0, 0.0],
                key("arm_upper_R"): [40.0, 20.0, 0.0],
                key("hand_L"): [1.0, 1.0, 1.0],
                key("finger_thumb_0_R"): [33.0, 0.0, 0.0],
                key("eye_L"): [0.0, -20.0, 0.0],
                key("jaw"): [18.0, 0.0, 0.0],
            },
            "ik": {
                "arm_r": {"target": [12.0, -10.0, 50.0], "roll": 10.0},
                "leg_r": {"target": [4.0, -9.0, 1.0], "roll": 2.0},
                "pelvis_z": 12.0,
            },
            "hands": {"preset_r": "open", "spread_r": 60},
            "face": {"eye_yaw": 25},
            "face_expr": {"preset": "happy", "strength": 95},
            "face_lr": {"smile_delta": 40},
            "extras": {"wing_fold": 80},
        }

        # 1. full: replaces all pose layers, keeps preset/mesh_group_mask/cloth
        full = pose_library.apply_pose_with_mask(current, saved, "full")
        self.assertEqual(full["preset"], "idle")
        self.assertEqual(full["mesh_group_mask"], 5)
        self.assertEqual(full["cloth"]["enabled"], False)
        self.assertEqual(full["controls"], rig_pose.validate(saved)["controls"])
        self.assertEqual(full["bones"], rig_pose.validate(saved)["bones"])
        self.assertEqual(full["extras"], {"wing_fold": 80})

        # 2. upper: replaces upper controls/bones/arm IK/hands/face, keeps pelvis/leg & leg IK & extras
        upper = pose_library.apply_pose_with_mask(current, saved, "upper")
        self.assertEqual(upper["controls"]["head_yaw"], -35.0)
        self.assertEqual(upper["controls"]["arm_r_raise"], 130.0)
        self.assertNotIn("arm_l_raise", upper["controls"])
        self.assertEqual(upper["controls"]["leg_l_stride"], 45.0)
        self.assertEqual(upper["controls"]["knee_l"], 35.0)
        self.assertNotIn("knee_r", upper["controls"])
        self.assertEqual(upper["bones"][key("pelvis")], [1.0, 2.0, 3.0])
        self.assertEqual(upper["bones"][key("leg_upper_L")], [10.0, 0.0, 0.0])
        self.assertNotIn(key("spine_1"), upper["bones"])
        self.assertEqual(upper["bones"][key("spine_2")], [15.0, -10.0, 0.0])
        self.assertEqual(upper["bones"][key("arm_upper_R")], [40.0, 20.0, 0.0])
        self.assertEqual(upper["ik"]["leg_l"], current["ik"]["leg_l"])
        self.assertEqual(upper["ik"]["pelvis_z"], -6.0)
        self.assertTrue(upper["ik"]["stretch"])
        self.assertNotIn("arm_l", upper["ik"])
        self.assertEqual(upper["ik"]["arm_r"], saved["ik"]["arm_r"])
        self.assertNotIn("leg_r", upper["ik"])
        self.assertEqual(upper["extras"], {"tail_curl": -30})

        # 3. face: replaces face/face_expr/face_lr and face bones ONLY
        face = pose_library.apply_pose_with_mask(current, saved, "face")
        self.assertEqual(face["controls"], rig_pose.validate(current)["controls"])
        self.assertEqual(face["hands"], rig_pose.validate(current)["hands"])
        self.assertEqual(face["ik"], rig_pose.validate(current)["ik"])
        self.assertEqual(face["extras"], {"tail_curl": -30})
        self.assertEqual(face["face"], {"eye_yaw": 25})
        self.assertEqual(face["face_expr"], {"preset": "happy", "strength": 95})
        self.assertEqual(face["face_lr"], {"smile_delta": 40})
        self.assertEqual(face["bones"][key("eye_L")], [0.0, -20.0, 0.0])
        self.assertEqual(face["bones"][key("jaw")], [18.0, 0.0, 0.0])
        self.assertEqual(face["bones"][key("pelvis")], [1.0, 2.0, 3.0])
        self.assertEqual(face["bones"][key("hand_L")], [7.0, 8.0, 9.0])
        self.assertNotIn(key("arm_upper_R"), face["bones"])

        # 4. hands: replaces hands details & wrist/finger bones ONLY
        hands = pose_library.apply_pose_with_mask(current, saved, "hands")
        self.assertEqual(hands["controls"], rig_pose.validate(current)["controls"])
        self.assertEqual(hands["face"], rig_pose.validate(current)["face"])
        self.assertEqual(hands["face_expr"], rig_pose.validate(current)["face_expr"])
        self.assertEqual(hands["ik"], rig_pose.validate(current)["ik"])
        self.assertEqual(hands["hands"], {"preset_r": "open", "spread_r": 60})
        self.assertEqual(hands["bones"][key("hand_L")], [1.0, 1.0, 1.0])
        self.assertEqual(hands["bones"][key("finger_thumb_0_R")], [33.0, 0.0, 0.0])
        self.assertNotIn(key("finger_index_0_L"), hands["bones"])
        self.assertEqual(hands["bones"][key("pelvis")], [1.0, 2.0, 3.0])
        self.assertEqual(hands["bones"][key("eye_L")], [0.0, 15.0, 0.0])
        self.assertNotIn(key("spine_2"), hands["bones"])

        with self.assertRaises(ValueError):
            pose_library.apply_pose_with_mask(current, saved, "invalid_mask")

    def test_thumbnails_render_save_readback_and_delete(self):
        pose_a = {"controls": {"arm_r_raise": 140.0}, "hands": {"preset_r": "open"}}
        pose_b = {"controls": {"leg_l_stride": 60.0, "knee_l": 80.0},
                  "face_expr": {"preset": "shout", "strength": 90}}
        png_a = pose_library.render_placeholder_pose_thumb(pose_a, size=96)
        png_b = pose_library.render_placeholder_pose_thumb(pose_b, size=96)
        self.assertTrue(png_a.startswith(b"\x89PNG\r\n\x1a\n"))
        w, h = struct.unpack_from(">II", png_a, 16)
        self.assertEqual((w, h), (96, 96))
        self.assertNotEqual(png_a, png_b)

        # Save via directory path & via poses.json path + raw RGB buffer
        rel = pose_library.save_pose_thumbnail(self.store, 100, png_a, size=96)
        self.assertEqual(rel, "100.png")
        thumb_file = self.store / "pose_thumbs" / "100.png"
        self.assertTrue(thumb_file.is_file())
        self.assertEqual(pose_library.load_pose_thumbnail(self.store, 100), png_a)

        rgb_96 = bytes([20, 30, 50] * (96 * 96))
        rel_rgb = pose_library.save_pose_thumbnail(self.store / "poses.json", 101, rgb_96, size=96)
        self.assertEqual(rel_rgb, "101.png")
        read_rgb_png = pose_library.load_pose_thumbnail(self.store, 101)
        self.assertIsNotNone(read_rgb_png)
        self.assertTrue(read_rgb_png.startswith(b"\x89PNG\r\n\x1a\n"))
        self.assertEqual(struct.unpack_from(">II", read_rgb_png, 16), (96, 96))

        # save_pose with render_thumbnail=True stores filename and delete_pose cleans it up
        entry = pose_library.save_pose("Auto Thumb", pose_a, self.store,
                                       hero_tag="hero_haze", render_thumbnail=True)
        self.assertEqual(entry["thumbnail"], f"{entry['id']}.png")
        auto_path = pose_library.thumbnail_path(self.store, entry["thumbnail"])
        self.assertTrue(auto_path.is_file())
        self.assertEqual(pose_library.load_pose_thumbnail(self.store, entry["id"]), png_a)

        pose_library.delete_pose(entry["id"], self.store)
        self.assertFalse(auto_path.exists())

        # Reject path traversal thumbnail names
        with self.assertRaises(ValueError):
            pose_library.clean_thumbnail_name("../escape.png")
        with self.assertRaises(ValueError):
            pose_library.clean_thumbnail_name("sub/100.png")


class FilmmakerDispatchTests(unittest.TestCase):
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    place_character = anim_cases.DispatchTests.place_character
    event = staticmethod(anim_cases.DispatchTests.event)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.store = Path(folder.name)
        patcher = mock.patch.dict(os.environ, {"DOLLY_POSE_LIBRARY_DIR": folder.name})
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_actions_are_appended_after_softness(self):
        self.assertEqual(editor_wire.SANDBOX_FILMMAKER_ACTIONS,
                         ("scene_sandbox_add_three_point_rig", "scene_sandbox_rig_mirror",
                          "scene_sandbox_rig_pose_lib"))
        idx = editor_wire.EXTRA_ACTIONS.index("scene_sandbox_add_three_point_rig")
        self.assertEqual(idx, 159)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[idx:idx + 3],
                         editor_wire.SANDBOX_FILMMAKER_ACTIONS)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxAddThreePointRig) == 185", header)
        self.assertIn("SceneSandboxRigMirror) == 186", header)
        self.assertIn("SceneSandboxRigPoseLib) == 187", header)
        last_match = re.search(r"kEditorActionLast\)\s*==\s*(\d+)", header)
        self.assertIsNotNone(last_match)
        self.assertGreaterEqual(int(last_match.group(1)), 250)
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        for name in ("SceneSandboxAddThreePointRig", "SceneSandboxRigMirror",
                     "SceneSandboxRigPoseLib"):
            self.assertIn(f"action == EditorAction::{name}", source)
        doc = (ROOT / "docs" / "internal" / "SCENE_SANDBOX_WIRE.md").read_text(encoding="utf-8")
        for name in editor_wire.SANDBOX_FILMMAKER_ACTIONS:
            self.assertIn(f"`{name}`", doc)
        self.assertIn("DLYPLIB1", doc)

    def test_three_point_rig_is_one_undo_step(self):
        app = self.make_app()
        hero = self.place_character(app)
        name = app.project.objects[hero].name
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_add_three_point_rig", hero, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual(len(app.project.objects), hero + 4)
        self.assertEqual(app._scene_selected, hero)
        self.assertEqual(app.project.objects[-1].name, f"{name} Rim")
        self.assertEqual(app.status, f"Added Warm noir 3-point rig around {name}.")
        state = app.shot_history.move()
        self.assertEqual(len(state.project.objects), hero + 1)
        state = app.shot_history.move(redo=True)
        self.assertEqual(len(state.project.objects), hero + 4)
        for bad in ([3, 0, 0, 0, 0, 0, 0], [0.5, 0, 0, 0, 0, 0, 0], [0, 1, 0, 0, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_add_three_point_rig", hero, bad)
        with self.assertRaises(ValueError):  # a light is no subject
            self.dispatch(app, "scene_sandbox_add_three_point_rig", hero + 1,
                          [0, 0, 0, 0, 0, 0, 0])

    def test_mirror_is_one_undo_step(self):
        app = self.make_app()
        hero = self.place_character(app)
        name = app.project.objects[hero].name
        app.project = picks.set_rig_pose(app.project, hero, {
            "preset": "idle", "controls": {"arm_l_raise": 60.0, "head_yaw": 30.0}})
        app._mark_dirty()
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_mirror", hero, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[hero].rig_pose,
                         {"preset": "idle",
                          "controls": {"head_yaw": -30.0, "arm_r_raise": 60.0}})
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual(app.status, f"Mirrored the pose of {name}.")
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[hero].rig_pose["controls"]["arm_l_raise"], 60.0)
        app.shot_history.move(redo=True)
        # A symmetric pose mirrors onto itself: no step.
        app.project = picks.set_rig_pose(app.project, hero, {"controls": {"head_pitch": 10.0}})
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_mirror", hero, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_mirror", hero, [1, 0, 0, 0, 0, 0, 0])

    def test_pose_library_apply_save_delete(self):
        app = self.make_app()
        hero = self.place_character(app)
        name = app.project.objects[hero].name
        # Saving an unposed character only explains itself.
        self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.status, f"Pose {name} first before saving to the library.")
        self.assertFalse((self.store / "poses.json").exists())
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, [0, 3, 0, 0, 0, 0, 0])
        pose = app.project.objects[hero].rig_pose
        self.assertEqual(pose["preset"], "idle")  # the character keeps its base
        self.assertEqual(pose["controls"]["arm_r_raise"], 140.0)
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual(app.status, f"Applied 'Casual Wave' to {name}.")
        self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.status, f"Saved '{name} Pose 1' to Pose Library.")
        self.assertEqual(len(app.history_keys), steps + 1)  # the library is no undo step
        self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, [1, 0, 0, 0, 0, 0, 0])
        saved = pose_library.list_poses()[6:]
        self.assertEqual([p["name"] for p in saved], [f"{name} Pose 1", f"{name} Pose 2"])
        self.assertIn(f"100\t0\t{name} Pose 1",
                      (self.store / "poses.idx").read_text(encoding="utf-8"))
        state = app.shot_history.move()
        app.project = state.project
        self.assertNotIn("controls", app.project.objects[hero].rig_pose)
        self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, [0, 100, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[hero].rig_pose["controls"]["arm_r_raise"], 140.0)
        self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, [2, 101, 0, 0, 0, 0, 0])
        self.assertEqual(app.status, f"Removed '{name} Pose 2' from Pose Library.")
        self.assertNotIn("101\t", (self.store / "poses.idx").read_text(encoding="utf-8"))
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, [2, 0, 0, 0, 0, 0, 0])
        for bad in ([3, 0, 0, 0, 0, 0, 0], [1, 5, 0, 0, 0, 0, 0], [0, 70000, 0, 0, 0, 0, 0],
                    [0, 1.5, 0, 0, 0, 0, 0], [0, 1, 0, 0, 0, 0, 1]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_pose_lib", hero, bad)


if __name__ == "__main__":
    unittest.main()
