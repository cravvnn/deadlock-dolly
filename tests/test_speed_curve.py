"""Keyframed speed multiplier curve: the closed-form map (golden vectors
shared with native/tests/speed_curve_tests.cpp), the Project field and its
version, the edit helpers and scene_anim_speed (242), DLYSPD01 / DLYSHOT5,
the DLYTME01 keys, export frame counts, Stage Collab sync and the replay
timescale driver."""
import json
import math
import random
import struct
import unittest
from pathlib import Path
from types import SimpleNamespace

from dolly import (camera_export, capture_estimate, collab_protocol, collab_session, editor_wire,
                   native_effects, shot_timing, speed_curve)
from dolly.controller import Controller
from dolly.path import (FX_FILTER_FORMAT_VERSION, MAX_SPEED_KEYS, SPEED_BLEND_FORMAT_VERSION,
                        SPEED_EASES, SPEED_MAX, SPEED_MIN, Keyframe, Project, SpeedKey)

import test_rig_appearance as appearance

ROOT = Path(__file__).resolve().parents[1]
CURVE_A = [SpeedKey(0, 1, "smooth"), SpeedKey(3, 0.1, "smooth"), SpeedKey(6, 2.5, "linear"),
           SpeedKey(9, 1, "smooth")]
CURVE_B = [SpeedKey(2, 0.25, "step"), SpeedKey(4, 2, "linear"), SpeedKey(7, 0.5, "smooth")]
# keys, shot seconds, gain, pieces, D_out, (t, out_time(t)), (tau, shot_time(tau)), frames @60
GOLDEN = (
    (CURVE_A, 10, 1.0, 34, 17.818311486793093, (5.0, 14.542925769585308),
     (8.0, 2.868714955536103), 1070),
    (CURVE_A, 10, 0.5, 34, 35.636622973586185, (5.0, 29.085851539170616),
     (8.0, 2.27262420219659), 2139),
    (CURVE_A, 10, 4.0, 35, 4.939311449017222, (5.0, 3.6893114490172216),
     (8.0, 22.242754203931113), 297),
    (CURVE_B, 8, 1.0, 4, 20.77258872223978, (3.0, 12.0), (10.0, 2.5), 1247),
)


def key(time, x):
    return Keyframe(time=time, x=x, y=0.0, z=64.0, pitch=0.0, yaw=0.0, roll=0.0)


def shot(keys=()):
    return Project(keyframes=[key(0.0, 0.0), key(10.0, 100.0)], speed_keys=list(keys))


class MapTests(unittest.TestCase):
    def test_golden_vectors(self):
        for keys, duration, gain, pieces, total, (t, out), (tau, back), frames in GOLDEN:
            with self.subTest(keys=len(keys), gain=gain):
                speed_map = speed_curve.compile_map(keys, duration, gain)
                self.assertEqual(len(speed_map.pieces), pieces)
                self.assertLessEqual(abs(speed_map.out_duration - total), 1e-9)
                self.assertLessEqual(abs(speed_map.out_time(t) - out), 1e-9)
                self.assertLessEqual(abs(speed_map.shot_time(tau) - back), 1e-9)
                self.assertEqual(speed_map.frames(60), frames)

    def test_round_trip_and_stepping(self):
        rng = random.Random(7)
        for _ in range(100):
            time, keys = rng.uniform(0, 2), []
            for _ in range(rng.randint(1, 12)):
                keys.append(SpeedKey(round(time, 4), round(rng.uniform(SPEED_MIN, SPEED_MAX), 4),
                                     rng.choice(SPEED_EASES)))
                time += rng.uniform(0.05, 2)
            speed_map = speed_curve.compile_map(keys, 10.0, rng.uniform(0.05, 4))
            for step in range(51):
                t = step / 5
                self.assertLessEqual(abs(speed_map.shot_time(speed_map.out_time(t)) - t), 1e-9)
                self.assertTrue(SPEED_MIN - 1e-12 <= speed_map.speed_at(t) <= SPEED_MAX + 1e-12)
        speed_map = speed_curve.compile_map(CURVE_A, 10, 1.0)
        phase = 0.0
        for frame in range(1, 1071):
            phase = speed_map.advance(phase, 1 / 60)
            self.assertLessEqual(abs(phase - speed_map.shot_time(frame / 60)), 1e-9)
        self.assertEqual((speed_map.min_speed, speed_map.max_speed), (0.1, 2.5))

    def test_project_helpers(self):
        self.assertIsNone(speed_curve.project_map(shot()))
        self.assertEqual(speed_curve.out_duration(shot(), 2.0), 5.0)
        self.assertEqual(speed_curve.window_seconds(shot(), 2.0, 4.0, 0.5), 4.0)
        curved = shot(CURVE_A)
        self.assertLessEqual(abs(speed_curve.out_duration(curved) - 17.818311486793093), 1e-9)
        whole = speed_curve.window_seconds(curved, 0.0, 10.0)
        self.assertLessEqual(abs(whole - 17.818311486793093), 1e-9)
        self.assertEqual(speed_curve.format_seconds(17.82), "17.8 s")
        self.assertEqual(speed_curve.format_seconds(125.0), "2:05")


class ProjectTests(unittest.TestCase):
    def test_version_26_only_with_keys(self):
        self.assertEqual(SPEED_BLEND_FORMAT_VERSION, FX_FILTER_FORMAT_VERSION + 1)
        plain = shot().to_dict()
        self.assertNotIn("speed_keys", plain)
        self.assertLess(plain["version"], SPEED_BLEND_FORMAT_VERSION)
        saved = json.loads(json.dumps(shot(CURVE_B).to_dict()))
        self.assertEqual(saved["version"], SPEED_BLEND_FORMAT_VERSION)
        self.assertEqual(saved["speed_keys"][0], {"time_s": 2, "speed": 0.25, "ease": "step"})
        self.assertEqual(Project.from_dict(saved).speed_keys, CURVE_B)
        saved["version"] = FX_FILTER_FORMAT_VERSION
        with self.assertRaises(ValueError):
            Project.from_dict(saved)

    def test_invalid_keys_are_refused(self):
        for keys in ([SpeedKey(1, 0.01)], [SpeedKey(1, 5)], [SpeedKey(-1, 1)],
                     [SpeedKey(1, 1), SpeedKey(1.005, 1)], [SpeedKey(1, 1, "bounce")],
                     [SpeedKey(i * 0.1, 1) for i in range(MAX_SPEED_KEYS + 1)]):
            with self.subTest(keys=len(keys)), self.assertRaises(ValueError):
                shot(keys).validate()

    def test_retime_scales_key_times(self):
        project = shot(CURVE_B)
        project.tick_rate = 64.0
        project.retime(32.0)
        self.assertEqual([key.time_s for key in project.speed_keys], [4.0, 8.0, 14.0])


class EditTests(unittest.TestCase):
    def test_helpers(self):
        project = shot()
        self.assertEqual(speed_curve.value_at(project, 4.0), 1.0)
        project, index = speed_curve.add_key(project, 3.0, 0.5)
        project, index = speed_curve.add_key(project, 6.0)  # keeps the curve's value
        self.assertEqual(index, 1)
        self.assertEqual(project.speed_keys[1].speed, 0.5)
        project = speed_curve.edit_key(project, 1, 2.0, 3.0)  # clamped past its neighbour
        self.assertEqual(project.speed_keys[1].time_s, 3.01)
        self.assertEqual(project.speed_keys[1].speed, 3.0)
        project = speed_curve.set_ease(project, 0, "step")
        self.assertEqual(project.speed_keys[0].ease, "step")
        project = speed_curve.delete_key(project, 0)
        self.assertEqual(len(project.speed_keys), 1)
        self.assertEqual(speed_curve.reset(project).speed_keys, [])
        same, index = speed_curve.add_key(project, 3.01, 3.0)
        self.assertIs(same, project)
        with self.assertRaises(ValueError):
            speed_curve.set_ease(project, 0, "bounce")
        with self.assertRaises(ValueError):
            speed_curve.delete_key(project, 4)

    def test_valid_action_mirrors_native(self):
        ok = speed_curve.valid_action
        self.assertEqual((speed_curve.SPEED_ADD, speed_curve.SPEED_RESET, speed_curve.SPEED_OPS),
                         (0, 4, 5))
        self.assertTrue(ok(0, [0, 2.5, 0, 1, 0, 0, 0]))
        self.assertTrue(ok(0, [0, 2.5, 0.25, 2, 0, 0, 0]))
        self.assertFalse(ok(1, [0, 2.5, 0, 1, 0, 0, 0]))
        self.assertFalse(ok(0, [0, 1, 5, 1, 0, 0, 0]))
        self.assertFalse(ok(0, [0, 1, 0, 3, 0, 0, 0]))
        self.assertTrue(ok(3, [1, 2.0, 0.5, 0, 0, 0, 1]))
        self.assertFalse(ok(3, [1, 2.0, 0.5, 0, 0, 0, 2]))
        self.assertFalse(ok(64, [1, 2.0, 0.5, 0, 0, 0, 0]))
        self.assertTrue(ok(2, [2, 2, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(2, [2, 3, 0, 0, 0, 0, 0]))
        self.assertTrue(ok(4, [3, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(4, [3, 1, 0, 0, 0, 0, 0]))
        self.assertTrue(ok(0, [4, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(0, [5, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(ok(math.nan, [4, 0, 0, 0, 0, 0, 0]))
        header = (ROOT / "native" / "include" / "dolly_speed_curve.hpp").read_text(encoding="utf-8")
        for text in ("kSpeedMin = 0.05", "kSpeedMax = 4.0", "kSpeedKeyGap = 0.01",
                     "kMaxKeys = 64", "kMaxPieces = 4096", "kSmoothSteps = 16"):
            self.assertIn(text, header)

    def test_action_is_appended_last(self):
        self.assertEqual(editor_wire.SPEED_ACTIONS, ("scene_anim_speed",))
        # B-18's motion blur actions (243, 244) follow it.
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-32:-31], editor_wire.SPEED_ACTIONS)
        self.assertEqual(editor_wire.LAST_ACTION, 273)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneAnimSpeed) == 242", header)
        self.assertIn("kEditorActionLast = EditorAction::SceneSandboxSetMeshLook", header)
        admitted = header.split("constexpr bool editor_action_accepts_pose", 1)[1]
        self.assertIn("A::SceneAnimSpeed", admitted.split("default:", 1)[0])


class DispatchTests(unittest.TestCase):
    make_app = appearance.AppearanceDispatchTests.make_app
    dispatch = appearance.AppearanceDispatchTests.dispatch
    event = staticmethod(appearance.AppearanceDispatchTests.event)

    def test_edits_are_single_undo_steps(self):
        app = self.make_app()
        app.project = shot()
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_speed", 0, [0, 3.0, 0.5, 1, 0, 0, 0])
        self.assertEqual(app.project.speed_keys, [SpeedKey(3.0, 0.5, "smooth")])
        self.assertEqual(len(app.history_keys), steps + 1)
        for speed in (0.6, 0.7, 0.8):  # a drag merges into one step
            self.dispatch(app, "scene_anim_speed", 0, [1, 3.0, speed, 0, 0, 0, 1])
        self.assertEqual(app.project.speed_keys[0].speed, 0.8)
        self.assertEqual(len(set(app.history_keys[steps + 1:])), 1)
        before = len(app.history_keys)
        self.dispatch(app, "scene_anim_speed", 0, [2, 2, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.speed_keys[0].ease, "step")
        self.dispatch(app, "scene_anim_speed", 0, [2, 2, 0, 0, 0, 0, 0])  # unchanged: no step
        self.assertEqual(len(app.history_keys), before + 1)
        self.dispatch(app, "scene_anim_speed", 0, [4, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.speed_keys, [])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_speed", 0, [0, 3.0, 9.0, 1, 0, 0, 0])


class NativeTests(unittest.TestCase):
    def test_speed_block_and_shot_envelope(self):
        self.assertEqual(native_effects.compile_speed(shot()), b"")
        plain = native_effects.compile_shot(shot())
        self.assertNotEqual(plain[:8], b"DLYSHOT5")
        block = native_effects.compile_speed(shot(CURVE_A), 0.5)
        magic, abi, count, duration, total = struct.unpack_from("<8s2I2d", block)
        self.assertEqual((magic, abi, count, duration), (b"DLYSPD01", 1, 34, 10.0))
        self.assertLessEqual(abs(total - 35.636622973586185), 1e-9)
        self.assertEqual(len(block), 32 + 40 * count)
        # A smooth segment is 16 linear sub-pieces (0..3 s: 0.1875 s each).
        self.assertEqual(struct.unpack_from("<5d", block, 32)[:2], (0.0, 0.1875))
        envelope = native_effects.compile_shot(shot(CURVE_A), 0.5)
        header = struct.unpack_from("<8s7I", envelope)
        self.assertEqual(header[0], b"DLYSHOT5")
        self.assertEqual((header[1], header[6], header[7]), (1, len(block), 0))
        self.assertTrue(envelope.endswith(block))
        # A POV take carries no curve.
        self.assertNotEqual(native_effects.compile_shot(shot(CURVE_A), 0.5, curve=False)[:8],
                            b"DLYSHOT5")

    def test_timing_block_carries_the_keys(self):
        decoded = shot_timing.unpack(shot_timing.pack(2, shot(CURVE_B)))
        self.assertEqual(decoded["keys"], [{"time_s": 2.0, "speed": 0.25, "ease": "step"},
                                           {"time_s": 4.0, "speed": 2.0, "ease": "linear"},
                                           {"time_s": 7.0, "speed": 0.5, "ease": "smooth"}])
        self.assertEqual(decoded["shot_duration"], 10.0)
        expected = speed_curve.compile_map(CURVE_B, 10.0).out_duration
        self.assertLessEqual(abs(decoded["out_duration"] - expected), 1e-9)


class ExportTests(unittest.TestCase):
    def test_frame_counts_follow_the_curve(self):
        self.assertEqual(capture_estimate.take_frames(10, 60, 1.0, True,
                                                      out_duration=17.818311486793093), 1070)
        self.assertEqual(capture_estimate.video_seconds(10, 2.0, True, out_duration=12.5), 12.5)
        self.assertEqual(capture_estimate.take_frames(10, 60, 2.0, True), 300)

    def test_camera_samples_follow_the_curve(self):
        project = shot(CURVE_B)
        speed_map = speed_curve.project_map(project)
        take = camera_export.sample_camera(project, 24.0)
        self.assertEqual(len(take.frames), math.floor(speed_map.out_duration * 24 + 1e-9) + 1)
        for index in (0, 24, 100, len(take.frames) - 1):
            expected = project.evaluate(speed_map.shot_time(index / 24))["x"]
            self.assertAlmostEqual(take.frames[index].position[0], expected, places=6)


class CollabTests(unittest.TestCase):
    def test_curve_travels_as_one_value(self):
        self.assertIn("anim_speed", collab_protocol.EXACT_KEYS)
        self.assertEqual(collab_protocol.TIMELINE_SPEED, "speed")
        self.assertIn("speed_keys", collab_session.TIMELINE_FIELDS)
        self.assertEqual(collab_session.TIMELINE_FIELDS[-1], "active_camera_id")
        items = collab_session._camera_items(shot(CURVE_B))
        self.assertEqual(items["anim_speed"], {"keys": [
            {"time_s": 2, "speed": 0.25, "ease": "step"},
            {"time_s": 4, "speed": 2, "ease": "linear"},
            {"time_s": 7, "speed": 0.5, "ease": "smooth"}]})
        self.assertNotIn("anim_speed", collab_session._camera_items(shot()))

    def test_remote_keys_are_sanitized(self):
        keys = collab_session._valid_speed({"keys": [
            {"time_s": 4, "speed": 9, "ease": "linear"},
            {"time_s": 1, "speed": 0.5, "ease": "bounce"},
            {"time_s": 1.004, "speed": 1},
            {"time_s": "x", "speed": 1},
            {"time_s": math.inf, "speed": 1}]})
        self.assertEqual(keys, [SpeedKey(1, 0.5, "smooth"), SpeedKey(4, SPEED_MAX, "linear")])
        self.assertEqual(collab_session._valid_speed(None), [])


class TimescaleTests(unittest.TestCase):
    def test_replay_timescale_follows_the_curve(self):
        sent = []
        owner = SimpleNamespace(_export_timing=None, _demo_speed_changed=False,
                                _request=sent.append)
        drive = Controller._drive_curve_timescale
        speed_map = speed_curve.compile_map(CURVE_B, 10.0)
        value = drive(owner, speed_map, 2.5, None)
        self.assertEqual((value, sent), (0.25, ["demo_timescale 0.25"]))
        self.assertTrue(owner._demo_speed_changed)
        # Under 1 % change: nothing sent.
        self.assertEqual(drive(owner, speed_map, 2.6, value), 0.25)
        self.assertEqual(len(sent), 1)
        self.assertEqual(drive(owner, speed_map, 4.0, value), 2.0)
        self.assertEqual(sent[-1], "demo_timescale 2")
        # A fixed-step export is paced natively.
        owner._export_timing = {"suspended": False}
        self.assertEqual(drive(owner, speed_map, 7.0, 2.0), 2.0)
        self.assertEqual(len(sent), 2)
        owner._export_timing = {"suspended": True}
        self.assertEqual(drive(owner, speed_map, 7.0, 2.0), 0.5)


if __name__ == "__main__":
    unittest.main()
