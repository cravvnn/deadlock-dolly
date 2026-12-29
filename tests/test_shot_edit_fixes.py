"""Shot edits keep their effect: bank with a roll curve, parked framing, rebase, retime."""
import itertools
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from dolly import editor_dispatch, editor_wire, gui
from dolly.path import AttachKey, Keyframe, Project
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
        return enabled, sensor, focus

    def test_out_of_range_effect_values_still_publish(self):
        keys = [_key(0.0), _key(5.0, 10)]
        far = Project(keyframes=keys, setup_values={
            "r_citadel_depthoffield_focus_distance": 20000.0,
            "r_citadel_depthoffield_sensor_size": 0.1})
        self.assertEqual(self._published(far, 0.0)[1:], (0.5, 10000.0))

    def test_in_range_effect_values_publish_unchanged(self):
        from dolly import editor_dof
        project = Project(keyframes=[_key(0.0), _key(5.0, 10)], setup_values={
            "r_depth_of_field": 1.0, "r_citadel_depthoffield_focus_distance": 350.0})
        self.assertEqual(editor_dof.published_citadel_values_at(project, 1.0),
                         editor_dof.citadel_values_at(project, 1.0))

    def test_legacy_r_dof_override_stripped_on_load(self):
        raw = Project(keyframes=[_key(0.0), _key(5.0, 10)], setup_values={
            "r_depth_of_field": 1.0,
            "r_citadel_depthoffield_enable": 1.0,
            "r_citadel_depthoffield_focus_distance": 350.0,
        }).to_dict()
        raw["setup_values"]["r_dof_override"] = 1.0
        raw["setup_values"]["r_dof_override_near_blurry"] = -40.0
        raw["tracks"].append({
            "name": "r_dof_override_ranges",
            "interpolation": "smooth",
            "keys": [{"time": 0.0, "value": [-100.0, 0.0, 180.0, 2000.0]}],
            "restore_value": None,
        })
        loaded = Project.from_dict(raw)
        self.assertNotIn("r_dof_override", loaded.setup_values)
        self.assertNotIn("r_dof_override_near_blurry", loaded.setup_values)
        self.assertFalse(any(t.name.startswith("r_dof_override") for t in loaded.tracks))
        self.assertEqual(loaded.setup_values["r_citadel_depthoffield_focus_distance"], 350.0)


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


class UnifiedCurvesTests(unittest.TestCase):
    """The desktop Curves card: Camera | Move | Face, one graph, gold ease handles."""

    def setUp(self):
        import tkinter as tk
        from dolly import anim_timeline
        self.anim = anim_timeline
        self.root = tk.Tk()
        self.root.withdraw()
        self.addCleanup(self.root.destroy)
        self.obj = SimpleNamespace(uid=7, name="Crate", is_character=False, position=(0, 0, 0),
                                   angles=(0, 0, 0), scale=1.0)
        timeline = {}
        for time, x in ((0.0, 0.0), (1.0, 100.0), (2.0, 50.0)):
            self.obj.position = (x, 0, 0)
            timeline, _index = anim_timeline.capture_move(timeline, 7, time, self.obj)
        self.timeline, self.calls, self.camera_calls = timeline, [], []

    def apply(self, name, index, pose):
        """What editor_dispatch's keyframe action does with each op."""
        self.calls.append((name, index, pose))
        op = int(pose[0])
        if op == 4:
            updated = self.anim.set_key_value(self.timeline, name, index, int(pose[1]), pose[2])
            if pose[3]:
                updated = self.anim.retime_key(updated, name, index, pose[4])
        elif op == 5:
            updated = self.anim.set_key_bezier(self.timeline, name, index, pose[1:5])
        else:
            updated = self.anim.set_key_easing(self.timeline, name, index,
                                               self.anim.EASINGS[int(pose[1])])
        self.timeline = updated
        return True

    def apply_ease(self, index, ease, bezier):
        """What the desktop's camera ease commit does: one edit, then a refresh."""
        self.camera_calls.append(("ease", index, ease, bezier))
        import copy
        candidate = copy.deepcopy(self.workspace_ref.state.project)
        candidate.set_camera_ease(index, ease, bezier)
        self.workspace_ref.set_project(candidate, self.workspace_ref.state.selected)
        return True

    def workspace(self, objects=None):
        from dolly.curve_workspace import CameraCurveWorkspace
        workspace = CameraCurveWorkspace(
            self.root, on_change=lambda *edit: self.camera_calls.append(("value", *edit)),
            on_select=lambda _index: None, on_reset=lambda _channel: None, context=lambda: ("shot", 1),
            on_tangent_change=lambda *edit: self.camera_calls.append(("tangent", *edit)),
            anim_context=lambda: (self.timeline, objects or [self.obj], 0), on_anim_edit=self.apply,
            on_ease_change=self.apply_ease)
        workspace.pack()
        workspace.winfo_ismapped = lambda: True
        for lane in (*workspace.lanes, workspace.anim_lane):
            lane.canvas.winfo_width = lambda: 900
            lane.canvas.winfo_height = lambda: 300
        workspace.set_project(Project(keyframes=[_key(0.0), _key(1.0, 80), _key(2.0, 20)]), 1)
        self.workspace_ref = workspace
        return workspace

    @staticmethod
    def event(x, y):
        return SimpleNamespace(x=x, y=y, state=0, keysym="", delta=0)

    def test_layout_is_one_graph_without_stack_or_original(self):
        workspace = self.workspace()
        for gone in ("stack_var", "original_var", "stack_check", "original_check", "graphs_button",
                     "update_original"):
            self.assertFalse(hasattr(workspace, gone), gone)
        self.assertEqual(tuple(workspace.source_buttons), ("Camera", "Move", "Face"))
        self.assertEqual(workspace.visible_groups(), (0,))
        lane = workspace.lanes[0]
        self.assertEqual(lane._context_text, "Cam A | Key 2 of 3 | 1.00 s")
        self.assertEqual([str(button.cget("text")) for button in lane.ease_buttons],
                         ["Linear", "Easy Ease", "Step"])
        # A segment without an authored ease lights no preset; Easy Ease once set.
        self.assertEqual({str(button.cget("style")) for button in lane.ease_buttons}, {"Kit.Tab.TButton"})
        workspace.set_project(Project(keyframes=[_key(0.0), _key(1.0, 80, ease="smooth"), _key(2.0, 20)]), 1)
        self.assertEqual(str(lane.ease_buttons[1].cget("style")), "Kit.Tab.Selected.TButton")
        workspace.select_source("Move")
        self.assertIs(workspace.visible_lane(), workspace.anim_lane)
        self.assertEqual([str(button.cget("text")) for button in workspace.anim_tab_buttons],
                         ["Position", "Rotation", "Scale", "Light"])
        workspace.select_anim_group(1)
        self.assertEqual(workspace.anim_channel["Move"], 3)
        self.assertEqual(str(workspace.anim_lane.pill_buttons[0].cget("text")), "Pitch")

    def test_camera_handles_are_gold_and_ease_bar_sets_segment_eases(self):
        from dolly.curve_workspace import EASE_GOLD
        workspace = self.workspace()
        lane = workspace.lanes[0]
        workspace.redraw()
        # The selected key's left and right handles (its incoming and outgoing segments).
        self.assertEqual(set(lane._handle_points), {("out", 1), ("in", 0)})
        handle = lane.canvas.find_withtag("ease-out")[0]
        self.assertEqual(lane.canvas.itemcget(handle, "fill"), EASE_GOLD)
        low_high = workspace.state.scales["x"]
        # The Ease bar works on every group, Step included.
        for group in (0, 1, 2):
            enabled, _current = workspace.lanes[group].ease_state()
            self.assertTrue(enabled, group)
            self.assertEqual({str(button.cget("state")) for button in workspace.lanes[group].ease_buttons},
                             {"normal"})
        lane.set_ease(0)
        self.assertEqual(self.camera_calls[-1], ("ease", 1, "linear", None))
        workspace.lanes[1].set_ease(2)
        self.assertEqual(self.camera_calls[-1], ("ease", 1, "step", None))
        self.assertEqual(workspace.state.project.keyframes[1].ease, "step")
        workspace.redraw()
        self.assertEqual(set(lane._handle_points), {("in", 0)})  # a Step segment has no handles
        lane.set_ease(1)
        self.assertEqual(self.camera_calls[-1], ("ease", 1, "smooth", None))
        calls = len(self.camera_calls)
        # Dragging the right handle bends the segment live, sends one edit on release.
        workspace.redraw()
        hx, hy = lane._handle_points[("out", 1)]
        before = list(lane.canvas.coords(lane.canvas.find_withtag("current")[0]))
        lane._press(self.event(hx, hy))
        lane._motion(self.event(hx+30, hy-35))
        self.assertIsNotNone(lane._preview)
        self.assertEqual(len(self.camera_calls), calls)
        self.assertNotEqual(list(lane.canvas.coords(lane.canvas.find_withtag("current")[0])), before)
        lane._release()
        kind, index, ease, bezier = self.camera_calls[-1]
        self.assertEqual((kind, index, ease), ("ease", 1, None))
        self.assertEqual(len(bezier), 4)
        self.assertIsNone(lane._preview)
        # Auto button / clear_ease() clears custom Bezier or Easy Ease back to shot curve.
        lane.clear_ease()
        self.assertEqual(self.camera_calls[-1], ("ease", 1, None, None))
        self.assertIsNone(workspace.state.project.keyframes[1].ease)
        self.assertIsNone(workspace.state.project.keyframes[1].ease_bezier)
        before_calls = len(self.camera_calls)
        lane.clear_ease()
        self.assertEqual(len(self.camera_calls), before_calls)
        # The left handle shapes the previous key's segment (x2, y2 of key 0).
        workspace.redraw()
        hx, hy = lane._handle_points[("in", 0)]
        lane._press(self.event(hx, hy))
        lane._motion(self.event(hx-20, hy+25))
        lane._release()
        kind, index, ease, bezier = self.camera_calls[-1]
        self.assertEqual((kind, index, ease), ("ease", 0, None))
        # Escape mid-drag and an untouched press send nothing.
        calls = len(self.camera_calls)
        workspace.redraw()
        hx, hy = lane._handle_points[("in", 0)]
        lane._press(self.event(hx, hy))
        lane._motion(self.event(hx+10, hy+10))
        lane._cancel()
        lane._press(self.event(hx, hy))
        lane._release()
        self.assertEqual(len(self.camera_calls), calls)
        # Escape mid-drag sends nothing; a released value drag sends one edit and
        # keeps the value range.
        workspace.set_project(Project(keyframes=[_key(0.0), _key(1.0, 80), _key(2.0, 20)]), 1)
        workspace.redraw()
        calls = len(self.camera_calls)
        x, y = lane._points[1]
        lane._press(self.event(x, y))
        lane._motion(self.event(x, y-40))
        lane._cancel()
        self.assertEqual(len(self.camera_calls), calls)
        lane._press(self.event(x, y))
        lane._motion(self.event(x, y-40))
        lane._release()
        self.assertEqual(self.camera_calls[-1][:3], ("value", 1, "x"))
        workspace.set_project(Project(keyframes=[_key(0.0), _key(1.0, 400), _key(2.0, 20)]), 1)
        self.assertEqual(workspace.state.scales["x"], low_high)
        workspace.frame_all()
        self.assertNotEqual(workspace.state.scales["x"], low_high)

    def test_move_key_drag_is_one_edit_and_keeps_view_and_selection(self):
        workspace = self.workspace()
        workspace.select_source("Move")
        lane = workspace.anim_lane
        self.assertEqual(lane._context_text, "Crate | 3 keys")
        view = lane._range
        x, y = lane._points[1]
        lane._press(self.event(x, y))
        self.assertEqual(workspace.anim_selected["Move"], 1)
        self.assertEqual(lane._context_text, "Crate | Key 2 of 3 | 1.00 s")
        lane._motion(self.event(x, y-30))
        lane._motion(self.event(x+30, y-30))
        self.assertEqual(self.calls, [])
        lane._release()
        self.assertEqual(len(self.calls), 1)
        name, index, pose = self.calls[0]
        self.assertEqual((name, index, pose[0], pose[1], pose[3]), ("moves", 1, 4.0, 0.0, 1.0))
        self.assertGreater(pose[2], 100.0)
        self.assertGreater(pose[4], 1.0)
        self.assertEqual(self.timeline["moves"][1]["time_s"], pose[4])
        self.assertEqual(lane._range, view)
        self.assertEqual(workspace.anim_selected["Move"], 1)
        # Escape and a right-click drop a drag without an edit.
        x, y = lane._points[1]
        for cancel in (lane.cancel, lambda: lane._pan_press(self.event(x, y))):
            lane._press(self.event(x, y))
            lane._motion(self.event(x, y+20))
            cancel()
            lane._release()
        self.assertEqual(len(self.calls), 1)

    def test_move_handles_ease_both_sides_and_snap(self):
        workspace = self.workspace()
        workspace.select_source("Move")
        lane = workspace.anim_lane
        x, y = lane._points[1]
        lane._press(self.event(x, y))
        lane._release()
        self.assertEqual(set(lane._handle_points), {"in", "out"})
        # The right handle shapes the selected key's segment (x1, y1).
        hx, hy = lane._handle_points["out"]
        lane._press(self.event(hx, hy))
        lane._motion(self.event(hx+20, hy+40))
        lane._release()
        name, index, pose = self.calls[-1]
        self.assertEqual((name, index, pose[0]), ("moves", 1, 5.0))
        self.assertIn("bezier", self.timeline["moves"][1])
        # The left handle shapes the previous key's segment (x2, y2); x1, y1 stay
        # at the default linear move easing.
        self.assertEqual(self.timeline["moves"][0]["easing"], "linear")
        hx, hy = lane._handle_points["in"]
        lane._press(self.event(hx, hy))
        lane._motion(self.event(hx-15, hy+25))
        lane._release()
        name, index, pose = self.calls[-1]
        self.assertEqual((name, index, pose[0]), ("moves", 0, 5.0))
        linear = self.anim.quantize_bezier(self.anim.BEZIER_PRESETS["linear"])
        self.assertEqual(pose[1:3], linear[:2])
        # Back near Linear: the handle snaps and the key drops its custom shape.
        hx, hy = lane._handle_points["in"]
        bounds, rows = lane._bounds, lane._rows
        tx, ty = bounds.point(rows[0][1]+linear[2]*(rows[1][1]-rows[0][1]),
                              rows[0][2]+linear[3]*(rows[1][2]-rows[0][2]))
        lane._press(self.event(hx, hy))
        lane._motion(self.event(tx+3, ty-2))
        lane._release()
        self.assertEqual(self.calls[-1][2][:2], [2.0, 0.0])
        self.assertNotIn("bezier", self.timeline["moves"][0])
        # The Ease bar and F9.
        lane.set_ease(2)
        self.assertEqual(self.timeline["moves"][1]["easing"], "step")
        lane.canvas.event_generate("<KeyPress-F9>")
        lane.set_ease(1)
        self.assertEqual(self.timeline["moves"][1]["easing"], "smooth")
        self.assertNotIn("bezier", self.timeline["moves"][1])

    def test_face_curves_need_a_character_and_read_face_details(self):
        from dolly import rig_pose
        from dolly.curve_workspace import anim_key_value, anim_wire_channel
        workspace = self.workspace()
        workspace.select_source("Face")
        self.assertEqual(workspace.anim_lane.resolve()[2], "Face curves belong to a character")
        self.assertEqual(anim_wire_channel("Face", 2), rig_pose.DETAIL_IDS.index("smile"))
        self.assertEqual(anim_wire_channel("Move", 4), 4)
        group = next(name for name, details in rig_pose.GROUP_DETAILS.items() if "smile" in details)
        values = [0] * len(rig_pose.GROUP_DETAILS[group])
        values[rig_pose.GROUP_DETAILS[group].index("smile")] = 40
        key = {"pose": rig_pose.with_details({}, group, values)}
        self.assertEqual(anim_key_value(key, "Face", 2), 40.0)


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


class SpeedCurveLaneTests(unittest.TestCase):
    """B-10: the desktop Curves workspace's Speed group (one Undo step per gesture)."""

    def setUp(self):
        import tkinter as tk
        self.root = tk.Tk()
        self.root.withdraw()
        self.addCleanup(self.root.destroy)
        self.edits = []

    def workspace(self, project, on_speed_edit=None):
        from dolly.curve_workspace import CameraCurveWorkspace
        workspace = CameraCurveWorkspace(
            self.root, on_change=lambda *edit: None, on_select=lambda _index: None,
            on_reset=lambda _channel: None, context=lambda: ("shot", 1),
            on_speed_edit=on_speed_edit or self.apply)
        workspace.pack()
        workspace.winfo_ismapped = lambda: True
        workspace.speed_lane.canvas.winfo_width = lambda: 900
        workspace.speed_lane.canvas.winfo_height = lambda: 300
        workspace.set_project(project, None)
        self.workspace_ref = workspace
        return workspace

    def apply(self, op, index, time_s, speed, ease):
        """What the app's commit does: one speed_curve edit, then a refresh."""
        from dolly import speed_curve
        self.edits.append((op, index, time_s, speed, ease))
        project, added = self.workspace_ref.state.project, None
        if op == 0:
            project, added = speed_curve.add_key(project, time_s, speed, ease)
        elif op == 1:
            project = speed_curve.edit_key(project, index, time_s, speed)
        elif op == 2:
            project = speed_curve.set_ease(project, index, ease)
        elif op == 3:
            project = speed_curve.delete_key(project, index)
        else:
            project = speed_curve.reset(project)
        self.workspace_ref.set_project(project, None)
        return added if added is not None else True

    @staticmethod
    def event(x, y):
        return SimpleNamespace(x=x, y=y, state=0, keysym="", delta=0)

    def test_speed_tab_is_group_three_and_disables_normalize_and_fit(self):
        from dolly.curve_workspace import GROUPS, CHANNELS
        self.assertEqual(GROUPS, ("Position", "Rotation", "Framing", "Speed"))
        self.assertEqual(CHANNELS[3], ("speed",))
        workspace = self.workspace(Project(keyframes=[_key(0.0), _key(10.0, 100)]))
        self.assertEqual([str(button.cget("text")) for button in workspace.tab_buttons], list(GROUPS))
        self.assertEqual(len(workspace.lanes), 3)
        workspace.select_group(3)
        self.assertEqual(workspace.group, 3)
        self.assertIs(workspace.visible_lane(), workspace.speed_lane)
        self.assertEqual(str(workspace.tab_buttons[3].cget("style")), "Kit.Tab.Selected.TButton")
        self.assertEqual(str(workspace.normalize_check.cget("state")), "disabled")
        self.assertEqual(str(workspace.frame_all_button.cget("state")), "disabled")
        self.assertEqual(workspace.speed_lane.winfo_manager(), "grid")
        self.assertEqual(workspace.lanes[0].winfo_manager(), "")
        self.assertEqual([str(button.cget("text")) for button in workspace.speed_lane.ease_buttons],
                         ["Linear", "Smooth", "Step"])
        workspace.select_group(0)
        self.assertEqual(str(workspace.normalize_check.cget("state")), "normal")
        self.assertEqual(str(workspace.frame_all_button.cget("state")), "normal")
        workspace.select_group(4)  # out of range: ignored
        self.assertEqual(workspace.group, 0)

    def test_lane_draws_a_flat_line_and_hint_without_keys(self):
        from dolly.curve_workspace import SPEED_EMPTY_HINT
        workspace = self.workspace(Project(keyframes=[_key(0.0), _key(10.0, 100)]))
        workspace.select_group(3)
        lane = workspace.speed_lane
        lane._redraw()
        canvas = lane.canvas
        self.assertEqual(lane._context_text, "No speed keys")
        self.assertEqual(str(lane.hint.cget("text")), SPEED_EMPTY_HINT)
        self.assertFalse(canvas.find_withtag("keys"))
        curves = canvas.find_withtag("curve")
        self.assertEqual(len(curves), 1)
        ys = canvas.coords(curves[0])[1::2]
        self.assertEqual(len(set(round(y, 3) for y in ys)), 1)  # a flat 1.0x line
        unity = canvas.find_withtag("unity")[0]
        self.assertAlmostEqual(canvas.coords(unity)[1], ys[0])
        self.assertEqual(canvas.itemcget(unity, "dash").split(), ["6", "4"])
        labels = {canvas.itemcget(item, "text") for item in canvas.find_withtag("value-label")}
        self.assertEqual(labels, {"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"})
        self.assertEqual(str(lane.output_label.cget("text")), "Output: 10.0 s (shot 10.0 s)")
        self.assertEqual(str(lane.playhead_label.cget("text")), "1.00x at playhead")
        for button in (lane.delete_button, lane.reset_button):
            self.assertEqual(str(button.cget("state")), "disabled")

    def test_lane_draws_keys_and_readouts(self):
        from dolly.path import SpeedKey
        from dolly import speed_curve
        project = Project(keyframes=[_key(0.0), _key(10.0, 100)],
                          speed_keys=[SpeedKey(2.0, 0.5, "linear"), SpeedKey(6.0, 2.0, "step")])
        workspace = self.workspace(project)
        workspace.select_group(3)
        lane = workspace.speed_lane
        workspace.state.current_time = 4.0
        lane._redraw()
        self.assertEqual(len(lane.canvas.find_withtag("keys")), 2)
        self.assertEqual(lane._context_text, "2 speed keys")
        out = speed_curve.compile_map(project.speed_keys, 10.0).out_duration
        self.assertEqual(str(lane.output_label.cget("text")),
                         f"Output: {speed_curve.format_seconds(out)} (shot 10.0 s)")
        self.assertEqual(str(lane.playhead_label.cget("text")), "1.25x at playhead")
        self.assertEqual(str(lane.hint.cget("text")), "")
        # A log2 axis: 1x sits halfway between 0.25x and 4x.
        bounds = lane._bounds
        y = {speed: lane.point(0.0, speed)[1] for speed in (0.25, 1.0, 4.0)}
        self.assertAlmostEqual(y[1.0] - y[4.0], (y[0.25] - y[4.0]) / 2)
        self.assertAlmostEqual(y[4.0], bounds.top)
        # Selecting a key lights its ease and fills the value.
        x, ky = lane._points[1]
        lane._press(self.event(x, ky))
        lane._release()
        self.assertEqual(lane.selected, 1)
        self.assertEqual(lane._context_text, "Key 2 of 2 | 6.00 s")
        self.assertEqual(lane.value_text.get(), "2.00")
        self.assertEqual(str(lane.ease_buttons[2].cget("style")), "Kit.Tab.Selected.TButton")
        self.assertEqual(self.edits, [])  # a click without a drag commits nothing

    def test_drag_drafts_locally_and_commits_once_on_release(self):
        from dolly.path import SpeedKey
        project = Project(keyframes=[_key(0.0), _key(10.0, 100)],
                          speed_keys=[SpeedKey(2.0, 0.5, "linear"), SpeedKey(6.0, 2.0, "smooth")])
        workspace = self.workspace(project)
        workspace.select_group(3)
        lane = workspace.speed_lane
        lane._redraw()
        x, y = lane._points[0]
        lane._press(self.event(x, y))
        # Past the next key in time and above 4x: clamped to the gap and the range.
        far = lane.point(9.0, 4.0)
        lane._motion(self.event(far[0], far[1] - 50))
        lane._motion(self.event(*lane.point(3.0, 1.02)))
        self.assertEqual(self.edits, [])
        self.assertEqual(lane._draft[0].time_s, 3.0)
        self.assertEqual(lane._draft[0].speed, 1.0)  # snaps to 1.00x within 0.03
        self.assertIs(workspace.state.project, project)  # nothing committed mid-drag
        lane._release()
        self.assertEqual(self.edits, [(1, 0, 3.0, 1.0, "linear")])
        self.assertEqual(workspace.state.project.speed_keys[0], SpeedKey(3.0, 1.0, "linear"))
        # A drag into the next key stops one gap short of it.
        x, y = lane._points[0]
        lane._press(self.event(x, y))
        lane._motion(self.event(*lane.point(9.0, 0.5)))
        self.assertAlmostEqual(lane._draft[0].time_s, 5.99)
        lane.cancel()
        self.assertEqual(len(self.edits), 1)

    def test_double_click_adds_and_delete_and_reset(self):
        workspace = self.workspace(Project(keyframes=[_key(0.0), _key(10.0, 100)]))
        workspace.select_group(3)
        lane = workspace.speed_lane
        lane._redraw()
        lane._double_press(self.event(*lane.point(5.0, 2.0)))
        self.assertEqual(len(self.edits), 1)
        op, index, time_s, speed, ease = self.edits[0]
        self.assertEqual((op, index, speed, ease), (0, None, None, "smooth"))
        self.assertAlmostEqual(time_s, 5.0, delta=0.05)
        self.assertEqual(lane.selected, 0)
        self.assertEqual(workspace.state.project.speed_keys[0].speed, 1.0)  # the curve's value there
        lane.set_ease(0)
        self.assertEqual(self.edits[-1], (2, 0, None, None, "linear"))
        lane.value_entry.focus_force()
        lane._begin_value()
        lane.value_text.set("9")
        lane._apply_value()
        self.assertTrue(lane._value_error)
        self.assertEqual(len(self.edits), 2)
        lane.value_text.set("0.35")
        lane._apply_value()
        self.assertEqual(self.edits[-1][:2], (1, 0))
        self.assertEqual(workspace.state.project.speed_keys[0].speed, 0.35)
        lane._delete_key_event()
        self.assertEqual(self.edits[-1][:2], (3, 0))
        self.assertEqual(workspace.state.project.speed_keys, [])
        self.assertIsNone(lane.selected)
        lane.add_key()
        self.assertEqual(self.edits[-1][0], 0)
        lane.reset()
        self.assertEqual(self.edits[-1][0], 4)
        self.assertEqual(workspace.state.project.speed_keys, [])


class ChangeSpeedCurveTests(unittest.TestCase):
    """gui._change_speed_curve: one validated commit (one Undo step) per edit."""

    def _app(self, project, read_only=False):
        app = SimpleNamespace(project=project, status_text=_Var(), busy=False, playing=False,
                              camera_tree=SimpleNamespace(selection=lambda: ("1",)),
                              collab_session=SimpleNamespace(is_read_only_viewer=lambda: read_only),
                              refreshes=0, commits=[])
        app._shot_edit_ready = lambda: True
        app._selection_index = lambda tree: gui.DollyApp._selection_index(app, tree)
        app._guard = lambda title, function: gui.DollyApp._guard(app, title, function)
        app._error = lambda title, exc: app.status_text.set(f"{title}: {exc}")

        def refresh():
            app.refreshes += 1
        app._refresh_curve = refresh

        def commit(candidate, time=None):
            app.commits.append((candidate, time, getattr(app, "_history_edit_group", "unset")))
            app.project = candidate
        app._commit_project = commit
        return app

    def test_each_op_is_one_commit_keeping_the_camera_selection(self):
        from dolly.path import SpeedKey
        app = self._app(Project(keyframes=[_key(0.0), _key(4.0, 100)]))
        change = lambda *args: gui.DollyApp._change_speed_curve(app, *args)  # noqa: E731
        self.assertEqual(change(0, None, 2.0, 0.5, "smooth"), 0)
        self.assertEqual(len(app.commits), 1)
        candidate, select_time, group = app.commits[0]
        self.assertEqual(candidate.speed_keys, [SpeedKey(2.0, 0.5, "smooth")])
        self.assertEqual(select_time, 4.0)
        self.assertIsNone(group)  # committed inside _history_group: its own Undo step
        self.assertIn("Speed curve: 1 key", app.status_text.get())
        self.assertIs(change(1, 0, 3.0, 2.0, None), True)
        self.assertEqual(app.project.speed_keys, [SpeedKey(3.0, 2.0, "smooth")])
        self.assertIs(change(2, 0, None, None, "step"), True)
        self.assertEqual(app.project.speed_keys[0].ease, "step")
        # The same ease again is not another Undo step.
        self.assertIs(change(2, 0, None, None, "step"), False)
        self.assertEqual(len(app.commits), 3)
        self.assertIs(change(3, 0, None, None, None), True)
        self.assertEqual(app.project.speed_keys, [])
        self.assertIs(change(4, None, None, None, None), False)  # nothing to reset
        self.assertEqual(len(app.commits), 4)
        self.assertGreaterEqual(app.refreshes, 6)

    def test_bad_edits_and_read_only_viewers_commit_nothing(self):
        app = self._app(Project(keyframes=[_key(0.0), _key(4.0, 100)]))
        self.assertIsNone(gui.DollyApp._change_speed_curve(app, 3, 0, None, None, None))
        self.assertIn("Choose a speed key", app.status_text.get())
        viewer = self._app(Project(keyframes=[_key(0.0), _key(4.0, 100)]), read_only=True)
        self.assertIs(gui.DollyApp._change_speed_curve(viewer, 0, None, 1.0, None, "smooth"), False)
        self.assertIn("Read-only", viewer.status_text.get())
        self.assertEqual(app.commits + viewer.commits, [])


class ExportSpeedHintTests(unittest.TestCase):
    def test_hint_reads_the_output_at_the_export_speed(self):
        from dolly.path import SpeedKey
        from dolly.ui.export_page import speed_curve_hint
        plain = Project(keyframes=[_key(0.0), _key(10.0, 100)])
        self.assertEqual(speed_curve_hint(plain, "1"), "")
        self.assertEqual(speed_curve_hint(None, "1"), "")
        timed = Project(keyframes=[_key(0.0), _key(10.0, 100)], speed_keys=[SpeedKey(0.0, 0.5, "linear")])
        self.assertEqual(speed_curve_hint(timed, "1"), "Speed curve active: output 20.0 s at 1x.")
        self.assertEqual(speed_curve_hint(timed, "2"), "Speed curve active: output 10.0 s at 2x.")
        self.assertEqual(speed_curve_hint(timed, "bad"), "")


if __name__ == "__main__":
    unittest.main()


class InGameTextTests(unittest.TestCase):
    def test_ellipsis_reaches_the_game_font_as_periods(self):
        # The overlay fonts hold Latin-1 only; U+2026 drew as "?" in game.
        self.assertEqual(editor_wire._text("Preparing replay for the shot…", 128),
                         b"Preparing replay for the shot...")


class ReplaceTimeTests(unittest.TestCase):
    def _capture_app(self, project, *, selected=0, stage_map=False, capture_mode="Replay timing",
                     replay_tick=1000, anim_playhead=0.0):
        errors = []
        captured_pose = _key(0.0, x=555.0, pitch=12.0, yaw=45.0, roll=3.0)

        class _Controller:
            standard_aspect = project.standard_aspect

            def status(self):
                return {"stage_map": stage_map, "tick": replay_tick, "playing": False}

            def replay_tick_rate(self):
                return project.tick_rate

            def capture_native_snapshot(self, snap, time=0.0, *, pause=False):
                k = Keyframe(time=time, x=snap["pose"][0], y=snap["pose"][1], z=snap["pose"][2],
                             pitch=snap["pose"][3], yaw=snap["pose"][4], roll=snap["pose"][5])
                return k, int(snap.get("tick", replay_tick))

            def capture_at_replay(self, start_tick, rate):
                t = 0.0 if start_tick is None else (replay_tick - start_tick) / rate
                return Keyframe(time=t, x=captured_pose.x, y=captured_pose.y, z=captured_pose.z,
                                pitch=captured_pose.pitch, yaw=captured_pose.yaw, roll=captured_pose.roll)

            def capture(self, t):
                return Keyframe(time=t, x=captured_pose.x, y=captured_pose.y, z=captured_pose.z,
                                pitch=captured_pose.pitch, yaw=captured_pose.yaw, roll=captured_pose.roll)

        app = SimpleNamespace(
            project=project,
            controller=_Controller(),
            capture_mode=_Var(capture_mode),
            segment_seconds=_Var("2"),
            start_tick=_Var(str(project.start_tick)),
            tick_rate=_Var(str(project.tick_rate)),
            interpolation=_Var(project.interpolation),
            status_text=_Var(),
            camera_tree=SimpleNamespace(selection=lambda: (str(selected),) if selected is not None else ()),
            app_settings=SimpleNamespace(pause_after_capture=False),
            full_editor=_Var(False),
            camera_tab="camera",
            _anim_playhead=anim_playhead,
            _tick_rate_prompted=set(),
            _sync_options=lambda: None,
            _mark_dirty=lambda: None,
            _refresh_keys=lambda _t=None: None,
            _set_time=lambda _t=None: None,
            _select_page=lambda _p=None: None,
            _selection_index=lambda tree: shot_commands.selection_index(tree.selection()),
            _valid_tick_rate=gui.DollyApp._valid_tick_rate,
            _resolve_replay_tick_rate=lambda cand, adopt=False: float(cand.tick_rate),
            _submit=lambda _label, fn, done=None: done(fn()) if done else fn(),
            _guard=lambda _title, fn: fn(),
            _errors=errors,
        )
        return app

    def test_replace_stays_pose_only_while_parked_at_another_tick(self):
        proj = Project(
            start_tick=1000, tick_rate=64.0,
            keyframes=[_key(0.0, x=10.0, ease="smooth"), _key(2.0, x=200.0, ease="linear")],
        )
        app = self._capture_app(proj, selected=1, replay_tick=1064)
        gui.DollyApp._capture_view(app, "replace")
        self.assertEqual(app.project.start_tick, 1000)
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.0])
        self.assertEqual(app.project.keyframes[1].x, 555.0)
        self.assertEqual(app.project.keyframes[1].ease, "linear")

    def test_replace_time_replay_moves_earlier_than_start_tick_and_rebases_without_drift(self):
        from dolly.path import CvarTrack, SpeedKey, TrackKey
        proj = Project(
            start_tick=1000, tick_rate=64.0,
            keyframes=[
                _key(0.0, x=10.0, ease="smooth", source_blend=0.5),
                _key(2.0, x=200.0, ease="linear"),
            ],
            tracks=[CvarTrack(name="fov", keys=[TrackKey(0.5, 90.0), TrackKey(1.5, 60.0)])],
            speed_keys=[SpeedKey(1.0, 0.5, "smooth")],
        )
        # Camera 02 sits at tick 1000 + 128 = 1128; track keys at 1032 & 1096; speed key at 1064.
        # Move Camera 01 earlier to tick 936 (-64 ticks = -1.0 s).
        app = self._capture_app(proj, selected=0, replay_tick=936)
        gui.DollyApp._capture_view(app, "replace_time")
        self.assertEqual(app.project.start_tick, 936)
        self.assertAlmostEqual(app.project.keyframes[0].time, 0.0, places=6)
        self.assertAlmostEqual(app.project.keyframes[1].time, 3.0, places=6)
        # Camera 02 replay tick stays exactly 936 + 3.0 * 64 = 1128!
        self.assertAlmostEqual(app.project.start_tick + app.project.keyframes[1].time * 64.0, 1128.0, places=6)
        self.assertEqual(app.project.keyframes[0].x, 555.0)
        self.assertEqual(app.project.keyframes[0].ease, "smooth")
        self.assertEqual(app.project.keyframes[0].source_blend, 0.5)
        self.assertAlmostEqual(app.project.tracks[0].keys[0].time, 1.5, places=6)
        self.assertAlmostEqual(app.project.tracks[0].keys[1].time, 2.5, places=6)
        self.assertAlmostEqual(app.project.speed_keys[0].time_s, 2.0, places=6)

    def test_replace_time_replay_moves_single_camera_start_tick(self):
        proj = Project(start_tick=1000, tick_rate=64.0, keyframes=[_key(0.0, x=10.0)])
        app = self._capture_app(proj, selected=0, replay_tick=1500)
        gui.DollyApp._capture_view(app, "replace_time")
        self.assertEqual(app.project.start_tick, 1500)
        self.assertEqual(app.project.keyframes[0].time, 0.0)
        self.assertEqual(app.project.keyframes[0].x, 555.0)

    def test_replace_time_replay_moves_later_and_preserves_other_camera_ticks(self):
        proj = Project(
            start_tick=1000, tick_rate=64.0,
            keyframes=[_key(0.0, x=10.0), _key(2.0, x=200.0)],
        )
        # Move Camera 01 later to tick 1064 (t=1.0 s); Camera 02 stays at tick 1128 (t=2.0 s).
        app = self._capture_app(proj, selected=0, replay_tick=1064)
        gui.DollyApp._capture_view(app, "replace_time")
        self.assertEqual(app.project.start_tick, 1000)
        self.assertAlmostEqual(app.project.keyframes[0].time, 1.0, places=6)
        self.assertAlmostEqual(app.project.keyframes[1].time, 2.0, places=6)
        self.assertEqual(app.project.keyframes[0].x, 555.0)
        self.assertEqual(app.project.keyframes[1].x, 200.0)

    def test_replace_time_replay_refuses_duplicate_timestamp(self):
        proj = Project(
            start_tick=1000, tick_rate=64.0,
            keyframes=[_key(0.0, x=10.0), _key(2.0, x=200.0)],
        )
        # Camera 02 sits at tick 1128; moving Camera 01 to tick 1128 must fail clearly.
        app = self._capture_app(proj, selected=0, replay_tick=1128)
        with self.assertRaisesRegex(ValueError, "Another camera already sits at this moment"):
            gui.DollyApp._capture_view(app, "replace_time")
        self.assertEqual(app.project.keyframes[0].x, 10.0)

    def test_replace_time_stage_moves_to_anim_playhead_and_refuses_duplicate(self):
        proj = Project(keyframes=[_key(0.0, x=10.0), _key(3.0, x=200.0)])
        app = self._capture_app(proj, selected=0, stage_map=True, anim_playhead=1.5)
        gui.DollyApp._capture_view(app, "replace_time")
        self.assertAlmostEqual(app.project.keyframes[0].time, 1.5, places=6)
        self.assertEqual(app.project.keyframes[0].x, 555.0)
        app2 = self._capture_app(app.project, selected=0, stage_map=True, anim_playhead=3.0)
        with self.assertRaisesRegex(ValueError, "Another camera already sits at this moment"):
            gui.DollyApp._capture_view(app2, "replace_time")

    def test_replace_time_timed_shot_keeps_time_and_explains(self):
        proj = Project(keyframes=[_key(0.0, x=10.0), _key(2.5, x=200.0)])
        app = self._capture_app(proj, selected=1, stage_map=False, capture_mode="Timed shot")
        gui.DollyApp._capture_view(app, "replace_time")
        self.assertEqual(app.project.keyframes[1].time, 2.5)
        self.assertEqual(app.project.keyframes[1].x, 555.0)
        self.assertIn("Timed shot", app.status_text.get())

    def test_dispatch_skip_next_replace_guards_replace_time_across_playhead_sync(self):
        calls = []
        app = SimpleNamespace(
            busy=False,
            _skip_next_replace=True,
            _capture_view=lambda op, native_snapshot=None: calls.append(op),
            project=Project(),
            status_text=_Var(),
            _anim_playhead=0.0,
            _anim_playhead_epoch=0,
        )
        # Simulated anim_sync_playhead (op 1) arriving between failed SelectCamera and ReplaceTime
        editor_dispatch._dispatch(
            app,
            {"action": "scene_anim_timeline", "value": 0.0, "pose": [1.0, 1.25, 0, 0, 0, 0, 0]},
            SimpleNamespace(),
            publish=lambda: None,
        )
        self.assertTrue(app._skip_next_replace)
        editor_dispatch._dispatch(
            app,
            {"action": "replace_time", "value": 90.0, "pose": [0, 0, 0, 0, 0, 0, 1.0], "tick": 100, "paused": True},
            SimpleNamespace(),
            publish=lambda: None,
        )
        self.assertFalse(app._skip_next_replace)
        self.assertEqual(calls, [])
