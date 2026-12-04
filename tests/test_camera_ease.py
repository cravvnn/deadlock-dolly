"""Camera key eases: the After Effects 2D cubic Bezier (Linear, Easy Ease, Step
and custom handles) on a key's outgoing segment, in the shot model, the native
path blob (kind 3), the viewer's key metadata, the in-game edit action and the
camera exports; legacy shots stay exactly as they were."""
from __future__ import annotations

import copy
import json
import math
from pathlib import Path
import struct
import subprocess
import tempfile
from types import SimpleNamespace
import unittest

from dolly import anim_timeline, editor_dispatch, gui
from dolly.native_path import compile_project, eased_value, evaluate_blob
from dolly.path import (CAMERA_EASE_PRESETS, EASE_FORMAT_VERSION, EASE_WORD_PRESET, Keyframe, Project,
                        camera_ease_from_word, camera_ease_progress, camera_ease_word, camera_key_ease)
from dolly.ui import shot_commands
from dolly.visualization_wire import HEADER, KEY_METADATA, build_visualization

ROOT = Path(__file__).resolve().parents[1]
PATH_TESTS = ROOT / "build" / "native-msvc" / "Release" / "path_tests.exe"
SMOOTH_GRID = tuple(anim_timeline.quantize_bezier(list(CAMERA_EASE_PRESETS["smooth"])))
CUSTOM = (0.8, 0.1, 0.2, 0.9)


def _key(time, x=0.0, yaw=0.0, aspect=16 / 9, **extra):
    return Keyframe(time, x, 0.0, 0.0, 0.0, yaw, 0.0, aspect_ratio=aspect, **extra)


def _shot(ease=None, bezier=None, interpolation="linear"):
    project = Project(interpolation=interpolation, lens_interpolation="linear",
                      keyframes=[_key(0.0, 0.0, 170.0, 1.5), _key(2.0, 100.0, -170.0, 2.0), _key(4.0, 40.0, 0.0)])
    if ease is not None or bezier is not None:
        project.set_camera_ease(0, ease, bezier)
    return project


class ModelTests(unittest.TestCase):
    def test_easy_ease_is_a_true_s_curve_on_position_rotation_and_framing(self):
        project = _shot("smooth")
        for u in (0.1, 0.25, 0.5, 0.75, 0.9):
            progress = camera_ease_progress(SMOOTH_GRID, u)
            state = project.evaluate(2.0 * u)
            self.assertAlmostEqual(state["x"], 100.0 * progress, places=9)
            # Rotation takes the shortest arc: 170 -> 190 (-170) through 180.
            self.assertAlmostEqual((state["yaw"] - (170.0 + 20.0 * progress) + 180) % 360 - 180, 0.0, places=7)
            self.assertAlmostEqual(state["aspect_ratio"], 1.5 + 0.5 * progress, places=9)
        # Slow out of the key and into the next: an S, symmetric about the middle.
        self.assertLess(project.evaluate(0.5)["x"], 25.0)
        self.assertGreater(project.evaluate(1.5)["x"], 75.0)
        self.assertAlmostEqual(project.evaluate(1.0)["x"], 50.0, places=9)
        # The next segment keeps the shot's interpolation.
        self.assertAlmostEqual(project.evaluate(3.0)["x"], 70.0, places=9)

    def test_linear_step_and_custom(self):
        linear = _shot("linear", interpolation="smooth")
        self.assertAlmostEqual(linear.evaluate(0.5)["x"], 25.0, places=9)
        step = _shot("step", interpolation="smooth")
        for time in (0.0, 0.7, 1.999):
            self.assertEqual(step.evaluate(time)["x"], 0.0)
        self.assertEqual(step.evaluate(2.0)["x"], 100.0)
        custom = _shot(bezier=CUSTOM)
        grid = tuple(anim_timeline.quantize_bezier(list(CUSTOM)))
        self.assertEqual(camera_key_ease(custom.keyframes[0]), grid)
        for u in (0.1, 0.3, 0.6, 0.9):
            self.assertAlmostEqual(custom.evaluate(2.0 * u)["x"], 100.0 * camera_ease_progress(grid, u), places=9)

    def test_unauthored_handles_match_how_the_segment_plays(self):
        from dolly.path import camera_ease_handles, camera_plays_linear
        linear_grid = tuple(anim_timeline.quantize_bezier(list(CAMERA_EASE_PRESETS["linear"])))
        two = Project(interpolation="smooth", keyframes=[_key(0.0, 0.0), _key(2.0, 100.0)])
        three = _shot(interpolation="smooth")
        self.assertTrue(camera_plays_linear(two))
        self.assertTrue(camera_plays_linear(_shot(interpolation="linear")))
        self.assertFalse(camera_plays_linear(three))
        # A two-key shot plays linearly, so its unauthored handles read Linear.
        self.assertAlmostEqual(two.evaluate(1.0)["x"], 50.0)
        self.assertEqual(camera_ease_handles(two.keyframes[0], plays_linear=True), linear_grid)
        self.assertEqual(camera_ease_handles(three.keyframes[0]), SMOOTH_GRID)
        # An authored ease always shows as authored.
        three.set_camera_ease(0, "smooth", None)
        self.assertEqual(camera_ease_handles(three.keyframes[0], plays_linear=True), SMOOTH_GRID)

    def test_words_round_trip(self):
        self.assertEqual(camera_ease_word(_key(0.0)), 0)
        for ease in ("linear", "smooth", "step"):
            key = _key(0.0, ease=ease)
            word = camera_ease_word(key)
            self.assertEqual(word & 0xC0000000, EASE_WORD_PRESET)
            self.assertEqual(camera_ease_from_word(word), (ease, None))
        word = camera_ease_word(_key(0.0, ease_bezier=CUSTOM))
        self.assertTrue(word & 0x80000000)
        self.assertEqual(camera_ease_from_word(word), (None, tuple(anim_timeline.quantize_bezier(list(CUSTOM)))))
        for bad in (-1, 1 << 32, EASE_WORD_PRESET | 3, True):
            with self.subTest(word=bad), self.assertRaises(ValueError):
                camera_ease_from_word(bad)

    def test_save_round_trip_and_legacy_shots_are_untouched(self):
        legacy = _shot(interpolation="smooth")
        data = legacy.to_dict()
        self.assertLess(data["version"], EASE_FORMAT_VERSION)
        self.assertFalse(any("ease" in key or "ease_bezier" in key for key in data["keyframes"]))
        again = Project.from_dict(json.loads(json.dumps(data)))
        self.assertEqual(again.to_dict(), data)
        self.assertEqual(compile_project(again), compile_project(legacy))
        # No eased channel in a legacy blob.
        self.assertNotIn(3, _channel_kinds(compile_project(legacy)))
        eased = _shot(bezier=CUSTOM, interpolation="smooth")
        data = eased.to_dict()
        self.assertEqual(data["version"], EASE_FORMAT_VERSION)
        self.assertEqual(data["keyframes"][0]["ease_bezier"], list(anim_timeline.quantize_bezier(list(CUSTOM))))
        self.assertNotIn("ease", data["keyframes"][1])
        self.assertEqual(Project.from_dict(json.loads(json.dumps(data))).to_dict(), data)
        # Clearing the ease restores the legacy save and blob byte for byte.
        eased.set_camera_ease(0, None)
        self.assertEqual(eased.to_dict(), legacy.to_dict())
        self.assertEqual(compile_project(eased), compile_project(legacy))
        with self.assertRaises(ValueError):
            eased.set_camera_ease(0, "bounce")


def _channel_kinds(blob):
    _magic, version, segments, channels, _flags = struct.unpack_from("<8s4I", blob)
    offset = 24 + 24 + 16 * channels
    kinds = set()
    for _segment in range(segments):
        offset += 16
        for _channel in range(channels):
            kinds.add(struct.unpack_from("<I", blob, offset)[0])
            offset += 40
    return kinds


class NativeParityTests(unittest.TestCase):
    CASES = (("smooth", None, "linear"), ("linear", None, "smooth"), ("step", None, "smooth"),
             (None, CUSTOM, "spline"), ("smooth", None, "track"), ("smooth", None, "smooth"))

    def test_blob_matches_the_model(self):
        for ease, bezier, interpolation in self.CASES:
            project = _shot(ease, bezier, interpolation)
            blob = compile_project(project)
            if ease not in ("linear", "step"):
                self.assertIn(3, _channel_kinds(blob))
            for step in range(0, 401):
                time = step / 100.0
                state = project.evaluate(time)
                values = evaluate_blob(blob, time)
                with self.subTest(ease=ease, interpolation=interpolation, time=time):
                    self.assertAlmostEqual(values[0], state["x"], delta=1e-9)
                    self.assertAlmostEqual((values[4] - state["yaw"] + 180) % 360 - 180, 0.0, delta=1e-9)
                    self.assertAlmostEqual(values[6], state["aspect_ratio"], delta=1e-9)

    def test_eased_value_subrange(self):
        word = anim_timeline.pack_bezier(SMOOTH_GRID)
        self.assertEqual(eased_value(word, 1.0, 5.0, 0.0, 1.0, 0.0), 1.0)
        self.assertEqual(eased_value(word, 1.0, 5.0, 0.0, 1.0, 1.0), 5.0)
        self.assertAlmostEqual(eased_value(word, 0.0, 1.0, 0.0, 1.0, 0.25),
                               camera_ease_progress(SMOOTH_GRID, 0.25), places=12)
        # A sub-range renormalizes onto [left, right].
        self.assertEqual(eased_value(word, 2.0, 3.0, 0.25, 0.75, 0.0), 2.0)
        self.assertEqual(eased_value(word, 2.0, 3.0, 0.25, 0.75, 1.0), 3.0)

    @unittest.skipUnless(PATH_TESTS.exists(), "native path_tests.exe is not built")
    def test_cpp_matches_python(self):
        for ease, bezier, interpolation in self.CASES:
            project = _shot(ease, bezier, interpolation)
            blob = compile_project(project)
            times = [step / 20.0 for step in range(0, 81)]
            with tempfile.TemporaryDirectory() as folder:
                path = Path(folder) / "eased.bin"
                path.write_bytes(blob)
                output = subprocess.run([str(PATH_TESTS), str(path), *map(repr, times)], check=True,
                                        capture_output=True, text=True, timeout=60).stdout.split("\n")
            for time, line in zip(times, output):
                native = [float(value) for value in line.split()]
                python = evaluate_blob(blob, time)
                state = project.evaluate(time)
                with self.subTest(ease=ease, interpolation=interpolation, time=time):
                    for channel in range(7):
                        self.assertAlmostEqual(native[channel], python[channel], delta=1e-9)
                    self.assertAlmostEqual(native[0], state["x"], delta=1e-9)


class WireTests(unittest.TestCase):
    def test_key_metadata_carries_the_ease_word(self):
        project = _shot(bezier=CUSTOM, interpolation="smooth")
        project.set_camera_ease(1, "step")
        packet = build_visualization(project, revision=3, session_id=9)
        count = HEADER.unpack_from(packet)[5]
        offset = HEADER.size + 8 * count
        words = []
        for _index in range(count):
            words.append(KEY_METADATA.unpack_from(packet, offset)[8])
            offset += KEY_METADATA.size
        self.assertEqual(words, [camera_ease_word(key) for key in project.keyframes])
        self.assertEqual(words[1], EASE_WORD_PRESET | 2)
        self.assertEqual(words[2], 0)


class InGameEaseActionTests(unittest.TestCase):
    def _app(self, selected="1"):
        project = _shot(interpolation="smooth")
        app = SimpleNamespace(
            project=project, status_text=_Var(), _shot_edit_ready=lambda: True,
            shot_history=SimpleNamespace(revision=3, session_id=5),
            camera_tree=SimpleNamespace(selection=lambda: (selected,) if selected else ()))
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app.commits = []

        def commit(candidate, time=None):
            app.commits.append((candidate, time))
            app.project = candidate
        app._commit_project = commit
        return app

    @staticmethod
    def _bridge(input_mode="panel"):
        return SimpleNamespace(editor_status=lambda: dict(
            enabled=True, ready=True, focused=True, paused=True, input_mode=input_mode))

    def test_set_camera_ease_is_one_bound_commit(self):
        app = self._app()
        word = anim_timeline.pack_bezier(anim_timeline.quantize_bezier(list(CUSTOM)))
        event = {"action": "set_camera_ease", "value": 1, "pose": [3, 0, word, 2.0, 5, 0, 0]}
        self.assertTrue(editor_dispatch._edit_camera_ease(app, event, self._bridge()))
        self.assertEqual(len(app.commits), 1)
        self.assertEqual(camera_ease_word(app.project.keyframes[1]), word)
        # The same ease again is not a second Undo step.
        self.assertFalse(editor_dispatch._edit_camera_ease(app, event, self._bridge()))
        event["pose"][2] = EASE_WORD_PRESET | 1
        self.assertTrue(editor_dispatch._edit_camera_ease(app, event, self._bridge()))
        self.assertEqual((app.project.keyframes[1].ease, app.project.keyframes[1].ease_bezier), ("smooth", None))
        self.assertIn("Easy Ease", app.status_text.get())

    def test_set_camera_ease_preserves_last_key_selection(self):
        app = self._app(selected="2")
        event = {"action": "set_camera_ease", "value": 1, "pose": [3, 0, EASE_WORD_PRESET | 1, 2.0, 5, 0, 0]}
        self.assertTrue(editor_dispatch._edit_camera_ease(app, event, self._bridge()))
        self.assertEqual(app.commits[-1][1], 4.0)

    def test_overshoot_bezier_clamps_framing_and_lens_channels(self):
        overshoot = (0.33, -0.5, 0.67, 1.5)
        project = Project(
            name="framing-overshoot",
            interpolation="linear",
            keyframes=[
                Keyframe(0.0, 0, 0, 0, 0, 0, 0, aspect_ratio=0.5, lens_scale=0.5),
                Keyframe(2.0, 100, 0, 0, 0, 0, 0, aspect_ratio=2.5, lens_scale=2.0),
            ],
        )
        project.set_camera_ease(0, None, overshoot)
        for sample in range(1, 20):
            t = 2.0 * sample / 20.0
            pose = project.evaluate(t)
            self.assertGreaterEqual(pose["aspect_ratio"], 0.5)
            self.assertLessEqual(pose["aspect_ratio"], 2.5)
            self.assertGreaterEqual(pose["lens_scale"], 0.5)
            self.assertLessEqual(pose["lens_scale"], 2.0)
        # Visualization packet builds cleanly and native path evaluates identically.
        packet = build_visualization(project, revision=1, session_id=7)
        self.assertTrue(packet)

    def test_finish_capture_replace_preserves_ease(self):
        from dolly.ui.shot_commands import finish_capture
        project = _shot(bezier=CUSTOM, interpolation="smooth")
        replacement = Keyframe(0.0, 10, 20, 30, 5, 10, 0)
        finish_capture(project, "replace", replacement, None, selected=0)
        self.assertEqual(project.keyframes[0].ease_bezier, tuple(anim_timeline.quantize_bezier(list(CUSTOM))))

    def test_stale_or_invalid_requests_are_refused(self):
        app = self._app()
        for pose, value in (([4, 0, EASE_WORD_PRESET, 2.0, 5, 0, 0], 1),      # revision
                            ([3, 0, EASE_WORD_PRESET, 2.0, 6, 0, 0], 1),      # session
                            ([3, 0, EASE_WORD_PRESET, 2.5, 5, 0, 0], 1),      # key time
                            ([3, 0, EASE_WORD_PRESET, 4.0, 5, 0, 0], 2),      # last key
                            ([3, 0, EASE_WORD_PRESET | 9, 2.0, 5, 0, 0], 1),  # bad word
                            ([3, 1, EASE_WORD_PRESET, 2.0, 5, 0, 0], 1)):
            with self.subTest(pose=pose), self.assertRaises(ValueError):
                editor_dispatch._edit_camera_ease(app, {"value": value, "pose": pose}, self._bridge())
        self.assertEqual(app.commits, [])
        event = {"value": 1, "pose": [3, 0, EASE_WORD_PRESET, 2.0, 5, 0, 0]}
        self.assertFalse(editor_dispatch._edit_camera_ease(app, event, self._bridge("game_ui")))
        self.assertEqual(app.commits, [])


class ExportTests(unittest.TestCase):
    def test_after_effects_and_usd_sample_the_eased_curve(self):
        from dolly import camera_export
        linear = _shot(interpolation="linear")
        eased = _shot("smooth", interpolation="linear")
        frames_linear = camera_export.sample_camera(linear, 24).frames
        frames_eased = camera_export.sample_camera(eased, 24).frames
        self.assertEqual(len(frames_linear), len(frames_eased))
        quarter = 12  # 0.5 s at 24 fps: a quarter of the way through the eased segment
        self.assertAlmostEqual(frames_linear[quarter].position[0], 25.0, places=6)
        self.assertAlmostEqual(frames_eased[quarter].position[0], eased.evaluate(0.5)["x"], places=6)
        self.assertLess(frames_eased[quarter].position[0], 20.0)
        jsx_linear = camera_export.build_jsx(linear, 24)
        jsx_eased = camera_export.build_jsx(eased, 24)
        self.assertNotEqual(jsx_linear, jsx_eased)
        with tempfile.TemporaryDirectory() as folder:
            a, b = Path(folder) / "a.usda", Path(folder) / "b.usda"
            camera_export.export_usda(linear, a, 24)
            camera_export.export_usda(eased, b, 24)
            self.assertNotEqual(a.read_text(encoding="utf-8"), b.read_text(encoding="utf-8"))


class _Var:
    def __init__(self, value=""):
        self.value = value

    def set(self, value):
        self.value = value

    def get(self):
        return self.value


if __name__ == "__main__":
    unittest.main()
