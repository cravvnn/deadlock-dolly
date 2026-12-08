"""Tests for transactional multi-select undo batching (E-04)."""
from types import SimpleNamespace
import unittest

from unittest.mock import patch

from dolly import anim_timeline, editor_dispatch, editor_session, object_model
from dolly.path import Project
from dolly.shot_history import ShotHistory


class _DummyVar:
    def __init__(self, value=""):
        self._value = value

    def get(self):
        return self._value

    def set(self, value):
        self._value = value


class _FakeBridge:
    def __init__(self, batches):
        self._batches = list(batches)
        self.acked = []

    def editor_status(self):
        events = self._batches.pop(0) if self._batches else []
        return {"connected": True, "dropped_events": 0, "events": events}

    def acknowledge_editor_event(self, seq):
        self.acked.append(seq)


class _UndoApp:
    def __init__(self, project, bridge):
        self.project = project
        self.history = ShotHistory(project)
        self.busy = False
        self.native_editor_active = True
        self.status_text = _DummyVar("")
        self.selected_camera = None
        self.selected_object = 0
        self._editor_active_until = 0.0
        self._native_editor_dropped = (None, 0)
        self._native_editor_error = None
        self._history_edit_group = None
        self.controller = SimpleNamespace(
            native=bridge,
            _native_bridge=lambda: bridge,
            status=lambda: {"connected": True},
        )
        self.published = 0

    def _mark_dirty(self):
        self.history.record(
            self.project,
            self.selected_camera,
            merge_key=getattr(self, "_history_edit_group", None),
        )

    def _refresh_objects(self):
        pass

    def _publish_native_editor(self, force=False):
        self.published += 1

    def _error(self, title, exc):
        raise AssertionError(f"Unexpected editor error ({title}): {exc}")

    def undo(self):
        state = self.history.move(redo=False)
        if state is not None:
            self.project = state.project
        return state is not None


class MultiSelectUndoTests(unittest.TestCase):
    def test_multi_object_transform_batch_commits_as_one_undo_step(self):
        objs = [
            object_model.PlacedObject(uid=10, kind="prop", name="A", position=[0.0, 0.0, 100.0]),
            object_model.PlacedObject(uid=11, kind="prop", name="B", position=[10.0, 0.0, 120.0]),
            object_model.PlacedObject(uid=12, kind="prop", name="C", position=[20.0, 0.0, 140.0]),
        ]
        project = Project(objects=objs)
        batch = [
            {"sequence": 1, "action": "scene_sandbox_transform", "value": 0,
             "pose": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]},
            {"sequence": 2, "action": "scene_sandbox_transform", "value": 1,
             "pose": [10.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]},
            {"sequence": 3, "action": "scene_sandbox_transform", "value": 2,
             "pose": [20.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]},
        ]
        bridge = _FakeBridge([batch])
        app = _UndoApp(project, bridge)

        with patch.object(editor_session, "configure", lambda _app: None):
            editor_session.poll(app)

        self.assertEqual([o.position[2] for o in app.project.objects], [0.0, 0.0, 0.0])
        self.assertEqual(len(app.history._states), 2)
        self.assertTrue(app.undo())
        self.assertEqual([o.position[2] for o in app.project.objects], [100.0, 120.0, 140.0])
        self.assertFalse(app.history.can_undo)

    def test_multi_keyframe_drag_across_polls_commits_as_one_undo_step(self):
        obj = object_model.PlacedObject(uid=42, kind="prop", name="Hero", position=[0.0, 0.0, 0.0])
        tl = {
            "duration_s": 10.0,
            "loop": True,
            "moves": [
                {"uid": 42, "time_s": 1.0, "easing": "linear",
                 "position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0},
                {"uid": 42, "time_s": 2.0, "easing": "linear",
                 "position": [10.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0},
            ],
        }
        project = Project(objects=[obj], anim_timeline=tl)
        # Op 1 = retime move key; pose[1] = new time, pose[6] = 1.0 (merge drag).
        poll1 = [
            {"sequence": 10, "action": "scene_anim_move_key", "value": 0,
             "pose": [1.0, 1.25, 0.0, 0.0, 0.0, 0.0, 1.0]},
            {"sequence": 11, "action": "scene_anim_move_key", "value": 1,
             "pose": [1.0, 2.25, 0.0, 0.0, 0.0, 0.0, 1.0]},
        ]
        poll2 = [
            {"sequence": 12, "action": "scene_anim_move_key", "value": 0,
             "pose": [1.0, 1.5, 0.0, 0.0, 0.0, 0.0, 1.0]},
            {"sequence": 13, "action": "scene_anim_move_key", "value": 1,
             "pose": [1.0, 2.5, 0.0, 0.0, 0.0, 0.0, 1.0]},
        ]
        bridge = _FakeBridge([poll1, poll2])
        app = _UndoApp(project, bridge)

        with patch.object(editor_session, "configure", lambda _app: None):
            editor_session.poll(app)
        with patch.object(editor_session, "configure", lambda _app: None):
            editor_session.poll(app)

        times = [k["time_s"] for k in app.project.anim_timeline["moves"]]
        self.assertEqual(times, [1.5, 2.5])
        self.assertEqual(len(app.history._states), 2)
        self.assertTrue(app.undo())
        restored = [k["time_s"] for k in app.project.anim_timeline["moves"]]
        self.assertEqual(restored, [1.0, 2.0])
        self.assertFalse(app.history.can_undo)

    def test_two_separate_non_merge_batches_keep_two_undo_steps(self):
        obj = object_model.PlacedObject(uid=42, kind="prop", name="Hero", position=[0.0, 0.0, 0.0])
        tl = {
            "duration_s": 10.0,
            "loop": True,
            "moves": [
                {"uid": 42, "time_s": 1.0, "easing": "linear",
                 "position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0},
                {"uid": 42, "time_s": 2.0, "easing": "linear",
                 "position": [10.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0},
            ],
        }
        project = Project(objects=[obj], anim_timeline=tl)
        poll1 = [
            {"sequence": 20, "action": "scene_anim_move_key", "value": 0,
             "pose": [1.0, 1.5, 0.0, 0.0, 0.0, 0.0, 0.0]},
            {"sequence": 21, "action": "scene_anim_move_key", "value": 1,
             "pose": [1.0, 2.5, 0.0, 0.0, 0.0, 0.0, 0.0]},
        ]
        poll2 = [
            {"sequence": 22, "action": "scene_anim_move_key", "value": 0,
             "pose": [1.0, 1.8, 0.0, 0.0, 0.0, 0.0, 0.0]},
            {"sequence": 23, "action": "scene_anim_move_key", "value": 1,
             "pose": [1.0, 2.8, 0.0, 0.0, 0.0, 0.0, 0.0]},
        ]
        bridge = _FakeBridge([poll1, poll2])
        app = _UndoApp(project, bridge)

        with patch.object(editor_session, "configure", lambda _app: None):
            editor_session.poll(app)
        with patch.object(editor_session, "configure", lambda _app: None):
            editor_session.poll(app)

        self.assertEqual(len(app.history._states), 3)
        self.assertTrue(app.undo())
        self.assertEqual([k["time_s"] for k in app.project.anim_timeline["moves"]], [1.5, 2.5])
        self.assertTrue(app.undo())
        self.assertEqual([k["time_s"] for k in app.project.anim_timeline["moves"]], [1.0, 2.0])


class CameraMountConversionTests(unittest.TestCase):
    def test_world_and_camera_local_roundtrip_and_flag_toggle(self):
        from dolly import object_picker as picks
        from dolly import object_wire
        cam_pos = (100.0, 200.0, 50.0)
        cam_ang = (15.0, 90.0, -5.0)
        world_pos = (130.0, 240.0, 75.0)
        world_ang = (25.0, 120.0, 10.0)
        loc_pos, loc_ang = picks.world_to_camera_local(world_pos, world_ang, cam_pos, cam_ang)
        back_pos, back_ang = picks.camera_local_to_world(loc_pos, loc_ang, cam_pos, cam_ang)
        for a, b in zip(world_pos, back_pos):
            self.assertAlmostEqual(a, b, places=2)
        for a, b in zip(world_ang, back_ang):
            self.assertAlmostEqual(a, b, places=2)

        # Pure yaw=90 camera: forward=+Y, right=+X, up=+Z.
        light = object_model.PlacedObject(
            uid=7, library_id="spot_light", kind="light", name="Key",
            light_type="spot", position=[110.0, 220.0, 55.0], angles=[0.0, 90.0, 0.0],
        )
        project = Project(objects=[light])
        attach_flags = (
            object_wire.SCENE_SANDBOX_ROW_FLAG_VISIBLE
            | object_wire.SCENE_SANDBOX_ROW_FLAG_SHADOWS
            | object_wire.SCENE_SANDBOX_ROW_FLAG_ATTACH_CAMERA
        )
        detach_flags = (
            object_wire.SCENE_SANDBOX_ROW_FLAG_VISIBLE
            | object_wire.SCENE_SANDBOX_ROW_FLAG_SHADOWS
        )
        bridge = _FakeBridge([
            [{"sequence": 1, "action": "scene_sandbox_set_flags", "value": 0,
              "pose": [float(attach_flags), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]}],
            [{"sequence": 2, "action": "scene_sandbox_set_flags", "value": 0,
              "pose": [float(detach_flags), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]}],
        ])
        app = _UndoApp(project, bridge)
        cam_state = {"applied_pose": (100.0, 200.0, 50.0, 0.0, 90.0, 0.0, 90.0)}
        bridge.status = lambda: dict(cam_state)
        with patch.object(editor_session, "configure", lambda _app: None):
            editor_session.poll(app)
        mounted = app.project.objects[0]
        self.assertTrue(mounted.attach_camera)
        self.assertEqual(mounted.position, [20.0, 10.0, 5.0])
        self.assertEqual(mounted.angles, [0.0, 0.0, 0.0])
        self.assertEqual(len(app.history._states), 2)

        # Move camera to (500, 600, 100), then detach: light stays at its live world pose.
        cam_state["applied_pose"] = (500.0, 600.0, 100.0, 0.0, 90.0, 0.0, 90.0)
        with patch.object(editor_session, "configure", lambda _app: None):
            editor_session.poll(app)
        detached = app.project.objects[0]
        self.assertFalse(detached.attach_camera)
        self.assertEqual(detached.position, [510.0, 620.0, 105.0])
        self.assertEqual(detached.angles, [0.0, 90.0, 0.0])


if __name__ == "__main__":
    unittest.main()
