"""Focus lands in the panel-owned native manual camera (never a Hold), so
middle-mouse orbit / pan / dolly and Flight keep working right after it."""
from __future__ import annotations

from copy import deepcopy
from pathlib import Path
import unittest

from dolly.path import Keyframe, Project
from test_stage_mode import FakeBridge, stage_controller


def focus_project():
    return Project(name="Focus", keyframes=[
        Keyframe(time=0.0, x=1, y=2, z=3, pitch=4, yaw=5, roll=6, aspect_ratio=1.5),
        Keyframe(time=2.0, x=10, y=20, z=30, pitch=4, yaw=5, roll=6, aspect_ratio=1.5),
    ])


class FocusManualTests(unittest.TestCase):
    def focus(self):
        bridge = FakeBridge()
        controller, console = stage_controller(bridge=bridge)
        controller._probe()
        bridge.calls.clear()
        console.requests.clear()
        project = focus_project()
        before = deepcopy(project.keyframes)
        pose = {"x": 100.0, "y": -50.0, "z": 75.0, "pitch": 12.0, "yaw": 90.0, "roll": 0.0}
        frame = controller.focus_paused_camera(project, 0.5, pose)
        return bridge, controller, project, before, frame

    def test_focus_enters_panel_manual_with_the_focus_pose(self):
        bridge, controller, _, _, frame = self.focus()
        flights = [call for call in bridge.calls
                   if isinstance(call, tuple) and call[0] == "start_flight"]
        self.assertEqual(len(flights), 1)
        _, session, owner, pose = flights[0]
        self.assertEqual(session, "stage:dl_midtown")
        self.assertEqual(owner, "panel")
        # The focus pose with the shot's own aspect (framing preserved).
        self.assertEqual(pose, (100.0, -50.0, 75.0, 12.0, 90.0, 0.0, 1.5))
        self.assertTrue(controller._native_active)
        self.assertTrue(controller._native_manual)
        self.assertEqual(frame["time"], 0.5)

    def test_focus_prepares_first_and_never_leaves_a_hold(self):
        bridge, _, _, _, _ = self.focus()
        names = [call[0] if isinstance(call, tuple) else call for call in bridge.calls]
        self.assertIn("prepare", names)
        self.assertLess(names.index("prepare"), names.index("start_flight"))
        # Manual is the last camera mode published: nothing re-holds it.
        self.assertEqual(names[-1], "start_flight")
        self.assertNotIn("hold", names[names.index("start_flight"):])

    def test_focus_does_not_touch_the_project_keyframes(self):
        _, _, project, before, _ = self.focus()
        self.assertEqual(len(project.keyframes), 2)
        for old, new in zip(before, project.keyframes):
            self.assertEqual((old.time, old.x, old.y, old.z, old.pitch, old.yaw, old.roll),
                             (new.time, new.x, new.y, new.z, new.pitch, new.yaw, new.roll))

    def test_focus_without_native_flight_keeps_the_held_select(self):
        bridge = FakeBridge()
        controller, _ = stage_controller(bridge=bridge)
        controller._supports_native_flight = lambda: False
        seen = []
        controller.select_paused_camera = lambda view, time, cancelled=None: seen.append(
            (len(view.keyframes), time)) or {}
        controller.focus_paused_camera(focus_project(), 0.5,
                                       {"x": 1, "y": 2, "z": 3, "pitch": 0, "yaw": 0, "roll": 0})
        self.assertEqual(seen, [(1, 0.5)])
        self.assertFalse([call for call in bridge.calls
                          if isinstance(call, tuple) and call[0] == "start_flight"])

    def test_focus_in_replay_mode_pauses_demo_and_enters_panel_manual(self):
        bridge = FakeBridge("match.dem")
        controller, console = stage_controller(bridge=bridge)
        controller._probe()
        controller._stage_map = None
        controller._demo = Path("match.dem")
        controller._require_demo = lambda: {"tick": 1200, "playing": True}
        bridge.calls.clear()
        console.requests.clear()
        captured_playback = []
        orig_start = bridge.start_flight

        def spy_start(session, pose=None, cancelled=None, owner="flight", playback=None):
            captured_playback.append(playback)
            return orig_start(session, pose=pose, cancelled=cancelled, owner=owner,
                              playback=playback)

        bridge.start_flight = spy_start
        pose = {"x": 12.0, "y": 34.0, "z": 56.0, "pitch": 5.0, "yaw": -45.0, "roll": 0.0}
        controller.focus_paused_camera(focus_project(), 0.5, pose)
        self.assertIn("demo_pause", console.requests)
        self.assertEqual(captured_playback, [False])
        self.assertTrue(controller._native_active)
        self.assertTrue(controller._native_manual)

    def test_focus_releases_native_camera_if_start_flight_fails_after_prepare(self):
        bridge = FakeBridge()
        controller, _ = stage_controller(bridge=bridge)
        controller._probe()
        bridge.calls.clear()
        released = []
        controller._release_native_camera = lambda: released.append(True)

        def fail_flight(*_args, **_kwargs):
            raise ValueError("bad pose")

        bridge.start_flight = fail_flight
        with self.assertRaises(ValueError):
            controller.focus_paused_camera(
                focus_project(), 0.5,
                {"x": 1, "y": 2, "z": 3, "pitch": 0, "yaw": 0, "roll": 0})
        self.assertEqual(released, [True])
        self.assertFalse(controller._native_active)
        self.assertFalse(controller._native_manual)


if __name__ == "__main__":
    unittest.main()
