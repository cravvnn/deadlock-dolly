"""Regression and contract tests for Track 2 runtime, UI, IPC, history, and collab optimizations."""
from __future__ import annotations

import hashlib
from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest.mock import patch

import numpy as np

from dolly import anim_timeline, curve_workspace, gui, object_picker, reshade_setup, speed_curve
from dolly.collab_crdt import CollabDocument, HybridClock, canonical_json
from dolly.controller import Controller
from dolly.native_bridge import MAPPING_BYTES, NativeBridge
from dolly.object_model import PlacedObject
from dolly.path import (CameraCut, CameraTangent, CvarTrack, Keyframe, Project,
                        ProjectEvaluator, ShotCamera, SpeedKey, TrackKey)
from dolly.shot_history import ShotHistory, estimate_size


def _sample_project(*, multicam: bool = False, interpolation: str = "smooth") -> Project:
    keys = [
        Keyframe(time=0.0, x=0.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0, fov=90.0, aspect_ratio=1.7778),
        Keyframe(time=2.0, x=100.0, y=50.0, z=120.0, pitch=-10.0, yaw=90.0, roll=5.0, fov=80.0, aspect_ratio=2.0,
                 ease="smooth"),
        Keyframe(time=5.0, x=250.0, y=-25.0, z=140.0, pitch=5.0, yaw=200.0, roll=-5.0, fov=75.0, aspect_ratio=1.6),
    ]
    tracks = [
        CvarTrack("fov_cs_debug", [TrackKey(0.0, 90.0), TrackKey(2.5, 65.0), TrackKey(5.0, 85.0)], "smooth"),
    ]
    objects = [
        PlacedObject(
            library_id="stock_prop",
            model="models/heroes/atlas/atlas.vmdl_c",
            position=[float(i * 10), 0.0, 0.0],
            angles=[0.0, 0.0, 0.0],
            uid=i + 1,
            name=f"Hero {i + 1}",
            rig_pose={"controls": {"head_yaw": float(i), "spine_bend": 2.0}},
        )
        for i in range(6)
    ]
    if multicam:
        cam_b_keys = [
            Keyframe(time=0.0, x=50.0, y=200.0, z=160.0, pitch=12.0, yaw=-45.0, roll=2.0, fov=85.0, aspect_ratio=1.85),
            Keyframe(time=3.0, x=120.0, y=240.0, z=180.0, pitch=4.0, yaw=40.0, roll=-3.0, fov=70.0, aspect_ratio=2.2),
        ]
        proj = Project(
            name="MulticamPerf",
            keyframes=keys,
            tracks=tracks,
            setup_values={"r_drawviewmodel": 0.0},
            interpolation=interpolation,
            objects=objects,
            cameras=[ShotCamera(0, "Cam A", []), ShotCamera(1, "Cam B", cam_b_keys)],
            camera_cuts=[
                CameraCut(0, 0.0, 2.0),
                CameraCut(1, 2.0, 2.5, blend_s=0.6, blend_ease="smooth"),
            ],
            active_camera_id=0,
        )
    else:
        proj = Project(
            name="SinglePerf",
            keyframes=keys,
            tracks=tracks,
            setup_values={"r_drawviewmodel": 0.0},
            interpolation=interpolation,
            objects=objects,
        )
    proj.validate()
    return proj


class ProjectEvaluatorAndSpeedMapTests(unittest.TestCase):
    def test_evaluate_cvars_and_evaluator_match_project_evaluate(self):
        for interp in ("linear", "smooth", "spline", "track"):
            for multicam in (False, True):
                with self.subTest(interp=interp, multicam=multicam):
                    proj = _sample_project(multicam=multicam, interpolation=interp)
                    ev = proj.compile_evaluator()
                    self.assertIsInstance(ev, ProjectEvaluator)
                    sample_times = [0.0, 0.4, 1.999, 2.0, 2.25, 2.6, 3.5, 4.9, 5.0]
                    batch = ev.evaluate_batch(sample_times)
                    for idx, t in enumerate(sample_times):
                        ref = proj.evaluate(t)
                        got = ev.evaluate(t)
                        self.assertEqual(proj.evaluate_cvars(t), ref["cvars"])
                        self.assertEqual(ev.evaluate_cvars(t), ref["cvars"])
                        for ch in ev.fields:
                            self.assertAlmostEqual(got[ch], ref[ch], places=10)
                            self.assertAlmostEqual(float(batch[ch][idx]), ref[ch], places=10)
                        for cname, cval in ref["cvars"].items():
                            self.assertAlmostEqual(float(batch["cvars"][cname][idx]), float(cval), places=10)

    def test_speed_map_precomputes_tuples_with_zero_list_allocations(self):
        keys = [SpeedKey(0.0, 0.5, "smooth"), SpeedKey(2.0, 2.0, "linear"), SpeedKey(4.0, 1.0, "step")]
        smap = speed_curve.compile_map(keys, 5.0, gain=1.0)
        self.assertIsInstance(smap.begins, tuple)
        self.assertIsInstance(smap.out0s, tuple)
        self.assertEqual(len(smap.begins), len(smap.pieces))
        self.assertEqual(len(smap.out0s), len(smap.pieces))
        for t in (0.0, 0.5, 1.25, 2.5, 3.9, 5.0):
            tau = smap.out_time(t)
            self.assertAlmostEqual(smap.shot_time(tau), t, places=6)
        # Direct 3-arg construction still populates begins/out0s via __post_init__.
        direct = speed_curve.SpeedMap(smap.pieces, smap.shot_duration, smap.out_duration)
        self.assertEqual(direct.begins, smap.begins)
        self.assertEqual(direct.out0s, smap.out0s)


class CowAndShotHistoryTests(unittest.TestCase):
    def test_object_picker_cow_preserves_source_and_validates_cross_object_rules(self):
        proj = _sample_project()
        orig_obj0 = proj.objects[0]
        orig_obj1 = proj.objects[1]

        updated = object_picker.set_properties(proj, 0, name="Renamed Hero")
        self.assertEqual(proj.objects[0].name, "Hero 1")
        self.assertEqual(updated.objects[0].name, "Renamed Hero")
        self.assertIsNot(updated.objects[0], orig_obj0)
        self.assertIs(updated.objects[1], orig_obj1)

        rigged = object_picker.add_three_point_rig(updated, 0, preset=0)
        self.assertEqual(len(updated.objects), 6)
        self.assertEqual(len(rigged.objects), 9)
        rigged.validate()

        with self.assertRaises(ValueError):
            object_picker.set_rig_pose(proj, 0, {"look_target": {"uid": 999}})

    def test_shot_history_structural_sharing_isolation_and_exact_size(self):
        proj = _sample_project()
        history = ShotHistory(proj)
        cur = object_picker.set_properties(proj, 0, name="Edited 1")
        self.assertTrue(history.record(cur))
        # Stored snapshot size matches fresh estimate_size exactly.
        self.assertEqual(history._states[-1].size, estimate_size(cur))
        # Unchanged private objects are shared across internal history states, never with caller.
        self.assertIs(history._states[0].project.objects[1], history._states[1].project.objects[1])
        self.assertIsNot(history._states[1].project.objects[1], cur.objects[1])
        # Mutating caller's project in-place after record() does not corrupt history.
        cur.objects[1].position[0] = 777.0
        cur.objects[0].rig_pose["controls"]["head_yaw"] = -55.0
        undone = history.move()
        self.assertEqual(undone.project.objects[0].name, "Hero 1")
        self.assertEqual(undone.project.objects[1].position[0], 10.0)
        redone = history.move(True)
        self.assertEqual(redone.project.objects[0].name, "Edited 1")
        self.assertEqual(redone.project.objects[0].rig_pose["controls"]["head_yaw"], 0.0)


class BatchCaptureTests(unittest.TestCase):
    def test_batch_capture_matches_sequential_poses_and_moves(self):
        poses = [
            (1, i * 0.1, {"controls": {"head_yaw": float((i * 7) % 40 - 20)}}, "smooth")
            for i in range(15)
        ]
        moves = [
            (2, i * 0.1, {"position": [float(i), 1.0, 2.0], "angles": [0.0, float(i * 5), 0.0],
                          "scale": 1.0, "visible": True}, "linear")
            for i in range(15)
        ]
        seq = {}
        for uid, ts, pose, easing in poses:
            seq, _ = anim_timeline.capture_pose(seq, uid, ts, pose, easing=easing)
        for uid, ts, obj, easing in moves:
            seq, _ = anim_timeline.capture_move(seq, uid, ts, obj, easing=easing)

        batched = anim_timeline.batch_capture({}, poses=poses, moves=moves)
        self.assertEqual(batched, seq)


class ControllerGuiAndBridgeContractTests(unittest.TestCase):
    def test_set_native_scene_sandbox_forwards_cameras_and_skip_unchanged(self):
        seen = {}
        bridge = SimpleNamespace(configure_scene_sandbox=lambda objects, **kw: seen.update(kw))
        controller = Controller()
        proj = _sample_project()
        with patch.object(controller, "_native_bridge", return_value=bridge):
            controller.set_native_scene_sandbox([], cameras=proj, skip_unchanged=True)
        self.assertIs(seen["cameras"], proj)
        self.assertTrue(seen["skip_unchanged"])

    def test_controller_status_calls_alive_once(self):
        controller = Controller()
        calls = []

        def fake_alive():
            calls.append(1)
            return False

        with patch.object(controller, "_alive", side_effect=fake_alive):
            controller.status()
        self.assertEqual(len(calls), 1)

    def test_gui_error_surfaces_export_and_force_dialog_while_keeping_ingame_quiet(self):
        def make_app(native_active: bool):
            text = [""]
            app = SimpleNamespace(
                closed=False,
                root=None,
                native_editor_active=native_active,
                status_text=SimpleNamespace(set=lambda v: text.__setitem__(0, v), get=lambda: text[0]),
                logged=[],
            )
            app._log = app.logged.append
            return app

        app_ingame = make_app(True)
        with patch.object(gui.dialogs, "show_error") as show:
            gui.DollyApp._error(app_ingame, "In-game editor", ValueError("minor"))
            show.assert_not_called()
            gui.DollyApp._error(app_ingame, "Finishing video recording", RuntimeError("audio mux failed"))
            self.assertEqual(show.call_count, 1)
            gui.DollyApp._error(app_ingame, "Background task", RuntimeError("forced"), force_dialog=True)
            self.assertEqual(show.call_count, 2)

    def test_reshade_ttl_cache_avoids_repeated_stat_calls(self):
        with tempfile.TemporaryDirectory() as tmp:
            dll = Path(tmp) / "missing.dll"
            reshade_setup._DLL_INSPECT_CACHE.clear()
            reshade_setup._RUNTIME_ISSUE_CACHE.clear()
            # Prime inspect cache with a dummy entry so TTL cache isn't cleared by empty inspect cache.
            reshade_setup._DLL_INSPECT_CACHE[("sentinel", 0, 0)] = {"exists": True}
            first = reshade_setup.runtime_issue(dll, mtime_check_ttl=5.0)
            self.assertIsNotNone(first)
            with patch.object(Path, "is_file", side_effect=AssertionError("should hit TTL cache")):
                second = reshade_setup.runtime_issue(dll, mtime_check_ttl=5.0)
            self.assertEqual(first, second)

    def test_native_bridge_patch_header_and_single_pack(self):
        mapping = bytearray(MAPPING_BYTES)
        bridge = NativeBridge(mapping, "0" * 32, 1234, lambda: 0.0, lambda _s: None, False)
        try:
            tl = anim_timeline.batch_capture({}, moves=[
                (1, 0.0, {"position": [1.0, 2.0, 3.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0, "visible": True}),
            ])
            bridge.configure_scene_sandbox([], anim=tl, anim_playhead=0.25, anim_playhead_epoch=1)
            seq_before = bridge._editor_scene_anim_sequence
            bridge.configure_scene_sandbox([], anim=tl, anim_playhead=0.75, anim_playhead_epoch=2)
            self.assertEqual(bridge._editor_scene_anim_sequence, seq_before + 2)
            unpacked = anim_timeline.unpack(
                bytes(mapping[2 * 1024 * 1024 + 24576 + 4096 + 32768 + 32768 + 12288:
                              2 * 1024 * 1024 + 24576 + 4096 + 32768 + 32768 + 12288 + anim_timeline.BLOCK_BYTES])
            )
            self.assertAlmostEqual(unpacked["playhead"], 0.75, places=4)
            self.assertEqual(unpacked["playhead_epoch"], 2)
        finally:
            bridge.close()

    def test_curve_tangent_preview_shallow_copy_validates_without_mutating_source(self):
        proj = _sample_project(interpolation="smooth")
        state = curve_workspace.CurveWorkspaceState(on_change=lambda *a: None, on_tangent_change=lambda *a: None)
        state.refresh(proj, selected=1, current_time=2.0)
        self.assertTrue(state.begin_tangent(1, "x"))
        preview = state.tangent_preview("flat")
        self.assertIsNotNone(preview)
        self.assertEqual(preview.camera_tangent(1, "x"), CameraTangent("flat"))
        self.assertEqual(proj.camera_tangent(1, "x"), CameraTangent("auto"))
        self.assertIsNone(state.tangent_preview("linked", incoming=float("inf"), outgoing=float("inf")))
        self.assertTrue(state.tangent_error)

    def test_collab_document_digest_cache_matches_canonical_json(self):
        doc = CollabDocument(HybridClock(1))
        for i in range(25):
            doc.local_set(f"scene:{i + 1}", {"name": f"Obj {i}", "pos": [float(i), 2.5, -1.0]})
        expected = hashlib.sha256(canonical_json(doc.export_state()).encode("utf-8")).hexdigest()
        self.assertEqual(doc.digest(), expected)
        self.assertEqual(doc.digest(), expected)  # cached hit

        doc.local_delete("scene:5")
        expected_after_del = hashlib.sha256(canonical_json(doc.export_state()).encode("utf-8")).hexdigest()
        self.assertEqual(doc.digest(), expected_after_del)

        live = {k: op.value for k, op in sorted(doc._entries.items()) if not op.deleted}
        expected_val = hashlib.sha256(canonical_json(live).encode("utf-8")).hexdigest()
        self.assertEqual(doc.value_digest(), expected_val)


if __name__ == "__main__":
    unittest.main()
