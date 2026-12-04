"""Stage 34: the left panel and the Anim timeline.

DLYANM01 ABI 2 keys cloth settings (in pose keys), object visibility and a
light's radius and cones (in move keys); the Anim dock's Auto-Key toggle keys
every left-panel edit at the playhead; Rig and Scene edits start from the
frame the timeline shows, so editing while scrubbed keys what is on screen.
"""
from __future__ import annotations

from dataclasses import replace
from pathlib import Path
import struct
import unittest

from dolly import anim_timeline as anim, object_picker as picks, rig_pose
from dolly.path import Project
import test_anim_timeline as anim_cases

ROOT = Path(__file__).resolve().parents[1]

CALM = {"enabled": True, "freeze": False, "tails": False, "stiffness": 0.45,
        "damping": 0.65, "gravity": 1.0, "wind": 0.0}
STORMY = {"enabled": True, "freeze": True, "tails": True, "stiffness": 0.25,
          "damping": 0.65, "gravity": 0.5, "wind": 2.0}


class WireTests(unittest.TestCase):
    def test_layout_matches_native(self):
        header = (ROOT / "native" / "include" / "dolly_anim_timeline.hpp").read_text(
            encoding="utf-8")
        self.assertEqual((anim.ABI, anim.MOVE_KEY.size, anim.BLOCK_BYTES), (4, 76, 56624))
        for text in ("kWireAbi = 4", "kFlagLoop = 1, kFlagAutoKey = 2",
                     "kMoveLight = 1, kMoveHidden = 2", "sizeof(WireMoveKey) == 76",
                     "sizeof(WireBlock) == 56624", "kRadiusMin = 16.0f, kRadiusMax = 16384.0f",
                     "kInnerConeMax = 89.0f, kOuterConeMin = 1.0f, kOuterConeMax = 89.5f"):
            self.assertIn(text, header)
        self.assertEqual((anim.FLAG_AUTOKEY, anim.MOVE_HIDDEN), (2, 2))
        self.assertEqual((anim.RADIUS_RANGE, anim.INNER_CONE_RANGE, anim.OUTER_CONE_RANGE),
                         ((16.0, 16384.0), (0.0, 89.0), (1.0, 89.5)))

    def test_cloth_rides_in_pose_keys(self):
        value = anim.validate(anim_cases.timeline(poses=[
            dict(anim_cases.pose_key(uid=3, time_s=0.0), cloth=CALM),
            anim_cases.pose_key(uid=3, time_s=1.0),
            dict(anim_cases.pose_key(uid=3, time_s=4.0), cloth=STORMY)]))
        data = anim.pack(2, value)
        # The cloth row is the payload's last row, exactly as DLYRIG01 encodes it.
        first, count = struct.unpack_from("<2I", data, anim.POSES_OFFSET + 8)
        key, *row = anim.POSE_ROW.unpack_from(data, anim.ROWS_OFFSET + (first + count - 1)
                                              * anim.POSE_ROW.size)
        self.assertEqual(key, rig_pose.CLOTH_KEY)
        self.assertEqual(tuple(row), rig_pose.encode_cloth_row(CALM))
        parsed = anim.unpack(data)["timeline"]["poses"]
        self.assertEqual([p.get("cloth") for p in parsed], [CALM, None, STORMY])
        self.assertEqual(parsed[0]["pose"], value["poses"][0]["pose"])
        # The default cloth is still a key (it is the track's value there).
        default = anim.validate(anim_cases.timeline(poses=[
            dict(anim_cases.pose_key(uid=3), cloth=dict(rig_pose.CLOTH_DEFAULTS))]))
        self.assertEqual(anim.unpack(anim.pack(2, default))["timeline"]["poses"][0]["cloth"],
                         rig_pose.CLOTH_DEFAULTS)
        for bad in ({"wind": "x"}, {"colour": 1}, [1]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                anim.validate(anim_cases.timeline(poses=[
                    dict(anim_cases.pose_key(uid=3), cloth=bad)]))

    def test_cloth_track_lerps_sliders_and_steps_switches(self):
        value = anim.validate(anim_cases.timeline(poses=[
            dict(anim_cases.pose_key(uid=3, time_s=0.0, easing="linear"), cloth=CALM),
            anim_cases.pose_key(uid=3, time_s=1.0, easing="linear"),
            dict(anim_cases.pose_key(uid=3, time_s=4.0, easing="linear"), cloth=STORMY)]))
        cloth = anim.evaluate_cloth(value, 3, 1.0)
        self.assertAlmostEqual(cloth["wind"], 0.5)
        self.assertAlmostEqual(cloth["gravity"], 0.875)
        self.assertFalse(cloth["tails"] or cloth["freeze"])
        cloth = anim.evaluate_cloth(value, 3, 2.0)
        self.assertTrue(cloth["tails"] and cloth["freeze"])
        self.assertEqual(anim.evaluate_cloth(value, 3, 9.0), STORMY)
        self.assertIsNone(anim.evaluate_cloth(value, 4, 1.0))
        self.assertEqual(anim.blend_cloth(CALM, STORMY, 0.0), CALM)
        self.assertEqual(anim.blend_cloth(CALM, STORMY, 1.0), STORMY)

    def test_visibility_and_light_shape(self):
        light = {"uid": 5, "kind": "light", "position": [0, 0, 0], "angles": [0, 0, 0],
                 "scale": 1.0, "visible": False, "intensity": 3.0, "color": [1, 1, 1],
                 "radius": 900.0, "inner_cone": 12.0, "outer_cone": 30.0}
        values = anim.move_values(light)
        self.assertEqual((values["visible"], values["radius"], values["inner_cone"],
                          values["outer_cone"]), (False, 900.0, 12.0, 30.0))
        lit = anim_cases.move_key(uid=5, time_s=0.0, easing="linear", intensity=2.0,
                                  color=[1, 1, 1], radius=100.0, inner_cone=10.0,
                                  outer_cone=20.0, visible=True)
        dark = dict(lit, time_s=2.0, radius=300.0, inner_cone=30.0, outer_cone=60.0,
                    visible=False)
        value = anim.validate(anim_cases.timeline(moves=[lit, dark]))
        sample = anim.evaluate_move(value, 5, 0.5)
        self.assertTrue(sample["visible"])
        self.assertAlmostEqual(sample["radius"], 150.0)
        self.assertAlmostEqual(sample["outer_cone"], 30.0)
        self.assertFalse(anim.evaluate_move(value, 5, 1.0)["visible"])
        parsed = anim.unpack(anim.pack(2, value))["timeline"]["moves"]
        self.assertEqual(parsed, [dict(m, softness=0.0) for m in value["moves"]])
        for bad in (dict(lit, radius=4.0), dict(lit, inner_cone=None),
                    dict(lit, outer_cone=95.0), dict(lit, visible=1),
                    anim_cases.move_key(uid=5, radius=640.0, inner_cone=1.0, outer_cone=2.0)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                anim.validate(anim_cases.timeline(moves=[bad]))

    def test_older_keys_take_the_objects_current_values(self):
        """Backward compatible JSON: a key from before ABI 2 has no visibility or
        radius; publishing it uses the object's current ones."""
        old = anim_cases.move_key(uid=5, intensity=2.0, color=[1, 0.5, 0.25])
        value = anim.validate(anim_cases.timeline(moves=[old]))
        self.assertNotIn("visible", value["moves"][0])
        objects = [{"uid": 5, "kind": "light", "visible": False, "radius": 1200.0,
                    "inner_cone": 5.0, "outer_cone": 15.0}]
        parsed = anim.unpack(anim.pack(2, value, objects))["timeline"]["moves"][0]
        self.assertEqual((parsed["visible"], parsed["radius"], parsed["inner_cone"],
                          parsed["outer_cone"]), (False, 1200.0, 5.0, 15.0))
        # Without objects the stock shape and visible stand in.
        parsed = anim.unpack(anim.pack(2, value))["timeline"]["moves"][0]
        self.assertEqual((parsed["visible"], parsed["radius"]), (True, 640.0))

    def test_autokey_header_flag(self):
        value = anim.validate(anim_cases.timeline(moves=[anim_cases.move_key()]))
        flags = struct.unpack_from("<I", anim.pack(2, value, autokey=True), 16)[0]
        self.assertEqual(flags, anim.FLAG_LOOP | anim.FLAG_AUTOKEY)
        self.assertTrue(anim.unpack(anim.pack(2, value, autokey=True))["autokey"])
        self.assertFalse(anim.unpack(anim.pack(2, {}))["autokey"])


class EditorTests(unittest.TestCase):
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    place_character = anim_cases.DispatchTests.place_character
    event = staticmethod(anim_cases.DispatchTests.event)

    def place_light(self, app):
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        return len(app.project.objects) - 1

    def seek(self, app, time_s):
        self.dispatch(app, "scene_anim_timeline", 0, [1, time_s, 0, 0, 0, 0, 0])

    def test_autokey_toggle_is_session_state(self):
        app = self.make_app()
        self.place_light(app)
        before = len(app.history_keys)
        self.dispatch(app, "scene_anim_timeline", 0, [3, 1, 0, 0, 0, 0, 0])
        self.assertTrue(app._anim_autokey_enabled)
        self.assertIn("Auto-Key on", app.status)
        self.assertEqual(len(app.history_keys), before)  # never an Undo step
        self.dispatch(app, "scene_anim_timeline", 0, [3, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app._anim_autokey_enabled)
        for bad in ([3, 2, 0, 0, 0, 0, 0], [3, 1, 1, 0, 0, 0, 0], [4, 0, 0, 0, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_timeline", 0, bad)

    def test_autokey_keys_unkeyed_objects_at_the_playhead(self):
        app = self.make_app()
        light = self.place_light(app)
        hero = self.place_character(app)
        # Off: an edit of an unkeyed object keys nothing.
        self.dispatch(app, "scene_sandbox_set_intensity", light, [5, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.anim_timeline)
        self.dispatch(app, "scene_anim_timeline", 0, [3, 1, 0, 0, 0, 0, 0])
        self.seek(app, 2.5)
        before = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_set_radius", light, [900, 0, 0, 0, 0, 0, 0])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual([(m["uid"], m["time_s"], m["radius"]) for m in moves],
                         [(app.project.objects[light].uid, 2.5, 900.0)])
        self.assertEqual(len(app.history_keys), before + 1)  # the edit and its key: one step
        # A rig edit keys the character's pose at the playhead.
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, 30, 0, 0, 0, 0, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual([(p["time_s"], p["pose"]["controls"]["head_yaw"]) for p in poses],
                         [(2.5, 30.0)])
        self.assertNotIn("cloth", poses[0])
        # A cloth edit with Auto-Key on starts the cloth track.
        self.dispatch(app, "scene_sandbox_rig_cloth", hero, [1, 0.45, 0.65, 0.55, 1.5, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual(len(poses), 1)
        self.assertEqual(poses[0]["cloth"]["wind"], 1.5)
        # Undo takes the cloth edit and its key back together.
        state = app.shot_history.move()
        self.assertNotIn("cloth", state.project.anim_timeline["poses"][0])

    def test_light_shape_and_visibility_rekey_a_keyed_light(self):
        app = self.make_app()
        light = self.place_light(app)
        self.dispatch(app, "scene_anim_move_key", light, [0, 0.0, 0, 0, 0, 0, 0])
        self.seek(app, 3.0)
        self.dispatch(app, "scene_sandbox_set_cone", light, [10, 50, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_set_flags", light, [0, 0, 0, 0, 0, 0, 0])
        moves = sorted(app.project.anim_timeline["moves"], key=lambda m: m["time_s"])
        self.assertEqual([m["time_s"] for m in moves], [0.0, 3.0])
        self.assertEqual((moves[1]["inner_cone"], moves[1]["outer_cone"], moves[1]["visible"]),
                         (10.0, 50.0, False))
        self.assertTrue(moves[0]["visible"])
        # The switch steps at the middle (1.5 s).
        timeline, uid = app.project.anim_timeline, moves[0]["uid"]
        self.assertTrue(anim.evaluate_move(timeline, uid, 1.4)["visible"])
        self.assertFalse(anim.evaluate_move(timeline, uid, 1.6)["visible"])

    def test_cloth_edit_rekeys_a_cloth_track_and_the_cloth_diamond(self):
        app = self.make_app()
        hero = self.place_character(app)
        uid = app.project.objects[hero].uid
        # The Cloth diamond (pose[2] == 1) keys the pose with its cloth.
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 1, 0, 0, 0, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual(poses[0]["cloth"], rig_pose.CLOTH_DEFAULTS)
        self.assertIn("Keyed the cloth", app.status)
        self.seek(app, 2.0)
        self.dispatch(app, "scene_sandbox_rig_cloth", hero, [1, 0.45, 0.65, 0.55, 1.8, 0])
        poses = sorted(app.project.anim_timeline["poses"], key=lambda p: p["time_s"])
        self.assertEqual([(p["time_s"], p["cloth"]["wind"]) for p in poses],
                         [(0.0, 0.5), (2.0, 1.8)])
        # A plain pose capture keeps riding the cloth track.
        self.seek(app, 4.0)
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 4.0, 0, 0, 0, 0, 0])
        poses = sorted(app.project.anim_timeline["poses"], key=lambda p: p["time_s"])
        self.assertEqual(poses[2]["cloth"]["wind"], 1.8)
        self.assertEqual(anim.evaluate_cloth(app.project.anim_timeline, uid, 1.0)["wind"],
                         anim.blend_cloth(poses[0]["cloth"], poses[1]["cloth"],
                                          anim.ease("smooth", 0.5))["wind"])
        for bad in ([0, 1.0, 2, 0, 0, 0, 0], [0, 1.0, 1, 1, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_pose_key", hero, bad)
        light = self.place_light(app)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_move_key", light, [0, 1.0, 1, 0, 0, 0, 0])

    def test_editing_while_scrubbed_starts_from_the_shown_pose(self):
        """A rig edit between two keys changes what is on screen: the other
        controls keep their interpolated values instead of the stored base."""
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, 40, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 0, 0, 0, 0, 0])
        self.seek(app, 4.0)
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, 0, 0, 0, 0, 0, 0])
        for key in app.project.anim_timeline["poses"]:
            key["easing"] = "linear"
        self.seek(app, 2.0)
        # Shown at 2 s: head_yaw 20. Edit another control there.
        self.dispatch(app, "scene_sandbox_rig_control", hero, [2, 15, 0, 0, 0, 0, 0])
        name = rig_pose.CONTROL_IDS[2]
        poses = sorted(app.project.anim_timeline["poses"], key=lambda p: p["time_s"])
        self.assertEqual([p["time_s"] for p in poses], [0.0, 2.0, 4.0])
        self.assertAlmostEqual(poses[1]["pose"]["controls"]["head_yaw"], 20.0, places=3)
        self.assertEqual(poses[1]["pose"]["controls"][name], 15.0)

    def test_publication_carries_autokey(self):
        from dolly.gui import DollyApp
        from types import SimpleNamespace
        project = picks.place_light(Project(name="Auto"), "spot", [0, 0, 0], name="Spot")
        calls = []
        stub = SimpleNamespace(
            project=project, _scene_selected=0, _vpk_thumbs_warmed=True, _anim_playhead=0.0,
            _anim_autokey_enabled=True, scene_mode=SimpleNamespace(get=lambda: "objects"),
            controller=SimpleNamespace(set_native_scene_sandbox=lambda objects, **kw: calls.append(kw)))
        DollyApp._push_scene_sandbox(stub)
        self.assertTrue(calls[0]["anim_autokey"])

    def test_native_actions_accept_the_new_ops(self):
        source = (ROOT / "native" / "src" / "dolly_anim_timeline.cpp").read_text(encoding="utf-8")
        self.assertIn("op == 2 || op == 3", source)
        self.assertIn("kind == 2 ? pose[2] == 0.0 || pose[2] == 1.0", source)

    def test_editing_light_property_between_move_keys_preserves_other_properties(self):
        """Editing radius or visible while scrubbed between move keys keeps
        the interpolated position/intensity instead of teleporting back to
        stored base values; cast_shadows does not key."""
        app = self.make_app()
        light = self.place_light(app)
        self.dispatch(app, "scene_sandbox_transform", light, [0, 0, 100, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_set_intensity", light, [1.0])
        self.dispatch(app, "scene_sandbox_set_radius", light, [500.0])
        self.dispatch(app, "scene_anim_move_key", light, [0, 0.0, 0, 0, 0, 0, 0])
        self.seek(app, 2.0)
        self.dispatch(app, "scene_sandbox_transform", light, [200, 0, 100, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_set_intensity", light, [9.0])
        self.dispatch(app, "scene_sandbox_set_radius", light, [1300.0])
        for key in app.project.anim_timeline["moves"]:
            key["easing"] = "linear"
        # Scrub to t = 1.0 (shown: pos=[100,0,100], intensity=5.0, radius=900.0)
        self.seek(app, 1.0)
        # Toggling cast_shadows alone must NOT add a move key at 1.0 s.
        self.dispatch(app, "scene_sandbox_set_flags", light, [1 | 0])  # visible=True, shadows=False
        self.assertEqual([m["time_s"] for m in app.project.anim_timeline["moves"]], [0.0, 2.0])
        # Editing radius at t = 1.0 must preserve interpolated pos=[100,0,100] & intensity=5.0.
        self.dispatch(app, "scene_sandbox_set_radius", light, [777.0])
        moves = sorted(app.project.anim_timeline["moves"], key=lambda m: m["time_s"])
        self.assertEqual([m["time_s"] for m in moves], [0.0, 1.0, 2.0])
        self.assertAlmostEqual(moves[1]["position"][0], 100.0, places=3)
        self.assertAlmostEqual(moves[1]["intensity"], 5.0, places=3)
        self.assertAlmostEqual(moves[1]["radius"], 777.0, places=3)

    def test_cloth_edit_off_autokey_and_cloth_only_gold_diamond_removal(self):
        """A cloth edit with Auto-Key off does not pollute a non-cloth pose
        track; clicking a gold cloth diamond removes only cloth."""
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, 30, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 0, 0, 0, 0, 0])
        self.seek(app, 2.0)
        # Auto-Key is off and no cloth track exists -> editing cloth must not add a pose key at 2.0.
        self.dispatch(app, "scene_sandbox_rig_cloth", hero, [1, 0.6, 0.7, 0.55, 1.2, 0])
        self.assertEqual([p["time_s"] for p in app.project.anim_timeline["poses"]], [0.0])
        # Key cloth at 0.0 s (same key as head_yaw=30), then remove cloth only (op 3, pose[2]=1).
        self.seek(app, 0.0)
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 1, 0, 0, 0, 0])
        self.assertIn("cloth", app.project.anim_timeline["poses"][0])
        self.dispatch(app, "scene_anim_pose_key", hero, [3, 0.0, 1, 0, 0, 0, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual(len(poses), 1)
        self.assertNotIn("cloth", poses[0])
        self.assertEqual(poses[0]["pose"]["controls"]["head_yaw"], 30.0)

    def test_float32_playhead_rounding_at_timeline_end(self):
        """Float32 duration rounding (e.g. 1.1f) is accepted by playhead sync."""
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [0, 1.1, 0, 0, 0, 0, 0])
        # float(1.1f) == 1.100000023841858 > 1.1
        self.dispatch(app, "scene_anim_timeline", 0, [1, 1.100000023841858, 0, 0, 0, 0, 0])
        self.assertEqual(app._anim_playhead, 1.1)


if __name__ == "__main__":
    unittest.main()
