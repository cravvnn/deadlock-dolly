"""Animation timeline (DLYANM01): validation, editing, the wire block, the
project JSON, the dock's editor actions with Undo, and the evaluator mirror."""
from __future__ import annotations

import math
from pathlib import Path
import re
import struct
import unittest

from dolly import anim_timeline as anim, editor_wire, object_wire, rig_pose
from dolly.path import ANIM_FORMAT_VERSION, LATEST_FORMAT_VERSION, Project
import test_rig_appearance as appearance

ROOT = Path(__file__).resolve().parents[1]
NAN = float("nan")
SPINE = f"{rig_pose.bone_key('spine_1'):08x}"
INF = float("inf")


def timeline(**extra):
    value = {"duration_s": 10.0, "loop": True}
    value.update(extra)
    return value


def strip(uid=7, clip_id=0x1001, start=0.0, length=1.0, **extra):
    return {"uid": uid, "clip_id": clip_id, "start_s": start, "duration_s": length, **extra}


def pose_key(uid=7, time_s=1.0, easing="smooth", pose=None):
    return {"uid": uid, "time_s": time_s, "easing": easing,
            "pose": pose if pose is not None else {"controls": {"head_yaw": 30.0}}}


def move_key(uid=9, time_s=0.0, easing="smooth", position=(0, 0, 0), angles=(0, 0, 0),
             scale=1.0, **light):
    return {"uid": uid, "time_s": time_s, "easing": easing, "position": list(position),
            "angles": list(angles), "scale": scale, **light}


class LayoutTests(unittest.TestCase):
    def test_block_layout_matches_native(self):
        self.assertEqual(anim.HEADER.size, 48)
        self.assertEqual(anim.STRIP.size, 28)
        self.assertEqual(anim.POSE_KEY.size, 20)
        self.assertEqual(anim.MOVE_KEY.size, 76)
        self.assertEqual(anim.POSE_ROW.size, 16)
        self.assertEqual(anim.BLOCK_BYTES, 56624)
        self.assertEqual(anim.ROWS_OFFSET, 48 + 64 * 28 + 128 * 20 + 256 * 76)
        header = (ROOT / "native" / "include" / "dolly_anim_timeline.hpp").read_text(
            encoding="utf-8")
        self.assertIn('sizeof(WireBlock) == 56624', header)
        self.assertIn('sizeof(WireMoveKey) == 76', header)
        self.assertIn('kWireAbi = 4', header)
        self.assertIn('kWireAbiPresets = 3', header)
        self.assertIn('kEasingBezier = 0x80000000u', header)
        self.assertEqual((anim.ABI, anim.ABI_PRESETS, anim.EASING_BEZIER), (4, 3, 0x80000000))
        self.assertIn('kFlagAutoKey = 2', header)
        self.assertIn('kMoveHidden = 2', header)
        self.assertIn("kMaxStrips = 64", header)
        self.assertIn("kMaxPoseKeys = 128", header)
        self.assertIn("kMaxMoveKeys = 256", header)
        self.assertIn("kMaxPoseRows = 2048", header)

    def test_page_follows_the_rig_page_and_ends_the_mapping(self):
        from dolly import native_bridge
        self.assertEqual(object_wire.SCENE_ANIM_OFFSET, 2203648)
        self.assertEqual(object_wire.SCENE_ANIM_PAGE_BYTES, 65536)
        self.assertEqual(object_wire.SCENE_ANIM_WAVE_OFFSET, 2269184)
        self.assertEqual(object_wire.SCENE_ANIM_WAVE_PAGE_BYTES, 8192)
        self.assertEqual(object_wire.SCENE_ANIM_MAPPING_BYTES, 2277376)
        # The 4 KiB Stage Collab page (DLYPER01), 16 KiB live FX filter page
        # (DLYFXF01), 16 KiB Stage FX multi-CP page (DLYFX002), and 16 KiB
        # Stage Constraints page (DLYCON01) follow.
        self.assertEqual(object_wire.SCENE_COLLAB_OFFSET, 2277376)
        self.assertEqual(object_wire.SCENE_FX_FILTER_MAPPING_BYTES, 2297856)
        self.assertEqual(object_wire.SCENE_FX_CP_MAPPING_BYTES, 2314240)
        self.assertEqual(native_bridge.MAPPING_BYTES, 2531328)
        protocol = (ROOT / "native" / "include" / "dolly_protocol.hpp").read_text(
            encoding="utf-8")
        self.assertIn("kEditorSceneAnimOffset = kEditorSceneRigOffset + kEditorSceneRigPageBytes",
                      protocol)
        self.assertIn("kEditorSceneAnimPageBytes = 65536", protocol)

    def test_actions_are_appended_after_the_appearance_actions(self):
        self.assertEqual(editor_wire.SANDBOX_ANIM_ACTIONS,
                         ("scene_anim_timeline", "scene_anim_clip", "scene_anim_pose_key",
                          "scene_anim_move_key"))
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-108:-104], editor_wire.SANDBOX_ANIM_ACTIONS)
        # Light softness (184) follows the Anim actions, then the filmmaker pack.
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-104:-103], editor_wire.SANDBOX_LIGHT_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-103:-100], editor_wire.SANDBOX_FILMMAKER_ACTIONS)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        for name, number in (("SceneAnimTimeline", 180), ("SceneAnimClip", 181),
                             ("SceneAnimPoseKey", 182), ("SceneAnimMoveKey", 183),
                             ("SceneSandboxSetSoftness", 184)):
            self.assertIn(f"{name}) == {number}", header)
        self.assertIn("kEditorActionLast) == 287", header)

    def test_every_native_timeline_send_puts_the_time_in_the_pose(self):
        # scene_anim_timeline carries value 0 and the op's value in pose[1]
        # (_scene_anim_timeline refuses anything else): the Curves scrub
        # commit and the Stage Stop / Space stop must match the Anim dock.
        sends = re.compile(
            r"(?:d\.send|editor_enqueue)\(EditorAction::SceneAnimTimeline,\s*([^,]+),\s*&(\w+)\)")
        for name in ("dolly_curve_panel.cpp", "dolly_anim_panel.cpp"):
            source = (ROOT / "native" / "src" / name).read_text(encoding="utf-8")
            found = sends.findall(source)
            self.assertTrue(found, name)
            for value, pose in found:
                with self.subTest(file=name, value=value, pose=pose):
                    self.assertIn(value.strip(), ("0", "0.0"))
        curve = (ROOT / "native" / "src" / "dolly_curve_panel.cpp").read_text(encoding="utf-8")
        # The playhead sends (op 1) that are not a rewind to 0 clamp their time
        # into [0, duration] so Replay/long-shot scrubs never exceed the timeline.
        self.assertIn("void send_anim_playhead(RailDesignState& d, double time_s)", curve)
        self.assertGreaterEqual(curve.count("send_anim_playhead(d, std::clamp("), 4)
        self.assertEqual(curve.count("p[1] = anim_t;"), 1)
        self.assertEqual(curve.count("send_anim_playhead(d, t);"), 1)


class ValidationTests(unittest.TestCase):
    def test_empty_is_omitted(self):
        self.assertEqual(anim.validate(None), {})
        self.assertEqual(anim.validate({}), {})
        # Settings alone hold no track.
        self.assertEqual(anim.validate({"duration_s": 20.0, "loop": False}), {})

    def test_normalizes_and_defaults(self):
        value = anim.validate({"clips": [strip()], "moves": [move_key()]})
        self.assertEqual(value["duration_s"], 15.0)
        self.assertTrue(value["loop"])
        clip = value["clips"][0]
        self.assertEqual((clip["trim_in_s"], clip["speed"], clip["loop"], clip["in_place"]),
                         (0.0, 1.0, True, True))
        self.assertNotIn("poses", value)

    def test_rejects_bad_values(self):
        bad = [
            {"duration_s": 0.5, "clips": [strip()]},
            {"duration_s": 301, "clips": [strip()]},
            {"duration_s": NAN, "clips": [strip()]},
            {"clips": [strip(uid=0)]},
            {"clips": [strip(clip_id=0)]},
            {"clips": [strip(start=NAN)]},
            {"clips": [strip(start=-1)]},
            {"clips": [strip(length=0.01)]},
            {"clips": [strip(speed=9.0)]},
            {"clips": [strip(trim_in_s=-0.5)]},
            {"clips": [strip(loop=1)]},
            {"clips": [dict(strip(), extra=1)]},
            {"poses": [pose_key(time_s=INF)]},
            {"poses": [pose_key(easing="bounce")]},
            {"poses": [pose_key(pose={"preset": "idle"})]},
            {"poses": [pose_key(), pose_key()]},  # two keys at one time
            {"moves": [move_key(position=(2e6, 0, 0))]},
            {"moves": [move_key(scale=0)]},
            {"moves": [move_key(intensity=1.0)]},  # intensity without color
            {"moves": [move_key(intensity=-1.0, color=[1, 1, 1])]},
            {"moves": [move_key(intensity=1.0, color=[2, 1, 1])]},
            {"clips": "nope"},
            {"tracks": []},
        ]
        for value in bad:
            with self.subTest(value=value), self.assertRaises(ValueError):
                anim.validate(value)

    def test_overflow_is_rejected(self):
        with self.assertRaises(ValueError):
            anim.validate({"clips": [strip(start=i * 0.01) for i in range(anim.MAX_STRIPS + 1)]})
        with self.assertRaises(ValueError):
            anim.validate({"moves": [move_key(time_s=i * 0.01)
                                     for i in range(anim.MAX_MOVE_KEYS + 1)]})
        timeline_value = {}
        for index in range(anim.MAX_STRIPS):
            timeline_value, _ = anim.add_strip(timeline_value, 7, 0x10, index * 0.1, 1.0)
        with self.assertRaises(ValueError):
            anim.add_strip(timeline_value, 7, 0x10, 0.0, 1.0)


class EditingTests(unittest.TestCase):
    def test_add_update_delete_strip(self):
        value, index = anim.add_strip({}, 7, 0x1001, 0.5, 2.0, speed=1.5, loop=False)
        self.assertEqual(index, 0)
        self.assertEqual(value["clips"][0]["speed"], 1.5)
        value = anim.update_strip(value, 0, start=1.0, trim_in=0.25)
        self.assertEqual((value["clips"][0]["start_s"], value["clips"][0]["trim_in_s"]),
                         (1.0, 0.25))
        self.assertEqual(anim.delete_strip(value, 0), {})
        with self.assertRaises(ValueError):
            anim.update_strip(value, 3, start=1.0)

    def test_settings_on_an_empty_timeline_stay_empty(self):
        self.assertEqual(anim.set_duration({}, 20.0), {})
        value, _ = anim.add_strip({}, 7, 0x1001, 0.0, 1.0)
        self.assertEqual(anim.set_duration(value, 20.0)["duration_s"], 20.0)
        self.assertFalse(anim.set_loop(value, False)["loop"])

    def test_capture_replaces_a_key_at_the_same_time(self):
        value, first = anim.capture_pose({}, 7, 1.0, {"controls": {"head_yaw": 10.0}})
        value = anim.set_key_easing(value, "poses", first, "step")
        value, again = anim.capture_pose(value, 7, 1.0004, {"controls": {"head_yaw": 20.0},
                                                            "preset": "idle"})
        self.assertEqual(first, again)
        self.assertEqual(len(value["poses"]), 1)
        self.assertEqual(value["poses"][0]["easing"], "step")
        # Only the pose layers are kept (no preset, clip, cloth, bodygroups).
        self.assertEqual(value["poses"][0]["pose"], {"controls": {"head_yaw": 20.0}})

    def test_light_move_key_carries_intensity_and_color(self):
        light = {"uid": 3, "kind": "light", "position": [1, 2, 3], "angles": [0, 90, 0],
                 "scale": 1.0, "intensity": 4.0, "color": [1.0, 0.5, 0.25]}
        value, _ = anim.capture_move({}, 3, 2.0, light)
        key = value["moves"][0]
        self.assertEqual(key["intensity"], 4.0)
        self.assertEqual(key["color"], [1.0, 0.5, 0.25])
        prop = {"uid": 4, "kind": "prop", "position": [0, 0, 0], "angles": [0, 0, 0]}
        value, _ = anim.capture_move(value, 4, 2.0, prop)
        self.assertNotIn("intensity", value["moves"][1])

    def test_playback_ends_at_the_longest_animation(self):
        self.assertEqual(anim.content_end({}), 0.0)
        self.assertEqual(anim.playback_end({}), anim.DURATION_DEFAULT)
        value, _ = anim.add_strip({}, 7, 0x1001, 0.2, 1.6)
        self.assertTrue(math.isclose(anim.content_end(value), 1.8))
        self.assertTrue(math.isclose(anim.playback_end(value), 1.8))
        value, _ = anim.capture_pose(value, 7, 2.4, {"controls": {"head_yaw": 10.0}})
        value, _ = anim.capture_move(value, 4, 0.9, {"uid": 4})
        self.assertTrue(math.isclose(anim.playback_end(value), 2.4))
        value, _ = anim.capture_move(value, 4, 3.25, {"uid": 4})
        self.assertTrue(math.isclose(anim.playback_end(value), 3.25))
        # A lone key at 0.00 s plays the whole duration.
        lone, _ = anim.capture_move({}, 4, 0.0, {"uid": 4})
        self.assertEqual(anim.content_end(lone), 0.0)
        self.assertEqual(anim.playback_end(anim.set_duration(lone, 6.0)), 6.0)

    def test_set_key_value_clamps_by_channel(self):
        timeline = {"moves": [{"uid": 3, "time_s": 0.0, "easing": "smooth",
                               "position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0],
                               "scale": 1.0}]}
        timeline = anim.validate(timeline)
        edited = anim.set_key_value(timeline, "moves", 0, 6, 50.0)
        self.assertEqual(edited["moves"][0]["scale"], anim.SCALE_RANGE[1])
        edited = anim.set_key_value(timeline, "moves", 0, 4, -45.0)
        self.assertEqual(edited["moves"][0]["angles"][1], -45.0)
        self.assertEqual(timeline["moves"][0]["angles"][1], 0.0)  # the input is untouched
        with self.assertRaises(ValueError):
            anim.set_key_value(timeline, "moves", 0, 7, 1.0)  # not a light key
        with self.assertRaises(ValueError):
            anim.set_key_value(timeline, "moves", 0, 15, 1.0)
        with self.assertRaises(ValueError):
            anim.set_key_value(timeline, "moves", 0, 0, float("nan"))
        self.assertEqual(len(anim.MOVE_CHANNELS), 15)
        self.assertEqual(len(anim.FACE_CURVE_DETAILS), 9)
        self.assertEqual(len(anim.FACE_LR_CURVE_DETAILS), 8)
        pose_tl = anim.validate({
            "duration_s": 4.0,
            "poses": [{"uid": 4, "time_s": 1.0, "pose": {"face": {"smile": 20}}}],
        })
        lr_idx = rig_pose.DETAIL_IDS.index("smile_delta")
        lr_edited = anim.set_key_value(pose_tl, "poses", 0, lr_idx, 55.0)
        self.assertEqual(lr_edited["poses"][0]["pose"]["face_lr"]["smile_delta"], 55)

    def test_retime_refuses_a_twin_and_prune_drops_gone_objects(self):
        value, _ = anim.capture_move({}, 4, 0.0, {"uid": 4})
        value, second = anim.capture_move(value, 4, 2.0, {"uid": 4})
        with self.assertRaises(ValueError):
            anim.retime_key(value, "moves", second, 0.0)
        value = anim.retime_key(value, "moves", second, 3.0)
        self.assertEqual(value["moves"][second]["time_s"], 3.0)
        self.assertEqual(anim.prune(value, [{"uid": 5}]), {})
        self.assertEqual(anim.prune(value, [{"uid": 4}]), value)
        # Character tracks need the object to still be a character.
        poses, _ = anim.capture_pose({}, 6, 1.0, {"controls": {"head_yaw": 5.0}})
        self.assertEqual(anim.prune(poses, [{"uid": 6}]), {})
        self.assertEqual(anim.prune(poses, [{"uid": 6, "is_character": True}]), poses)


class WireTests(unittest.TestCase):
    def full(self):
        return anim.validate({
            "duration_s": 12.5, "loop": False,
            "clips": [strip(start=0.5, length=2.0, trim_in_s=0.25, speed=1.5, in_place=False)],
            "poses": [pose_key(pose={"controls": {"head_yaw": 30.0},
                                     "bones": {SPINE: [10.0, 0.0, 0.0]}})],
            "moves": [move_key(uid=9, time_s=2.0, easing="step", position=(10, 20, 30),
                               angles=(0, 90, 0), scale=1.5, intensity=4.0,
                               color=[1.0, 0.5, 0.25])]})

    def test_round_trip(self):
        value = self.full()
        data = anim.pack(6, value, playhead=3.25)
        self.assertEqual(len(data), anim.BLOCK_BYTES)
        self.assertEqual(data[:8], b"DLYANM01")
        parsed = anim.unpack(data)
        self.assertEqual(parsed["sequence"], 6)
        self.assertEqual(parsed["playhead"], 3.25)
        self.assertEqual(parsed["timeline"]["clips"], value["clips"])
        # Unpacking spells out what the key left to the defaults.
        self.assertEqual(parsed["timeline"]["moves"],
                         [dict(value["moves"][0], visible=True, radius=640.0, inner_cone=22.0,
                               outer_cone=42.0, softness=0.0)])
        self.assertEqual(parsed["timeline"]["poses"][0]["pose"]["controls"], {"head_yaw": 30.0})
        self.assertNotIn("cloth", parsed["timeline"]["poses"][0])
        self.assertFalse(parsed["timeline"]["loop"])
        self.assertFalse(parsed["autokey"])
        self.assertTrue(anim.unpack(anim.pack(6, value, autokey=True))["autokey"])

    def test_playhead_is_clamped_and_empty_publishes_a_valid_block(self):
        data = anim.pack(2, self.full(), playhead=99.0)
        self.assertEqual(struct.unpack_from("<f", data, 44)[0], 12.5)
        empty = anim.unpack(anim.pack(2, {}))
        self.assertEqual(empty["timeline"], {})
        self.assertIsNone(anim.unpack(bytes(anim.BLOCK_BYTES)))
        with self.assertRaises(ValueError):
            anim.pack(2, self.full(), playhead=NAN)
        with self.assertRaises(ValueError):
            anim.pack(-1, {})

    def test_rows_of_removed_objects_are_dropped(self):
        data = anim.pack(2, self.full(), [{"uid": 7}])
        parsed = anim.unpack(data)["timeline"]
        self.assertNotIn("moves", parsed)
        self.assertEqual(len(parsed["clips"]), 1)

    def test_bad_headers_reject(self):
        good = bytearray(anim.pack(2, self.full()))
        for offset, value in ((8, struct.pack("<I", 3)), (12, struct.pack("<I", 1)),
                              (16, struct.pack("<I", 4)), (20, struct.pack("<I", 65)),
                              (40, struct.pack("<f", 0.5)), (44, struct.pack("<f", NAN))):
            data = bytearray(good)
            data[offset:offset + len(value)] = value
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                anim.unpack(bytes(data))


class ProjectJsonTests(unittest.TestCase):
    def test_saved_only_when_present(self):
        self.assertGreaterEqual(LATEST_FORMAT_VERSION, ANIM_FORMAT_VERSION)
        self.assertEqual(ANIM_FORMAT_VERSION, 17)
        plain = Project(name="Plain").to_dict()
        self.assertNotIn("anim_timeline", plain)
        value, _ = anim.add_strip({}, 7, 0x1001, 0.0, 1.0)
        project = Project(name="Shot", anim_timeline=value)
        data = project.to_dict()
        self.assertEqual(data["version"], 17)
        self.assertEqual(data["anim_timeline"], value)
        self.assertEqual(Project.from_dict(data).anim_timeline, value)

    def test_older_files_load_with_no_timeline(self):
        # A project with no timeline still saves at its older version.
        data = Project(name="Old").to_dict()
        self.assertLess(data["version"], ANIM_FORMAT_VERSION)
        self.assertEqual(Project.from_dict(data).anim_timeline, {})

    def test_a_timeline_in_an_older_file_or_a_bad_timeline_is_rejected(self):
        value, _ = anim.add_strip({}, 7, 0x1001, 0.0, 1.0)
        data = Project(name="Old").to_dict()
        data["anim_timeline"] = value
        with self.assertRaises(ValueError):
            Project.from_dict(data)
        data = Project(name="Shot", anim_timeline=value).to_dict()
        data["anim_timeline"]["clips"][0]["speed"] = NAN
        with self.assertRaises(ValueError):
            Project.from_dict(data)


class EvaluatorTests(unittest.TestCase):
    def test_easing_and_angle_path(self):
        self.assertEqual(anim.ease("linear", 0.25), 0.25)
        self.assertAlmostEqual(anim.ease("smooth", 0.25), 0.15625)
        self.assertEqual(anim.ease("step", 0.99), 0.0)
        self.assertEqual(anim.ease("step", 1.0), 1.0)
        self.assertEqual(anim.ease("linear", NAN), 0.0)
        self.assertAlmostEqual(anim.lerp_angle(170, -170, 0.5), 180.0)
        self.assertAlmostEqual(anim.lerp_angle(10, 350, 0.5), 0.0)
        self.assertAlmostEqual(anim.wrap_time(12.5, 10.0, True), 2.5)
        self.assertAlmostEqual(anim.wrap_time(12.5, 10.0, False), 10.0)
        # End holds the end with Loop on; only times past it wrap.
        self.assertEqual(anim.seek_time(10.0, 10.0, True), 10.0)
        self.assertEqual(anim.seek_time(0.0, 10.0, True), 0.0)
        self.assertAlmostEqual(anim.seek_time(12.5, 10.0, True), 2.5)
        self.assertEqual(anim.seek_time(NAN, 10.0, True), 0.0)

    def test_crossfade(self):
        value = anim.validate({"clips": [strip(clip_id=100, length=1.0),
                                         strip(clip_id=200, start=0.6, length=2.0,
                                               trim_in_s=0.5, speed=2.0)]})
        self.assertEqual(len(anim.clip_layers(value, 7, 0.3)), 1)
        (a, _ta, wa), (b, tb, wb) = anim.clip_layers(value, 7, 0.8)
        self.assertEqual((a["clip_id"], b["clip_id"]), (100, 200))
        self.assertAlmostEqual(wa, 0.5)
        self.assertAlmostEqual(wb, 0.5)
        self.assertAlmostEqual(tb, 0.5 + 0.2 * 2.0)
        (only,) = anim.clip_layers(value, 7, 1.5)
        self.assertEqual(only[0]["clip_id"], 200)
        # Hold forward: past the last strip its final frame holds.
        ((held, held_time, held_weight),) = anim.clip_layers(value, 7, 3.0)
        self.assertEqual((held["clip_id"], held_weight), (200, 1.0))
        self.assertAlmostEqual(held_time, 0.5 + 2.0 * 2.0, places=3)
        self.assertEqual(anim.clip_layers(value, 8, 3.0), [])

    def test_wave0_six_active_clips_and_additive_ref_wire(self):
        """B07/B08: up to 6 overlapping strips survive clip_layers and additive_ref round-trips on wire."""
        clips = [
            strip(clip_id=100, start=0.0, length=4.0),
            strip(clip_id=200, start=0.2, length=3.0, mask="upper", additive=True, additive_ref="clip_first_frame", weight=0.75),
            strip(clip_id=300, start=0.4, length=3.0, mask="head", additive=True, additive_ref="identity", weight=0.5),
            strip(clip_id=400, start=0.6, length=3.0, mask="arms", weight=0.8),
        ]
        tl = anim.validate({"duration_s": 5.0, "clips": clips})
        layers = anim.clip_layers(tl, 7, 1.5)
        self.assertEqual([item[0]["clip_id"] for item in layers], [100, 200, 300, 400])
        packed = anim.pack(2, tl)
        unpacked = anim.unpack(packed)
        self.assertEqual(unpacked["timeline"]["clips"][1]["additive_ref"], "clip_first_frame")
        self.assertEqual(unpacked["timeline"]["clips"][2]["additive_ref"], "identity")
        self.assertNotIn("additive_ref", unpacked["timeline"]["clips"][0])

    def test_plan_chain_blends_clamps_and_grows(self):
        empty = anim.validate({"duration_s": 4.0, "clips": [strip(uid=9, length=1.0)]})
        plan = anim.plan_chain(empty, 3, 1.2)
        self.assertEqual((plan["start_s"], plan["blend_s"], plan["after"]), (0.0, 0.0, None))
        value = anim.validate({"duration_s": 4.0, "clips": [strip(uid=3, length=1.2)]})
        plan = anim.plan_chain(value, 3, 0.9, 0.15)
        self.assertAlmostEqual(plan["start_s"], 1.05)
        self.assertAlmostEqual(plan["blend_s"], 0.15)
        # Short clips clamp the blend to 40 % of either strip.
        self.assertAlmostEqual(anim.plan_chain(value, 3, 0.2, 0.15)["blend_s"], 0.08)
        short = anim.validate({"clips": [strip(uid=3, length=0.1)]})
        self.assertAlmostEqual(anim.plan_chain(short, 3, 2.0, 0.5)["blend_s"], 0.04)
        self.assertEqual(anim.chain_blend(5.0, 10.0, 10.0), 1.0)
        self.assertEqual(anim.chain_blend(-1.0, 10.0, 10.0), 0.0)
        self.assertEqual(anim.chain_blend(NAN, 1.0, 1.0), 0.0)
        # The duration grows to the next whole second past the chain's end.
        value, index = anim.chain_strip(value, 3, 0x2002, 2.5, 0.15)
        self.assertEqual(index, 1)
        self.assertAlmostEqual(value["clips"][1]["start_s"], 1.05)
        self.assertEqual(value["duration_s"], 4.0)
        value, _index = anim.chain_strip(value, 3, 0x2003, 1.0, 0.15)
        self.assertAlmostEqual(value["clips"][2]["start_s"], 3.4)
        self.assertEqual(value["duration_s"], 5.0)
        self.assertEqual(anim.chain_count(value, 3), 3)
        self.assertEqual(anim.chain_order(value, 3), [0, 1, 2])
        full = anim.validate({"duration_s": 300.0,
                              "clips": [strip(uid=3, length=300.0)]})
        self.assertIsNone(anim.plan_chain(full, 3, 1.0, 0.0))
        with self.assertRaises(ValueError):
            anim.chain_strip(full, 3, 0x2004, 1.0, 0.0)

    def test_plan_chain_at_the_playhead(self):
        value = anim.validate({"duration_s": 10.0, "clips": [
            strip(uid=3, start=0.0, length=1.0), strip(uid=3, clip_id=0x1002, start=0.85, length=1.0),
            strip(uid=3, clip_id=0x1003, start=5.0, length=1.0), strip(uid=4, start=2.0, length=2.0)]})
        # Without a playhead nothing changes: after the strip that ends last.
        self.assertAlmostEqual(anim.plan_chain(value, 3, 1.0, 0.15)["start_s"], 5.85)
        # In a gap between strips: starts right at the playhead, no blend.
        plan = anim.plan_chain(value, 3, 1.0, 0.15, at_time=3.0)
        self.assertEqual((plan["start_s"], plan["blend_s"], plan["after"]), (3.0, 0.0, None))
        # Before every strip and past the last one: also right at the playhead.
        late = anim.validate({"duration_s": 10.0, "clips": [strip(uid=3, start=2.0, length=1.0)]})
        self.assertEqual(anim.plan_chain(late, 3, 1.0, 0.15, at_time=0.5)["start_s"], 0.5)
        plan = anim.plan_chain(value, 3, 1.0, 0.15, at_time=8.25)
        self.assertEqual((plan["start_s"], plan["blend_s"]), (8.25, 0.0))
        self.assertEqual(plan["timeline_s"], 10.0)
        # On a strip: after its chain run (strips 0 and 1 touch), with the blend.
        plan = anim.plan_chain(value, 3, 1.0, 0.15, at_time=0.2)
        self.assertEqual(plan["after"], 1)
        self.assertAlmostEqual(plan["start_s"], 1.85 - 0.15)
        self.assertAlmostEqual(plan["blend_s"], 0.15)
        plan = anim.plan_chain(value, 3, 1.0, 0.15, at_time=5.5)
        self.assertEqual(plan["after"], 2)
        self.assertAlmostEqual(plan["start_s"], 5.85)
        # Another character's strips never anchor the chain.
        self.assertEqual(anim.plan_chain(value, 4, 1.0, 0.15, at_time=1.0)["start_s"], 1.0)
        # A chain past the duration grows it; out-of-range playheads clamp.
        plan = anim.plan_chain(value, 3, 3.0, 0.15, at_time=9.0)
        self.assertEqual((plan["start_s"], plan["timeline_s"]), (9.0, 12.0))
        self.assertEqual(anim.plan_chain(value, 9, 1.0, 0.15, at_time=-4.0)["start_s"], 0.0)
        self.assertAlmostEqual(anim.plan_chain(value, 3, 1.0, 0.15, at_time=NAN)["start_s"], 5.85)
        result, index = anim.chain_strip(value, 3, 0x2001, 1.0, 0.15, at_time=3.0)
        self.assertEqual((result["clips"][index]["start_s"], result["clips"][index]["clip_id"]),
                         (3.0, 0x2001))
        # Unrounded playhead that rounds up at the 4th decimal (e.g. 1.23456 -> 1.2346):
        # a second chain at the same playhead anchors on strip 0 instead of stacking on top.
        first_tl, first_idx = anim.chain_strip({}, 7, 0x3001, 1.0, 0.15, at_time=1.23456)
        self.assertAlmostEqual(first_tl["clips"][first_idx]["start_s"], 1.2346)
        second_tl, second_idx = anim.chain_strip(first_tl, 7, 0x3002, 1.0, 0.15, at_time=1.23456)
        self.assertAlmostEqual(second_tl["clips"][second_idx]["start_s"], 1.2346 + 1.0 - 0.15)

    def test_continuous_root_motion_and_hold(self):
        # Clip 100 runs +100 u/s along X; clip 200 turns 90 deg/s and drifts
        # +10 Y/s when travelling.
        def motion(item, clip_time):
            if item["clip_id"] == 100:
                return (0.0, 0.0, 0.0) if item["in_place"] else (100.0 * clip_time, 0.0, 0.0)
            return (0.0, 0.0 if item["in_place"] else 10.0 * clip_time,
                    math.pi / 2 * clip_time)

        def shown(value, uid, t):
            layers = anim.clip_layers(value, uid, t)
            points = []
            for item, clip_time, weight in layers:
                index = next(i for i, c in enumerate(value["clips"]) if c is item)
                points.append((anim.compose(anim.chain_offset(value, index, motion),
                                            motion(item, clip_time)), weight))
            if len(points) == 1:
                return points[0][0]
            (a, _wa), (b, wb) = points
            return tuple(a[i] + (b[i] - a[i]) * wb for i in range(3))

        value = anim.validate({"clips": [
            strip(uid=3, clip_id=100, length=1.0, in_place=False),
            strip(uid=3, clip_id=200, start=0.85, length=1.0, loop=False, in_place=False),
            strip(uid=3, clip_id=100, start=1.7, length=1.0, in_place=False)]})
        self.assertEqual(anim.chain_offset(value, 0, motion), (0.0, 0.0, 0.0))
        offset = anim.chain_offset(value, 1, motion)
        self.assertAlmostEqual(offset[0], 85.0)
        # Strip 2 starts where strip 1 is: no teleport anywhere along the chain.
        last, worst = shown(value, 3, 0.0), 0.0
        for step in range(1, 700):
            now = shown(value, 3, step * 0.005)
            worst = max(worst, math.hypot(now[0] - last[0], now[1] - last[1]))
            last = now
        self.assertLess(worst, 1.5)
        self.assertGreater(math.hypot(last[0], last[1]), 100.0)
        # Hold forward after the final strip.
        self.assertEqual(shown(value, 3, 3.0), shown(value, 3, 9.0))
        # In place throughout: nothing carries, nothing drifts.
        still = anim.validate({"clips": [
            strip(uid=5, clip_id=100, length=1.0),
            strip(uid=5, clip_id=200, start=0.85, length=1.0),
            strip(uid=5, clip_id=100, start=1.7, length=1.0)]})
        for index in range(3):
            self.assertEqual(anim.chain_offset(still, index, motion), (0.0, 0.0, 0.0))
        for step in range(60):
            x, y, _yaw = shown(still, 5, step * 0.05)
            self.assertAlmostEqual(x, 0.0)
            self.assertAlmostEqual(y, 0.0)
        # A planar transform undone by its inverse.
        back = anim.compose((3.0, -2.0, 0.7), anim.inverse((3.0, -2.0, 0.7)))
        for value_ in back:
            self.assertAlmostEqual(value_, 0.0)

    def test_pose_slerp_under_each_easing(self):
        for easing in anim.EASINGS:
            value = anim.validate({"poses": [
                pose_key(time_s=1.0, easing=easing,
                         pose={"controls": {"head_yaw": 0.0001},
                               "bones": {SPINE: [0.0, 0.0, 0.0001]}}),
                pose_key(time_s=3.0, pose={"controls": {"head_yaw": 40.0},
                                           "bones": {SPINE: [0.0, 80.0, 0.0]}})]})
            with self.subTest(easing=easing):
                quarter = anim.ease(easing, 0.25)
                pose = anim.evaluate_pose(value, 7, 1.5)
                yaw = pose.get("controls", {}).get("head_yaw", 0.0)
                self.assertAlmostEqual(yaw, 0.0001 + (40.0 - 0.0001) * quarter, places=2)
                bone = pose.get("bones", {}).get(SPINE, [0.0, 0.0, 0.0])
                self.assertAlmostEqual(bone[1], 80.0 * quarter, delta=0.05)
                self.assertEqual(anim.evaluate_pose(value, 7, 9.0)["controls"]["head_yaw"], 40.0)
                self.assertIsNone(anim.evaluate_pose(value, 8, 1.0))

    def test_face_expression_keys_step_the_preset_and_ease_the_amounts(self):
        happy = {"face_expr": {"preset": "happy", "strength": 100, "squint": -40}}
        angry = {"face_expr": {"preset": "angry", "strength": 20, "squint": 60, "tongue": 50,
                               "jaw_side": -30}}
        value = anim.validate({"poses": [pose_key(time_s=0.0, easing="linear", pose=happy),
                                         pose_key(time_s=2.0, easing="linear", pose=angry)]})
        quarter = anim.evaluate_pose(value, 7, 0.5)["face_expr"]
        self.assertEqual(quarter, {"preset": "happy", "strength": 80, "squint": -15,
                                   "jaw_side": -7, "tongue": 13})
        late = anim.evaluate_pose(value, 7, 1.5)["face_expr"]
        self.assertEqual((late["preset"], late["strength"], late["tongue"]), ("angry", 40, 38))
        self.assertEqual(anim.evaluate_pose(value, 7, 9.0)["face_expr"], angry["face_expr"])
        # Fading to a neutral key: the preset clears at the middle, Strength eases out.
        fade = anim.validate({"poses": [pose_key(time_s=0.0, easing="linear", pose=happy),
                                        pose_key(time_s=2.0, easing="linear",
                                                 pose={"controls": {"head_yaw": 1.0}})]})
        mid = anim.evaluate_pose(fade, 7, 1.0)["face_expr"]
        self.assertEqual(mid, {"strength": 50, "squint": -20})
        # The DLYANM01 block carries the FaceExpr row both ways.
        parsed = anim.unpack(anim.pack(6, value))
        self.assertEqual([key["pose"]["face_expr"] for key in parsed["timeline"]["poses"]],
                         [happy["face_expr"], angry["face_expr"]])

    def test_bone_slerp_matches_the_shortest_arc(self):
        half = anim.blend_bone([0.0, 0.0, 0.0], [0.0, 90.0, 0.0], 0.5)
        self.assertAlmostEqual(half[1], 45.0, places=4)
        wrap = anim.blend_bone([0.0, 170.0, 0.0], [0.0, -170.0, 0.0], 0.5)
        self.assertAlmostEqual(abs(wrap[1]), 180.0, places=3)

    def test_light_fade_and_move_angle_path(self):
        value = anim.validate({"moves": [
            move_key(time_s=0.0, easing="linear", angles=(0, 170, 0), intensity=0.0,
                     color=[1, 1, 1]),
            move_key(time_s=2.0, position=(100, -50, 20), angles=(0, -170, 10), scale=3.0,
                     intensity=10.0, color=[1, 0, 0])]})
        sample = anim.evaluate_move(value, 9, 1.0)
        self.assertEqual(sample["position"], [50.0, -25.0, 10.0])
        self.assertAlmostEqual(abs(sample["angles"][1]), 180.0)
        self.assertAlmostEqual(sample["angles"][2], 5.0)
        self.assertAlmostEqual(sample["scale"], 2.0)
        self.assertAlmostEqual(sample["intensity"], 5.0)
        self.assertEqual(sample["color"], [1.0, 0.5, 0.5])
        self.assertEqual(anim.evaluate_move(value, 9, 5.0)["intensity"], 10.0)
        self.assertIsNone(anim.evaluate_move(value, 1, 1.0))


class RootPoseKeyTests(unittest.TestCase):
    """The animator-only Root keys and eases like every pose layer."""

    def test_root_keys_validate_and_ease(self):
        value = anim.validate({"poses": [
            pose_key(time_s=0.0, easing="linear", pose={"controls": {"head_yaw": 10.0}}),
            pose_key(time_s=2.0, easing="linear",
                     pose={"controls": {"head_yaw": 10.0}, "root_pos": [40.0, -8.0, 0.0],
                           "root_rot": [0.0, 60.0, 0.0]})]})
        mid = anim.evaluate_pose(value, 7, 1.0)
        self.assertEqual(mid["root_pos"], [20.0, -4.0, 0.0])
        self.assertEqual(mid["root_rot"], [0.0, 30.0, 0.0])
        self.assertNotIn("root_pos", anim.evaluate_pose(value, 7, 0.0))
        self.assertEqual(anim.evaluate_pose(value, 7, 5.0)["root_rot"], [0.0, 60.0, 0.0])
        self.assertIn("root_pos", rig_pose.ROOT_FIELDS)
        for field in rig_pose.ROOT_FIELDS:
            self.assertIn(field, anim.POSE_LAYERS)
        # A pose key never carries the Posed | Bind mode.
        with self.assertRaises(ValueError):
            anim.validate({"poses": [pose_key(pose={"preset": "idle",
                                                    "root_pos": [1.0, 0.0, 0.0]})]})


class BezierTests(unittest.TestCase):
    # The native anim_timeline_tests checks the same words and values.
    CASES = (
        ([0.42, 0, 0.58, 1], [0.4173, 0.0, 0.5827, 1.0], 0xafe52035,
         (0.01992963, 0.129978785, 0.5, 0.870021215, 0.98007037)),
        ([0.1, 0.9, 0.2, 1.0], [0.1024, 0.8976, 0.1969, 1.0], 0xafccd90d,
         (0.582632112, 0.848939452, 0.966083494, 0.994887977, 0.999373469)),
        ([0.3, -0.4, 0.7, 1.4], [0.2992, -0.4016, 0.7008, 1.4016], 0xbcac86a6,
         (-0.058536315, 0.055668827, 0.5, 0.944331173, 1.058536315)),
        ([0, 0, 1, 1], [0.0, 0.0, 1.0, 1.0], 0xafffa000, (0.1, 0.25, 0.5, 0.75, 0.9)),
        ([1, 0, 0, 1], [1.0, 0.0, 0.0, 1.0], 0xafc0207f,
         (0.003761675, 0.029724606, 0.5, 0.970275394, 0.996238325)),
    )

    def test_grid_words_and_values_match_native(self):
        for handles, grid, word, values in self.CASES:
            with self.subTest(handles=handles):
                self.assertEqual(anim.quantize_bezier(handles), grid)
                self.assertEqual(anim.quantize_bezier(grid), grid)
                self.assertEqual(anim.pack_bezier(grid), word)
                self.assertEqual(anim.unpack_bezier(word), grid)
                key = {"easing": "smooth", "bezier": grid}
                for u, value in zip((0.1, 0.25, 0.5, 0.75, 0.9), values):
                    self.assertAlmostEqual(anim.key_ease(key, u), value, places=6)

    def test_clamps_rounding_and_presets(self):
        self.assertEqual(anim.quantize_bezier([-3, -9, 4, 9]), [0.0, -0.4961, 1.0, 1.4961])
        self.assertEqual(anim.quantize_bezier([0.5, 0, 0.5, 1])[0], round(64 / 127, 4))
        with self.assertRaises(ValueError):
            anim.quantize_bezier([0, 0, 1])
        with self.assertRaises(ValueError):
            anim.quantize_bezier([math.nan, 0, 1, 1])
        for word in (0, 1, 2, 0x40000000, 0xC0000000):
            self.assertIsNone(anim.unpack_bezier(word))
        # Easy Ease's exact handles are the smoothstep the "smooth" preset uses.
        for step in range(21):
            u = step / 20
            self.assertAlmostEqual(anim.bezier_ease((1 / 3, 0, 2 / 3, 1), u),
                                   anim.ease("smooth", u), places=9)
        self.assertEqual(anim.bezier_ease((0.42, 0, 0.58, 1), 7.0), 1.0)
        self.assertEqual(anim.bezier_ease((0.42, 0, 0.58, 1), math.nan), 0.0)
        # A key without handles keeps its preset.
        self.assertEqual(anim.key_ease({"easing": "step"}, 0.5), anim.ease("step", 0.5))

    def test_json_validation(self):
        value = anim.validate({"poses": [dict(pose_key(), easing="linear",
                                              bezier=[0.42, 0, 0.58, 1])],
                               "moves": [dict(move_key(), bezier=[0.1, 0.9, 0.2, 1.0])]})
        self.assertEqual(value["poses"][0]["bezier"], [0.4173, 0.0, 0.5827, 1.0])
        self.assertEqual(value["poses"][0]["easing"], "smooth")
        self.assertEqual(value["moves"][0]["bezier"], [0.1024, 0.8976, 0.1969, 1.0])
        self.assertNotIn("bezier", anim.validate({"moves": [move_key()]})["moves"][0])
        for bad in ([1.1, 0, 1, 1], [0, -0.6, 1, 1], [0, 0, -0.1, 1], [0, 0, 1, 1.6],
                    [0, 0, 1], "ease", [0, 0, 1, math.inf]):
            with self.subTest(bezier=bad), self.assertRaises(ValueError):
                anim.validate({"moves": [dict(move_key(), bezier=bad)]})

    def test_editing_and_capture(self):
        value, index = anim.capture_pose({}, 7, 1.0, {"controls": {"head_yaw": 10.0}})
        value = anim.set_key_bezier(value, "poses", index, [0.42, 0, 0.58, 1])
        self.assertEqual(value["poses"][0]["bezier"], [0.4173, 0.0, 0.5827, 1.0])
        # A recapture at the same time keeps the shaped ease.
        value, again = anim.capture_pose(value, 7, 1.0, {"controls": {"head_yaw": 20.0}})
        self.assertEqual(again, index)
        self.assertEqual(value["poses"][0]["bezier"], [0.4173, 0.0, 0.5827, 1.0])
        # A preset drops the handles.
        value = anim.set_key_easing(value, "poses", index, "linear")
        self.assertNotIn("bezier", value["poses"][0])
        self.assertEqual(value["poses"][0]["easing"], "linear")
        with self.assertRaises(ValueError):
            anim.set_key_bezier(value, "poses", 4, [0, 0, 1, 1])

    def test_evaluation_follows_the_handles(self):
        value = anim.validate({"moves": [
            dict(move_key(time_s=0.0), bezier=[0.42, 0, 1, 1]),
            move_key(time_s=2.0, position=(100, 0, 0))]})
        expected = anim.key_ease(value["moves"][0], 0.5)
        self.assertLess(expected, 0.4)
        self.assertAlmostEqual(anim.evaluate_move(value, 9, 1.0)["position"][0],
                               100 * expected, places=4)

    def test_wire_round_trip_and_abi_3(self):
        value = anim.validate({
            "poses": [dict(pose_key(time_s=0.0), bezier=[0.3, -0.4, 0.7, 1.4]),
                      pose_key(time_s=1.0, easing="step")],
            "moves": [dict(move_key(), bezier=[1, 0, 0, 1]), move_key(time_s=1.0)]})
        data = anim.pack(2, value)
        word = struct.unpack_from("<I", data, anim.POSES_OFFSET + 4)[0]
        self.assertEqual(word, 0xbcac86a6)
        self.assertEqual(struct.unpack_from("<I", data, 12)[0], anim.ABI)
        parsed = anim.unpack(data)["timeline"]
        self.assertEqual(parsed["poses"][0]["bezier"], [0.2992, -0.4016, 0.7008, 1.4016])
        self.assertEqual(parsed["poses"][0]["easing"], "smooth")
        self.assertNotIn("bezier", parsed["poses"][1])
        self.assertEqual(parsed["poses"][1]["easing"], "step")
        self.assertEqual(parsed["moves"][0]["bezier"], [1.0, 0.0, 0.0, 1.0])
        self.assertNotIn("bezier", parsed["moves"][1])
        # An ABI 3 block (presets only) still unpacks; a Bezier word in one is refused.
        presets = anim.pack(2, anim.validate({"moves": [move_key(), move_key(time_s=1.0)]}))
        old = bytearray(presets)
        struct.pack_into("<I", old, 12, anim.ABI_PRESETS)
        self.assertEqual(anim.unpack(bytes(old))["timeline"]["moves"],
                         anim.unpack(presets)["timeline"]["moves"])
        old = bytearray(data)
        struct.pack_into("<I", old, 12, anim.ABI_PRESETS)
        with self.assertRaises(ValueError):
            anim.unpack(bytes(old))
        old = bytearray(data)
        struct.pack_into("<I", old, 12, 5)
        with self.assertRaises(ValueError):
            anim.unpack(bytes(old))


class DispatchTests(unittest.TestCase):
    make_app = appearance.AppearanceDispatchTests.make_app
    dispatch = appearance.AppearanceDispatchTests.dispatch
    event = staticmethod(appearance.sandbox_cases.DispatchTests.event)

    def place_character(self, app):
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.assertTrue(app.project.objects[-1].is_character)
        return len(app.project.objects) - 1

    def test_clip_strip_add_turns_pin_feet_off_in_the_same_step(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_ik", hero,
                      [2, -10.8061, 8.61, 8.7787, -3.7, 1, 0])
        self.dispatch(app, "scene_sandbox_rig_ik", hero, [4, -6, 0, 0, 0, 0, 0])
        self.assertIn("leg_l", rig_pose.ik_of(app.project.objects[hero].rig_pose))
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_clip", hero, [0, 0x1001, 0.0, 1.0, 1.0, 3, 0])
        self.assertEqual(rig_pose.ik_of(app.project.objects[hero].rig_pose), {})
        self.assertEqual(len(app.project.anim_timeline["clips"]), 1)
        self.assertEqual(len(app.history_keys), steps + 1)
        state = app.shot_history.move()
        self.assertIn("leg_l", rig_pose.ik_of(state.project.objects[hero].rig_pose))
        self.assertFalse((state.project.anim_timeline or {}).get("clips"))

    def test_masked_clip_strip_keeps_pin_feet(self):
        # An upper body, arms or head strip (a wave, a face clip) never moves
        # the legs, so adding it leaves Pin feet on; a lower body strip owns
        # the feet like a full-body one.
        self.assertTrue(anim.strip_drives_legs(None))
        self.assertTrue(anim.strip_drives_legs("full"))
        self.assertTrue(anim.strip_drives_legs("lower"))
        for mask in ("upper", "arms", "head"):
            self.assertFalse(anim.strip_drives_legs(mask), mask)
        for mask, pinned in (("upper", True), ("head", True), ("arms", True), ("lower", False)):
            with self.subTest(mask=mask):
                app = self.make_app()
                hero = self.place_character(app)
                self.dispatch(app, "scene_sandbox_rig_ik", hero,
                              [2, -10.8061, 8.61, 8.7787, -3.7, 1, 0])
                self.dispatch(app, "scene_sandbox_rig_ik", hero, [4, -6, 0, 0, 0, 0, 0])
                flags = 3 | (anim.STRIP_MASKS.index(mask) << anim.STRIP_MASK_SHIFT)
                self.dispatch(app, "scene_anim_clip", hero,
                              [0, 0x1001, 0.0, 1.0, 1.0, flags, 0])
                clips = app.project.anim_timeline["clips"]
                self.assertEqual(clips[0].get("mask"), mask)
                ik = rig_pose.ik_of(app.project.objects[hero].rig_pose)
                self.assertEqual("leg_l" in ik, pinned)

    def test_clip_add_drag_and_delete_with_undo(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_clip", hero, [0, 0x1001, 0.0, 1.0, 1.0, 3, 0])
        self.dispatch(app, "scene_anim_clip", hero, [0, 0x1002, 0.6, 1.6, 1.0, 2, 0])
        clips = app.project.anim_timeline["clips"]
        self.assertEqual([c["clip_id"] for c in clips], [0x1001, 0x1002])
        self.assertFalse(clips[1]["loop"])
        steps = len(app.history_keys)
        # A drag released once is one step; a streaming drag merges into one.
        for start in (0.7, 0.8, 0.9):
            self.dispatch(app, "scene_anim_clip", 1, [1, start, 1.6, 0.0, 1.0, 2, 1])
        self.assertEqual(app.project.anim_timeline["clips"][1]["start_s"], 0.9)
        self.assertEqual(len(set(app.history_keys[steps:])), 1)
        self.dispatch(app, "scene_anim_clip", 0, [2, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.anim_timeline["clips"]), 1)
        state = app.shot_history.move()
        self.assertEqual(len(state.project.anim_timeline["clips"]), 2)
        state = app.shot_history.move(redo=True)
        self.assertEqual(len(state.project.anim_timeline["clips"]), 1)
        for bad in ([0, 0, 0, 1, 1, 3, 0], [1, 0, 1, 0, 1, 64, 0], [9, 0, 0, 0, 0, 0, 0],
                    [2, 1, 0, 0, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_clip", 0, bad)

    def test_chain_promotes_the_active_clip_in_one_undo_step(self):
        app = self.make_app()
        hero = self.place_character(app)
        # The character plays Run (not In place) in DLYRIG01.
        self.dispatch(app, "scene_sandbox_rig_clip", hero, [0x1001, 0.0, 1.0, 1, 0])
        self.assertTrue(rig_pose.clip_of(app.project.objects[hero].rig_pose))
        steps = len(app.history_keys)
        # + Chain Melee: Run becomes strip 0 at 0 s, Melee follows it.
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1002, 0.67, 0.15, 1.0, 0, 0.6])
        self.assertEqual(len(app.history_keys), steps + 1)
        clips = app.project.anim_timeline["clips"]
        self.assertEqual([c["clip_id"] for c in clips], [0x1001, 0x1002])
        self.assertEqual((clips[0]["start_s"], clips[0]["duration_s"]), (0.0, 0.6))
        self.assertFalse(clips[0]["in_place"])
        self.assertAlmostEqual(clips[1]["start_s"], 0.6 - 0.15)
        self.assertFalse(rig_pose.clip_of(app.project.objects[hero].rig_pose))
        # Two more in a row: each overlaps the last by the clamped blend.
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1003, 3.0, 0.15, 1.0, 3, 0.6])
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1004, 0.2, 0.15, 1.0, 3, 0])
        clips = app.project.anim_timeline["clips"]
        self.assertEqual(len(clips), 4)
        self.assertAlmostEqual(clips[2]["start_s"], 0.45 + 0.67 - 0.15)
        self.assertAlmostEqual(clips[3]["start_s"], anim.strip_end(clips[2]) - 0.08)
        self.assertEqual(app.project.anim_timeline["duration_s"], 15.0)
        self.assertEqual(len(app.history_keys), steps + 3)
        # One Undo removes exactly one link; the first one brings the clip back.
        state = app.shot_history.move()
        self.assertEqual(len(state.project.anim_timeline["clips"]), 3)
        app.shot_history.move()
        state = app.shot_history.move()
        self.assertEqual(state.project.anim_timeline, {})
        self.assertTrue(rig_pose.clip_of(state.project.objects[hero].rig_pose))

    def test_chain_places_at_the_playhead_gap(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_clip", hero, [0, 0x1001, 0.0, 1.0, 1.0, 3, 0])
        # Playhead in the empty gap at 4 s: the chained clip starts right there.
        app._anim_playhead = 4.0
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1002, 1.0, 0.15, 1.0, 3, 0])
        clips = app.project.anim_timeline["clips"]
        self.assertEqual((clips[1]["clip_id"], clips[1]["start_s"]), (0x1002, 4.0))
        # Playhead on the first strip: it follows that strip with the blend.
        app._anim_playhead = 0.5
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1003, 1.0, 0.15, 1.0, 3, 0])
        clips = app.project.anim_timeline["clips"]
        self.assertAlmostEqual(clips[2]["start_s"], 0.85)
        # A playing clip with no strip yet is promoted at the playhead.
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_clip", hero, [0x1001, 0.0, 1.0, 3, 0])
        app._anim_playhead = 2.0
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1002, 1.0, 0.15, 1.0, 3, 0.6])
        clips = app.project.anim_timeline["clips"]
        self.assertEqual([c["clip_id"] for c in clips], [0x1001, 0x1002])
        self.assertEqual(clips[0]["start_s"], 2.0)
        self.assertAlmostEqual(clips[1]["start_s"], 2.6 - 0.15)

    def test_add_clip_stops_the_active_clip_in_one_undo_step(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_clip", hero, [0x1001, 0.0, 1.0, 1, 0])
        self.assertTrue(rig_pose.clip_of(app.project.objects[hero].rig_pose))
        steps = len(app.history_keys)
        # + Add Clip: the strip drives the character, the single clip stops.
        self.dispatch(app, "scene_anim_clip", hero, [0, 0x1002, 0.0, 1.0, 1.0, 3, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual([c["clip_id"] for c in app.project.anim_timeline["clips"]], [0x1002])
        self.assertFalse(rig_pose.clip_of(app.project.objects[hero].rig_pose))
        # One Undo brings back both: no strip, the clip playing again.
        state = app.shot_history.move()
        self.assertEqual(state.project.anim_timeline, {})
        self.assertTrue(rig_pose.clip_of(state.project.objects[hero].rig_pose))
        # A character with no clip keeps its pose untouched.
        app = self.make_app()
        hero = self.place_character(app)
        before = app.project.objects[hero].rig_pose
        self.dispatch(app, "scene_anim_clip", hero, [0, 0x1002, 0.0, 1.0, 1.0, 3, 0])
        self.assertEqual(app.project.objects[hero].rig_pose, before)

    def test_chain_of_the_playing_clip_only_promotes_and_grows_duration(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_clip", hero, [0x1001, 0.0, 1.0, 3, 0])
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1001, 0.6, 0.15, 1.0, 3, 0.6])
        self.assertEqual(len(app.project.anim_timeline["clips"]), 1)
        # Duplicate after: chains copies; a long one grows the duration.
        self.dispatch(app, "scene_anim_clip", 0, [4, 0.15, 0, 0, 0, 0, 0])
        clips = app.project.anim_timeline["clips"]
        self.assertEqual(len(clips), 2)
        self.assertAlmostEqual(clips[1]["start_s"], 0.6 - 0.15)
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1005, 16.0, 0.15, 1.0, 3, 0])
        self.assertEqual(app.project.anim_timeline["duration_s"], 17.0)
        # Chaining when strips already exist still clears a leftover single clip.
        self.dispatch(app, "scene_sandbox_rig_clip", hero, [0x1006, 0.0, 1.0, 3, 0])
        self.assertTrue(rig_pose.clip_of(app.project.objects[hero].rig_pose))
        self.dispatch(app, "scene_anim_clip", hero, [3, 0x1007, 1.0, 0.15, 1.0, 3, 0])
        self.assertFalse(rig_pose.clip_of(app.project.objects[hero].rig_pose))
        for bad in ([3, 0, 1.0, 0.15, 1.0, 3, 0], [3, 7, 1.0, 1.5, 1.0, 3, 0],
                    [3, 7, 0.01, 0.15, 1.0, 3, 0], [3, 7, 1.0, 0.15, 1.0, 4, 0],
                    [3, 7, 1.0, 0.15, 1.0, 3, 0.01]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_clip", hero, bad)
        for bad in ([4, 1.5, 0, 0, 0, 0, 0], [4, 0.1, 1, 0, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_clip", 0, bad)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clip", 9, [4, 0.1, 0, 0, 0, 0, 0])

    def test_chain_failure_is_atomic_and_mixed_in_place_handoff(self):
        # Failing second chain_strip leaves the promoted active clip intact.
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_clip", hero, [0x1001, 0.0, 1.0, 1, 0])
        before_pose = app.project.objects[hero].rig_pose
        self.assertTrue(rig_pose.clip_of(before_pose))
        # promote == DURATION_MAX with blend == 0 leaves zero room for strip 2.
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clip", hero,
                          [3, 0x1002, 1.0, 0.0, 1.0, 0, anim.DURATION_MAX])
        self.assertEqual(app.project.objects[hero].rig_pose, before_pose)
        self.assertEqual(app.project.anim_timeline, {})

        # Mixed chain [travel -> in_place_A -> in_place_B] does not leak
        # in_place_A's inverse start onto in_place_B.
        def motion(strip, t):
            if strip["clip_id"] == 100:
                return (100.0 * t, 0.0, 0.0)
            if strip["clip_id"] == 201:
                return (10.0, 0.0, 0.0)
            return (0.0, 0.0, 0.0)

        tl = {"duration_s": 10.0, "loop": True, "clips": [
            {"uid": 7, "clip_id": 100, "start_s": 0.0, "duration_s": 1.0,
             "trim_in_s": 0.0, "speed": 1.0, "loop": False, "in_place": False},
            {"uid": 7, "clip_id": 201, "start_s": 0.85, "duration_s": 1.0,
             "trim_in_s": 0.0, "speed": 1.0, "loop": False, "in_place": True},
            {"uid": 7, "clip_id": 202, "start_s": 1.70, "duration_s": 1.0,
             "trim_in_s": 0.0, "speed": 1.0, "loop": False, "in_place": True},
        ]}
        self.assertAlmostEqual(anim.chain_offset(tl, 1, motion)[0], 75.0)
        self.assertAlmostEqual(anim.chain_offset(tl, 2, motion)[0], 85.0)

    def test_pose_keys_capture_retime_ease_and_autokey(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, 25, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 1.0, 0, 0, 0, 0, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual(poses[0]["pose"]["controls"]["head_yaw"], 25.0)
        # The playhead is session state: no Undo step.
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_timeline", 0, [1, 3.0, 0, 0, 0, 0, 0])
        self.assertEqual(app._anim_playhead, 3.0)
        self.assertEqual(len(app.history_keys), steps)
        # Editing a keyed character re-keys it at the playhead (auto-key).
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, -15, 0, 0, 0, 0, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual([p["time_s"] for p in poses], [1.0, 3.0])
        self.assertEqual(poses[0]["easing"], "smooth")
        self.assertEqual(poses[1]["pose"]["controls"]["head_yaw"], -15.0)
        # Move keys default to linear (no foot skating / waypoint pauses) while
        # pose[3] overrides default easing cleanly (1=linear, 2=smooth, 3=step).
        self.dispatch(app, "scene_anim_move_key", hero, [0, 0.5, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_move_key", hero, [0, 2.0, 0, 2, 0, 0, 0])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual(moves[0]["easing"], "linear")
        self.assertEqual(moves[1]["easing"], "smooth")
        self.dispatch(app, "scene_anim_pose_key", 1, [1, 4.0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.anim_timeline["poses"][1]["time_s"], 4.0)
        self.dispatch(app, "scene_anim_pose_key", 0, [2, 2, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.anim_timeline["poses"][0]["easing"], "step")
        self.dispatch(app, "scene_anim_pose_key", 0, [3, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.anim_timeline["poses"]), 1)
        state = app.shot_history.move()
        self.assertEqual(len(state.project.anim_timeline["poses"]), 2)
        for bad in ([1, 4.0, 0, 0, 0, 0, 0], [3, 0, 0, 0, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_pose_key", 5, bad)
        for bad in ([2, 3, 0, 0, 0, 0, 0], [0, 1.0, 0, 0, 0, 0, 1], [7, 0, 0, 0, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_pose_key", 0, bad)

    def test_curves_dock_value_edits_are_one_undo_step(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        light = len(app.project.objects) - 1
        self.dispatch(app, "scene_anim_move_key", light, [0, 0.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 2.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_move_key", light, [0, 2.0, 0, 0, 0, 0, 0])
        steps = len(app.history_keys)
        # Op 4: key 1's X (channel 0) to 75, one Undo step.
        self.dispatch(app, "scene_anim_move_key", 1, [4, 0, 75.0, 0, 0, 0, 0])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual(moves[1]["position"][0], 75.0)
        self.assertEqual(len(app.history_keys), steps + 1)
        # Value + retime together: still one step; the key lands at 1.5 s.
        self.dispatch(app, "scene_anim_move_key", 1, [4, 7, 3.5, 1, 1.5, 0, 0])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual([m["time_s"] for m in moves], [0.0, 1.5])
        self.assertEqual(moves[1]["intensity"], 3.5)
        self.assertEqual(len(app.history_keys), steps + 2)
        state = app.shot_history.move()
        self.assertEqual(state.project.anim_timeline["moves"][1]["time_s"], 2.0)
        for bad in ([4, 15, 1.0, 0, 0, 0, 0], [4, 0, 1.0, 0, 1.5, 0, 0],
                    [4, 0, 1.0, 2, 1.5, 0, 0], [4, 0, 1.0, 0, 0, 1, 0],
                    [4, 0.5, 1.0, 0, 0, 0, 0], [4, 0, 1.0, 0, 0, 0, 2]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_move_key", 0, bad)

    def test_curves_dock_bezier_handles_are_one_undo_step(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        light = len(app.project.objects) - 1
        self.dispatch(app, "scene_anim_move_key", light, [0, 0.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 2.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_move_key", light, [0, 2.0, 0, 0, 0, 0, 0])
        steps = len(app.history_keys)
        # Op 5: key 0's segment handles, released once: one Undo step.
        self.dispatch(app, "scene_anim_move_key", 0, [5, 0.42, 0.0, 0.58, 1.0, 0, 0])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual(moves[0]["bezier"], [0.4173, 0.0, 0.5827, 1.0])
        self.assertEqual(moves[0]["easing"], "smooth")
        self.assertEqual(len(app.history_keys), steps + 1)
        # The same handles again change nothing.
        self.dispatch(app, "scene_anim_move_key", 0, [5, 0.42, 0.0, 0.58, 1.0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        # A preset (op 2) replaces the handles.
        self.dispatch(app, "scene_anim_move_key", 0, [2, 0, 0, 0, 0, 0, 0])
        self.assertNotIn("bezier", app.project.anim_timeline["moves"][0])
        state = app.shot_history.move()
        self.assertEqual(state.project.anim_timeline["moves"][0]["bezier"],
                         [0.4173, 0.0, 0.5827, 1.0])
        state = app.shot_history.move()
        self.assertNotIn("bezier", state.project.anim_timeline["moves"][0])
        for bad in ([5, -0.1, 0, 1, 1, 0, 0], [5, 0, -0.6, 1, 1, 0, 0],
                    [5, 0, 0, 1.1, 1, 0, 0], [5, 0, 0, 1, 1.6, 0, 0],
                    [5, 0, 0, 1, 1, 1, 0], [5, 0, 0, 1, 1, 0, 1]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_move_key", 0, bad)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_move_key", 7, [5, 0, 0, 1, 1, 0, 0])
        # Pose keys take the same op.
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 1.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_pose_key", 0, [5, 0.1, 0.9, 0.2, 1.0, 0, 0])
        self.assertEqual(app.project.anim_timeline["poses"][0]["bezier"],
                         [0.1024, 0.8976, 0.1969, 1.0])

    def test_curves_dock_face_edit(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 1.0, 0, 0, 0, 0, 0])
        smile = rig_pose.DETAIL_IDS.index("smile")
        self.dispatch(app, "scene_anim_pose_key", 0, [4, smile, 140.0, 0, 0, 0, 0])
        pose = app.project.anim_timeline["poses"][0]["pose"]
        low, high = rig_pose.DETAIL_RANGES["smile"]
        group = next(g for g, names in rig_pose.GROUP_DETAILS.items() if "smile" in names)
        values = rig_pose.detail_values(pose, group)
        self.assertEqual(values[rig_pose.GROUP_DETAILS[group].index("smile")], high)
        # A non-slider detail is not a graph channel.
        look = rig_pose.DETAIL_IDS.index("look_at") if "look_at" in rig_pose.DETAIL_IDS else -1
        if look >= 0:
            with self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_pose_key", 0, [4, look, 1.0, 0, 0, 0, 0])

    def test_light_move_keys_and_pruning_on_delete(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        light = len(app.project.objects) - 1
        self.dispatch(app, "scene_anim_move_key", light, [0, 0.0, 0, 0, 0, 0, 0])
        key = app.project.anim_timeline["moves"][0]
        self.assertIn("intensity", key)
        self.assertIn("color", key)
        self.dispatch(app, "scene_anim_timeline", 0, [1, 2.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_transform", light, [50, 20, 30, 0, 45, 0, 1])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual([m["time_s"] for m in moves], [0.0, 2.0])
        self.assertEqual(moves[1]["position"], [50.0, 20.0, 30.0])
        self.dispatch(app, "scene_sandbox_delete", light)
        self.assertEqual(app.project.anim_timeline, {})
        state = app.shot_history.move()
        self.assertEqual(len(state.project.anim_timeline["moves"]), 2)

    def test_timeline_settings(self):
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_timeline", 0, [0, 20, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.anim_timeline, {})  # nothing to keep yet
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 1.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [0, 20, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [2, 0, 0, 0, 0, 0, 0])
        self.assertEqual((app.project.anim_timeline["duration_s"],
                          app.project.anim_timeline["loop"]), (20.0, False))
        for bad in ([0, 0.5, 0, 0, 0, 0, 0], [1, 25.0, 0, 0, 0, 0, 0], [2, 0.5, 0, 0, 0, 0, 0],
                    [5, 0, 0, 0, 0, 0, 0], [1, 1.0, 1, 0, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_timeline", 0, bad)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_timeline", 1, [1, 1.0, 0, 0, 0, 0, 0])

    def test_multi_select_poll_batch_merges_into_one_undo_step(self):
        from types import SimpleNamespace
        from dolly import editor_session
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_clip", hero, [0, 100, 1.0, 2.0, 1.0, 3, 0])
        self.dispatch(app, "scene_anim_clip", hero, [0, 100, 2.8, 2.0, 1.0, 3, 0])
        steps_before = len(app.history_keys)
        # Simulate one native poll tick carrying a 2-clip multi-select move.
        events = [
            {"sequence": 41, "action": "scene_anim_clip", "value": 0.0,
             "pose": [1, 0.25, 2.0, 0.0, 1.0, 3, 0]},
            {"sequence": 42, "action": "scene_anim_clip", "value": 1.0,
             "pose": [1, 2.05, 2.0, 0.0, 1.0, 3, 0]},
        ]

        class FakeBridge:
            def __init__(self):
                self.acked = []
            def editor_status(self):
                return {"enabled": True, "dropped_events": 0, "events": events}
            def acknowledge_editor_event(self, seq):
                self.acked.append(seq)

        bridge = FakeBridge()
        app.native_editor_active = True
        app.busy = False
        app.closed = False
        app._editor_closed = False
        app.controller = SimpleNamespace(status=lambda: {"connected": True})
        original_bridge = editor_session._bridge
        original_configure = editor_session.configure
        editor_session._bridge = lambda _app: bridge
        editor_session.configure = lambda _app: None
        try:
            editor_session.poll(app)
        finally:
            editor_session._bridge = original_bridge
            editor_session.configure = original_configure
        self.assertEqual(bridge.acked, [41, 42])
        self.assertEqual(app.project.anim_timeline["clips"][0]["start_s"], 0.25)
        self.assertEqual(app.project.anim_timeline["clips"][1]["start_s"], 2.05)
        # Both clip moves landed under one shared batch merge key -> 1 undo step.
        new_keys = app.history_keys[steps_before:]
        self.assertEqual(len(new_keys), 2)
        self.assertIsNotNone(new_keys[0])
        self.assertEqual(new_keys[0], new_keys[1])

    def test_publication_carries_the_timeline_and_playhead(self):
        from dolly import editor_publication
        source = Path(editor_publication.__file__).read_text(encoding="utf-8")
        self.assertIn("anim_timeline", source)
        self.assertIn("_anim_playhead", source)

    def test_bake_strip_root_motion_to_moves_and_single_undo(self):
        from dolly import vpk_clip_events

        # Synthetic 1.0s clip translating +100u along +X with a gentle curve.
        root = {
            "m_flDuration": 1.0,
            "m_rootMotion": {
                "m_transforms": [
                    [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0],
                    [50.0, 12.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0],
                    [100.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0],
                ],
                "m_totalDelta": [100.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0],
                "m_flAverageLinearVelocity": 100.0,
            },
        }
        motion = vpk_clip_events.parse_clip_root_motion(root)
        self.assertIsNotNone(motion)
        self.assertTrue(motion.has_root_motion)
        # Multi-lap loop carries forward +100u per lap.
        x1, y1, _ = vpk_clip_events.sample_clip_root_motion(motion, 1.5, loop=True)
        self.assertAlmostEqual(x1, 150.0, places=2)
        self.assertAlmostEqual(y1, 12.0, places=2)

        clip_path = "models/heroes_staging/haze/clips/run_f.vnmclip_c"
        tl = anim.validate({})
        tl, idx = anim.add_strip(
            tl, 7, rig_pose.clip_id(clip_path), 1.0, 2.0,
            path=clip_path,
            speed=1.0, loop=True, in_place=False,
        )
        # Facing +Y (yaw = 90 deg) rotates +X root motion into +Y world travel.
        baked, count = anim.bake_strip_root_motion_to_moves(
            tl, idx, [10.0, 20.0, 0.0], [0.0, 90.0, 0.0], 1.0,
            lambda ct, lp: vpk_clip_events.sample_clip_root_motion(motion, ct, loop=lp),
        )
        self.assertGreaterEqual(count, 3)
        self.assertTrue(baked["clips"][idx]["in_place"])
        moves = [m for m in baked["moves"] if m["uid"] == 7]
        self.assertEqual(len(moves), count)
        self.assertAlmostEqual(moves[0]["position"][0], 10.0, places=1)
        self.assertAlmostEqual(moves[0]["position"][1], 20.0, places=1)
        # 2.0s at 100u/s along yaw 90 deg -> +200u along +Y.
        self.assertAlmostEqual(moves[-1]["position"][0], 10.0, places=1)
        self.assertAlmostEqual(moves[-1]["position"][1], 220.0, places=1)
        # Already in_place strips cannot be baked twice.
        with self.assertRaises(ValueError):
            anim.bake_strip_root_motion_to_moves(
                baked, idx, [10.0, 20.0, 0.0], [0.0, 90.0, 0.0], 1.0,
                lambda ct, lp: vpk_clip_events.sample_clip_root_motion(motion, ct, loop=lp),
            )


class NativeDeclarationTests(unittest.TestCase):
    def test_native_validates_the_actions(self):
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("anim::valid_action", source)
        self.assertIn("kEditorSceneAnimOffset", source)

    def test_wire_doc_describes_the_page(self):
        doc = (ROOT / "docs" / "internal" / "SCENE_SANDBOX_WIRE.md").read_text(encoding="utf-8")
        self.assertIn("DLYANM01", doc)
        self.assertIn("2,203,648", doc)
        self.assertRegex(doc, r"kEditorActionLast\) == (?:278|284)")

    def test_rig_pose_row_count_fits_a_key(self):
        self.assertEqual(anim.MAX_ROWS_PER_KEY, rig_pose.MAX_WIRE_ROWS)
        self.assertTrue(math.isclose(anim.DURATION_DEFAULT, 15.0))


if __name__ == "__main__":
    unittest.main()
