"""Multi-camera cut switcher: named cameras, cut strips, instant cuts in
playback / the native path / exports, the DLYCUT01 block and the Anim dock's
scene_anim_camera / scene_anim_cut actions."""
import copy
import json
import struct
import unittest
from pathlib import Path

from dolly import camera_cuts, camera_export, editor_wire, native_path
from dolly.path import (LATEST_FORMAT_VERSION, MULTICAM_FORMAT_VERSION, CameraCut, Keyframe,
                        Project)

import test_rig_appearance as appearance

ROOT = Path(__file__).resolve().parents[1]


def key(time, x, yaw=0.0):
    return Keyframe(time=time, x=x, y=0.0, z=64.0, pitch=0.0, yaw=yaw, roll=0.0)


def single():
    return Project(keyframes=[key(0.0, 0.0), key(2.0, 20.0), key(4.0, 40.0)])


def two_cameras():
    """Cam A moves along x from 0 to 40; Cam B sits far away at x 1000..1040.
    Cam B's strip plays 2..3 s, replaying Cam B from its first key (1000..1010)."""
    project, cam_b = camera_cuts.add_camera(single())
    project = camera_cuts.select_camera(project, cam_b)
    project.keyframes = [key(0.0, 1000.0, 90.0), key(4.0, 1040.0, 90.0)]
    project, _ = camera_cuts.add_cut(project, cam_b, 2.0, 1.0)
    return camera_cuts.select_camera(project, 0), cam_b


class ModelTests(unittest.TestCase):
    def test_single_camera_shot_is_unchanged(self):
        project = single()
        self.assertFalse(project.multicam)
        data = project.to_dict()
        for name in ("cameras", "camera_cuts", "active_camera"):
            self.assertNotIn(name, data)
        self.assertLess(data["version"], MULTICAM_FORMAT_VERSION)
        again = Project.from_dict(json.loads(json.dumps(data)))
        self.assertEqual(json.dumps(again.to_dict(), sort_keys=True),
                         json.dumps(data, sort_keys=True))
        # The native blob and the wire block stay the single-camera ones.
        self.assertEqual(native_path.compile_master(project), native_path.compile_project(project))

    def test_add_select_and_roundtrip(self):
        project, cam_b = two_cameras()
        self.assertTrue(project.multicam)
        self.assertEqual(cam_b, 1)
        self.assertEqual(project.camera_ids(), [0, 1])
        self.assertEqual(project.camera_name(1), "Cam B")
        self.assertEqual(project.active_camera_id, 0)
        self.assertEqual(len(project.camera_keys(1)), 2)
        data = project.to_dict()
        self.assertEqual(data["version"], MULTICAM_FORMAT_VERSION)
        self.assertGreaterEqual(data["version"], MULTICAM_FORMAT_VERSION)
        self.assertEqual([c["id"] for c in data["cameras"]], [0, 1])
        self.assertNotIn("keyframes", data["cameras"][0])
        self.assertEqual(len(data["keyframes"]), 3)
        self.assertNotIn("active_camera", data)
        again = Project.from_dict(json.loads(json.dumps(data)))
        self.assertEqual(again.to_dict(), data)
        # Editing Cam B swaps its keys in; Cam A's keys are still saved as
        # the shot's own keyframes.
        editing = camera_cuts.select_camera(project, 1)
        self.assertEqual([k.x for k in editing.keyframes], [1000.0, 1040.0])
        saved = editing.to_dict()
        self.assertEqual(saved["active_camera"], 1)
        self.assertEqual([k["x"] for k in saved["keyframes"]], [0.0, 20.0, 40.0])
        reloaded = Project.from_dict(json.loads(json.dumps(saved)))
        self.assertEqual(reloaded.active_camera_id, 1)
        self.assertEqual([k.x for k in reloaded.keyframes], [1000.0, 1040.0])
        self.assertEqual([k.x for k in reloaded.camera_keys(0)], [0.0, 20.0, 40.0])

    def test_instant_cut_playback(self):
        project, _ = two_cameras()
        # Uncovered time plays Cam A; the cut plays Cam B from its own start
        # (its first key at 0 s); no blend between.
        self.assertAlmostEqual(project.evaluate(1.0)["x"], 10.0, places=6)
        self.assertAlmostEqual(project.evaluate(2.0 - 1e-4)["x"], 19.999, places=3)
        self.assertAlmostEqual(project.evaluate(2.0)["x"], 1000.0, places=6)
        self.assertAlmostEqual(project.evaluate(2.5)["x"], 1005.0, places=6)
        self.assertAlmostEqual(project.evaluate(3.0 - 1e-4)["x"], 1009.999, places=3)
        # The cut back to Cam A is just as instant at the strip's end.
        self.assertAlmostEqual(project.evaluate(3.0)["x"], 30.0, places=6)
        self.assertEqual(project.master_camera_at(2.5)[0], 1)
        self.assertEqual(project.master_camera_at(3.5)[0], 0)
        self.assertEqual(project.cut_at(3.0), CameraCut(1, 2.0, 1.0))
        self.assertIsNone(project.cut_at(3.5))

    def test_native_master_matches_python(self):
        project, _ = two_cameras()
        blob = native_path.compile_master(project)
        self.assertNotEqual(blob, native_path.compile_project(project))
        for step in range(0, 401):
            time = step / 100.0
            native = native_path.evaluate_blob(blob, time)
            expected = project.evaluate(time)
            with self.subTest(time=time):
                self.assertAlmostEqual(native[0], expected["x"], places=6)
                self.assertAlmostEqual(native[4], expected["yaw"], places=6)
        # The switch is exactly at the cut on both sides.
        self.assertAlmostEqual(native_path.evaluate_blob(blob, 2.0)[0], 1000.0, places=6)
        self.assertLess(native_path.evaluate_blob(blob, 2.0 - 2e-6)[0], 21.0)

    def test_each_cut_strip_replays_its_camera_from_the_start(self):
        """Two back-to-back Cam B strips: each plays Cam B's motion from its
        first key, so the second never sits on Cam B's last pose."""
        project, cam_b = camera_cuts.add_camera(single())
        project = camera_cuts.select_camera(project, cam_b)
        project.keyframes = [key(0.5, 1000.0, 90.0), key(2.5, 1040.0, 110.0)]
        project = camera_cuts.select_camera(project, 0)
        project, _ = camera_cuts.add_cut(project, cam_b, 0.0, 2.12)
        project, _ = camera_cuts.add_cut(project, cam_b, 2.12, 2.98)
        self.assertEqual([(c.start_s, c.end_s) for c in project.camera_cuts],
                         [(0.0, 2.12), (2.12, 5.1)])
        spans = project.master_spans()
        self.assertEqual([(cam, offset) for _b, _e, cam, offset in spans],
                         [(cam_b, 0.5), (cam_b, 0.5 - 2.12)])
        # Both strips start on Cam B's first key and move the same way.
        for start in (0.0, 2.12):
            with self.subTest(start=start):
                self.assertAlmostEqual(project.evaluate(start)["x"], 1000.0, places=9)
                self.assertAlmostEqual(project.evaluate(start + 1.0)["x"],
                                       project.camera_view(cam_b).evaluate(1.5)["x"], places=9)
        self.assertNotAlmostEqual(project.evaluate(3.5)["x"], 1040.0, places=3)
        # The second strip reaches Cam B's last key 2 s in, then holds it.
        self.assertAlmostEqual(project.evaluate(4.12)["x"], 1040.0, places=9)
        # The cut between them is instant: the first strip holds its last
        # frame, the second lands on Cam B's first key.
        self.assertGreater(project.evaluate(2.12 - 1e-4)["x"], 1030.0)
        # Python and native evaluation agree to 1e-12 across the whole shot.
        blob = native_path.compile_master(project)
        for step in range(0, 521):
            time = step / 100.0
            native = native_path.evaluate_blob(blob, time)
            expected = project.evaluate(time)
            with self.subTest(time=time):
                for channel, name in ((0, "x"), (1, "y"), (4, "yaw")):
                    self.assertLessEqual(abs(native[channel] - expected[name]),
                                         1e-12 * max(1.0, abs(expected[name])))
        # Exports mark both cuts, the second one included (Cam B to Cam B).
        take = camera_export.load_take(project, 24)
        self.assertEqual([name for _frame, name in take.cuts], ["Cam B"])
        self.assertEqual(take.cuts[0][0], round(2.12 * 24 + 0.5))

    def test_retime_moves_every_camera_and_cut(self):
        project, _ = two_cameras()
        retimed = copy.deepcopy(project)
        retimed.tick_rate = 64.0
        retimed.retime(32.0)
        self.assertEqual([k.time for k in retimed.camera_keys(1)], [0.0, 8.0])
        self.assertEqual((retimed.camera_cuts[0].start_s, retimed.camera_cuts[0].duration_s),
                         (4.0, 2.0))

    def test_cut_edits_clamp_between_neighbours(self):
        project, cam_b = two_cameras()
        project, index = camera_cuts.add_cut(project, 0, 0.5, 5.0)
        # Clamped to the free gap before Cam B's cut.
        self.assertEqual(index, 0)
        self.assertEqual((project.camera_cuts[0].start_s, project.camera_cuts[0].end_s),
                         (0.5, 2.0))
        moved = camera_cuts.edit_cut(project, 1, 0.0, 1.0)
        self.assertGreaterEqual(moved.camera_cuts[1].start_s, moved.camera_cuts[0].end_s)
        split, right = camera_cuts.split_cut(project, 1, 2.5)
        self.assertEqual(right, 2)
        self.assertEqual([(c.start_s, c.end_s) for c in split.camera_cuts],
                         [(0.5, 2.0), (2.0, 2.5), (2.5, 3.0)])
        switched = camera_cuts.switch_cut(split, 2, 0)
        self.assertEqual(switched.camera_cuts[2].cam_id, 0)
        with self.assertRaises(ValueError):
            camera_cuts.switch_cut(split, 2, 5)
        with self.assertRaises(ValueError):
            camera_cuts.split_cut(project, 1, 2.01)
        # + Cut inside a strip: the second half goes to the next camera.
        recut, right = camera_cuts.split_cut(project, 1, 2.5, 0)
        self.assertEqual([c.cam_id for c in recut.camera_cuts], [0, cam_b, 0])
        self.assertEqual(recut.camera_cuts[right].start_s, 2.5)
        with self.assertRaises(ValueError):
            camera_cuts.split_cut(project, 1, 2.5, 5)

    def test_delete_camera_prunes_its_cuts(self):
        project, cam_b = two_cameras()
        with self.assertRaises(ValueError):
            camera_cuts.delete_camera(project, 0)
        gone = camera_cuts.delete_camera(project, cam_b)
        self.assertEqual(gone.camera_cuts, [])
        # Back to a single-camera shot: saved exactly like one.
        self.assertFalse(gone.multicam)
        self.assertNotIn("cameras", gone.to_dict())
        self.assertEqual(gone.to_dict(), single().to_dict())


    def test_empty_new_camera_keeps_the_cut_guide(self):
        from dolly import visualization_wire
        project, _ = two_cameras()
        project, cam_c = camera_cuts.add_camera(project)
        project = camera_cuts.select_camera(project, cam_c)
        self.assertEqual(project.keyframes, [])
        packet = visualization_wire.build_visualization(project, sequence=4)
        header = visualization_wire.HEADER.unpack_from(packet)
        abi, enabled, selected, count = header[2], header[3], header[4], header[5]
        flags, master = header[12], header[13]
        # Enabled with Cam A's keys as the drawn path (count >= 1, so the
        # native loader's invariants hold) and the cut-assembled master.
        self.assertEqual((abi, enabled, selected, count), (visualization_wire.MASTER_ABI, 1, 0, 3))
        self.assertTrue(flags & visualization_wire.FLAG_MASTER and master > 0)
        # A single-camera shot without keys still clears the guide.
        empty = visualization_wire.build_visualization(Project(), sequence=4)
        self.assertEqual(visualization_wire.HEADER.unpack_from(empty)[3], 0)


class WireTests(unittest.TestCase):
    def test_block_layout(self):
        self.assertEqual(camera_cuts.BLOCK_BYTES, 640)
        self.assertEqual(camera_cuts.CUTS_OFFSET, 2203648 + 56640)
        self.assertLessEqual(camera_cuts.PAGE_OFFSET + camera_cuts.BLOCK_BYTES, 57344)
        header = (ROOT / "native" / "include" / "dolly_camera_cuts.hpp").read_text(
            encoding="utf-8")
        self.assertIn("kPageOffset = 56640", header)
        self.assertIn('sizeof(WireBlock) == 640', header)

    def test_pack_and_unpack(self):
        project, _ = two_cameras()
        project = camera_cuts.rename_camera(project, 1, "Wide")
        data = camera_cuts.pack(6, project)
        self.assertEqual(len(data), camera_cuts.BLOCK_BYTES)
        magic, sequence, abi, active, mask, count, flags = struct.unpack_from("<8s6I", data)
        self.assertEqual((magic, sequence, abi, active, mask, count, flags),
                         (b"DLYCUT01", 6, 1, 0, 0b11, 1, 0))
        block = camera_cuts.unpack(data)
        self.assertEqual([(c["id"], c["name"], c["keys"]) for c in block["cameras"]],
                         [(0, "Cam A", 3), (1, "Wide", 2)])
        self.assertEqual(block["cuts"], [{"cam_id": 1, "start_s": 2.0, "duration_s": 1.0}])
        # A single-camera (or missing) shot publishes the default Cam A.
        default = camera_cuts.unpack(camera_cuts.pack(2, None))
        self.assertEqual(([c["id"] for c in default["cameras"]], default["cuts"]), ([0], []))
        self.assertIsNone(camera_cuts.unpack(b"DLYCUT02" + data[8:]))

    def test_valid_action_mirrors_native(self):
        ok = camera_cuts.valid_action
        self.assertTrue(ok(0, 3, [1, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(0, 8, [0, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(0, 1, [0, 1, 0, 0, 0, 0, 0]))
        self.assertTrue(ok(1, 1, [0, 1.25, 2.0, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 1, [0, 1.25, 0.01, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 1, [0, 1.25, 2.0, 0, 0, 0, 1]))
        self.assertTrue(ok(1, 0, [1, 1.25, 2.0, 0, 0, 0, 1]))
        self.assertFalse(ok(1, 0, [2, 8, 0, 0, 0, 0, 0]))
        self.assertTrue(ok(1, 31, [4, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 32, [4, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [6, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0.5, [4, 0, 0, 0, 0, 0, 0]))
        # Blend (op 5): seconds 0..5, ease id 0..3, optional merge flag.
        self.assertEqual((camera_cuts.CUT_BLEND, camera_cuts.CUT_OPS), (5, 6))
        self.assertTrue(ok(1, 0, [5, 0, 0, 0, 0, 0, 0]))
        self.assertTrue(ok(1, 31, [5, 0.5, 1, 0, 0, 0, 0]))
        self.assertTrue(ok(1, 0, [5, 5.0, 3, 0, 0, 0, 1]))
        self.assertFalse(ok(1, 0, [5, 5.01, 1, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [5, -0.1, 1, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [5, 0.5, 4, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [5, 0.5, 1.5, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [5, 0.5, 1, 1, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [5, 0.5, 1, 0, 0, 0, 2]))
        self.assertFalse(ok(1, 0, [4, float("nan"), 0, 0, 0, 0, 0]))
        # Split: pose[2] = 1 + the second half's camera, 0 keeps it.
        self.assertTrue(ok(1, 0, [3, 2.5, 0, 0, 0, 0, 0]))
        self.assertTrue(ok(1, 0, [3, 2.5, 2, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [3, 2.5, 9, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [3, 2.5, 1.5, 0, 0, 0, 0]))
        self.assertFalse(ok(1, 0, [3, 2.5, 1, 1, 0, 0, 0]))
        # Rename: op 3 with the name in pose[1..6]; op 4 is unknown.
        self.assertEqual((camera_cuts.CAMERA_RENAME, camera_cuts.CAMERA_OPS), (3, 4))
        self.assertTrue(ok(0, 1, [3, *camera_cuts.encode_name("Wide")]))
        self.assertFalse(ok(0, 1, [3, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(0, 1, [4, 0, 0, 0, 0, 0, 0]))

    def test_rename_words_mirror_native(self):
        words = camera_cuts.encode_name("Wide")
        self.assertEqual(words, [float(0x65646957), 0.0, 0.0, 0.0, 0.0, 0.0])
        self.assertEqual(camera_cuts.decode_name(words), "Wide")
        name = "ABCDEFGHIJKLMNOPQRSTUVW"
        self.assertEqual(camera_cuts.decode_name(camera_cuts.encode_name(name)), name)
        self.assertEqual(camera_cuts.decode_name(camera_cuts.encode_name("Cam \u00e9")),
                         "Cam \u00e9")
        for bad in ("", "   ", "ABCDEFGHIJKLMNOPQRSTUVWX", "Tab\tName", "Del\x7f"):
            with self.subTest(name=bad), self.assertRaises(ValueError):
                camera_cuts.encode_name(bad)
        for bad in ([4294967296.0, 0, 0, 0, 0, 0], [65.5, 0, 0, 0, 0, 0],
                    [float(0x00410041), 0, 0, 0, 0, 0], [0, 0, 0, 0, 0, 0],
                    [float(0xC3), 0, 0, 0, 0, 0], [1, 2, 3]):
            with self.subTest(words=bad), self.assertRaises(ValueError):
                camera_cuts.decode_name(bad)
        header = (ROOT / "native" / "include" / "dolly_camera_cuts.hpp").read_text(encoding="utf-8")
        for text in ("kCameraRename = 3", "kCameraOps = 4", "kNameWords = 6",
                     "kNameMaxBytes = kNameBytes - 1"):
            self.assertIn(text, header)
        panel = (ROOT / "native" / "src" / "dolly_anim_panel.cpp").read_text(encoding="utf-8")
        for text in ('"##anim-cam-rename"', "camera_cuts::kCameraRename",
                     "camera_cuts::encode_name"):
            self.assertIn(text, panel)

    def test_actions_are_appended_last(self):
        self.assertEqual(editor_wire.CAMERA_CUT_ACTIONS, ("scene_anim_camera", "scene_anim_cut"))
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-51:-49], editor_wire.CAMERA_CUT_ACTIONS)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneAnimCamera) == 195", header)
        self.assertIn("SceneAnimCut) == 196", header)
        doc = (ROOT / "docs" / "internal" / "SCENE_SANDBOX_WIRE.md").read_text(encoding="utf-8")
        for text in ("DLYCUT01", "`scene_anim_camera`", "`scene_anim_cut`",
                     "kEditorCameraCutsOffset"):
            self.assertIn(text, doc)


class ExportTests(unittest.TestCase):
    def test_single_camera_exports_have_no_cut_data(self):
        project = single()
        jsx, _ = camera_export.build_jsx(project, 24)
        usda, _ = camera_export.build_usda(project, 24)
        self.assertNotIn("cutFrames", jsx)
        self.assertNotIn("cameraCuts", usda)

    def test_cut_exports_hold_the_frame_before_each_cut(self):
        project, _ = two_cameras()
        take = camera_export.load_take(project, 24)
        self.assertEqual(take.cuts, ((48, "Cam B"), (72, "Cam A")))
        # Per-frame samples jump at the cut instead of blending.
        xs = [frame.position[0] for frame in take.frames]
        self.assertAlmostEqual(xs[47], 47 / 24 * 10, places=4)
        self.assertAlmostEqual(xs[48], 1000.0, places=4)
        jsx, _ = camera_export.build_jsx(project, 24, take=take)
        self.assertIn("var cutFrames = ", jsx)
        self.assertIn("KeyframeInterpolationType.HOLD", jsx)
        self.assertIn("Cut to ", jsx)
        usda, _ = camera_export.build_usda(project, 24, take=take)
        self.assertIn("cameraCuts", usda)
        self.assertIn("47.999", usda)


class DispatchTests(unittest.TestCase):
    make_app = appearance.AppearanceDispatchTests.make_app
    dispatch = appearance.AppearanceDispatchTests.dispatch
    event = staticmethod(appearance.AppearanceDispatchTests.event)

    def app_with_shot(self):
        app = self.make_app()
        app.project = copy.deepcopy(single())
        return app

    def test_camera_and_cut_edits_are_single_undo_steps(self):
        app = self.app_with_shot()
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_camera", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.camera_ids(), [0, 1])
        self.assertEqual(app.project.active_camera_id, 1)
        self.assertEqual(app.project.keyframes, [])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.dispatch(app, "scene_anim_cut", 1, [0, 1.0, 1.5, 0, 0, 0, 0])
        self.assertEqual(app.project.camera_cuts, [CameraCut(1, 1.0, 1.5)])
        self.assertEqual(len(app.history_keys), steps + 2)
        # A drag's frames merge into one step.
        for start in (1.1, 1.2, 1.3):
            self.dispatch(app, "scene_anim_cut", 0, [1, start, 1.5, 0, 0, 0, 1])
        self.assertEqual(app.project.camera_cuts[0].start_s, 1.3)
        self.assertEqual(len(set(app.history_keys[steps + 2:])), 1)
        self.dispatch(app, "scene_anim_camera", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.active_camera_id, 0)
        self.assertEqual(len(app.project.keyframes), 3)
        self.dispatch(app, "scene_anim_camera", 1, [2, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.multicam)
        self.assertEqual(app.project.camera_cuts, [])
        for action, value, pose in (("scene_anim_camera", 8, [0, 0, 0, 0, 0, 0, 0]),
                                    ("scene_anim_camera", 0, [3, 0, 0, 0, 0, 0, 0]),
                                    ("scene_anim_camera", 0, [4, 0, 0, 0, 0, 0, 0]),
                                    ("scene_anim_cut", 0, [9, 0, 0, 0, 0, 0, 0]),
                                    ("scene_anim_cut", 0, [4, 0, 0, 0, 0, 0, 0])):
            with self.subTest(action=action, pose=pose), self.assertRaises(ValueError):
                self.dispatch(app, action, value, pose)

    def test_rename_is_one_undo_step_and_survives_a_round_trip(self):
        app = self.app_with_shot()
        self.dispatch(app, "scene_anim_camera", 0, [1, 0, 0, 0, 0, 0, 0])
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_camera", 1, [3, *camera_cuts.encode_name("  Close-up ")])
        self.assertEqual(app.project.camera_name(1), "Close-up")
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertIn("Renamed", app.status)
        # The same name again records nothing.
        self.dispatch(app, "scene_anim_camera", 1, [3, *camera_cuts.encode_name("Close-up")])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.dispatch(app, "scene_anim_camera", 0, [3, *camera_cuts.encode_name("Master")])
        self.assertEqual(app.project.camera_name(0), "Master")
        loaded = Project.from_dict(app.project.to_dict())
        self.assertEqual((loaded.camera_name(0), loaded.camera_name(1)), ("Master", "Close-up"))
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_camera", 5, [3, *camera_cuts.encode_name("Ghost")])

    def test_step_lens_master_continuity_and_jsx_linear_hold(self):
        from dolly import editor_publication
        kf = lambda t, x, ar, ls: Keyframe(time=t, x=x, y=0.0, z=64.0, pitch=0.0, yaw=0.0,
                                           roll=0.0, aspect_ratio=ar, lens_scale=ls)
        p = Project(keyframes=[
            kf(0.0, 0.0, 1.777, 0.5),
            kf(2.0, 100.0, 2.39, 0.9),
            kf(4.0, 200.0, 1.33, 0.6),
        ], lens_interpolation="step")
        p, cam_b = camera_cuts.add_camera(p)
        p = camera_cuts.select_camera(p, cam_b)
        p.keyframes = [kf(0.0, 500.0, 1.777, 0.75), kf(4.0, 600.0, 1.777, 0.75)]
        p = camera_cuts.select_camera(p, 0)
        p, _ = camera_cuts.add_cut(p, cam_b, 2.5, 1.5)
        blob = native_path.compile_master(p)
        # Verify segment endpoint continuity matches NativePath::load()'s invariant.
        magic, ver, seg_count, ch_count, _ = struct.unpack_from("<8sIIII", blob, 0)
        self.assertEqual(magic, native_path.MAGIC)
        header_size = native_path.LENS_HEADER.size if ver == 2 else native_path.HEADER.size
        seg_size = native_path.SEGMENT_TIMES.size + ch_count * native_path.CHANNEL_RECORD.size
        self.assertEqual(len(blob), header_size + seg_count * seg_size)
        prev_right = None
        for i in range(seg_count):
            off = header_size + i * seg_size
            t0, t1 = native_path.SEGMENT_TIMES.unpack_from(blob, off)
            self.assertGreater(t1, t0)
            rights = []
            for ch in range(ch_count):
                kind, flags, left, right, d0, d1 = native_path.CHANNEL_RECORD.unpack_from(
                    blob, off + native_path.SEGMENT_TIMES.size + ch * native_path.CHANNEL_RECORD.size)
                if prev_right is not None:
                    self.assertEqual(left, prev_right[ch])
                rights.append(right)
            prev_right = rights
        script, _ = camera_export.build_jsx(p, 30.0)
        self.assertIn("KeyframeInterpolationType.LINEAR,\n", script)
        self.assertIn("KeyframeInterpolationType.HOLD)", script)
        # _camera_signature tracks active camera key count changes.
        sig_before = editor_publication._camera_signature(p)
        p2 = copy.deepcopy(p)
        p2.keyframes.pop()
        self.assertNotEqual(sig_before, editor_publication._camera_signature(p2))
        # Malformed boolean active_camera is rejected by from_dict.
        bad = p.to_dict()
        bad["active_camera"] = False
        with self.assertRaises(ValueError):
            Project.from_dict(bad)

    def test_cut_compile_master_handles_ieee754_offset_knots_and_eases(self):
        kf = lambda t, x, ease=None: Keyframe(time=t, x=x, y=0.0, z=64.0, pitch=0.0, yaw=0.0,
                                              roll=0.0, ease=ease)
        # Non-power-of-two cut start (1.3 s) with interior key at 0.2 s where
        # (0.2 - (-1.3)) + (-1.3) = 0.19999999999999996 != 0.2 in IEEE-754.
        p = Project(keyframes=[kf(0.0, 0.0), kf(5.0, 50.0)])
        p, cam_b = camera_cuts.add_camera(p)
        p = camera_cuts.select_camera(p, cam_b)
        p.keyframes = [kf(0.0, 100.0), kf(0.2, 200.0), kf(1.0, 400.0)]
        p, cam_c = camera_cuts.add_camera(p)
        p = camera_cuts.select_camera(p, cam_c)
        p.keyframes = [kf(0.1, 1000.0, ease="smooth"), kf(2.1, 1400.0)]
        p = camera_cuts.select_camera(p, 0)
        p, _ = camera_cuts.add_cut(p, cam_b, 1.3, 1.0)
        p, _ = camera_cuts.add_cut(p, cam_c, 2.6, 2.0)
        blob = native_path.compile_master(p)
        magic, ver, seg_count, ch_count, _ = struct.unpack_from("<8sIIII", blob, 0)
        self.assertEqual(magic, native_path.MAGIC)
        header_size = native_path.LENS_HEADER.size if ver == 2 else native_path.HEADER.size
        seg_size = native_path.SEGMENT_TIMES.size + ch_count * native_path.CHANNEL_RECORD.size
        prev_right = None
        for i in range(seg_count):
            off = header_size + i * seg_size
            t0, t1 = native_path.SEGMENT_TIMES.unpack_from(blob, off)
            self.assertGreater(t1, t0)
            rights = []
            for ch in range(ch_count):
                _kind, _flags, left, right, _d0, _d1 = native_path.CHANNEL_RECORD.unpack_from(
                    blob, off + native_path.SEGMENT_TIMES.size + ch * native_path.CHANNEL_RECORD.size)
                if prev_right is not None:
                    self.assertEqual(left, prev_right[ch])
                rights.append(right)
            prev_right = rights
        for sample_t in (1.35, 1.5, 1.9, 2.65, 3.6, 4.5):
            py_pose = p.evaluate(sample_t)
            native_pose = native_path.evaluate_blob(blob, sample_t)
            self.assertAlmostEqual(native_pose[0], py_pose["x"], places=5)


if __name__ == "__main__":
    unittest.main()
