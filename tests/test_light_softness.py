"""Stage 37: light softness (model, DLYSCN01 ABI 2, DLYANM01 ABI 3, the
setter action with Auto-Key), the Stage + Anim capture plan and the Anim
dock's full-shot camera requests."""
from __future__ import annotations

from pathlib import Path
import struct
from types import SimpleNamespace
import math
import unittest

from dolly import anim_timeline as anim, editor_dispatch, object_picker as picks, object_wire
from dolly.object_model import DEFAULT_SOFTNESS, SOFTNESS_MAX, SOFTNESS_MIN, PlacedObject
from dolly.path import Keyframe, Project
from dolly.ui import shot_commands
import test_anim_timeline as anim_cases

ROOT = Path(__file__).resolve().parents[1]


def spot(**values):
    obj = PlacedObject(library_id="spot_light", kind="light", light_type="spot",
                       uid=values.pop("uid", 5), position=[1.0, 2.0, 3.0], **values)
    obj.validate()
    return obj


def key(time_s, x=0.0):
    return Keyframe(time=time_s, x=x, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0)


class ModelTests(unittest.TestCase):
    def test_range_default_and_json(self):
        self.assertEqual((SOFTNESS_MIN, SOFTNESS_MAX, DEFAULT_SOFTNESS), (0.0, 1.0, 0.0))
        hard = spot()
        self.assertNotIn("softness", hard.to_dict())  # older files stay byte-identical
        soft = spot(softness=0.35)
        data = soft.to_dict()
        self.assertEqual(data["softness"], 0.35)
        self.assertEqual(PlacedObject.from_dict(data).softness, 0.35)
        self.assertEqual(PlacedObject.from_dict(hard.to_dict()).softness, 0.0)
        for bad in (-0.01, 1.01, math.nan, math.inf):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                spot(softness=bad)

    def test_set_properties_and_place_light(self):
        project = Project(name="Lights")
        project = picks.place_light(project, "spot", [0.0, 0.0, 0.0], softness=0.5)
        self.assertEqual(project.objects[0].softness, 0.5)
        edited = picks.set_properties(project, 0, softness=0.25)
        self.assertEqual(edited.objects[0].softness, 0.25)
        self.assertEqual(project.objects[0].softness, 0.5)  # a new project
        with self.assertRaises(ValueError):
            picks.set_properties(project, 0, softness=1.5)
        project = picks.place(project, "crate", [0.0, 0.0, 0.0])
        with self.assertRaisesRegex(ValueError, "not a light"):
            picks.set_properties(project, 1, softness=0.5)


class SandboxWireTests(unittest.TestCase):
    def test_softness_rides_at_the_end_of_the_row(self):
        self.assertEqual(object_wire.SCENE_SANDBOX_ABI, 2)
        self.assertEqual(object_wire.SCENE_SANDBOX_ROW.size, 396)
        data = object_wire.pack_sandbox(2, [spot(softness=0.75), spot(uid=6)])
        rows = object_wire.unpack_sandbox(data)["objects"]
        self.assertEqual([round(row["softness"], 6) for row in rows], [0.75, 0.0])
        # The float sits at byte 392 of the first row.
        offset = object_wire.SCENE_SANDBOX_HEADER.size + 392
        self.assertEqual(data[offset:offset + 4], struct.pack("<f", 0.75))
        header = (ROOT / "native" / "include" / "dolly_scene_sandbox.hpp").read_text(
            encoding="utf-8")
        self.assertIn("kAbi = 2", header)
        self.assertIn("offsetof(SceneSandboxWireRow, softness) == 392", header)

    def test_a_bad_softness_is_refused(self):
        data = bytearray(object_wire.pack_sandbox(2, [spot(softness=0.5)]))
        offset = object_wire.SCENE_SANDBOX_HEADER.size + 392
        for bad in (1.5, -0.5, math.nan):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                struct.pack_into("<f", data, offset, bad)
                object_wire.unpack_sandbox(bytes(data))


class AnimSoftnessTests(unittest.TestCase):
    def test_keys_carry_softness_only_when_keyed(self):
        light = spot(softness=0.4)
        values = anim.move_values(light)
        self.assertEqual(values["softness"], 0.4)
        self.assertNotIn("softness", anim.move_values(spot()))
        timeline, _ = anim.capture_move({}, 5, 0.0, spot())
        timeline, _ = anim.capture_move(timeline, 5, 2.0, light)
        moves = anim.validate(timeline)["moves"]
        self.assertNotIn("softness", moves[0])
        self.assertEqual(moves[1]["softness"], 0.4)
        # One key carries softness: the track exists and an unkeyed one means 0.
        sample = anim.evaluate_move(timeline, 5, 1.0)
        self.assertAlmostEqual(sample["softness"], 0.2)
        self.assertAlmostEqual(anim.evaluate_move(timeline, 5, 9.0)["softness"], 0.4)
        # A timeline whose keys never carry softness leaves the light's own.
        plain, _ = anim.capture_move({}, 5, 0.0, spot())
        self.assertNotIn("softness", anim.evaluate_move(plain, 5, 0.0))

    def test_pack_and_unpack(self):
        self.assertEqual((anim.ABI, anim.MOVE_KEY.size, anim.BLOCK_BYTES), (3, 76, 56624))
        light = spot(softness=0.6)
        keyed, _ = anim.capture_move({}, 5, 1.0, light)
        data = anim.pack(2, keyed, [light])
        values = anim.MOVE_KEY.unpack_from(data, anim.MOVES_OFFSET)
        self.assertAlmostEqual(values[-1], 0.6, places=6)
        back = anim.unpack(data)["timeline"]["moves"][0]
        self.assertAlmostEqual(back["softness"], 0.6, places=6)
        # A light with no softness track publishes its own softness.
        plain, _ = anim.capture_move({}, 5, 1.0, spot())
        data = anim.pack(2, plain, [spot(softness=0.3)])
        self.assertAlmostEqual(anim.MOVE_KEY.unpack_from(data, anim.MOVES_OFFSET)[-1], 0.3,
                               places=6)
        # A prop key publishes 0.
        prop, _ = anim.capture_move({}, 9, 1.0, {"uid": 9, "kind": "prop",
                                                 "position": [0, 0, 0]})
        data = anim.pack(2, prop)
        self.assertEqual(anim.MOVE_KEY.unpack_from(data, anim.MOVES_OFFSET)[-1], 0.0)
        bad = bytearray(anim.pack(2, keyed, [light]))
        struct.pack_into("<f", bad, anim.MOVES_OFFSET + 72, 2.0)
        with self.assertRaises(ValueError):
            anim.unpack(bytes(bad))

    def test_validation(self):
        good = anim_cases.timeline(moves=[anim_cases.move_key(
            uid=5, intensity=1.0, color=[1, 1, 1], softness=0.5)])
        self.assertEqual(anim.validate(good)["moves"][0]["softness"], 0.5)
        zero = anim_cases.timeline(moves=[anim_cases.move_key(
            uid=5, intensity=1.0, color=[1, 1, 1], softness=0.0)])
        self.assertNotIn("softness", anim.validate(zero)["moves"][0])
        for value in (1.5, -0.1, math.nan):
            bad = anim_cases.timeline(moves=[anim_cases.move_key(
                uid=5, intensity=1.0, color=[1, 1, 1], softness=value)])
            with self.subTest(value=value), self.assertRaises(ValueError):
                anim.validate(bad)
        prop = anim_cases.timeline(moves=[anim_cases.move_key(uid=5, softness=0.5)])
        with self.assertRaises(ValueError):
            anim.validate(prop)


class SetterActionTests(unittest.TestCase):
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    event = staticmethod(anim_cases.DispatchTests.event)

    def place_light(self, app):
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        return len(app.project.objects) - 1

    def test_set_softness_with_undo_and_autokey(self):
        app = self.make_app()
        light = self.place_light(app)
        self.dispatch(app, "scene_sandbox_set_softness", light, [0.45, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[light].softness, 0.45)
        self.assertFalse(app.project.anim_timeline)  # Auto-Key off: nothing keyed
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[light].softness, 0.0)
        app.shot_history.move(redo=True)
        for bad in ([1.2, 0, 0, 0, 0, 0, 0], [-0.1, 0, 0, 0, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_set_softness", light, bad)
        # Auto-Key on: the edit keys the light at the playhead.
        self.dispatch(app, "scene_anim_timeline", 0, [3, 1, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 2.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_set_softness", light, [0.8, 0, 0, 0, 0, 0, 0])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual([(m["time_s"], m["softness"]) for m in moves], [(2.0, 0.8)])

    def test_a_prop_has_no_softness(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 0, [10, 20, 30, 0, 0, 0, 1])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_softness", 0, [0.5, 0, 0, 0, 0, 0, 0])


class DesktopSceneTabTests(unittest.TestCase):
    """The desktop Scene tab's Softness slider and its key diamond."""

    def setUp(self):
        import test_stage_ui
        self.case = test_stage_ui.AppCase("run")
        self.case.setUp()
        self.addCleanup(self.case.tearDown)
        self.app = self.case.app

    def test_slider_edit_and_key(self):
        app = self.app
        app.project = picks.place_light(Project(name="Scene"), "spot", [0.0, 0.0, 0.0])
        app._scene_selected = 0
        errors = []
        app._error = lambda title, exc: errors.append(f"{title}: {exc}")
        app.scene_object_vars["softness"].set(42.5)
        app._scene_object_changed("softness")
        self.assertEqual(errors, [])
        self.assertEqual(app.project.objects[0].softness, 0.425)
        # Out of range is refused, the object keeps its softness.
        app.scene_object_vars["softness"].set(140)
        app._scene_object_changed("softness")
        self.assertEqual(len(errors), 1)
        self.assertEqual(app.project.objects[0].softness, 0.425)
        # The key diamond keys the light, softness included, at the playhead.
        app._anim_playhead = 1.25
        app._scene_key_object("softness")
        self.assertEqual(len(errors), 1)
        moves = app.project.anim_timeline["moves"]
        self.assertEqual([(m["time_s"], m["softness"]) for m in moves], [(1.25, 0.425)])
        # A keyed light: a later softness edit re-keys at the playhead.
        app._anim_playhead = 3.0
        app.scene_object_vars["softness"].set(80)
        app._scene_object_changed("softness")
        moves = sorted(app.project.anim_timeline["moves"], key=lambda m: m["time_s"])
        self.assertEqual([(m["time_s"], m["softness"]) for m in moves],
                         [(1.25, 0.425), (3.0, 0.8)])


class CapturePlanTests(unittest.TestCase):
    def test_insert_update_and_start(self):
        keys = [key(0.0), key(5.0)]
        self.assertEqual(shot_commands.anim_capture_plan(keys, 2.35), ("append", None, 2.35))
        self.assertEqual(shot_commands.anim_capture_plan(keys, 4.98), ("replace", 1, 5.0))
        self.assertEqual(shot_commands.anim_capture_plan(keys, 5.02), ("replace", 1, 5.0))
        self.assertEqual(shot_commands.anim_capture_plan(keys, 5.03)[0], "append")
        self.assertEqual(shot_commands.anim_capture_plan([], 1.5), ("start", None, 1.5))
        # The nearest camera wins.
        close = [key(1.0), key(1.03)]
        self.assertEqual(shot_commands.anim_capture_plan(close, 1.02), ("replace", 1, 1.03))
        for bad in (math.nan, math.inf, None, True):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                shot_commands.anim_capture_plan(keys, bad)

    def test_finish_capture_inserts_sorted(self):
        project = Project(name="Stage", keyframes=[key(0.0), key(5.0)])
        new = key(2.35, x=9)
        shot_commands.finish_capture(project, "append", new, None)
        self.assertEqual([k.time for k in project.keyframes], [0.0, 2.35, 5.0])
        self.assertEqual(project.keyframes[1].x, 9)

    def test_has_tracks(self):
        self.assertFalse(anim.has_tracks(None))
        self.assertFalse(anim.has_tracks({}))
        self.assertFalse(anim.has_tracks({"duration_s": 4.0, "loop": False}))
        value, _ = anim.add_strip({}, 7, 0x1001, 0.0, 1.0)
        self.assertTrue(anim.has_tracks(value))
        self.assertFalse(anim.has_tracks({"clips": "broken"}))


class FullShotTargetTests(unittest.TestCase):
    def app(self, times):
        return SimpleNamespace(project=Project(name="Shot", keyframes=[key(t) for t in times]))

    def test_full_shot_requests_must_name_the_camera_time(self):
        app = self.app([0.0, 1.0, 2.0])
        check = editor_dispatch._check_full_shot_target
        # A request without the marker is the ordinary list-page request.
        check(app, "view_camera", 1, [7, 0, 0, 0, 0, 0, 0])
        for action in ("select_camera", "delete_camera", "set_camera_time"):
            check(app, action, 2, [7, 0, 0, 2.0, 1, 0, 0])
        with self.assertRaises(ValueError):
            check(app, "set_camera_time", 2, [7, 0, 0, 1.0, 1, 0, 0])  # stale time
        with self.assertRaises(ValueError):
            check(app, "select_camera", 3, [7, 0, 0, 2.0, 1, 0, 0])  # out of range
        with self.assertRaises(ValueError):
            check(app, "view_camera", 1, [7, 0, 0, 1.0, 1, 0, 0])  # not a full-shot action
        with self.assertRaises(ValueError):
            check(app, "delete_camera", 1, [7, 0, 0, math.nan, 1, 0, 0])
        self.assertEqual(editor_dispatch.FULL_SHOT_CAMERA_TARGET, 1)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorFullShotCameraTarget = 1", header)


if __name__ == "__main__":
    unittest.main()
