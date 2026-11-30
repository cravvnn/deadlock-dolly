"""Shot edits keep their effect: bank with a roll curve, parked framing, rebase, retime."""
import itertools
import math
import unittest
from dataclasses import replace
from types import SimpleNamespace
from unittest.mock import patch

from test_track_path import _native

from dolly import editor_dispatch, editor_wire, gui
from dolly.camera_export import sample_camera
from dolly.camera_export import angle_vectors
from dolly.circle_path import Circle
from dolly.editor_actions import ACTION_ORDER
from dolly.native_path import CHANNELS, compile_project
from dolly.path import AttachKey, CvarTrack, Keyframe, Project, TrackKey
from dolly.ui import shot_commands


class _Var:
    def __init__(self, value=""):
        self.value = value

    def set(self, value):
        self.value = value

    def get(self):
        return self.value


class _App:
    def __init__(self, project):
        self.project = project
        self.status_text = _Var()

    def _commit_camera(self, keys, select_time=None):
        self.project = shot_commands.commit_camera(self.project, keys)


def _key(time, x=0.0, pitch=0.0, yaw=0.0, roll=0.0, **extra):
    return Keyframe(time, x, 0.0, 0.0, pitch, yaw, roll, **extra)


class CircleEditTests(unittest.TestCase):
    circle = Circle(2.0, 6.0, 2.0, 100.0, 200.0, 300.0, 50.0, 25.0, 0.0, False)

    def test_center_and_camera_offsets_are_independent_of_orbit_rotation(self):
        original = replace(self.circle, radius_y=35.0, rotation=32.0)
        moved = replace(original, center_x=1100, center_y=-200, center_z=450,
                        camera_yaw=45, camera_pitch=-15, camera_roll=23)
        base, *_ = shot_commands.create_circle(Project(), original)
        edited, *_ = shot_commands.create_circle(Project(), moved)
        for time in (2.0, 2.8, 4.0, 6.0):
            a, b = base.evaluate(time), edited.evaluate(time)
            for channel, offset in zip(("x", "y", "z", "pitch", "roll"), (1000, -400, 150, -15, 23)):
                self.assertAlmostEqual(b[channel] - a[channel], offset)
            self.assertAlmostEqual(math.remainder(b["yaw"] - a["yaw"], 360), 45)

    def test_temporary_guide_is_not_authorable_and_restores_saved_path(self):
        from dolly.editor_publication import _configure_visualization

        saved = Project(keyframes=[_key(0)])
        preview = Project(keyframes=[_key(0, x=200)])
        app = SimpleNamespace(project=saved, _circle_guide=preview,
                              shot_history=SimpleNamespace(revision=7, session_id=30))
        published = []
        bridge = SimpleNamespace(publish_visualization=lambda project, **options: published.append((project, options)))
        _configure_visualization(app, bridge, True, 0)
        _configure_visualization(app, bridge, True, 0)
        app._circle_guide = None
        _configure_visualization(app, bridge, True, 0)
        self.assertEqual(published, [(preview, {"enabled": True, "sample_budget": 2}),
                                     (saved, {"enabled": True, "selected_camera": 0,
                                              "revision": 7, "session_id": 30})])

    def test_narrow_ellipse_keeps_aim_and_reapplying_roll_is_idempotent(self):
        narrow = replace(self.circle, turns=1, radius=1000, radius_y=1, camera_roll=20)
        shot, *_ = shot_commands.create_circle(Project(), narrow)
        reapplied, *_ = shot_commands.create_circle(shot, narrow)
        reset, *_ = shot_commands.create_circle(reapplied, replace(narrow, camera_roll=0))
        self.assertTrue(all(key.roll == 20 for key in reapplied.keyframes))
        self.assertTrue(all(key.roll == 0 for key in reset.keyframes))
        sx, sy, yaw = (shot._camera_channel_samples(axis) for axis in ("x", "y", "yaw"))
        error = []
        for i in range(4001):
            time = 2 + i / 1000
            target = math.degrees(math.atan2(narrow.center_y - sy.evaluate(time), narrow.center_x - sx.evaluate(time)))
            error.append(abs(math.remainder(yaw.evaluate(time) - target, 360)))
        self.assertLess(max(error), 0.5)

    def test_rotated_ellipse_has_independent_radii_and_aims_at_center(self):
        ellipse = replace(self.circle, turns=1.0, radius_y=150.0, rotation=90.0)
        shot, _, _, _ = shot_commands.create_circle(Project(), ellipse)
        for time, expected in ((2, (100, 250)), (3, (-50, 200)), (4, (100, 150)), (5, (250, 200))):
            pose = shot.evaluate(time)
            for axis, coordinate in zip("xy", expected):
                self.assertAlmostEqual(pose[axis], coordinate)
        for time in (2.0, 2.5, 3.0, 4.2, 5.5, 6.0):
            pose = shot.evaluate(time)
            aim = tuple(center - pose[axis] for axis, center in zip("xyz", (100, 200, 300)))
            distance = math.hypot(*aim)
            forward, _, _ = angle_vectors(pose['pitch'], pose['yaw'], pose['roll'])
            self.assertAlmostEqual(sum(value * unit for value, unit in zip(aim, forward)) / distance,
                                   1.0, places=5)
        with self.assertRaisesRegex(ValueError, "positive radii"):
            replace(ellipse, radius_y=0.0).camera_keys(Project())

    def test_hud_circle_waits_for_event_ack_and_requires_paused_replay(self):
        self.assertEqual((ACTION_ORDER + editor_wire.EXTRA_ACTIONS)[149], "open_circle")
        callbacks, opened = [], []
        app = SimpleNamespace(busy=False, root=SimpleNamespace(after_idle=callbacks.append),
                              _shot_edit_ready=lambda: True, _open_circle_from_game=lambda *args: opened.append(args))
        bridge = object()
        event = {"action": "open_circle", "tick": 100, "paused": False}
        self.assertTrue(editor_dispatch.dispatch(app, event, bridge, publish=lambda: None))
        self.assertEqual(callbacks, [])
        event = {**event, "paused": True}
        self.assertTrue(editor_dispatch.dispatch(app, event, bridge, publish=lambda: None))
        self.assertEqual(opened, [])
        callbacks.pop()()
        self.assertEqual(opened, [(event, bridge)])

    def test_orbit_matches_export_and_native_after_round_trip(self):
        for mode in ("smooth", "linear", "spline", "track"):
            with self.subTest(mode=mode):
                original = Project(interpolation=mode)
                edited, _, _, replaced = shot_commands.create_circle(original, self.circle)
                self.assertEqual(replaced, 0)
                project = Project.from_dict(edited.to_dict())
                self.assertEqual((project.keyframes[0].time, project.duration), (2.0, 6.0))
                blob = compile_project(project)
                take = sample_camera(project, fps=100)
                for frame in (200, 228, 250, 300, 400, 450, 600):
                    time = frame / 100
                    phase = math.tau * (time - 2.0) / 2.0
                    expected = (100 + 50 * math.cos(phase), 200 + 50 * math.sin(phase), 325)
                    pose = project.evaluate(time)
                    for name, position in zip("xyz", expected):
                        self.assertAlmostEqual(pose[name], position, delta=0.06)
                    self.assertAlmostEqual(pose["pitch"], math.degrees(math.atan(0.5)))
                    self.assertAlmostEqual(math.remainder(pose["yaw"] - 180 - math.degrees(phase), 360), 0.0)
                    for actual, name in zip(_native(blob, time), CHANNELS):
                        self.assertAlmostEqual(actual, pose[name], places=9)
                    self.assertEqual(take.frames[frame].position, tuple(pose[name] for name in "xyz"))

    def test_clockwise_fractional_turn_replaces_only_closed_range(self):
        project = Project(start_tick=400, keyframes=[_key(1), _key(2), _key(5), _key(6), _key(7)],
                          tracks=[CvarTrack("cam_speed", [TrackKey(3, 2)])])
        circle = replace(self.circle, turns=0.25, clockwise=True)
        keys, replaced = circle.camera_keys(project)
        candidate = shot_commands.commit_camera(project, keys)
        self.assertEqual(replaced, 3)
        self.assertEqual(len(project.keyframes), 5)
        self.assertEqual((keys[0], keys[-1]), (project.keyframes[0], project.keyframes[-1]))
        self.assertEqual((candidate.start_tick, candidate.tracks), (400, project.tracks))
        end = candidate.evaluate(6.0)
        self.assertAlmostEqual(end["x"], 100)
        self.assertAlmostEqual(end["y"], 150)
        self.assertAlmostEqual(math.remainder(end["yaw"], 360), 90)

    def test_unwrapped_orbit_preserves_later_rotation_without_unwinding(self):
        project = Project(rotation_mode="unwrapped",
                          keyframes=[_key(0, yaw=180), _key(8, curve_yaw=180), _key(9, curve_yaw=570)])
        candidate, _, _, _ = shot_commands.create_circle(project, self.circle)
        self.assertEqual([candidate.evaluate(time)["yaw"] for time in (2, 6, 7, 8, 9)],
                         [180, 900, 900, 900, 1290])
        self.assertEqual(project.keyframes[1].curve_yaw, 180)

    def test_refuses_distorted_spline_or_native_attach_overflow(self):
        spline = Project(interpolation="spline", keyframes=[_key(1.99, x=400), _key(6.01, x=400)])
        with self.assertRaisesRegex(ValueError, "Smooth interpolation"):
            shot_commands.create_circle(spline, self.circle)
        attach = Project(keyframes=[_key(0, source="attach", attach=AttachKey(handle=1))])
        with self.assertRaisesRegex(ValueError, "native segments"):
            shot_commands.create_circle(attach, replace(self.circle, turns=4))
        self.assertEqual(len(attach.keyframes), 1)

    def test_circle_rejects_invalid_range_geometry_and_key_budget(self):
        project = Project()
        for changes in ({"start": -1}, {"end": 2}, {"turns": 0}, {"turns": 100},
                        {"turns": math.inf}, {"radius": 0}, {"center_z": 1e9},
                        {"start": 1e12, "end": math.nextafter(1e12, math.inf)}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                replace(self.circle, **changes).camera_keys(project)
        self.assertEqual(project.keyframes, [])


class BankEditTests(unittest.TestCase):
    def test_native_bank_edit_applies_over_roll_curve(self):
        app = _App(Project(keyframes=[_key(0.0), _key(2.0, 100, curve_roll=15.0)]))
        editor_dispatch._edit_camera_value(app, "set_camera_roll", 1, -30.0)
        self.assertEqual(app.project.evaluate(2.0)["roll"], -30.0)

    def test_camera_list_publishes_effective_roll(self):
        project = Project(keyframes=[_key(0.0), _key(2.0, 100, roll=4.0, curve_roll=15.0)])
        data = editor_wire.pack_camera_list(1, project, 1)
        row = editor_wire.CAMERA_LIST_ROW.unpack_from(
            data, editor_wire.CAMERA_LIST_HEADER.size + editor_wire.CAMERA_LIST_ROW.size)
        self.assertEqual(row[2], 15.0)

    def test_desktop_bank_update_applies_over_roll_curve(self):
        app = SimpleNamespace(
            project=Project(keyframes=[_key(0.0), _key(2.0, 100, roll=4.0, curve_roll=15.0)]),
            key_vars={field: _Var() for field in gui.FIELDS},
            camera_tree=SimpleNamespace(selection=lambda: ("1",)),
            shot_history=None, status_text=_Var(),
            _guard=lambda _title, function: function(),
            _set_time=lambda _time: None, _refresh_curve=lambda: None,
            _refresh_attach_card=lambda _key: None)
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app._read_key = lambda: gui.DollyApp._read_key(app)
        app._commit_camera = lambda keys, _time=None: setattr(
            app, "project", shot_commands.commit_camera(app.project, keys))
        gui.DollyApp._select_key(app)
        self.assertEqual(float(app.key_vars["roll"].get()), 15.0)
        gui.DollyApp._update_key(app)  # Unchanged form keeps the curve.
        self.assertEqual(app.project.keyframes[1].curve_roll, 15.0)
        self.assertEqual(app.project.keyframes[1].roll, 4.0)
        app.key_vars["roll"].set("-30")
        gui.DollyApp._update_key(app)
        self.assertEqual(app.project.evaluate(2.0)["roll"], -30.0)


class ParkedFramingTests(unittest.TestCase):
    def _parked(self, keys):
        app = SimpleNamespace(project=Project(keyframes=keys))
        results = []
        for index, key in enumerate(keys):
            e = app.project.evaluate(key.time)
            pose = [e[name] for name in ("x", "y", "z", "pitch", "yaw", "roll")] + [1.1]
            results.append(editor_dispatch._pose_matches_key(app, index, pose))
        return results

    def test_parked_on_curve_override(self):
        self.assertEqual(self._parked([_key(0.0, pitch=10, curve_pitch=25.0), _key(2.0, 100)]), [True, True])

    def test_parked_across_angle_wrap(self):
        self.assertEqual(self._parked([_key(0.0, yaw=170), _key(2.0, 100, yaw=-170)]), [True, True])
        app = SimpleNamespace(project=Project(keyframes=[_key(0.0, yaw=180.0)]))
        self.assertTrue(editor_dispatch._pose_matches_key(app, 0, [0, 0, 0, 0, -180.0, 0, 1.0]))
        self.assertFalse(editor_dispatch._pose_matches_key(app, 0, [0, 0, 0, 0, 90.0, 0, 1.0]))


class RebaseTests(unittest.TestCase):
    def test_deleting_first_camera_keeps_replay_ticks(self):
        p = Project(keyframes=[_key(0.0), _key(0.3, 1), _key(1.3, 2), _key(2.3, 3)],
                    start_tick=1000, tick_rate=64.0)

        def ticks(project):
            return [project.start_tick + k.time * project.tick_rate for k in project.keyframes]

        expected = ticks(p)
        for _ in range(3):
            p = shot_commands.delete_camera(p, 0)
            expected = expected[1:]
            for got, want in zip(ticks(p), expected):
                self.assertAlmostEqual(got, want, places=6)
            self.assertGreaterEqual(p.keyframes[0].time, 0)
            self.assertLess(p.keyframes[0].time, 1 / p.tick_rate)


class RetimeTests(unittest.TestCase):
    def test_retime_names_the_source_blend_that_overflows(self):
        p = Project(keyframes=[_key(0.0), _key(5.0, source="attach", attach=AttachKey(handle=1, model="m"),
                                               source_blend=6.0)], tick_rate=64.0)
        before = p.to_dict()
        with self.assertRaisesRegex(ValueError, r"(?i)retim.*camera 02.*source blend.*12\.0"):
            p.retime(32.0)
        self.assertEqual(p.to_dict(), before)


class CurveHelperTests(unittest.TestCase):
    """The curve workspace draws the graphs; dolly.curve keeps only its shared math."""

    def test_shared_curve_math(self):
        from dolly.curve import PositionBounds, TimelineView, hit_key, sample_channel
        view = TimelineView()
        view.zoom(0.5, 1.0, 4.0)
        self.assertEqual(view.window(4.0), (0.5, 2.5))
        bounds = PositionBounds(0.0, 0.0, 100.0, 100.0, 0.0, 2.0, -1e300, 1e300)
        self.assertAlmostEqual(bounds.value_at(bounds.point(1.0, 5e299)[1]) / 5e299, 1.0)
        self.assertEqual(hit_key([(0.0, 0.0), (10.0, 10.0)], 9.0, 9.0), 1)
        self.assertIsNone(hit_key([(0.0, 0.0)], 50.0, 50.0))
        project = Project(keyframes=[_key(0.0), _key(2.0, 10.0)])
        samples = sample_channel(project, "x", 0.0, 2.0, 3)
        self.assertEqual(samples[0], (0.0, 0.0))
        self.assertAlmostEqual(samples[-1][1], 10.0)

    def test_curve_editor_uses_the_project_limits(self):
        from dolly import curve, curve_workspace, path
        self.assertIs(curve_workspace.TANGENT_MODES, path.TANGENT_MODES)
        self.assertIs(curve.POSITION_CHANNELS, path.POSITION_CHANNELS)
        self.assertIs(curve.POSITION_LIMIT, path.AUTHORED_POSITION_LIMIT)
        self.assertTrue(curve_workspace.valid_value("aspect_ratio", path.ASPECT_MAX))
        self.assertTrue(curve_workspace.valid_value("aspect_ratio", path.ASPECT_MIN))
        self.assertFalse(curve_workspace.valid_value("aspect_ratio", path.ASPECT_MAX + 1e-9))
        self.assertFalse(curve_workspace.valid_value("aspect_ratio", path.ASPECT_MIN - 1e-9))

    def test_drawn_keys_sit_on_the_sampled_curve(self):
        from dolly.curve_workspace import display_values
        for mode in ("shortest", "unwrapped"):
            project = Project(rotation_mode=mode, keyframes=[
                _key(0.0, yaw=170, roll=-180), _key(1.0, 10, yaw=-170, roll=180, curve_yaw=-175.0),
                _key(2.0, 20, yaw=190, pitch=5)])
            for channel in ("yaw", "pitch", "roll"):
                self.assertEqual(display_values(project, channel),
                                 list(project.camera_channel_samples(channel).values), (mode, channel))
        self.assertEqual(display_values(Project(rotation_mode="shortest", keyframes=[
            _key(0.0, yaw=170), _key(1.0, yaw=-170), _key(2.0, yaw=190)]), "yaw"), [170.0, 190.0, 190.0])

    def test_project_versions_are_the_range_up_to_the_latest(self):
        from dolly import path
        versions = sorted(value for name, value in vars(path).items()
                          if name.endswith("FORMAT_VERSION") and name != "LATEST_FORMAT_VERSION")
        self.assertEqual(versions, list(range(2, path.LATEST_FORMAT_VERSION + 1)))
        for version in range(1, path.LATEST_FORMAT_VERSION + 1):
            try:
                Project.from_dict({"format": path.FORMAT_NAME, "version": version})
            except ValueError as error:
                self.assertNotIn("Unsupported project version", str(error))
        for version in (0, path.LATEST_FORMAT_VERSION + 1, True, 1.0):
            with self.assertRaisesRegex(ValueError, "Unsupported project version"):
                Project.from_dict({"format": path.FORMAT_NAME, "version": version})

    def test_close_keys_fall_back_to_linear_in_both_samplers(self):
        from dolly import path
        times, values = [0.0, 1e-300, 2e-300, 1.0], [0.0, 1e10, 0.0, 1e10]
        for interpolation in ("smooth", "spline"):
            for monotone in (True, False):
                self.assertIsNone(path._auto_tangents(times, values, interpolation, monotone))
                self.assertEqual(path._sample(times, values, 0.5, interpolation, monotone), 5e9)
        project = Project(keyframes=[_key(time, value) for time, value in zip(times, values)])
        self.assertEqual(project.camera_channel_samples("x").interpolation, "linear")
        normal = [0.0, 1.0, 2.0, 3.0], [0.0, 1.0, 4.0, 9.0]
        self.assertEqual(path._auto_tangents(*normal, "smooth", True), path._monotone_tangents(*normal))
        self.assertEqual(path._auto_tangents(*normal, "smooth", False), path._position_tangents(*normal))
        self.assertEqual(path._auto_tangents(*normal, "spline", True), path._spline_tangents(*normal))


class RenameTests(unittest.TestCase):
    def test_rename_refuses_name_longer_than_the_project_limit(self):
        marks = []
        app = SimpleNamespace(busy=False, playing=False, root=None, status_text=_Var(),
                              project=Project(name="Opening", keyframes=[_key(0.0), _key(1.0, 10)]),
                              _mark_dirty=lambda: marks.append(True))
        with patch.object(gui.simpledialog, "askstring", return_value="x" * 300):
            gui.DollyApp.rename(app)
        app.project.validate()
        self.assertEqual(app.project.name, "Opening")
        self.assertEqual(marks, [])
        self.assertIn("256", app.status_text.get())


class EffectPublicationTests(unittest.TestCase):
    """A saved effect value the in-game controls cannot show must not stop the editor poll."""

    def _published(self, project, playhead):
        from dolly import editor_dof
        enabled, sensor, focus = editor_dof.published_citadel_values_at(project, playhead)
        editor_wire.pack_citadel_dof(2, True, enabled, sensor, focus)
        values = editor_dof.published_values_at(project, playhead)
        editor_wire.pack_dof(2, True, values)
        return values, sensor, focus

    def test_out_of_range_effect_values_still_publish(self):
        from dolly.path import CvarTrack, TrackKey
        keys = [_key(0.0), _key(5.0, 10)]
        far = Project(keyframes=keys, setup_values={
            "r_citadel_depthoffield_focus_distance": 20000.0,
            "r_citadel_depthoffield_sensor_size": 0.1})
        self.assertEqual(self._published(far, 0.0)[1:], (0.5, 10000.0))
        fade = Project(keyframes=keys, tracks=[
            CvarTrack("r_dof_override", [TrackKey(0.0, 0.0), TrackKey(5.0, 1.0)], "linear")])
        self.assertEqual(self._published(fade, 2.5)[0][1], 1.0)
        self.assertEqual(self._published(fade, 0.0)[0][1], 0.0)

    def test_in_range_effect_values_publish_unchanged(self):
        from dolly import editor_dof
        project = Project(keyframes=[_key(0.0), _key(5.0, 10)], setup_values={
            "r_depth_of_field": 1.0, "r_citadel_depthoffield_focus_distance": 350.0,
            "r_dof_override_near_blurry": -40.0})
        self.assertEqual(editor_dof.published_values_at(project, 1.0),
                         editor_dof.values_at(project, 1.0))
        self.assertEqual(editor_dof.published_citadel_values_at(project, 1.0),
                         editor_dof.citadel_values_at(project, 1.0))


class BankDragHistoryTests(unittest.TestCase):
    def test_bank_drag_on_an_unselected_camera_is_one_undo_step(self):
        from dolly.shot_history import ShotHistory
        project = Project(keyframes=[_key(0.0), _key(2.0, 100), _key(4.0, 200)])
        history = ShotHistory(project)
        selection = ["0"]
        app = SimpleNamespace(
            project=project, shot_history=history, busy=False, playing=False, dirty=False,
            status_text=_Var(), shot_time=_Var(0.0), preview_attach=False,
            camera_tree=SimpleNamespace(selection=lambda: tuple(selection)),
            _shot_edit_ready=lambda: True, _title=lambda: None)

        def refresh_keys(selected_time=None):
            # The edited camera becomes the selected one, as in the camera list.
            for index, key in enumerate(app.project.keyframes):
                if key.time == selected_time:
                    selection[0] = str(index)
                    app.shot_time.set(key.time)

        app._refresh_keys = refresh_keys
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app._mark_dirty = lambda: gui.DollyApp._mark_dirty(app)
        app._commit_project = lambda candidate, time=None: gui.DollyApp._commit_project(app, candidate, time)
        app._commit_camera = lambda keys, time=None: gui.DollyApp._commit_camera(app, keys, time)
        for step in range(1, 6):
            event = {"action": "set_camera_roll", "value": 2.0,
                     "pose": [history.revision, step * .25, 0, 0, 0, 0, 0]}
            self.assertTrue(editor_dispatch.dispatch(app, event, None, publish=lambda: None))
        self.assertEqual(app.project.keyframes[2].roll, 1.25)
        self.assertEqual(history.move().project.keyframes[2].roll, 0.0)


class CurveEditHistoryGroupTests(unittest.TestCase):
    def test_a_graph_edit_is_its_own_undo_step_inside_a_running_drag(self):
        for channel, value in (("x", 50.0), ("pitch", 10.0)):
            for fails in (False, True):
                with self.subTest(channel=channel, fails=fails):
                    project = Project(keyframes=[_key(0.0), _key(2.0, 100)])
                    seen = []

                    def commit(*_args, **_kwargs):
                        seen.append(app._history_edit_group)
                        if fails:
                            raise RuntimeError("commit refused")

                    app = SimpleNamespace(project=project, busy=False, playing=False, status_text=_Var(),
                                          errors=[], _history_edit_group=("drag", 1),
                                          _shot_edit_ready=lambda: True, _refresh_curve=lambda: None,
                                          _commit_camera=commit, _commit_project=commit)
                    app._error = lambda title, exc: app.errors.append(str(exc))
                    app._guard = lambda title, function: gui.DollyApp._guard(app, title, function)
                    for name in ("_change_position_curve", "_change_rotation_curve", "_change_curve_key"):
                        setattr(app, name, getattr(gui.DollyApp, name).__get__(app))
                    gui.DollyApp._change_unified_curve(app, 1, channel, value)
                    self.assertEqual(seen, [None])
                    self.assertEqual(app._history_edit_group, ("drag", 1))
                    self.assertEqual(app.errors, ["commit refused"] if fails else [])


class ReplaceCaptureTests(unittest.TestCase):
    def test_replacing_a_view_keeps_its_blend_in(self):
        project = Project(keyframes=[
            _key(0.0, source="attach", attach=AttachKey(handle=1, model="m")),
            _key(2.0, 100, source_blend=0.5)])
        shot_commands.finish_capture(project, "replace", _key(2.0, 250), 128, selected=1)
        self.assertEqual(project.keyframes[1].x, 250)
        self.assertEqual(project.keyframes[1].source_blend, 0.5)

    def test_replacing_an_attached_view_keeps_it_attached(self):
        attach = AttachKey(handle=7, entity_id=3, model="m", point="bone", bone="head",
                           offset=(1.0, 2.0, 3.0, 4.0, 5.0, 6.0), smoothing=0.25)
        project = Project(keyframes=[_key(0.0), _key(2.0, 100, source="attach", attach=attach)])
        shot_commands.finish_capture(project, "replace", _key(2.0, 250), 128, selected=1)
        replaced = project.keyframes[1]
        self.assertEqual((replaced.x, replaced.source, replaced.attach), (250, "attach", attach))
        self.assertIsNot(replaced.attach, attach)

    def test_replacing_with_an_attached_view_uses_that_view_s_attachment(self):
        project = Project(keyframes=[
            _key(0.0), _key(2.0, 100, source="attach", attach=AttachKey(handle=7, model="m"))])
        other = AttachKey(handle=9, model="n")
        shot_commands.finish_capture(project, "replace", _key(2.0, 250, source="attach", attach=other),
                                     128, selected=1)
        self.assertEqual(project.keyframes[1].attach, other)

    def test_replacing_a_free_view_keeps_it_free(self):
        project = Project(keyframes=[_key(0.0), _key(2.0, 100)])
        shot_commands.finish_capture(project, "replace", _key(2.0, 250), 128, selected=1)
        self.assertEqual((project.keyframes[1].source, project.keyframes[1].attach), ("free", None))


class AttachedFlyHistoryTests(unittest.TestCase):
    def test_one_attached_fly_is_one_undo_step(self):
        from dolly.native_effects import model_token
        from dolly.shot_history import ShotHistory
        attach = AttachKey(handle=7, model="models/hero.vmdl")
        project = Project(keyframes=[_key(0.0), _key(2.0, 100, source="attach", attach=attach)])
        history = ShotHistory(project)
        bridge = SimpleNamespace(_editor_attach_sequence=3)
        app = SimpleNamespace(
            project=project, shot_history=history, preview_attach=True, dirty=False,
            camera_tree=SimpleNamespace(selection=lambda: ("1",)),
            controller=SimpleNamespace(_native_bridge=lambda: bridge),
            _title=lambda: None, _refresh_attach_card=lambda _key: None)
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app._mark_dirty = lambda: gui.DollyApp._mark_dirty(app)
        # An earlier edit the user may still want to undo after flying.
        earlier = shot_commands.commit_camera(project, [_key(0.0, 5), project.keyframes[1]])
        app.project = earlier
        app._mark_dirty()
        for step in range(1, 151):
            gui.DollyApp._attach_result_changed(app, {
                "config_sequence": 3, "handle": 7, "entity_index": 0,
                "model": model_token(attach.model), "point": 0,
                "offset": (float(step), 0.0, 0.0, 0.0, 0.0, 0.0)})
        self.assertEqual(app.project.keyframes[1].attach.offset[0], 150.0)
        self.assertEqual(history.move().project, earlier)
        self.assertEqual(history.move().project, project)


class AttachHereKeepsViewTests(unittest.TestCase):
    def test_attach_here_stores_the_free_view_then_attaches(self):
        from dolly.native_effects import model_token
        from dolly.shot_history import ShotHistory
        attach = AttachKey(handle=7, model="models/hero.vmdl", offset=(1.0, 2.0, 3.0, 4.0, 5.0, 6.0))
        project = Project(keyframes=[_key(0.0, source="attach", attach=attach), _key(2.0, 100)])
        bridge = SimpleNamespace(_editor_attach_sequence=3, status=lambda: {"state": "manual"})
        published = []
        app = SimpleNamespace(
            project=project, shot_history=ShotHistory(project), preview_attach=False, dirty=False,
            busy=False, playing=False, _bone_picker_context=None, status_text=_Var(),
            camera_tree=SimpleNamespace(selection=lambda: ("0",)),
            controller=SimpleNamespace(_native_bridge=lambda: bridge, _follow_active=False),
            _title=lambda: None, _refresh_attach_card=lambda _key: None,
            _publish_editor=lambda: published.append(app.preview_attach))
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app._mark_dirty = lambda: gui.DollyApp._mark_dirty(app)
        editor_dispatch.dispatch(app, {"action": "attach_preview", "value": 1}, bridge,
                                 publish=lambda: published.append(app.preview_attach))
        self.assertTrue(app._attach_snap_pending)
        self.assertEqual(app._attach_snap_request, 1)
        self.assertFalse(app.preview_attach, "The view is stored before attaching")
        # A second click while the view is on its way changes nothing.
        editor_dispatch.dispatch(app, {"action": "attach_preview", "value": 1}, bridge, publish=lambda: None)
        self.assertEqual(app._attach_snap_request, 1)
        gui.DollyApp._attach_result_changed(app, {
            "config_sequence": 3, "handle": 7, "entity_index": 0,
            "model": model_token(attach.model), "point": 0,
            "offset": (10.0, 20.0, 30.0, 40.0, 50.0, 60.0)})
        key = app.project.keyframes[0].attach
        self.assertEqual(key.offset, (10.0, 20.0, 30.0, 40.0, 50.0, 60.0))
        self.assertEqual(key.orientation_mode, "rigid")
        self.assertTrue(app.preview_attach)
        self.assertFalse(app._attach_snap_pending)
        self.assertEqual(published[-1], True)

    def test_attach_here_survives_a_roster_republish(self):
        from dolly import editor_publication
        from dolly.native_effects import model_token
        from dolly.shot_history import ShotHistory
        attach = AttachKey(handle=7, model="models/hero.vmdl")
        project = Project(keyframes=[_key(0.0, source="attach", attach=attach)])

        class Bridge:
            _editor_attach_sequence = 10
            configure_editor = staticmethod(lambda **values: None)

            def configure_editor_attach(self, offsets, attach=None, **options):
                self._editor_attach_sequence += 2
                return self._editor_attach_sequence

            def status(self):
                return {"state": "manual"}
        bridge = Bridge()
        app = SimpleNamespace(
            project=project, shot_history=None, preview_attach=False, dirty=False, busy=False,
            playing=False, closed=False, native_editor_active=True, _bone_picker_context=None,
            status_text=_Var(), attach_fields={"offset": 0}, app_settings=SimpleNamespace(),
            camera_tree=SimpleNamespace(selection=lambda: ("0",)),
            controller=SimpleNamespace(_native_bridge=lambda: bridge, _follow_active=False,
                                       status=lambda: {"connected": True, "native_editor_active": True}),
            _title=lambda: None, _refresh_attach_card=lambda _key: None, _publish_editor=lambda: None)
        app.shot_history = ShotHistory(project)
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app._mark_dirty = lambda: gui.DollyApp._mark_dirty(app)
        states = itertools.chain(("row 0",), itertools.repeat("row 1"))
        with (patch.object(editor_publication.editor_view, "editor_values", return_value={}),
              patch.object(editor_publication, "_playback_values", return_value=(1, 1)),
              patch.object(editor_publication, "_video_values", return_value=(0,) * 7),
              patch.object(editor_publication, "_pov_duration", return_value=0),
              patch.object(editor_publication, "_attach_state", side_effect=lambda *_: next(states)),
              patch.object(editor_publication, "_configure_visualization"),
              patch("dolly.curve_preview.configure")):
            publish = lambda: editor_publication.configure(app)
            editor_dispatch.dispatch(app, {"action": "attach_preview", "value": 1}, bridge, publish=publish)
            publish()  # The 2 s roster refresh reorders the target row.
            self.assertEqual(bridge._editor_attach_sequence, 14)
            gui.DollyApp._attach_result_changed(app, {
                "config_sequence": 12, "handle": 7, "entity_index": 0,
                "model": model_token(attach.model), "point": 0,
                "offset": (10.0, 20.0, 30.0, 40.0, 50.0, 60.0)})
        self.assertFalse(app._attach_snap_pending)
        self.assertTrue(app.preview_attach)
        self.assertEqual(app.project.keyframes[0].attach.offset, (10.0, 20.0, 30.0, 40.0, 50.0, 60.0))

    def test_attach_here_ignores_results_older_than_the_request(self):
        from dolly import editor_session
        bridge = SimpleNamespace(_editor_attach_sequence=14)
        app = SimpleNamespace(_attach_snap_context={"sequence": 12})
        self.assertEqual([editor_session.snap_result_current(app, bridge, value) for value in (10, 12, 14, 16)],
                         [False, True, True, False])

    def test_attach_here_says_why_native_could_not_keep_the_view(self):
        from unittest.mock import patch
        from dolly import editor_session, editor_wire
        raw = editor_wire.ATTACH_RESULT.pack(b"DLYATR01", 6, editor_wire.ATTACH_RESULT_ABI, 2, 20,
                                             7, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0)
        result = editor_wire.unpack_attach_result(raw)
        self.assertEqual((result["valid"], result["snap_failure"], result["config_sequence"]), (False, 1, 20))
        bridge = SimpleNamespace(_editor_attach_sequence=20, editor_attach_result=lambda: result,
                                 editor_status=lambda: {"enabled": True, "events": []})
        app = SimpleNamespace(
            closed=False, busy=False, native_editor_active=True, _attach_roster_at=float("inf"),
            _bone_picker_context=None, status_text=_Var(), _attach_snap_pending=True,
            _attach_snap_started=10**9, _attach_snap_context={"index": 0},
            controller=SimpleNamespace(status=lambda: {"connected": True}, _native_bridge=lambda: bridge))
        with patch.object(editor_session, "configure"), patch.object(editor_session, "snap_is_current",
                                                                     return_value=True):
            editor_session.poll(app)
        self.assertFalse(app._attach_snap_pending)
        self.assertIn("too far from the player", app.status_text.get())

    def test_detach_cancels_a_pending_attach_here(self):
        from unittest.mock import Mock
        app = SimpleNamespace(
            project=Project(keyframes=[_key(0.0)]), preview_attach=False, busy=False, playing=False,
            _bone_picker_context=None, status_text=_Var(), _submit=Mock(),
            controller=SimpleNamespace(_follow_active=False, enter_native_flight=Mock()),
            _attach_snap_pending=True, _attach_snap_started=1.0, _attach_snap_context={"index": 0})
        editor_dispatch.dispatch(app, {"action": "attach_preview", "value": 0},
                                 SimpleNamespace(status=lambda: {"state": "manual"}), publish=lambda: None)
        self.assertEqual((app._attach_snap_pending, app._attach_snap_context, app.preview_attach),
                         (False, None, False))


class AttachedViewChangeTests(unittest.TestCase):
    def _app(self):
        from unittest.mock import Mock
        selection = ["0"]
        app = SimpleNamespace(
            project=Project(keyframes=[_key(0.0), _key(2.0, 100)]), busy=False, playing=False,
            preview_attach=True, _native_attach_cache=object(), _bone_picker_context=None,
            _native_cinematic_request=None, status_text=_Var(), _submit=Mock(),
            controller=SimpleNamespace(stop=Mock()), _select_key=lambda: None, _snapshot=lambda: None,
            camera_tree=SimpleNamespace(selection=lambda: tuple(selection),
                                        selection_set=lambda item: selection.__setitem__(0, item),
                                        see=lambda _item: None))
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        return app

    def test_changing_view_while_attached_is_refused(self):
        app = self._app()
        bridge = SimpleNamespace(status=lambda: {"state": "manual"})
        for action in ("next_view", "previous_view"):
            with self.assertRaisesRegex(ValueError, "Detach the camera"):
                editor_dispatch.dispatch(app, {"action": action, "value": 0}, bridge, publish=lambda: None)
        app._submit.assert_not_called()
        self.assertEqual(app.camera_tree.selection(), ("0",))
        self.assertTrue(app.preview_attach)

    def test_stop_clears_attach_preview(self):
        app = self._app()
        published = []
        editor_dispatch.dispatch(app, {"action": "stop", "value": 0}, None,
                                 publish=lambda: published.append(app.preview_attach))
        self.assertFalse(app.preview_attach)
        self.assertIsNone(app._native_attach_cache)
        self.assertEqual(published, [False])
        app._submit.assert_called_once()

    def test_attach_reset_clears_a_pending_snap(self):
        app = self._app()
        app.project = Project(keyframes=[_key(0.0, source="attach", attach=AttachKey(handle=1, model="m")),
                                         _key(2.0, 100)])
        app._commit_camera = lambda keys, _time=None: setattr(
            app, "project", shot_commands.commit_camera(app.project, keys))
        app._attach_snap_pending, app._attach_snap_started = True, 1.0
        app._attach_snap_context = {"index": 0}
        editor_dispatch.dispatch(app, {"action": "attach_reset", "value": 0}, None, publish=lambda: None)
        self.assertEqual((app.preview_attach, app._attach_snap_pending, app._attach_snap_started,
                          app._attach_snap_context, app.status_text.get()), (False, False, None, None, ""))
        self.assertEqual(app.project.keyframes[0].source, "free")

    def test_parked_framing_waits_for_an_editable_shot(self):
        for ready in (False, True):
            app = self._app()
            app.preview_attach = False
            app._shot_edit_ready = lambda: ready
            app._commit_camera = lambda keys, _time=None: setattr(
                app, "project", shot_commands.commit_camera(app.project, keys))
            original = app.project.keyframes[0].aspect_ratio
            published = []
            event = {"action": "set_framing", "value": 0, "pose": [0, 0, 0, 0, 0, 0, 1.1]}
            bridge = SimpleNamespace(status=lambda: {"tick": app.project.start_tick})
            self.assertTrue(editor_dispatch.dispatch(app, event, bridge, publish=lambda: published.append(1)))
            self.assertEqual(app.project.keyframes[0].aspect_ratio,
                             round(original * 1.1, 4) if ready else original)
            self.assertEqual(published, [] if ready else [1])

    def _held_shot(self, live_tick):
        # Camera 3 captured at tick 1425; the user keeps the camera still and
        # moves the replay on before zooming for camera 4 (reported workflow).
        app = self._app()
        app.preview_attach = False
        app._shot_edit_ready = lambda: True
        app.project = Project(start_tick=1134, tick_rate=64.0, keyframes=[
            _key(0.0, x=-50), _key(2.61, x=-20), _key(4.546875, aspect_ratio=4.0)])
        app._selection_index = lambda tree: 2
        app._commit_camera = lambda keys, _time=None: setattr(
            app, "project", shot_commands.commit_camera(app.project, keys))
        event = {"action": "set_framing", "value": 2, "pose": [0, 0, 0, 0, 0, 0, 0.5]}
        bridge = None if live_tick is None else SimpleNamespace(status=lambda: {"tick": live_tick})
        if bridge is None:
            app.controller = SimpleNamespace(status=lambda: {"tick": None})
        editor_dispatch.dispatch(app, event, bridge, publish=lambda: None)
        return app

    def test_held_shot_zoom_leaves_the_previous_camera(self):
        for live_tick in (1490, None):
            app = self._held_shot(live_tick)
            self.assertEqual(app.project.keyframes[2].aspect_ratio, 4.0)
            self.assertEqual(app.status_text.get(), "Live framing updated. Capture a camera to save it.")

    def test_zoom_at_a_seeked_camera_still_edits_it(self):
        # A seek can land on the nearest recorded packet a few ticks away.
        for live_tick in (1425, 1428, 1422):
            app = self._held_shot(live_tick)
            self.assertEqual(app.project.keyframes[2].aspect_ratio, 2.0)

    def test_position_edits_only_arrive_as_curve_values(self):
        app = self._app()
        app.preview_attach = False
        event = {"action": "set_camera_position", "value": 0, "pose": [1, 0, 5.0, 0.0, 0, 0, 0]}
        with self.assertRaisesRegex(ValueError, "unsupported UI action"):
            editor_dispatch.dispatch(app, event, None, publish=lambda: None)
        self.assertEqual(app.project.keyframes[0].x, 0.0)


class InGameCurveGateTests(unittest.TestCase):
    def _run(self, kind, *, input_mode="panel", selected="1"):
        project = Project(interpolation="smooth", keyframes=[_key(0.0), _key(2.0, 100), _key(4.0, 200)])
        app = SimpleNamespace(
            project=project, status_text=_Var(), _shot_edit_ready=lambda: True,
            shot_history=SimpleNamespace(revision=3, session_id=5),
            camera_tree=SimpleNamespace(selection=lambda: (selected,) if selected else ()))
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app._commit_camera = lambda keys, _time=None: setattr(
            app, "project", shot_commands.commit_camera(app.project, keys))
        app._commit_project = lambda candidate, _time=None: setattr(app, "project", candidate)
        bridge = SimpleNamespace(editor_status=lambda: dict(
            enabled=True, ready=True, focused=True, paused=True, input_mode=input_mode))
        if kind == "curve":
            event = {"value": 1, "pose": [3, 0, 150.0, 2.0, 5, 0, 0]}
            result = editor_dispatch._edit_camera_curve(app, event, bridge)
            changed = app.project.keyframes[1].x == 150.0
        else:
            event = {"value": 1 * 12 + 0 * 4 + 2, "pose": [3, 7.0, 7.0, 2.0, 5, 0, 0]}
            result = editor_dispatch._edit_camera_position_tangents(app, event, bridge)
            changed = "x" in app.project.keyframes[1].tangents
        return result, changed, app.status_text.get()

    def test_curve_and_slope_edits_share_the_panel_and_selection_gates(self):
        for kind, noun in (("curve", "Curve"), ("tangent", "Arrival/departure")):
            self.assertEqual(self._run(kind, input_mode="game_ui"), (False, False,
                             f"{noun} edit cancelled. Pause the replay and return to Dolly's controls."))
            self.assertEqual(self._run(kind, selected="2"), (False, False,
                             f"{noun} edit cancelled because the selected camera changed."))
            self.assertEqual(self._run(kind, selected=None)[:2], (False, False))
            result, changed, _status = self._run(kind)
            self.assertEqual((result, changed), (True, True), kind)


class CurveGraphPressTests(unittest.TestCase):
    def test_clicking_the_graph_applies_a_typed_value(self):
        import tkinter as tk
        from dolly.curve_workspace import CameraCurveWorkspace
        root = tk.Tk()
        root.withdraw()
        calls = []
        try:
            workspace = CameraCurveWorkspace(root, on_change=lambda *edit: calls.append(edit),
                                             on_select=lambda _index: None, on_reset=lambda _channel: None,
                                             context=lambda: ("shot", 1))
            workspace.pack()
            workspace.set_project(Project(keyframes=[_key(0.0), _key(2.0, 100)]), 0)
            lane = workspace.lanes[0]
            for text in ("abc", "1234"):
                lane.value_entry.focus_force()
                root.update()
                lane._begin_value()
                lane.value_text.set(text)
                result = lane._press(SimpleNamespace(x=0, y=0))
                root.update()
                if text == "abc":
                    self.assertEqual(result, "break")
                    self.assertTrue(lane._value_error)
                    self.assertEqual(calls, [])
                    lane._cancel_value()
            self.assertEqual(calls, [(0, "x", 1234.0)])
        finally:
            root.destroy()


class EditorEventBusyTests(unittest.TestCase):
    def _follow_app(self, bridge):
        from unittest.mock import Mock
        app = SimpleNamespace(
            closed=False, busy=False, native_editor_active=True, _attach_roster_at=float("inf"),
            _bone_picker_context=None, _attach_snap_pending=False, preview_attach=False,
            status_text=_Var(), camera_tree=object(), _selection_index=lambda _: 0,
            _error=Mock(), _submit=Mock(),
            controller=SimpleNamespace(status=lambda: {"connected": True}, _native_bridge=lambda: bridge))
        return app

    def test_busy_roster_keeps_the_follow_event_queued(self):
        from dolly import editor_session
        from dolly.native_bridge import NativeStatusBusy
        event = {"action": "start_game_follow", "sequence": 1, "value": 135.0,
                 "pose": (34.0, 0.0, 0.0, 7, 3, 5, 0)}
        acks, reads = [], []

        def roster():
            reads.append(True)
            if len(reads) == 1:
                raise NativeStatusBusy("The native attach roster is busy; retry in a moment.")
            return {"players": [{"handle": 7, "entity_index": 3, "model": 5}]}

        bridge = SimpleNamespace(editor_status=lambda: {"enabled": True, "events": [event] if not acks else []},
                                 editor_roster=roster, acknowledge_editor_event=acks.append)
        app = self._follow_app(bridge)
        with patch.object(editor_session, "configure"):
            editor_session.poll(app)
            app._error.assert_not_called()
            app._submit.assert_not_called()
            self.assertEqual(acks, [])
            editor_session.poll(app)
        app._error.assert_not_called()
        self.assertEqual(app._submit.call_count, 1)
        self.assertEqual(acks, [1])

    def test_dropped_actions_and_errors_are_reported_per_bridge(self):
        from dolly import editor_session
        from dolly.native_bridge import NativeBridgeError
        dropped = "The editor was busy; an in-game action was ignored. Retry the action."

        def bridge(count):
            return SimpleNamespace(editor_status=lambda: {"enabled": True, "events": [],
                                                          "dropped_events": count})

        one, two = bridge(3), bridge(1)
        current = [one]
        app = self._follow_app(None)
        app.controller._native_bridge = lambda: current[0]
        with patch.object(editor_session, "configure"), self.assertLogs("dolly.editor_session", "ERROR"):
            editor_session.poll(app)
            self.assertEqual(app.status_text.get(), dropped)
            app.status_text.set("")
            editor_session.poll(app)
            self.assertEqual(app.status_text.get(), "")
            current[0] = two
            editor_session.poll(app)
            self.assertEqual(app.status_text.get(), dropped)
            app.status_text.set("")
            current[0] = bridge(1)  # Reconnected to the same game: no new drops.
            editor_session.poll(app)
            self.assertEqual(app.status_text.get(), "")
            current[0] = two

            failure = NativeBridgeError("The native editor stopped answering")
            two.editor_status = lambda: (_ for _ in ()).throw(failure)
            editor_session.poll(app)
            self.assertEqual(app.status_text.get(), str(failure))
            app.status_text.set("")
            editor_session.poll(app)
            self.assertEqual(app.status_text.get(), "")
            two.editor_status = lambda: {"enabled": True, "events": [], "dropped_events": 1}
            editor_session.poll(app)
            two.editor_status = lambda: (_ for _ in ()).throw(failure)
            editor_session.poll(app)
        self.assertEqual(app.status_text.get(), str(failure))

    def test_busy_status_skips_one_curve_preview_frame_only(self):
        from dolly import curve_preview
        from dolly.native_bridge import NativeStatusBusy
        reads, published = [], []

        def status():
            reads.append(True)
            if len(reads) == 1:
                raise NativeStatusBusy("Native editor status is being updated")
            return {"enabled": True, "ready": True, "paused": True, "flight_active": True,
                    "focused": True, "input_mode": "panel"}

        bridge = SimpleNamespace(editor_status=status,
                                 publish_visualization_preview=lambda data, **identity: published.append(identity))
        app = SimpleNamespace(project=Project(keyframes=[_key(0.0), _key(1.0, x=10.0)]),
                              shot_history=SimpleNamespace(session_id=5, revision=3),
                              camera_tree=object(), _selection_index=lambda _: 0)
        event = {"action": "preview_camera_curve_value", "value": 0, "pose": (3, 0, 4.0, 0.0, 5, 0, 9)}
        self.assertFalse(curve_preview.offer_native(app, event, bridge))
        self.assertFalse(app._curve_preview_state.native_terminal)
        self.assertTrue(curve_preview.offer_native(app, event, bridge))
        self.assertEqual(published[-1]["token"], 9)

    def test_busy_status_does_not_retire_a_paused_curve_preview(self):
        from dolly import curve_preview, visualization_preview_wire as wire
        from dolly.native_bridge import NativeStatusBusy

        def busy():
            raise NativeStatusBusy("Native editor status is being updated")

        state = curve_preview._State()
        state.native_session, state.native_token = 5, 9
        state.last_identity = dict(source=wire.NATIVE, token=9, revision=3, session_id=5,
                                   selected_camera=0, channel=0, key_time=0.0)
        bridge = SimpleNamespace(editor_status=busy, publish_visualization_preview=lambda *a, **k: None)
        state.bridge = bridge
        app = SimpleNamespace(_curve_preview_state=state)
        curve_preview.configure(app, bridge, active=True, selected=0)
        self.assertIsNotNone(state.last_identity)
        self.assertFalse(state.native_terminal)

    def test_closing_the_editor_retires_its_curve_preview(self):
        from dolly import curve_preview, editor_session, visualization_preview_wire as wire
        cleared, configured = [], []
        bridge = SimpleNamespace(publish_visualization_preview=lambda packet, **identity: cleared.append(
                                     (packet, identity)),
                                 configure_editor=lambda **kwargs: configured.append(kwargs))
        state = curve_preview._State()
        state.bridge, state.native_session, state.native_token = bridge, 5, 9
        state.last_identity = dict(source=wire.NATIVE, token=9, revision=3, session_id=5,
                                   selected_camera=0, channel=0, key_time=0.0)
        app = SimpleNamespace(_curve_preview_state=state,
                              controller=SimpleNamespace(status=lambda: {}, _native_bridge=lambda: bridge))
        editor_session.close(app)
        self.assertEqual([(packet, identity["token"]) for packet, identity in cleared], [(None, 9)])
        self.assertIsNone(state.last_identity)
        self.assertTrue(state.native_terminal)
        self.assertEqual(configured, [{"enabled": False, "owner": "disabled"}])


if __name__ == "__main__":
    unittest.main()


class InGameTextTests(unittest.TestCase):
    def test_ellipsis_reaches_the_game_font_as_periods(self):
        # The overlay fonts hold Latin-1 only; U+2026 drew as "?" in game.
        self.assertEqual(editor_wire._text("Preparing replay for the shot…", 128),
                         b"Preparing replay for the shot...")
