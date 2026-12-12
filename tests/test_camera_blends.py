"""Smooth blended camera cuts: CameraCut.blend_s / blend_ease, the blended
master camera in playback, the native path and exports, the scene_anim_cut
op 5 action, the DLYTME01 block and Stage Collab sync."""
import copy
import json
import math
import unittest
from pathlib import Path

from dolly import camera_cuts, camera_export, collab_session, native_path, shot_timing
from dolly.path import (BLEND_EASES, BLEND_MAX, LATEST_FORMAT_VERSION, SPEED_BLEND_FORMAT_VERSION,
                        CameraCut, Keyframe, Project, blend_weight)

import test_rig_appearance as appearance

ROOT = Path(__file__).resolve().parents[1]


def key(time, x, yaw=0.0):
    return Keyframe(time=time, x=x, y=0.0, z=64.0, pitch=0.0, yaw=yaw, roll=0.0)


def two_cameras(blend=0.0, ease="smooth"):
    """Cam A moves along x from 0 to 40 (yaw 0); Cam B sits at x 1000..1040
    (yaw 90). Cam B's strip plays 2..3 s, replaying Cam B from its first key."""
    project = Project(keyframes=[key(0.0, 0.0), key(2.0, 20.0), key(4.0, 40.0)])
    project, cam_b = camera_cuts.add_camera(project)
    project = camera_cuts.select_camera(project, cam_b)
    project.keyframes = [key(0.0, 1000.0, 90.0), key(4.0, 1040.0, 90.0)]
    project, _ = camera_cuts.add_cut(project, cam_b, 2.0, 1.0, blend, ease)
    return camera_cuts.select_camera(project, 0)


class WeightTests(unittest.TestCase):
    def test_eases_run_from_zero_to_one(self):
        self.assertEqual(BLEND_EASES, ("linear", "smooth", "ease_in", "ease_out"))
        for ease in BLEND_EASES:
            with self.subTest(ease=ease):
                self.assertEqual(blend_weight(ease, 0.0), 0.0)
                self.assertEqual(blend_weight(ease, 1.0), 1.0)
                self.assertEqual(blend_weight(ease, -1.0), 0.0)
                self.assertEqual(blend_weight(ease, 2.0), 1.0)
        self.assertEqual(blend_weight("linear", 0.25), 0.25)
        self.assertEqual(blend_weight("smooth", 0.5), 0.5)
        self.assertEqual(blend_weight("ease_in", 0.5), 0.25)
        self.assertEqual(blend_weight("ease_out", 0.5), 0.75)


class ModelTests(unittest.TestCase):
    def test_hard_cut_shot_is_byte_identical(self):
        hard = two_cameras()
        data = hard.to_dict()
        self.assertLess(data["version"], SPEED_BLEND_FORMAT_VERSION)
        self.assertNotIn("blend_s", json.dumps(data["camera_cuts"]))
        self.assertEqual(native_path.compile_master(hard),
                         native_path.compile_master(camera_cuts.set_cut_blend(hard, 0, 0.0)))

    def test_blend_round_trip_and_version(self):
        self.assertEqual(SPEED_BLEND_FORMAT_VERSION, 26)
        self.assertGreaterEqual(LATEST_FORMAT_VERSION, SPEED_BLEND_FORMAT_VERSION)
        project = camera_cuts.set_cut_blend(two_cameras(), 0, 0.5, "ease_out")
        data = json.loads(json.dumps(project.to_dict()))
        self.assertEqual(data["version"], SPEED_BLEND_FORMAT_VERSION)
        self.assertEqual(data["camera_cuts"][0]["blend_s"], 0.5)
        self.assertEqual(data["camera_cuts"][0]["blend_ease"], "ease_out")
        loaded = Project.from_dict(data)
        self.assertEqual(loaded.camera_cuts, [CameraCut(1, 2.0, 1.0, 0.5, "ease_out")])
        # An older shot never carries the members.
        data["version"] = SPEED_BLEND_FORMAT_VERSION - 1
        with self.assertRaises(ValueError):
            Project.from_dict(data)

    def test_invalid_blends_are_refused(self):
        project = two_cameras()
        for blend, ease in ((-0.1, "smooth"), (BLEND_MAX + 0.1, "smooth"), (math.nan, "smooth"),
                            (0.5, "bounce")):
            with self.subTest(blend=blend, ease=ease):
                candidate = copy.deepcopy(project)
                candidate.camera_cuts = [CameraCut(1, 2.0, 1.0, blend, ease)]
                with self.assertRaises(ValueError):
                    candidate.validate()

    def test_blend_moves_smoothly_between_the_cameras(self):
        project = two_cameras(0.5, "smooth")
        # Before the strip: Cam A. At its start: still Cam A (weight 0); over
        # 0.5 s it eases into Cam B, which keeps playing its own timeline.
        self.assertAlmostEqual(project.evaluate(1.9)["x"], 19.0, places=6)
        self.assertAlmostEqual(project.evaluate(2.0)["x"], 20.0, places=6)
        middle = project.evaluate(2.25)
        self.assertAlmostEqual(middle["x"], (22.5 + 1002.5) / 2, places=4)
        self.assertAlmostEqual(middle["yaw"], 45.0, places=4)
        self.assertAlmostEqual(project.evaluate(2.5)["x"], 1005.0, places=6)
        self.assertAlmostEqual(project.evaluate(2.75)["x"], 1007.5, places=6)
        # The end of the strip is still a hard cut back to Cam A.
        self.assertAlmostEqual(project.evaluate(3.0)["x"], 30.0, places=6)
        # No step anywhere inside the blend.
        previous = project.evaluate(2.0)["x"]
        for step in range(1, 51):
            current = project.evaluate(2.0 + step / 100)["x"]
            self.assertLess(abs(current - previous), 60.0)
            previous = current

    def test_yaw_takes_the_shortest_way(self):
        project = two_cameras(1.0, "linear")
        cam_b = next(camera for camera in project.cameras if camera.id == 1)
        cam_b.keyframes = [key(0.0, 1000.0, -170.0), key(4.0, 1040.0, -170.0)]
        cam_a_yaw = 170.0
        project.keyframes = [key(0.0, 0.0, cam_a_yaw), key(4.0, 40.0, cam_a_yaw)]
        project.validate()
        middle = project.evaluate(2.5)["yaw"]
        # 170 -> 190 (-170) through 180, never back through 0.
        self.assertAlmostEqual(math.remainder(middle - 180.0, 360.0), 0.0, places=4)

    def test_effective_blend_rules(self):
        project = two_cameras(0.5)
        self.assertEqual([row[1:4] for row in project.master_blends()], [(2.0, 2.5, "smooth")])
        # A blend longer than the strip is clipped to it.
        longer = copy.deepcopy(project)
        longer.camera_cuts = [CameraCut(1, 2.0, 1.0, 1.0, "smooth")]
        self.assertEqual([row[1:3] for row in longer.master_blends()], [(2.0, 3.0)])
        # A strip at 0 s has nothing to blend out of: a hard cut.
        first = copy.deepcopy(project)
        first.camera_cuts = [CameraCut(1, 0.0, 1.0, 0.5, "smooth")]
        self.assertEqual(first.master_blends(), [])
        # No blend: no row.
        self.assertEqual(two_cameras().master_blends(), [])

    def test_native_master_matches_the_blend(self):
        for ease in BLEND_EASES:
            project = two_cameras(0.5, ease)
            blob = native_path.compile_master(project)
            for step in range(0, 401):
                time = step / 100.0
                native = native_path.evaluate_blob(blob, time)
                expected = project.evaluate(time)
                with self.subTest(ease=ease, time=time):
                    self.assertLessEqual(abs(native[0] - expected["x"]), 2.5e-3)
                    self.assertLessEqual(abs(native[4] - expected["yaw"]), 3.9e-5 * 360)

    def test_set_cut_blend_clamps_and_keeps_identity(self):
        project = two_cameras()
        self.assertIs(camera_cuts.set_cut_blend(project, 0, 0.0), project)
        blended = camera_cuts.set_cut_blend(project, 0, 9.0)
        self.assertEqual(blended.camera_cuts[0].blend_s, 1.0)  # the strip's length
        self.assertEqual(blended.camera_cuts[0].blend_ease, "smooth")
        eased = camera_cuts.set_cut_blend(blended, 0, 1.0, "linear")
        self.assertEqual(eased.camera_cuts[0].blend_ease, "linear")
        hard = camera_cuts.set_cut_blend(eased, 0, 0.0)
        self.assertEqual(hard.camera_cuts[0].blend_s, 0.0)
        with self.assertRaises(ValueError):
            camera_cuts.set_cut_blend(project, 4, 0.5)
        # Trimming a strip under its blend shortens the blend.
        trimmed = camera_cuts.edit_cut(blended, 0, 2.0, 0.4)
        self.assertEqual(trimmed.camera_cuts[0].blend_s, 0.4)

    def test_retime_scales_the_blend(self):
        project = two_cameras(0.5)
        project.tick_rate = 64.0
        project.retime(32.0)
        self.assertAlmostEqual(project.camera_cuts[0].blend_s, 1.0, places=9)


class ExportTests(unittest.TestCase):
    def test_exports_sample_the_blend(self):
        project = two_cameras(0.5)
        take = camera_export.sample_camera(project, 24.0)
        xs = [frame.position[0] for frame in take.frames]
        # Frame 48 is the blend's first frame (still Cam A), frame 60 its end.
        self.assertAlmostEqual(xs[48], 20.0, places=4)
        self.assertAlmostEqual(xs[60], 1005.0, places=4)
        self.assertTrue(20.0 < xs[54] < 1005.0)


class WireTests(unittest.TestCase):
    def test_block_layout_matches_native(self):
        self.assertEqual((shot_timing.BLOCK_BYTES, shot_timing.WIRE_OFFSET), (1200, 2273792))
        header = (ROOT / "native" / "include" / "dolly_shot_timing.hpp").read_text(encoding="utf-8")
        for text in ("sizeof(WireBlock) == 1200", "kWireOffset == 2273792",
                     "'D', 'L', 'Y', 'T', 'M', 'E', '0', '1'"):
            self.assertIn(text, header)
        cuts = (ROOT / "native" / "include" / "dolly_camera_cuts.hpp").read_text(encoding="utf-8")
        self.assertIn("kCutBlend = 5, kCutOps = 6", cuts)
        self.assertIn("kBlendMax = 5.0", cuts)

    def test_pack_reports_the_blend_that_plays(self):
        project = two_cameras(0.5, "ease_in")
        block = shot_timing.pack(4, project)
        self.assertEqual(len(block), shot_timing.BLOCK_BYTES)
        decoded = shot_timing.unpack(block)
        self.assertEqual(decoded["sequence"], 4)
        self.assertEqual(decoded["blends"], [{"blend_s": 0.5, "effective_s": 0.5,
                                              "ease": "ease_in"}])
        self.assertEqual(decoded["keys"], [])
        self.assertEqual(decoded["shot_duration"], decoded["out_duration"])
        # A strip at 0 s blends nothing: effective 0, authored kept.
        first = copy.deepcopy(project)
        first.camera_cuts = [CameraCut(1, 0.0, 1.0, 0.5, "smooth")]
        self.assertEqual(shot_timing.unpack(shot_timing.pack(2, first))["blends"][0]["effective_s"],
                         0.0)
        with self.assertRaises(ValueError):
            shot_timing.pack(-1, project)
        self.assertIsNone(shot_timing.unpack(shot_timing.pack(3, project)))  # odd sequence
        self.assertIsNone(shot_timing.unpack(block[:-1]))


class DispatchTests(unittest.TestCase):
    make_app = appearance.AppearanceDispatchTests.make_app
    dispatch = appearance.AppearanceDispatchTests.dispatch
    event = staticmethod(appearance.AppearanceDispatchTests.event)

    def test_blend_edits_are_single_undo_steps(self):
        app = self.make_app()
        app.project = two_cameras()
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_cut", 0, [5, 0.5, 1, 0, 0, 0, 0])
        self.assertEqual(app.project.camera_cuts[0].blend_s, 0.5)
        self.assertEqual(len(app.history_keys), steps + 1)
        # A drag's frames merge into one step.
        for blend in (0.6, 0.7, 0.8):
            self.dispatch(app, "scene_anim_cut", 0, [5, blend, 1, 0, 0, 0, 1])
        self.assertEqual(app.project.camera_cuts[0].blend_s, 0.8)
        self.assertEqual(len(set(app.history_keys[steps + 1:])), 1)
        # The same value again changes nothing and adds no step.
        before = len(app.history_keys)
        self.dispatch(app, "scene_anim_cut", 0, [5, 0.8, 1, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), before)
        self.dispatch(app, "scene_anim_cut", 0, [5, 0.8, 3, 0, 0, 0, 0])
        self.assertEqual(app.project.camera_cuts[0].blend_ease, "ease_out")
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_cut", 0, [5, 5.5, 1, 0, 0, 0, 0])


class CollabTests(unittest.TestCase):
    def test_cut_values_carry_the_blend(self):
        project = two_cameras(0.5, "linear")
        items = collab_session._camera_items(project)
        values = [value for name, value in items.items() if name.startswith("anim_cut:")]
        self.assertEqual(values, [{"cam_id": 1, "start_s": 2.0, "duration_s": 1.0,
                                   "blend_s": 0.5, "blend_ease": "linear"}])
        hard = collab_session._camera_items(two_cameras())
        self.assertNotIn("blend_s", json.dumps(hard))

    def test_a_bad_blend_never_drops_the_cut(self):
        raw = [{"cam_id": 1, "start_s": 2.0, "duration_s": 1.0, "blend_s": "x"},
               {"cam_id": 1, "start_s": 4.0, "duration_s": 0.5, "blend_s": 0.25,
                "blend_ease": "bounce"},
               {"cam_id": 1, "start_s": 5.0, "duration_s": 0.5, "blend_s": 9.0,
                "blend_ease": "ease_out"}]
        cuts = collab_session._valid_cuts(raw, {0, 1})
        # Bad values play as a hard cut; a long blend is clamped to its strip.
        self.assertEqual(cuts, [CameraCut(1, 2.0, 1.0), CameraCut(1, 4.0, 0.5),
                                CameraCut(1, 5.0, 0.5, 0.5, "ease_out")])


if __name__ == "__main__":
    unittest.main()
