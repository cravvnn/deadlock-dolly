"""Sub-frame motion blur for fixed-step exports (B-18): the plan math shared
with native/tests/motion_blur_tests.cpp, the engine-rate cap (a speed curve's
slowest speed counts), the start_video and EditorConfig bits, actions 243 and
244, export timing, VideoOptions, the learned capture rate, the camera export
centre offset composed with the speed curve, the movie-audio windows and the
step-rate audit."""
import json
import math
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace as NS
from unittest.mock import patch

from dolly import (camera_export, capture_estimate, editor_wire, export_audit, media_wire, movie_audio,
                   shutter, speed_curve)
from dolly.path import Keyframe, Project, SpeedKey
from dolly.video_export import VideoOptions

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "native" / "include" / "dolly_shutter.hpp"
EDITOR_HEADER = ROOT / "native" / "include" / "dolly_editor.hpp"


def key(time, x):
    return Keyframe(time=time, x=x, y=0.0, z=64.0, pitch=0.0, yaw=0.0, roll=0.0)


def shot(speed_keys=()):
    return Project(keyframes=[key(0.0, 0.0), key(10.0, 100.0)], speed_keys=list(speed_keys))


class PlanTests(unittest.TestCase):
    """The shared plan table (motion_blur_tests.cpp "plan")."""

    def test_plan_table(self):
        for samples, angle, sub_steps in ((4, 360, 4), (4, 180, 8), (4, 90, 16), (8, 360, 8),
                                          (8, 180, 16), (8, 90, 32), (16, 180, 32), (32, 360, 32),
                                          (32, 180, 64), (32, 90, 128)):
            with self.subTest(samples=samples, angle=angle):
                plan = shutter.plan(samples, angle)
                self.assertEqual((plan.samples, plan.sub_steps, plan.sharp),
                                 (samples, sub_steps, samples // 2))
                self.assertTrue(plan.active)
                self.assertEqual(plan.angle, angle)

    def test_off_and_invalid_inputs_are_off(self):
        for samples, angle in ((1, 180), (2, 180), (0, 180), (64, 180), (8, 45), (8, 270),
                               (True, 180), (8.0, 180), (8, math.nan), (8, True), ("8", 180)):
            with self.subTest(samples=samples, angle=angle):
                self.assertIs(shutter.plan(samples, angle), shutter.OFF)
        self.assertFalse(shutter.OFF.active)
        self.assertEqual(shutter.OFF.angle, 0)
        self.assertEqual(shutter.center_offset_frames(shutter.OFF), 0.0)

    def test_center_offset_is_the_sharp_sub_frame(self):
        self.assertEqual(shutter.center_offset_frames(shutter.plan(8, 180)), 4 / 16)
        self.assertEqual(shutter.center_offset_frames(shutter.plan(8, 360)), 4 / 8)
        self.assertEqual(shutter.center_offset_frames(shutter.plan(4, 90)), 2 / 16)

    def test_engine_rate_and_limit_table(self):
        self.assertEqual(shutter.engine_fps(60, 1.0, 16), 960)
        self.assertEqual(shutter.engine_fps(60, 0.5, 16), 1920)
        self.assertEqual(shutter.engine_fps(60, 0, 16), math.inf)
        # fps, speed, requested, angle -> effective
        for fps, speed, requested, angle, effective in (
                (60, 1, 32, 180, 32), (60, 0.5, 32, 180, 16), (120, 0.5, 32, 180, 8),
                (600, 1, 32, 180, 1), (300, 1, 8, 360, 8), (300, 1, 16, 180, 4),
                (600, 1, 4, 360, 4), (30, 0.05, 32, 360, 4), (30, 0.05, 32, 90, 1),
                (60, 1, 1, 180, 1), (60, 1, 8, 45, 1)):
            with self.subTest(fps=fps, speed=speed, requested=requested, angle=angle):
                self.assertEqual(shutter.limit_samples(fps, speed, requested, angle), effective)

    def test_codes_round_trip(self):
        for samples, code in ((1, 0), (4, 1), (8, 2), (16, 3), (32, 4)):
            self.assertEqual(shutter.samples_code(samples), code)
            self.assertEqual(shutter.samples_from_code(code), samples)
        for angle, code in ((180, 0), (90, 1), (360, 2)):
            self.assertEqual(shutter.angle_code(angle), code)
            self.assertEqual(shutter.angle_from_code(code), angle)
        for code in (5, 6, 7):
            self.assertEqual(shutter.samples_from_code(code), 0)
        self.assertEqual(shutter.angle_from_code(3), 0)

    def test_labels_and_texts(self):
        self.assertEqual([shutter.parse_samples(label) for label in shutter.SAMPLE_LABELS],
                         list(shutter.SAMPLES))
        self.assertEqual([shutter.parse_angle(label) for label in shutter.ANGLE_LABELS],
                         list(shutter.ANGLES))
        self.assertEqual(shutter.parse_samples("8x"), 8)
        self.assertEqual(shutter.parse_samples("nonsense"), 1)
        self.assertEqual(shutter.parse_angle(""), 180)
        self.assertEqual(shutter.sample_label(16), "16×")
        self.assertEqual(shutter.angle_label(360), "360°")
        self.assertEqual(shutter.limit_text(120, 0.5, 32, 8), "Limited to 8× at 120 FPS, 0.5× speed")
        self.assertEqual(shutter.limit_text(600, 1, 8, 1), "Not available at 600 FPS, 1× speed")
        self.assertEqual(shutter.limit_text(60, 1, 8, 8), "")
        self.assertEqual(shutter.describe(shutter.plan(8, 180)),
                         "motion blur 8x at 180° (16 engine frames per video frame)")
        self.assertEqual(shutter.describe(shutter.OFF), "")

    def test_native_header_mirrors_the_constants(self):
        header = HEADER.read_text(encoding="utf-8")
        self.assertIn("kMaxEngineFps = %d;" % shutter.MAX_ENGINE_FPS, header)
        self.assertIn("kSamples[] = {1, 4, 8, 16, 32};", header)
        self.assertIn("kAngles[] = {90, 180, 360};", header)
        self.assertIn("kDefaultAngle = 180;", header)


class SpeedCurveCapTests(unittest.TestCase):
    """B-18 x B-10: the cap checks the slowest speed of the curve."""

    def test_min_speed_follows_the_curve(self):
        flat = shot()
        self.assertEqual(shutter.min_speed(flat, 2.0), 2.0)
        self.assertEqual(shutter.min_speed(None, 0.5), 0.5)
        curved = shot([SpeedKey(0, 1, "linear"), SpeedKey(5, 0.25, "linear"), SpeedKey(10, 1, "linear")])
        expected = speed_curve.project_map(curved, 1.0).min_speed
        self.assertAlmostEqual(shutter.min_speed(curved, 1.0), expected)
        self.assertAlmostEqual(expected, 0.25)

    def test_cap_uses_the_slowest_speed(self):
        curved = shot([SpeedKey(0, 1, "linear"), SpeedKey(5, 0.25, "linear"), SpeedKey(10, 1, "linear")])
        slowest = shutter.min_speed(curved, 1.0)
        # 60 FPS, 32x at 180 degrees: 3840 at 1x fits, 15360 at the 0.25x dip
        # does not; 8x at 180 (16 per frame) gives exactly 3840.
        self.assertEqual(shutter.limit_samples(60, 1.0, 32, 180), 32)
        self.assertEqual(shutter.limit_samples(60, slowest, 32, 180), 8)
        options = VideoOptions(Path("C:/take/clip.mp4"), fps=60, fixed_step=True, codec="builtin",
                               shutter_samples=32, shutter_angle=180, shutter_min_speed=slowest)
        with self.assertRaisesRegex(ValueError, "15360 frames per second"):
            options._validated_shutter(1.0)
        VideoOptions(Path("C:/take/clip.mp4"), fps=60, fixed_step=True, codec="builtin",
                     shutter_samples=8, shutter_angle=180,
                     shutter_min_speed=slowest)._validated_shutter(1.0)


class CameraExportTests(unittest.TestCase):
    """B-18 x B-10: t_out = k / fps + m / (S fps), then through the curve."""

    def test_offset_without_a_curve(self):
        project = shot()
        plan = shutter.plan(8, 180)
        plain = camera_export.sample_camera(project, 60, 1.0)
        blurred = camera_export.sample_camera(project, 60, 1.0, shutter_plan=plan)
        self.assertEqual(len(plain.frames), len(blurred.frames))
        for frame in blurred.frames[:5]:
            self.assertAlmostEqual(frame.phase, frame.time + 0.25 / 60, places=12)
        off = camera_export.sample_camera(project, 60, 1.0, shutter_plan=shutter.OFF)
        self.assertEqual([f.phase for f in off.frames], [f.phase for f in plain.frames])

    def test_offset_composes_with_the_speed_curve(self):
        project = shot([SpeedKey(0, 1, "linear"), SpeedKey(5, 0.25, "smooth"), SpeedKey(10, 2, "linear")])
        plan = shutter.plan(8, 360)
        speed_map = speed_curve.project_map(project, 0.5)
        take = camera_export.sample_camera(project, 30, 0.5, shutter_plan=plan)
        for frame in take.frames[::37]:
            t_out = frame.time + shutter.center_offset_frames(plan) / 30
            self.assertAlmostEqual(frame.phase, speed_map.shot_time(t_out), places=12)


class WireTests(unittest.TestCase):
    def reserved(self, **options):
        packed = media_wire.pack_command(2, "start_video", path="C:/take/clip.mp4", **options)
        return media_wire.COMMAND.unpack(packed)[6]

    def test_start_video_bits(self):
        base = dict(fixed_step=True)
        plain = self.reserved(**base)
        self.assertEqual(plain & (0x1f << 11), 0)
        # Off is byte-identical whatever angle the UI remembers.
        self.assertEqual(self.reserved(**base, shutter_angle_deg=360), plain)
        self.assertEqual(
            media_wire.pack_command(2, "start_video", path="C:/take/clip.mp4", fixed_step=True),
            media_wire.pack_command(2, "start_video", path="C:/take/clip.mp4", fixed_step=True,
                                    shutter_samples=1, shutter_angle_deg=90))
        for samples, angle in ((4, 180), (8, 90), (16, 360), (32, 180)):
            with self.subTest(samples=samples, angle=angle):
                value = self.reserved(**base, shutter_samples=samples, shutter_angle_deg=angle)
                self.assertEqual(shutter.samples_from_code(value >> 11 & 7), samples)
                self.assertEqual(shutter.angle_from_code(value >> 14 & 3), angle)
                self.assertEqual(value & ~(0x1f << 11), plain)
        # Mapping size is unchanged (no new fields).
        self.assertEqual(media_wire.COMMAND.size, 6192)

    def test_start_video_rejects(self):
        with self.assertRaisesRegex(ValueError, "fixed-step"):
            self.reserved(shutter_samples=8)
        with self.assertRaisesRegex(ValueError, "fixed-step"):
            self.reserved(fixed_step=True, shot_only=True, camera_track=True, camera_only=True,
                          max_frames=10, shutter_samples=8)
        with self.assertRaisesRegex(ValueError, "1, 4, 8, 16 or 32"):
            self.reserved(fixed_step=True, shutter_samples=2)
        with self.assertRaisesRegex(ValueError, "90, 180 or 360"):
            self.reserved(fixed_step=True, shutter_samples=8, shutter_angle_deg=270)

    def test_native_consumer_decodes_the_same_bits(self):
        source = (ROOT / "native" / "src" / "dolly_media_win.cpp").read_text(encoding="utf-8")
        self.assertIn(">> 11) & 7", source.replace("reserved", ""))
        self.assertIn(">> 14) & 3", source.replace("reserved", ""))

    def test_actions_243_and_244(self):
        from dolly.editor_actions import ACTION_ORDER
        names = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.SHUTTER_ACTIONS,
                         ("set_video_shutter_samples", "set_video_shutter_angle"))
        self.assertEqual(names[243:245], editor_wire.SHUTTER_ACTIONS)
        self.assertEqual(editor_wire.LAST_ACTION, 263)
        # The camera-preview PiP edit (245) follows them.
        self.assertEqual(names[245], "pip_camera_edit")
        self.assertEqual(len(names), 264)
        header = EDITOR_HEADER.read_text(encoding="utf-8")
        self.assertIn("SetVideoShutterSamples) == 243", header)
        self.assertIn("SetVideoShutterAngle) == 244", header)
        self.assertIn("kEditorActionLast) == 263", header)
        self.assertIn("kEditorConfigShutterSamplesShift = 8", header)
        self.assertIn("kEditorConfigShutterAngleShift = 11", header)

    def test_editor_config_flags(self):
        def flags(**values):
            return editor_wire.CONFIG.unpack(editor_wire.pack_config(2, 0, 0, values))[9]
        self.assertEqual(flags(), 0)
        self.assertEqual(flags(invert_y=True), 1)
        self.assertEqual(flags(video_shutter_samples=8, video_shutter_angle=360, invert_y=True),
                         1 | 2 << 8 | 2 << 11)
        self.assertEqual(flags(video_shutter_samples=32, video_shutter_angle=90), 4 << 8 | 1 << 11)
        # The default config is byte-identical to one without the keys.
        self.assertEqual(editor_wire.pack_config(2, 0, 0, {}),
                         editor_wire.pack_config(2, 0, 0, {"video_shutter_samples": 1,
                                                           "video_shutter_angle": 180}))
        for bad in ({"video_shutter_samples": 2}, {"video_shutter_angle": 45},
                    {"video_shutter_samples": True}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                editor_wire.pack_config(2, 0, 0, bad)


class DispatchTests(unittest.TestCase):
    def app(self):
        values = {}

        def var(name, value):
            values[name] = value
            return NS(get=lambda: values[name], set=lambda new: values.__setitem__(name, new))
        return NS(video_shutter_samples=var("samples", "Off"),
                  video_shutter_angle=var("angle", "180°"),
                  video_fixed_step=var("fixed", False),
                  busy=False, camera_tree=None, key_tree=None,
                  _selection_index=lambda *_: None,
                  _video_shutter_changed=lambda *_: None), values

    def test_actions_set_the_desktop_row_and_not_fixed_step(self):
        from dolly import editor_dispatch
        app, values = self.app()
        published = []
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_shutter_samples", "value": 8.0, "pose": [0.0] * 7},
            None, publish=lambda: published.append("pub")))
        self.assertEqual(values["samples"], "8×")
        self.assertFalse(values["fixed"])
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_shutter_angle", "value": 360.0, "pose": [0.0] * 7},
            None, publish=lambda: published.append("pub")))
        self.assertEqual(values["angle"], "360°")
        self.assertFalse(values["fixed"])
        self.assertGreaterEqual(len(published), 2)

    def test_publication_reads_the_labels(self):
        self.assertEqual(shutter.parse_samples("8×"), 8)
        self.assertEqual(shutter.parse_samples("Off"), 1)
        self.assertEqual(shutter.parse_angle("360°"), 360)
        self.assertEqual(shutter.parse_angle("180°"), 180)


class VideoOptionsTests(unittest.TestCase):
    def options(self, **values):
        values.setdefault("fixed_step", True)
        return VideoOptions(Path("C:/take/clip.mp4"), fps=values.pop("fps", 60), codec="builtin",
                            **values)

    def test_rules(self):
        self.options(shutter_samples=8)._validated_shutter(1.0)
        self.options(fixed_step=False)._validated_shutter(1.0)   # off: nothing to check
        with self.assertRaisesRegex(ValueError, "requires fixed-step"):
            self.options(fixed_step=False, shutter_samples=8)._validated_shutter(1.0)
        with self.assertRaisesRegex(ValueError, "Players layer"):
            self.options(shutter_samples=8, layers=("players",))._validated_shutter(1.0)
        self.options(shutter_samples=8, layers=("world", "effects"))._validated_shutter(1.0)
        with self.assertRaisesRegex(ValueError, "Off, 4, 8, 16 or 32"):
            self.options(shutter_samples=3)._validated_shutter(1.0)
        with self.assertRaisesRegex(ValueError, "90, 180 or 360"):
            self.options(shutter_samples=8, shutter_angle=120)._validated_shutter(1.0)
        with self.assertRaisesRegex(ValueError, "7680 frames per second"):
            self.options(fps=120, shutter_samples=32, shutter_angle=180)._validated_shutter(1.0)
        with self.assertRaisesRegex(ValueError, "camera-only"):
            VideoOptions(Path("C:/take/cam.json"), fixed_step=True, camera_only=True,
                         shutter_samples=8).validated()

    def test_plan_property(self):
        self.assertEqual(self.options(shutter_samples=16, shutter_angle=90).shutter_plan,
                         shutter.plan(16, 90))
        self.assertIs(self.options().shutter_plan, shutter.OFF)


class ExportTimingTests(unittest.TestCase):
    def test_engine_rate_and_cap(self):
        from dolly.controller import Controller
        controller = Controller.__new__(Controller)
        requests = []
        values = {"host_framerate": 0.0, "r_wait_on_present": 0.0}

        def request(command, **_kwargs):
            requests.append(command)
            for part in command.split(";"):
                name, *rest = part.split()
                if rest:
                    values[name] = float(rest[0])
            name = command.split()[0]
            return f'"{name}" = "{values.get(name, 0):g}"'
        controller._request = request
        controller._console = object()
        controller._alive = lambda: True
        controller._export_timing = None
        controller._publish_stage_fixed_step = lambda fps: None
        messages = []
        controller._message = messages.append
        with patch("dolly.export_timing.console_connected", lambda console: True), \
                patch("dolly.export_timing._stage_session", lambda owner: False):
            with self.assertRaisesRegex(ValueError, "15360 frames per second"):
                controller.set_export_timing(60, 0.5, 128, shutter_plan=shutter.plan(32, 90))
            self.assertEqual(requests, [])
            controller.set_export_timing(60, 0.5, 16, shutter_plan=shutter.plan(8, 180))
        self.assertEqual(values["host_framerate"], 1920)
        self.assertEqual(controller._export_timing["sub_steps"], 16)
        self.assertEqual(messages[-1], "Fixed-step export at 60 FPS, 0.5x, "
                                       "motion blur 8x at 180° (16 engine frames per video frame).")
        with self.assertRaisesRegex(ValueError, "sub-steps"):
            Controller.set_export_timing(controller, 60, 1.0, 0)


class CaptureRateTests(unittest.TestCase):
    def test_learned_rate_is_engine_frames(self):
        self.assertEqual(capture_estimate.scaled_rate(960.0, 16), 60.0)
        self.assertIsNone(capture_estimate.scaled_rate(None, 16))
        memory = capture_estimate.RateMemory()
        memory.remember(False, False, 4.0, sub_steps=16)
        # 4 output frames a second at 16 engine frames each: 64 engine frames/s.
        self.assertAlmostEqual(memory.rate(False, False), 64.0)
        self.assertAlmostEqual(memory.rate(False, False, sub_steps=16), 4.0)
        self.assertAlmostEqual(memory.rate(False, False, sub_steps=32), 2.0)


class MovieAudioTests(unittest.TestCase):
    def windows(self, rows, *, fps=60, span=16, blur=True):
        with tempfile.TemporaryDirectory() as folder:
            video = Path(folder) / "clip.mp4"
            mapping = {"version": 1, "complete": True, "frames": rows}
            if blur:
                mapping.update(movie_fps=fps * span, frames_per_video_frame=span)
            data = {"format": "deadlock-dolly-shot", "version": 1, "video_file": video.name,
                    "fps": fps, "fixed_step": True, "frames_written": len(rows),
                    "movie_audio": mapping}
            (Path(folder) / "shot.json").write_text(json.dumps(data), encoding="utf-8")
            status = {"frames_written": len(rows), "fps": fps, "duration": len(rows) / fps}
            return movie_audio._movie_sample_windows(video, status, "dolly_audio_000000002a")

    @staticmethod
    def row(frame, movie_fps, span):
        return [0x2a, (frame * 44100 + movie_fps // 2) // movie_fps,
                ((frame + span) * 44100 + movie_fps // 2) // movie_fps, frame, 44100]

    def test_contiguous_spans(self):
        movie_fps, span = 960, 16
        rows = [self.row(index * span + 5, movie_fps, span) for index in range(30)]
        rate, windows = self.windows(rows)
        self.assertEqual(rate, 48000)
        self.assertEqual(len(windows), 30)
        self.assertEqual(windows[0][1] - windows[0][0], 800)
        for previous, current in zip(windows, windows[1:]):
            self.assertEqual(previous[1], current[0])

    def test_gaps_and_mismatched_rates_are_refused(self):
        movie_fps, span = 960, 16
        rows = [self.row(index * span, movie_fps, span) for index in range(10)]
        rows[5:] = [self.row(index * span + 1, movie_fps, span) for index in range(5, 10)]
        with self.assertRaises(RuntimeError):
            self.windows(rows)
        with self.assertRaises(RuntimeError):
            self.windows([self.row(i * 16, 960, 16) for i in range(10)], span=8)

    def test_plain_take_is_unchanged(self):
        rows = [self.row(index, 60, 1) for index in range(12)]
        rate, windows = self.windows(rows, span=1, blur=False)
        self.assertEqual(windows[0], (0, 800))


class AuditTests(unittest.TestCase):
    def test_step_rate(self):
        data = {"fixed_step": True, "fps": 60, "shutter": {"samples": 8},
                "first_replay_time": 10.0, "last_replay_time": 10.0 + 59 * (0.5 / 60)}
        self.assertIsNone(export_audit._audit_step_rate(data, 60, 0.5))
        data["last_replay_time"] = 10.0 + 59 * (0.55 / 60)
        finding = export_audit._audit_step_rate(data, 60, 0.5)
        self.assertIn("did not hold the motion-blur step rate", finding)
        # Not checked without a speed, for short takes or without motion blur.
        self.assertIsNone(export_audit._audit_step_rate(data, 60, None))
        self.assertIsNone(export_audit._audit_step_rate(data, 10, 0.5))
        self.assertIsNone(export_audit._audit_step_rate(dict(data, shutter=None), 60, 0.5))


class StageTakeTests(unittest.TestCase):
    """End to end on a live stage: 8x at 180 degrees runs the engine at 960."""

    def test_stage_take_asks_for_fps_times_sub_steps(self):
        import test_stage_mode as stage
        from dolly.controller import Controller
        from dolly.video_export import VideoExport
        controller, console, bridge, patches = stage.startup_controller("dl_midtown", stage.RecordingBridge)
        self.addCleanup(lambda: [active.stop() for active in patches])
        controller.start_stage("game", "dl_midtown")
        bridge.state = "armed"
        controller._stop_event = stage.RecordedWaits()
        project = Project(name="Stage", keyframes=[Keyframe(0, 0, 0, 100, 0, 90, 0),
                                                   Keyframe(2, 200, 0, 100, 0, 70, 0)])
        console.values["mat_viewportscale"] = 1.0
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            options = VideoOptions(root / "take.mp4", fps=60, codec="h264_nvenc",
                                   ffmpeg_path=root / "ffmpeg.exe", fixed_step=True,
                                   shutter_samples=8, shutter_angle=180)

            def ready_status():
                return dict(Controller.status(controller), connected=True, camera_backend="native")

            with patch.object(controller, "status", ready_status), \
                    patch("dolly.video_export.resolve_ffmpeg", lambda configured: root / "ffmpeg.exe"), \
                    patch("dolly.video_export.ffmpeg_encoder_names", lambda ffmpeg: None):
                export = VideoExport(controller)
                export.start(options, project=project)
                (_path, native), = bridge.videos
                self.assertEqual(native["shutter_samples"], 8)
                self.assertEqual(native["shutter_angle_deg"], 180.0)
                self.assertEqual(console.values["host_framerate"], 960)
                self.assertEqual(controller._export_timing["sub_steps"], 16)
                export.stop()
        self.assertEqual(console.values["host_framerate"], 0)

    def test_sped_up_curve_and_movie_fps_cap(self):
        import test_stage_mode as stage
        from dolly.controller import Controller
        from dolly.path import SpeedKey
        from dolly.video_export import VideoExport
        # High #2: 120 FPS at 4x speed, 32x @ 90 deg -> movie_fps = 15360 > 10000 steps down to 16x.
        self.assertEqual(shutter.limit_samples(120, 4.0, 32, 90), 16)
        with self.assertRaises(ValueError):
            VideoOptions(Path("clip.mp4"), fps=120, speed=4.0, fixed_step=True,
                         shutter_samples=32, shutter_angle=90).validated()
        # High #1: sped-up 2x curve at 1x Export speed, 60 FPS, 32x @ 90 deg (S=128)
        # has slowest = 2.0 -> engine_fps = 3840 <= 3840 and movie_fps = 7680 <= 10000.
        controller, console, bridge, patches = stage.startup_controller("dl_midtown", stage.RecordingBridge)
        self.addCleanup(lambda: [active.stop() for active in patches])
        controller.start_stage("game", "dl_midtown")
        bridge.state = "armed"
        controller._stop_event = stage.RecordedWaits()
        project = Project(
            name="FastCurve",
            keyframes=[Keyframe(0, 0, 0, 100, 0, 90, 0), Keyframe(4, 200, 0, 100, 0, 70, 0)],
            speed_keys=[SpeedKey(0.0, 2.0, "linear"), SpeedKey(4.0, 2.0, "linear")],
        )
        console.values["mat_viewportscale"] = 1.0
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            options = VideoOptions(root / "fast.mp4", fps=60, speed=1.0, codec="h264_nvenc",
                                   ffmpeg_path=root / "ffmpeg.exe", fixed_step=True,
                                   shutter_samples=32, shutter_angle=90,
                                   shutter_min_speed=shutter.min_speed(project, 1.0))

            def ready_status():
                return dict(Controller.status(controller), connected=True, camera_backend="native")

            with patch.object(controller, "status", ready_status), \
                    patch("dolly.video_export.resolve_ffmpeg", lambda configured: root / "ffmpeg.exe"), \
                    patch("dolly.video_export.ffmpeg_encoder_names", lambda ffmpeg: None):
                export = VideoExport(controller)
                export.start(options, project=project)
                self.assertEqual(console.values["host_framerate"], 3840)
                self.assertEqual(controller._export_timing["speed"], 1.0)
                self.assertEqual(controller._export_timing["rate_speed"], 2.0)
                self.assertEqual(controller._export_timing["sub_steps"], 128)
                # Suspend & resume must preserve rate_speed (3840, not 7680).
                controller.suspend_export_timing()
                self.assertEqual(console.values["host_framerate"], 0)
                controller.resume_export_timing()
                self.assertEqual(console.values["host_framerate"], 3840)
                export.stop()


if __name__ == "__main__":
    unittest.main()
