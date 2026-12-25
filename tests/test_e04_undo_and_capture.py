"""Tests for transactional multi-select undo batching (E-04)."""
from types import SimpleNamespace
import unittest

from unittest.mock import patch

from dolly import anim_timeline, editor_dispatch, editor_session, object_model
from dolly.path import Project
from dolly.shot_history import ShotHistory


from core_helpers import FakeVar as _DummyVar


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


class HistoryCloneAndPublishCoalescingTests(unittest.TestCase):
    def test_shot_history_fast_clone_isolation_and_byte_cap(self):
        hero = object_model.PlacedObject(
            uid=1, library_id="stock_prop", kind="prop", name="Haze",
            model="models/heroes_wip/haze/haze.vmdl_c",
            position=[10.0, 20.0, 30.0], angles=[0.0, 0.0, 0.0], scale=1.0,
            rig_pose={"controls": {"head_yaw": 10.0}, "bones": {"11111111": [1.0, 2.0, 3.0]}},
        )
        project = Project(
            name="CloneTest",
            objects=[hero],
            anim_timeline=anim_timeline.validate({
                "duration_s": 5.0,
                "moves": [{"uid": 1, "time_s": 0.0, "easing": "linear",
                           "position": [10.0, 20.0, 30.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0}],
            }),
            anim_audio={"path": "beat.wav", "waveform_peaks": [0.1, 0.5, 0.9]},
        )
        history = ShotHistory(project)
        # Mutating the original project in place must not affect history or saved snapshot.
        project.objects[0].position[0] = 999.0
        project.objects[0].rig_pose["controls"]["head_yaw"] = -45.0
        project.anim_timeline["moves"][0]["position"][0] = 999.0
        project.anim_audio["waveform_peaks"].append(1.0)
        self.assertTrue(history.record(project))
        undone = history.move()
        self.assertEqual(undone.project.objects[0].position[0], 10.0)
        self.assertEqual(undone.project.objects[0].rig_pose["controls"]["head_yaw"], 10.0)
        self.assertEqual(undone.project.anim_timeline["moves"][0]["position"][0], 10.0)
        self.assertEqual(len(undone.project.anim_audio["waveform_peaks"]), 3)
        # Mutating the returned undo state must not corrupt stored history.
        undone.project.objects[0].rig_pose["controls"]["head_yaw"] = 77.0
        redone = history.move(True)
        self.assertEqual(redone.project.objects[0].rig_pose["controls"]["head_yaw"], -45.0)
        undone_again = history.move()
        self.assertEqual(undone_again.project.objects[0].rig_pose["controls"]["head_yaw"], 10.0)

        # Byte-cap eviction works using estimate_size.
        tight_cap = int(history._states[0].size * 1.5)
        bounded = ShotHistory(project, max_entries=10, max_bytes=tight_cap)
        self.assertEqual(len(bounded._states), 1)
        project.objects[0].position[0] = 1001.0
        self.assertTrue(bounded.record(project))
        self.assertEqual(len(bounded._states), 1)

    def test_poll_coalesces_consecutive_drag_events_and_flushes_on_barrier(self):
        prop = object_model.PlacedObject(
            uid=5, library_id="crate", kind="prop", name="Box",
            position=[0.0, 0.0, 0.0], angles=[0.0, 0.0, 0.0], scale=1.0,
        )
        project = Project(objects=[prop])
        batch = [
            {"sequence": i + 1, "action": "scene_sandbox_transform", "value": 0,
             "pose": [float(i * 10), 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]}
            for i in range(5)
        ]
        bridge = _FakeBridge([batch])
        app = _UndoApp(project, bridge)
        publish_calls = []

        def fake_configure(target):
            publish_calls.append(target.project.objects[0].position[0])

        with patch("dolly.editor_publication.configure", side_effect=fake_configure):
            editor_session.poll(app)

        # Poll publishes once before draining events (at x=0.0), then coalesces
        # all 5 consecutive drag transforms into 1 end-of-batch publication at x=40.0.
        self.assertEqual(publish_calls, [0.0, 40.0])
        self.assertEqual(bridge.acked, [1, 2, 3, 4, 5])

        # A non-coalescable barrier action flushes pending edits before executing.
        publish_calls.clear()
        barrier_batch = [
            {"sequence": 6, "action": "scene_sandbox_transform", "value": 0,
             "pose": [50.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]},
            {"sequence": 7, "action": "scene_sandbox_transform", "value": 0,
             "pose": [60.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]},
            {"sequence": 8, "action": "play_path", "value": 0,
             "pose": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            {"sequence": 9, "action": "scene_sandbox_transform", "value": 0,
             "pose": [70.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]},
        ]
        bridge._batches = [barrier_batch]
        app.camera_tree = None
        app._selection_index = lambda _tree: 0
        played = []
        app._play = lambda: played.append(len(publish_calls))
        with patch("dolly.editor_publication.configure", side_effect=fake_configure):
            editor_session.poll(app)

        # Initial poll configure (40.0), pre-barrier flush (60.0) before _play(),
        # and final flush (70.0).
        self.assertEqual(played, [2])
        self.assertEqual(publish_calls[0], 40.0)
        self.assertEqual(publish_calls[1], 60.0)
        self.assertEqual(publish_calls[-1], 70.0)
        self.assertNotIn(50.0, publish_calls)


if __name__ == "__main__":
    unittest.main()
