"""Unit and live Windows Named Pipe tests for Dolly Link (L4-06)."""
from __future__ import annotations

import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
import zipfile

from dolly import blender_link
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project


class BlenderLinkMathTests(unittest.TestCase):
    def test_position_round_trip(self) -> None:
        src = (1234.5, -678.25, 96.0)
        bl = blender_link.source_pos_to_blender(src)
        back = blender_link.blender_pos_to_source(bl)
        for a, b in zip(src, back):
            self.assertAlmostEqual(a, b, places=4)

    def test_camera_euler_round_trip(self) -> None:
        for angles in [
            (0.0, 0.0, 0.0),
            (15.5, 90.0, 0.0),
            (-22.0, -135.0, 12.5),
            (45.0, 179.0, -30.0),
        ]:
            bl = blender_link.source_camera_to_blender(angles)
            back = blender_link.blender_camera_to_source(bl)
            for a, b in zip(angles, back):
                self.assertAlmostEqual(a, b, places=4)

    def test_fov_focal_round_trip(self) -> None:
        for fov in (24.0, 50.0, 90.0, 120.0):
            mm = blender_link.fov_to_focal_mm(fov)
            back = blender_link.focal_mm_to_fov(mm)
            self.assertAlmostEqual(fov, back, places=4)


class BlenderLinkCodecTests(unittest.TestCase):
    def test_frame_encode_and_chunked_decode(self) -> None:
        raw = (
            blender_link.encode_frame(blender_link.OP_HELLO, {"v": 1, "client": "blender"})
            + blender_link.encode_frame(blender_link.OP_CAMERA, {"fov": 85.0})
        )
        reader = blender_link.FrameReader()
        frames = []
        for idx in range(0, len(raw), 7):
            frames.extend(reader.feed(raw[idx:idx + 7]))
        self.assertEqual(len(frames), 2)
        self.assertEqual(frames[0][0], blender_link.OP_HELLO)
        self.assertEqual(frames[1][1]["fov"], 85.0)

    def test_invalid_opcode_rejected(self) -> None:
        with self.assertRaises(ValueError):
            blender_link.encode_frame(99, {})

    def test_build_scene_snapshot_includes_camera_lights_and_actors(self) -> None:
        proj = Project(
            name="Link Test",
            keyframes=[Keyframe(time=0.0, x=100.0, y=200.0, z=50.0, pitch=5.0, yaw=45.0, roll=0.0, fov=80.0)],
            objects=[
                PlacedObject(
                    library_id="stock:light",
                    model="",
                    position=[10.0, 20.0, 80.0],
                    angles=[0.0, 0.0, 0.0],
                    scale=1.0,
                    kind="spot",
                    name="Key Light",
                    uid=1,
                ),
                PlacedObject(
                    library_id="stock:prop",
                    model="models/heroes_wip/abrams/abrams.vmdl_c",
                    position=[0.0, 0.0, 0.0],
                    angles=[0.0, 90.0, 0.0],
                    scale=1.0,
                    kind="prop",
                    name="Abrams",
                    uid=2,
                    rig_pose={"preset": "bind", "bones": {"9a3c12ef": [10.0, 0.0, 0.0]}},
                ),
            ],
        )
        snap = blender_link.build_scene_snapshot(proj, time_s=1.5, fps=60.0)
        self.assertEqual(snap["project_name"], "Link Test")
        self.assertEqual(snap["timeline"]["frame"], 90)
        self.assertEqual(len(snap["lights"]), 1)
        self.assertEqual(len(snap["actors"]), 1)
        self.assertIn("9a3c12ef", snap["actors"][0]["pose_bones"])

    def test_export_blender_addon_zip(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out = blender_link.export_blender_addon_zip(Path(td) / "dolly_link.zip")
            self.assertTrue(out.is_file())
            with zipfile.ZipFile(out, "r") as zf:
                names = set(zf.namelist())
                self.assertIn("dolly_link/__init__.py", names)
                self.assertIn("dolly_link/README.md", names)
                init_src = zf.read("dolly_link/__init__.py").decode("utf-8")
                self.assertIn("SPDX-License-Identifier: MIT", init_src)
                self.assertIn("bl_info", init_src)
                self.assertIn("DeadlockDollyLink", init_src)


@unittest.skipUnless(sys.platform == "win32", "Windows Named Pipe transport test")
class BlenderLinkNamedPipeTests(unittest.TestCase):
    def test_live_bidirectional_named_pipe_round_trip(self) -> None:
        pipe_name = rf"\\.\pipe\DeadlockDollyLinkTest_{os.getpid()}_{int(time.time() * 1000)}"
        received_cameras: list[dict] = []
        received_timelines: list[dict] = []

        host = blender_link.DollyLinkHost(
            pipe_name=pipe_name,
            app_version="0.8.26-beta",
            snapshot_provider=lambda: blender_link.build_scene_snapshot(None, time_s=2.0, fps=60.0),
            on_camera=received_cameras.append,
            on_timeline=received_timelines.append,
        )
        client = None
        try:
            host.start()
            self.assertEqual(host.state, "listening")

            client = blender_link.NamedPipeClient(pipe_name)
            client.send(blender_link.encode_frame(
                blender_link.OP_HELLO, {"v": 1, "client": "blender", "blender_version": "4.2.0"}
            ))

            reader = blender_link.FrameReader()
            got_frames = []
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline and len(got_frames) < 2:
                chunk = client.receive()
                if chunk:
                    got_frames.extend(reader.feed(chunk))
                else:
                    time.sleep(0.02)

            opcodes = [op for op, _ in got_frames]
            self.assertIn(blender_link.OP_READY, opcodes)
            self.assertIn(blender_link.OP_SNAPSHOT, opcodes)
            self.assertEqual(host.state, "connected")

            # Blender -> Dolly camera + timeline push
            client.send(blender_link.encode_frame(
                blender_link.OP_CAMERA, {"origin": "blender", "position": [10.0, 20.0, 30.0], "angles": [5.0, 90.0, 0.0], "fov": 75.0}
            ))
            client.send(blender_link.encode_frame(
                blender_link.OP_TIMELINE, {"origin": "blender", "frame": 120, "fps": 60.0, "time_s": 2.0}
            ))

            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline and (not received_cameras or not received_timelines):
                time.sleep(0.02)

            self.assertEqual(len(received_cameras), 1)
            self.assertEqual(received_cameras[0]["fov"], 75.0)
            self.assertEqual(len(received_timelines), 1)
            self.assertEqual(received_timelines[0]["frame"], 120)

            # Dolly -> Blender live camera push
            self.assertTrue(host.push_camera((50.0, 60.0, 70.0), (0.0, 45.0, 0.0), 65.0))
            got_cam = []
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline and not got_cam:
                chunk = client.receive()
                if chunk:
                    got_cam.extend(f for f in reader.feed(chunk) if f[0] == blender_link.OP_CAMERA)
                else:
                    time.sleep(0.02)
            self.assertEqual(len(got_cam), 1)
            self.assertEqual(got_cam[0][1]["fov"], 65.0)
        finally:
            if client is not None:
                client.close()
            host.stop()
            self.assertEqual(host.state, "stopped")


if __name__ == "__main__":
    unittest.main()
