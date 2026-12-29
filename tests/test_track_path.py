"""Track interpolation: rail shape independent of key timing, plus a monotone push."""

import json
import math
import struct
import tempfile
import unittest
from pathlib import Path

from dolly import native_path
from dolly.path import Keyframe, Project, TRACK_FORMAT_VERSION


def _shot(mode, keys):
    return Project(name="track", interpolation=mode, keyframes=[
        Keyframe(time=t, x=x, y=y, z=z, pitch=p, yaw=yaw, roll=0.0) for t, x, y, z, p, yaw in keys])


# Fast long move, two keys close in space but far apart in time, then fast again:
# the layout that makes the time-based spline swing wide.
UNEVEN = [(0, 0, 0, 100, 10, 0), (1, 800, 0, 100, 10, 20),
          (5, 840, 30, 100, 12, 25), (6, 1600, 400, 100, 15, 60)]


def _positions(project, keys, steps=2000):
    first, last = keys[0][0], keys[-1][0]
    return [tuple(project.evaluate(first + (last - first) * n / steps)[a] for a in "xyz")
            for n in range(steps + 1)]


def _excursion(points, keys):
    worst = 0.0
    for axis in range(3):
        low = min(k[1 + axis] for k in keys)
        high = max(k[1 + axis] for k in keys)
        worst = max(worst, *(max(low - p[axis], p[axis] - high) for p in points))
    return worst


def _native(blob, time):
    """Python mirror of NativePath::evaluate in native/src/dolly_path.cpp."""
    header = native_path.HEADER.unpack_from(blob, 0)
    count, channels = header[2], header[3]
    if time <= header[6]:
        return list(header[8:8 + channels])
    if time >= header[7]:
        return list(header[8 + channels:8 + 2 * channels])
    size = native_path.SEGMENT_BYTES
    for index in range(count):
        offset = native_path.HEADER_BYTES + index * size
        begin, end = native_path.SEGMENT_TIMES.unpack_from(blob, offset)
        if begin <= time < end:
            break
    span = end - begin
    u = (time - begin) / span
    result = []
    for channel in range(channels):
        kind, flags, left, right, d0, d1 = native_path.CHANNEL_RECORD.unpack_from(
            blob, offset + 16 + channel * native_path.CHANNEL_RECORD.size)
        if kind == 0:
            value = left
        elif kind == 1:
            value = (1 - u) * left + u * right
        else:
            value = ((2 * u ** 3 - 3 * u ** 2 + 1) * left + (u ** 3 - 2 * u ** 2 + u) * span * d0
                     + (-2 * u ** 3 + 3 * u ** 2) * right + (u ** 3 - u ** 2) * span * d1)
            if flags & 1:
                value = max(min(left, right), min(max(left, right), value))
        result.append(value)
    return result


class TrackShape(unittest.TestCase):
    def test_track_stays_close_where_spline_swings_wide(self):
        spline = _excursion(_positions(_shot("spline", UNEVEN), UNEVEN), UNEVEN)
        track = _excursion(_positions(_shot("track", UNEVEN), UNEVEN), UNEVEN)
        self.assertGreater(spline, 100)
        self.assertLess(track, spline / 5)

    def test_every_key_is_hit_at_its_time(self):
        project = _shot("track", UNEVEN)
        for t, x, y, z, *_ in UNEVEN:
            value = project.evaluate(t)
            self.assertEqual((value["x"], value["y"], value["z"]), (x, y, z))

    def test_motion_never_backtracks_along_a_line(self):
        keys = [(0, 0, 0, 0, 0, 0), (1, 100, 0, 0, 0, 0), (4, 200, 0, 0, 0, 0), (5, 600, 0, 0, 0, 0)]
        xs = [p[0] for p in _positions(_shot("track", keys), keys)]
        self.assertTrue(all(b >= a - 1e-9 for a, b in zip(xs, xs[1:])))

    def test_repeated_position_is_a_clean_hold(self):
        keys = [(0, 0, 0, 0, 0, 0), (1, 300, 100, 0, 0, 10), (3, 300, 100, 0, 0, 10), (4, 600, 0, 0, 0, 30)]
        project = _shot("track", keys)
        for step in range(21):
            value = project.evaluate(1 + 2 * step / 20)
            for axis, expected in zip("xyz", (300, 100, 0)):
                self.assertAlmostEqual(value[axis], expected, places=9)

    def test_rotation_uses_bounded_smooth_curves(self):
        track = _shot("track", UNEVEN)
        smooth = _shot("smooth", UNEVEN)
        for step in range(61):
            t = step / 10
            self.assertEqual(track.evaluate(t)["yaw"], smooth.evaluate(t)["yaw"])

    def test_fast_slow_fast_ramp_never_stalls_to_zero_speed(self):
        # 4-key fast -> slow -> fast ramp (6.7:1) and 3-key fast -> slow ramp must
        # never dip to 0 u/s inside a moving segment or at non-hold endpoints.
        for keys in (
            UNEVEN,
            [(0.0, 0, 0, 0, 0, 0), (0.5, 500, 0, 0, 0, 0), (1.5, 650, 0, 0, 0, 0), (2.0, 1150, 0, 0, 0, 0)],
            [(0.0, 0, 0, 0, 0, 0), (0.5, 500, 0, 0, 0, 0), (1.5, 650, 0, 0, 0, 0)],
        ):
            project = _shot("track", keys)
            dt = 0.005
            seg_avgs = []
            for a, b in zip(keys, keys[1:]):
                dist = math.dist(a[1:4], b[1:4])
                seg_avgs.append(dist / (b[0] - a[0]))
            floor_speed = 0.45 * min(seg_avgs)
            t = keys[0][0]
            prev = project.evaluate(t)
            min_speed = float("inf")
            while t + dt <= keys[-1][0] + 1e-9:
                t += dt
                cur = project.evaluate(min(t, keys[-1][0]))
                spd = math.dist((prev["x"], prev["y"], prev["z"]),
                                (cur["x"], cur["y"], cur["z"])) / dt
                min_speed = min(min_speed, spd)
                prev = cur
            self.assertGreater(min_speed, floor_speed, f"Track stalled to {min_speed:.2f} u/s")

    def test_eased_track_segment_keeps_3d_rail_and_matches_native_blob(self):
        # Curved 3-key L-bend: applying Easy Ease on segment 0->1 must ease along the
        # 3D centripetal Catmull-Rom rail (not flatten into a straight chord) and keep
        # segment 1->2 flowing at full Track velocity without zero-slope bleed.
        keys = [
            (0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
            (1.0, 200.0, 0.0, 0.0, 0.0, 45.0),
            (2.0, 200.0, 200.0, 0.0, 0.0, 90.0),
        ]
        eased = _shot("track", keys)
        eased.set_camera_ease(0, "smooth")
        # Midpoint of segment 0->1 must bow off the straight chord (y=0) onto the 3D rail.
        mid = eased.evaluate(0.5)
        self.assertGreater(abs(mid["y"]), 5.0)
        # Segment 1->2 (auto Track) must depart K1 cleanly without inheriting K0->K1's zero end slope.
        _, out_slope = eased.camera_tangent_slopes(1, "y")
        self.assertGreater(out_slope, 100.0)
        # Native blob evaluation must match Python evaluation bit-for-bit across both segments.
        blob = native_path.compile_project(eased)
        for step in range(201):
            t = step / 100.0
            editor = eased.evaluate(t)
            native = native_path.evaluate_blob(blob, t)
            for idx, name in enumerate(native_path.CHANNELS):
                self.assertAlmostEqual(editor[name], native[idx], delta=1e-9, msg=(name, t))


class TrackNative(unittest.TestCase):
    def test_native_blob_matches_editor_evaluation(self):
        project = _shot("track", UNEVEN)
        blob = native_path.compile_project(project)
        for step in range(601):
            t = step / 100
            editor = project.evaluate(t)
            native = _native(blob, t)
            for index, name in enumerate(native_path.CHANNELS):
                self.assertAlmostEqual(editor[name], native[index], places=9, msg=(name, t))

    def test_native_segments_are_contiguous_bit_for_bit(self):
        blob = native_path.compile_project(_shot("track", UNEVEN))
        header = native_path.HEADER.unpack_from(blob, 0)
        count, channels = header[2], header[3]
        previous = list(header[8:8 + channels])
        previous_time = header[6]
        for index in range(count):
            offset = native_path.HEADER_BYTES + index * native_path.SEGMENT_BYTES
            begin, end = native_path.SEGMENT_TIMES.unpack_from(blob, offset)
            self.assertEqual(begin, previous_time)
            self.assertGreater(end, begin)
            for channel in range(channels):
                record = native_path.CHANNEL_RECORD.unpack_from(
                    blob, offset + 16 + channel * native_path.CHANNEL_RECORD.size)
                self.assertEqual(record[2], previous[channel])
                self.assertTrue(all(math.isfinite(v) for v in record[2:]))
                previous[channel] = record[3]
            previous_time = end
        self.assertEqual(previous_time, header[7])
        self.assertEqual(previous, list(header[8 + channels:8 + 2 * channels]))

    def test_other_modes_compile_one_segment_per_key_interval(self):
        for mode in ("linear", "smooth", "spline"):
            blob = native_path.compile_project(_shot(mode, UNEVEN))
            self.assertEqual(struct.unpack_from("<I", blob, 12)[0], len(UNEVEN) - 1)


class TrackViewer(unittest.TestCase):
    def test_guide_packet_reports_key_slopes_from_the_track(self):
        from dolly import visualization_wire
        project = _shot("track", UNEVEN)
        packet = visualization_wire.build_visualization(project)
        self.assertTrue(packet)
        for index in range(len(UNEVEN)):
            slopes = project.camera_tangent_slopes(index, "x")
            self.assertTrue(all(math.isfinite(v) for v in slopes))


    def test_guide_packet_builds_while_cameras_are_being_placed(self):
        # The first placed camera is a one-key Track shot; it must still draw.
        from dolly import visualization_wire
        for count in range(1, len(UNEVEN) + 1):
            project = _shot("track", UNEVEN[:count])
            for selected in range(count):
                self.assertTrue(visualization_wire.build_visualization(
                    project, selected_camera=selected, revision=1, session_id=1))
            for name in ("x", "y", "z"):
                slopes = project.camera_tangent_slopes(count - 1, name)
                self.assertTrue(all(math.isfinite(v) for v in slopes))


class TrackFile(unittest.TestCase):
    def test_track_saves_with_its_own_format_version(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "shot.json"
            _shot("track", UNEVEN).save(path)
            raw = json.loads(path.read_text(encoding="utf-8"))
            self.assertEqual(raw["version"], TRACK_FORMAT_VERSION)
            loaded, version = Project.load_versioned(path)
        self.assertEqual((loaded.interpolation, version), ("track", TRACK_FORMAT_VERSION))

    def test_track_is_refused_in_older_versions(self):
        raw = _shot("track", UNEVEN).to_dict()
        raw["version"] = TRACK_FORMAT_VERSION - 1
        with self.assertRaises(ValueError):
            Project.from_dict(raw)

    def test_saved_shots_keep_their_mode_and_new_shots_use_the_new_shot_default(self):
        from dolly.path import INTERPOLATIONS, NEW_SHOT_INTERPOLATION
        from dolly.ui.shot_commands import finish_capture
        self.assertEqual(NEW_SHOT_INTERPOLATION, "track")
        self.assertIn(NEW_SHOT_INTERPOLATION, INTERPOLATIONS)
        raw = _shot("spline", UNEVEN).to_dict()
        self.assertLess(raw["version"], TRACK_FORMAT_VERSION)
        del raw["interpolation"]
        self.assertEqual(Project.from_dict(raw).interpolation, "smooth")
        candidate = _shot("smooth", UNEVEN)
        finish_capture(candidate, "start", candidate.keyframes[0], 10)
        self.assertEqual(candidate.interpolation, NEW_SHOT_INTERPOLATION)


class CameraInterpolationWireTests(unittest.TestCase):
    def test_config_packs_camera_interpolation_bits_and_defaults_to_track(self):
        from dolly import editor_view, editor_wire
        for code, mode in enumerate(editor_wire.CAMERA_INTERP_ORDER):
            blob = editor_wire.pack_config(2, 1, 0, {"camera_interpolation": mode})
            fields = editor_wire.CONFIG.unpack(blob)
            playback_flags = fields[70]
            self.assertEqual((playback_flags >> editor_wire.CAMERA_INTERP_SHIFT) & 0x3, code)
        default_blob = editor_wire.pack_config(2, 1, 0, {})
        self.assertEqual((editor_wire.CONFIG.unpack(default_blob)[70] >> editor_wire.CAMERA_INTERP_SHIFT) & 0x3, 0)
        with self.assertRaises(ValueError):
            editor_wire.pack_config(2, 1, 0, {"camera_interpolation": "bogus"})

        settings = type("S", (), {
            "action_bindings": {}, "reshade_binding": None,
            "movement_speed": 320.0, "mouse_sensitivity": 0.12,
            "pause_after_capture": False,
        })()
        proj = _shot("spline", UNEVEN)
        vals = editor_view.editor_values(
            active=True, settings=settings, project=proj, selected=0, count=len(UNEVEN),
            playhead=0.0, status={}, busy=False, playback=(1.0, 120),
            video=(60, 20, 0, False, 1.0, False, False), message="", video_pov=False,
            pov_duration=10.0, layers={"world": False, "players": False, "effects": False},
        )
        self.assertEqual(vals["camera_interpolation"], "spline")

    def test_dispatch_set_camera_interpolation_syncs_and_guards(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch, editor_wire

        class _Var:
            def __init__(self, v):
                self.v = v
            def set(self, v):
                self.v = v
            def get(self):
                return self.v

        published = []
        refreshed = []
        commits = []
        app = SimpleNamespace(
            busy=False,
            playing=False,
            project=_shot("track", UNEVEN),
            interpolation=_Var("track"),
            status_text=_Var(""),
            _shot_edit_ready=lambda: True,
            _commit_project=lambda cand: (commits.append(cand.interpolation), setattr(app, "project", cand)),
            _refresh_curve=lambda: refreshed.append(True),
        )
        for code, mode in enumerate(editor_wire.CAMERA_INTERP_ORDER):
            editor_dispatch._dispatch(
                app,
                {"action": "set_camera_interpolation", "value": float(code), "pose": [0.0] * 7},
                SimpleNamespace(),
                publish=lambda: published.append(app.project.interpolation),
            )
            self.assertEqual(app.project.interpolation, mode)
            self.assertEqual(app.interpolation.get(), mode)
        self.assertEqual(commits, ["spline", "smooth", "linear"])
        self.assertEqual(len(refreshed), 3)
        self.assertEqual(published, ["track", "spline", "smooth", "linear"])

        with self.assertRaises(ValueError):
            editor_dispatch._dispatch(
                app,
                {"action": "set_camera_interpolation", "value": 9.0, "pose": [0.0] * 7},
                SimpleNamespace(),
                publish=lambda: None,
            )

        app.playing = True
        with self.assertRaisesRegex(ValueError, "Stop path playback"):
            editor_dispatch._dispatch(
                app,
                {"action": "set_camera_interpolation", "value": 0.0, "pose": [0.0] * 7},
                SimpleNamespace(),
                publish=lambda: None,
            )

    def test_desktop_camera_page_lists_track_first(self):
        src = Path(__file__).resolve().parents[1] / "dolly" / "ui" / "camera_page.py"
        text = src.read_text(encoding="utf-8")
        self.assertIn('("track", "spline", "smooth", "linear")', text)


if __name__ == "__main__":
    unittest.main()
