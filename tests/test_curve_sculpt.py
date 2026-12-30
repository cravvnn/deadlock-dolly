"""Drop 7A (C5-4) tests: S2FM Feathered Curve Sculpting, 5 falloffs, continuous
Euler unwrap, 6 SO(3) & scalar filters, FaceLR channels, and atomic single-step
ShotHistory Undo/Redo dispatch (Action 278)."""
from __future__ import annotations

import copy
import unittest

from dolly import (
    anim_layers,
    anim_timeline,
    curve_sculpt,
    editor_dispatch,
    editor_wire,
    path,
    rig_pose,
)
from dolly.shot_history import ShotHistory


class _StatusVar:
    def __init__(self):
        self.value = ""

    def set(self, text: str):
        self.value = text


class _DummyApp:
    def __init__(self, project: path.Project):
        self.project = project
        self.shot_history = ShotHistory(project)
        self.status_text = _StatusVar()
        self.busy = False
        self._anim_playhead = 0.0
        self._anim_autokey_enabled = False
        self._history_edit_group = None
        self.published = 0

    def _mark_dirty(self):
        self.shot_history.record(self.project, merge_key=self._history_edit_group)

    def undo(self) -> bool:
        snap = self.shot_history.move(redo=False)
        if snap is None:
            return False
        self.project = copy.deepcopy(snap.project)
        return True

    def redo(self) -> bool:
        snap = self.shot_history.move(redo=True)
        if snap is None:
            return False
        self.project = copy.deepcopy(snap.project)
        return True


def _dispatch(app: _DummyApp, action: str, value: float, pose: list[float]):
    def _pub():
        app.published += 1

    ev = {"action": action, "value": value, "pose": list(pose) + [0.0] * max(0, 7 - len(pose))}
    editor_dispatch.dispatch(app, ev, bridge=None, publish=_pub)


class CurveSculptTests(unittest.TestCase):
    def test_feather_weights_all_5_falloffs(self):
        for kind in curve_sculpt.FALLOFF_KINDS:
            w = curve_sculpt.FeatherWindow(1.0, 2.0, 4.0, 5.0, falloff=kind)
            self.assertEqual(curve_sculpt.feather_weight(0.5, w), 0.0)
            self.assertEqual(curve_sculpt.feather_weight(1.0, w), 0.0)
            self.assertEqual(curve_sculpt.feather_weight(2.0, w), 1.0)
            self.assertEqual(curve_sculpt.feather_weight(3.0, w), 1.0)
            self.assertEqual(curve_sculpt.feather_weight(4.0, w), 1.0)
            self.assertEqual(curve_sculpt.feather_weight(5.0, w), 0.0)
            self.assertEqual(curve_sculpt.feather_weight(5.5, w), 0.0)
            mid_l = curve_sculpt.feather_weight(1.5, w)
            mid_r = curve_sculpt.feather_weight(4.5, w)
            self.assertGreater(mid_l, 0.0)
            self.assertLess(mid_l, 1.0)
            self.assertGreater(mid_r, 0.0)
            self.assertLess(mid_r, 1.0)
        self.assertAlmostEqual(
            curve_sculpt.feather_weight(
                1.5, curve_sculpt.FeatherWindow(1.0, 2.0, 4.0, 5.0, falloff="linear")
            ),
            0.5,
            places=6,
        )

    def test_unwrap_euler_deg_continuity(self):
        raw = [[0.0, 170.0, 0.0], [0.0, -175.0, 0.0], [0.0, -155.0, 0.0], [0.0, 175.0, 0.0]]
        unwrapped = curve_sculpt.unwrap_euler_deg(raw)
        self.assertAlmostEqual(unwrapped[0][1], 170.0, places=6)
        self.assertAlmostEqual(unwrapped[1][1], 185.0, places=6)
        self.assertAlmostEqual(unwrapped[2][1], 205.0, places=6)
        self.assertAlmostEqual(unwrapped[3][1], 175.0, places=6)

    def test_all_6_quat_and_scalar_filters(self):
        w = curve_sculpt.FeatherWindow(1.0, 1.5, 3.5, 4.0, falloff="smoothstep")
        q_samples = [
            (i * 0.5, anim_layers.euler_deg_to_quat(0.0, i * 5.0 + (30.0 if i == 5 else 0.0), 0.0))
            for i in range(11)
        ]
        # 1. FrechetSmooth
        sm, _ = curve_sculpt.apply_quat_filter(q_samples, "frechet_smooth", w, 0.8)
        self.assertLess(curve_sculpt.geodesic_angle_rad(sm[0][1], q_samples[0][1]), 1e-4)
        _, sy, _ = anim_layers.quat_to_euler_deg(sm[5][1])
        self.assertGreater(sy, 20.0)
        self.assertLess(sy, 50.0)

        # 2. Jitter
        jit, _ = curve_sculpt.apply_quat_filter(q_samples, "jitter", w, 0.5, seed=99)
        self.assertLess(curve_sculpt.geodesic_angle_rad(jit[0][1], q_samples[0][1]), 1e-4)
        self.assertGreater(curve_sculpt.geodesic_angle_rad(jit[5][1], q_samples[5][1]), 1e-3)

        # 3. GeodesicRdp on collinear rotation ramp
        q_lin = [(i * 0.5, anim_layers.euler_deg_to_quat(0.0, i * 4.0, 0.0)) for i in range(11)]
        rdp_out, kept = curve_sculpt.apply_quat_filter(q_lin, "geodesic_rdp", w, 2.0)
        self.assertLess(len(rdp_out), len(q_lin))
        self.assertEqual(len(rdp_out), len(kept))

        # 4. Round
        rnd, _ = curve_sculpt.apply_quat_filter(q_samples, "round", w, 1.0)
        self.assertLess(curve_sculpt.geodesic_angle_rad(rnd[0][1], q_samples[0][1]), 1e-4)

        # 5. BlendDefault -> identity in core
        bd, _ = curve_sculpt.apply_quat_filter(q_samples, "blend_default", w, 1.0)
        self.assertLess(curve_sculpt.geodesic_angle_rad(bd[5][1], (0.0, 0.0, 0.0, 1.0)), 1e-3)

        # 6. BlendPlayhead -> playhead orientation at t=0.0
        bp, _ = curve_sculpt.apply_quat_filter(q_samples, "blend_playhead", w, 1.0, playhead_time=0.0)
        self.assertLess(curve_sculpt.geodesic_angle_rad(bp[5][1], q_samples[0][1]), 1e-3)

        # Matching 6 scalar filters
        s_samples = [(float(i), i * 2.0 + (20.0 if i == 5 else 0.0)) for i in range(11)]
        sw = curve_sculpt.FeatherWindow(2.0, 3.0, 7.0, 8.0, falloff="bell")
        for fk in curve_sculpt.FILTER_KINDS:
            out, kept_s = curve_sculpt.apply_scalar_filter(
                s_samples, fk, sw, 1.0 if fk != "geodesic_rdp" else 0.5,
                default_value=0.0, playhead_time=1.0,
            )
            self.assertTrue(out)
            self.assertEqual(len(out), len(kept_s))
            self.assertAlmostEqual(out[0][1], s_samples[0][1], places=6)

    def test_curve_sculpt_dispatch_atomic_undo_across_targets_and_facelr(self):
        bk_int = rig_pose.bone_key("spine_2")
        bk_hex = rig_pose.key_text(bk_int)
        blink_delta_idx = rig_pose.DETAIL_IDS.index("blink_delta")
        self.assertIn("blink_delta", curve_sculpt.FACE_LR_CHANNELS)

        hero = path.PlacedObject(
            library_id="marker", uid=10, name="Haze", kind="prop",
            model="models/heroes_staging/haze/haze.vmdl_c",
            position=(0.0, 0.0, 0.0), angles=(0.0, 0.0, 0.0), scale=1.0,
        )
        project = path.Project(
            keyframes=[
                path.Keyframe(time=float(i), x=float(i) * 10.0 + (80.0 if i == 2 else 0.0),
                              y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0, fov=90.0)
                for i in range(5)
            ],
            objects=[hero],
            anim_timeline=anim_timeline.validate({
                "duration_s": 5.0,
                "loop": True,
                "moves": [
                    {"uid": 10, "time_s": float(i), "easing": "linear",
                     "position": [float(i) * 5.0 + (50.0 if i == 2 else 0.0), 0.0, 0.0],
                     "angles": [0.0, 0.0, 0.0], "scale": 1.0}
                    for i in range(5)
                ],
                "poses": [
                    {"uid": 10, "time_s": float(i), "easing": "smooth",
                     "pose": {"bones": {bk_hex: [0.0, float(i) * 5.0 + (40.0 if i == 2 else 0.0), 0.0]},
                              "face_lr": {"blink_delta": 80 if i == 2 else 0}}}
                    for i in range(5)
                ],
                "layers": [{
                    "layer_id": 1, "uid": 10, "name": "SculptLayer", "mode": "additive", "mask": "full",
                    "order": 0, "weight": 1.0,
                    "pose_keys": [
                        {"key_id": i + 1, "time_s": float(i), "easing": "smooth",
                         "pose": {"bones": {bk_hex: [0.0, 50.0 if i == 2 else 0.0, 0.0]},
                                  "face_lr": {"blink_delta": 60 if i == 2 else 0}}}
                        for i in range(5)
                    ],
                }],
            }),
        )
        app = _DummyApp(project)

        # 1. Camera X smooth + atomic single-step Undo/Redo
        orig_cam_x = app.project.keyframes[2].x
        w_cam = curve_sculpt.pack_curve_sculpt_word(
            editor_wire.CURVE_SCULPT_TARGET_CAMERA, 0, 0, 0, 0.8,
        )
        _dispatch(app, "scene_curve_sculpt", 0, [w_cam, 0, 0, 0.5, 1.5, 2.5, 3.5])
        sculpted_cam_x = app.project.keyframes[2].x
        self.assertLess(sculpted_cam_x, orig_cam_x - 10.0)
        self.assertTrue(app.undo())
        self.assertAlmostEqual(app.project.keyframes[2].x, orig_cam_x, places=6)
        self.assertTrue(app.redo())
        self.assertAlmostEqual(app.project.keyframes[2].x, sculpted_cam_x, places=6)

        # 2. Move X smooth + atomic Undo
        def _at_t(items, t):
            return min(items, key=lambda k: abs(float(k["time_s"]) - t))

        orig_mv_x = _at_t(app.project.anim_timeline["moves"], 2.0)["position"][0]
        w_mv = curve_sculpt.pack_curve_sculpt_word(
            editor_wire.CURVE_SCULPT_TARGET_MOVE, 0, 0, 0, 0.8,
        )
        _dispatch(app, "scene_curve_sculpt", 10, [w_mv, 0, 0, 0.5, 1.5, 2.5, 3.5])
        self.assertLess(_at_t(app.project.anim_timeline["moves"], 2.0)["position"][0], orig_mv_x - 5.0)
        self.assertTrue(app.undo())
        self.assertEqual(len(app.project.anim_timeline["moves"]), 5)
        self.assertAlmostEqual(_at_t(app.project.anim_timeline["moves"], 2.0)["position"][0], orig_mv_x, places=6)

        # 3. Bone SO(3) BlendDefault on Base (layer_id=0) + atomic Undo
        orig_bone_yaw = _at_t(app.project.anim_timeline["poses"], 2.0)["pose"]["bones"][bk_hex][1]
        w_bone = curve_sculpt.pack_curve_sculpt_word(
            editor_wire.CURVE_SCULPT_TARGET_BONE, 4, 0, 0, 1.0,
        )
        _dispatch(app, "scene_curve_sculpt", 10, [w_bone, 0, bk_int, 0.5, 1.5, 2.5, 3.5])
        self.assertNotIn(bk_hex, _at_t(app.project.anim_timeline["poses"], 2.0)["pose"].get("bones") or {})
        self.assertTrue(app.undo())
        self.assertEqual(len(app.project.anim_timeline["poses"]), 5)
        self.assertAlmostEqual(_at_t(app.project.anim_timeline["poses"], 2.0)["pose"]["bones"][bk_hex][1], orig_bone_yaw, places=6)

        # 4. FaceLR channel (`blink_delta`) smooth on Animation Layer 1 + atomic Undo
        w_face = curve_sculpt.pack_curve_sculpt_word(
            editor_wire.CURVE_SCULPT_TARGET_FACE, 0, 4, blink_delta_idx, 0.9,
        )
        _dispatch(app, "scene_curve_sculpt", 10, [w_face, 1, blink_delta_idx, 0.5, 1.5, 2.5, 3.5])
        new_blink = _at_t(app.project.anim_timeline["layers"][0]["pose_keys"], 2.0)["pose"]["face_lr"]["blink_delta"]
        self.assertLess(new_blink, 60)
        self.assertTrue(app.undo())
        self.assertEqual(len(app.project.anim_timeline["layers"][0]["pose_keys"]), 5)
        self.assertEqual(_at_t(app.project.anim_timeline["layers"][0]["pose_keys"], 2.0)["pose"]["face_lr"]["blink_delta"], 60)

        # 5. Locked layer refuses curve sculpt
        _dispatch(app, "scene_anim_layer", 10, [editor_wire.ANIM_LAYER_OP_TOGGLE_LOCK, 1])
        with self.assertRaisesRegex(ValueError, "locked"):
            _dispatch(app, "scene_curve_sculpt", 10, [w_face, 1, blink_delta_idx, 0.5, 1.5, 2.5, 3.5])

    def test_curve_sculpt_sparse_track_autosamples_and_rdp_does_not_insert(self):
        bk_int = rig_pose.bone_key("pelvis")
        bk_hex = rig_pose.key_text(bk_int)
        smile_idx = rig_pose.DETAIL_IDS.index("smile")
        hero = path.PlacedObject(
            library_id="marker", uid=10, name="Grey Talon", kind="character",
            model="models/heroes_staging/archer/archer.vmdl_c",
            position=(0.0, 0.0, 0.0), angles=(0.0, 0.0, 0.0), scale=1.0,
        )
        project = path.Project(
            objects=[hero],
            anim_timeline=anim_timeline.validate({
                "duration_s": 6.0,
                "moves": [
                    {"uid": 10, "time_s": 0.0, "easing": "smooth", "position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0},
                    {"uid": 10, "time_s": 0.4, "easing": "smooth", "position": [50.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0},
                    {"uid": 10, "time_s": 4.0, "easing": "smooth", "position": [100.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0},
                ],
                "layers": [{
                    "layer_id": 1, "uid": 10, "name": "Layer 1", "mode": "additive", "mask": "full",
                    "order": 0, "weight": 1.0, "active": True,
                    "pose_keys": [
                        {"key_id": 1, "time_s": 0.0, "easing": "smooth",
                         "pose": {"bones": {bk_hex: [-60.0, 0.0, 0.0]}, "face": {"smile": 0}}},
                        {"key_id": 2, "time_s": 0.2, "easing": "smooth",
                         "pose": {"bones": {bk_hex: [-55.0, 0.0, 0.0]}, "face": {"smile": 100}}},
                        {"key_id": 3, "time_s": 3.0, "easing": "smooth",
                         "pose": {"bones": {bk_hex: [57.0, 0.0, 0.0]}, "face": {"smile": 0}}},
                    ],
                }],
            }),
        )
        app = _DummyApp(project)

        # 1. Sparse 3-key Layer Bone track: Sculpt [0.2, 0.7, 2.5, 3.0] with Smooth inserts
        #    dense interior samples so the result matches the live dashed preview, leaving t=0.0 untouched.
        w_bone_smooth = curve_sculpt.pack_curve_sculpt_word(
            editor_wire.CURVE_SCULPT_TARGET_BONE, 0, 0, 0, 0.85,
        )
        _dispatch(app, "scene_curve_sculpt", 10, [w_bone_smooth, 1, bk_int, 0.2, 0.7, 2.5, 3.0])
        pkeys = app.project.anim_timeline["layers"][0]["pose_keys"]
        self.assertGreater(len(pkeys), 5)
        self.assertAlmostEqual(pkeys[0]["time_s"], 0.0, places=4)
        self.assertAlmostEqual(pkeys[0]["pose"]["bones"][bk_hex][0], -60.0, places=2)
        self.assertTrue(app.undo())
        self.assertEqual(len(app.project.anim_timeline["layers"][0]["pose_keys"]), 3)

        # 2. Sparse 3-key Layer Face track: Sculpt [0.2, 0.7, 2.5, 3.0] with Jitter inserts samples + undoes cleanly.
        w_face_jitter = curve_sculpt.pack_curve_sculpt_word(
            editor_wire.CURVE_SCULPT_TARGET_FACE, 1, 0, smile_idx, 0.7,
        )
        _dispatch(app, "scene_curve_sculpt", 10, [w_face_jitter, 1, smile_idx, 0.2, 0.7, 2.5, 3.0])
        self.assertGreater(len(app.project.anim_timeline["layers"][0]["pose_keys"]), 5)
        self.assertTrue(app.undo())
        self.assertEqual(len(app.project.anim_timeline["layers"][0]["pose_keys"]), 3)

        # 3. Geodesic RDP (Simplify = filter 2) strictly NEVER inserts extra keys.
        w_bone_rdp = curve_sculpt.pack_curve_sculpt_word(
            editor_wire.CURVE_SCULPT_TARGET_BONE, 2, 0, 0, 2.0,
        )
        _dispatch(app, "scene_curve_sculpt", 10, [w_bone_rdp, 1, bk_int, 0.0, 0.2, 2.8, 3.0])
        self.assertLessEqual(len(app.project.anim_timeline["layers"][0]["pose_keys"]), 3)


if __name__ == "__main__":
    unittest.main()
