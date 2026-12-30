"""Drop 7A (C5-1..C5-3) tests: Animation Layers (DLYLAY01), Dense Streams
(DLYDNS01), v33 `.dolly.json` roundtrip, CNmBodyGroupEvent/CNmClothEvent,
Replay-Lift v2, Blender export evaluation, dispatch ops + Undo/Redo,
active-layer routing, and Collab CRDT per-key_id merge."""
from __future__ import annotations

import copy
import unittest

from dolly import (
    anim_layers,
    anim_timeline,
    blender_export,
    collab_crdt,
    collab_protocol,
    dense_anim,
    editor_dispatch,
    editor_wire,
    path,
    replay_to_stage,
    rig_pose,
    vpk_clip_events,
)
from dolly.shot_history import ShotHistory


class _StatusVar:
    def __init__(self):
        self.value = ""

    def set(self, text: str):
        self.value = text

    def get(self) -> str:
        return self.value


class _DummyApp:
    """Minimal harness exercising editor_dispatch + ShotHistory without Tk."""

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


def _make_stage_app(*, uid: int = 10) -> _DummyApp:
    hero = path.PlacedObject(
        library_id="marker",
        uid=uid,
        name="Haze",
        kind="prop",
        model="models/heroes_staging/haze/haze.vmdl_c",
        position=(0.0, 0.0, 0.0),
        angles=(0.0, 0.0, 0.0),
        scale=1.0,
    )
    project = path.Project(
        keyframes=[
            path.Keyframe(time=0.0, x=0.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0, fov=90.0),
            path.Keyframe(time=2.0, x=100.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0, fov=90.0),
        ],
        objects=[hero],
    )
    return _DummyApp(project)


def _dispatch(app: _DummyApp, action: str, value: float, pose: list[float]):
    def _pub():
        app.published += 1

    ev = {"action": action, "value": value, "pose": list(pose) + [0.0] * max(0, 7 - len(pose))}
    editor_dispatch.dispatch(app, ev, bridge=None, publish=_pub)


class AnimLayersTests(unittest.TestCase):
    def test_dlylay01_pack_unpack_roundtrip(self):
        bk = rig_pose.key_text(rig_pose.bone_key("spine_2"))
        layers = [
            {
                "layer_id": 1,
                "uid": 10,
                "name": "Breathing",
                "mode": "additive",
                "mask": "upper",
                "order": 0,
                "weight": 0.75,
                "active": True,
                "weight_keys": [
                    {"time_s": 0.0, "weight": 0.25, "easing": "linear"},
                    {"time_s": 2.0, "weight": 1.0, "easing": "smooth"},
                ],
                "pose_keys": [
                    {
                        "key_id": 11,
                        "time_s": 0.5,
                        "easing": "smooth",
                        "pose": {"controls": {"head_pitch": 15.0}, "bones": {bk: [10.0, -20.0, 5.0]}},
                    }
                ],
            },
            {
                "layer_id": 2,
                "uid": 10,
                "name": "Face Expr",
                "mode": "override",
                "mask": "face",
                "order": 1,
                "weight": 1.0,
                "muted": True,
                "solo": True,
                "locked": True,
                "pose_keys": [
                    {"key_id": 22, "time_s": 1.0, "easing": "step", "pose": {"face": {"smile": 80}}}
                ],
            },
        ]
        wire = anim_layers.pack(6, layers)
        self.assertEqual(len(wire), anim_layers.PAGE_BYTES)
        decoded = anim_layers.unpack(wire)
        self.assertEqual(decoded["sequence"], 6)
        self.assertEqual(len(decoded["layers"]), 2)
        l0, l1 = decoded["layers"]
        self.assertEqual(l0["name"], "Breathing")
        self.assertEqual(l0["mode"], "additive")
        self.assertEqual(l0["mask"], "upper")
        self.assertIs(l0["active"], True)
        self.assertEqual(l0["pose_keys"][0]["key_id"], 11)
        self.assertAlmostEqual(l0["weight_keys"][0]["weight"], 0.25, delta=1e-3)
        self.assertEqual(l1["mode"], "override")
        self.assertEqual(l1["mask"], "face")
        self.assertTrue(l1.get("muted") and l1.get("solo") and l1.get("locked"))
        self.assertEqual(l1["pose_keys"][0]["pose"]["face"]["smile"], 80)

    def test_evaluate_stack_solo_mute_modes_and_masks(self):
        base = {"controls": {"head_pitch": 10.0, "leg_l_stride": 20.0}, "face": {"smile": 10}}
        l1 = {
            "layer_id": 1, "uid": 10, "name": "OverrideHead", "mode": "override", "mask": "head",
            "order": 0, "weight": 1.0,
            "pose_keys": [{"key_id": 1, "time_s": 0.0, "easing": "linear",
                           "pose": {"controls": {"head_pitch": 30.0, "leg_l_stride": -30.0}}}],
        }
        l2 = {
            "layer_id": 2, "uid": 10, "name": "AddFull", "mode": "additive", "mask": "full",
            "order": 1, "weight": 0.5,
            "pose_keys": [{"key_id": 2, "time_s": 0.0, "easing": "linear",
                           "pose": {"controls": {"head_pitch": 10.0}, "face": {"smile": 40}}}],
        }
        # Head mask blocks leg_l_stride from l1 and overrides face to 0; l2 adds +5 head_pitch and +20 smile.
        res = anim_layers.evaluate_stack([l1, l2], 10, 0.0, base)
        self.assertAlmostEqual(res["controls"]["head_pitch"], 35.0, delta=0.05)
        self.assertAlmostEqual(res["controls"]["leg_l_stride"], 20.0, delta=0.05)
        self.assertEqual(res["face"]["smile"], 20)

        # Solo on l2 excludes l1 => head_pitch = base(10) + 5 = 15
        l2_solo = dict(l2, solo=True)
        res_solo = anim_layers.evaluate_stack([l1, l2_solo], 10, 0.0, base)
        self.assertAlmostEqual(res_solo["controls"]["head_pitch"], 15.0, delta=0.05)

        # Muted solo on l2 does NOT activate solo => l1 applies cleanly (head_pitch = 30)
        l2_muted_solo = dict(l2_solo, muted=True)
        res_ms = anim_layers.evaluate_stack([l1, l2_muted_solo], 10, 0.0, base)
        self.assertAlmostEqual(res_ms["controls"]["head_pitch"], 30.0, delta=0.05)

        # Verify all 6 masks behave cleanly.
        for mask_name in anim_layers.LAYER_MASKS:
            lm = {
                "layer_id": 3, "uid": 10, "name": mask_name, "mode": "override", "mask": mask_name,
                "order": 0, "weight": 1.0,
                "pose_keys": [{"key_id": 1, "time_s": 0.0, "easing": "linear",
                               "pose": {"controls": {"head_pitch": 25.0, "arm_l_raise": 40.0, "leg_l_stride": 35.0},
                                        "face": {"smile": 50}, "hands": {"curl_l": 60}}}],
            }
            out = anim_layers.evaluate_stack([lm], 10, 0.0, {})
            if mask_name == "face":
                self.assertNotIn("controls", out)
                self.assertEqual(out["face"]["smile"], 50)
            elif mask_name == "lower":
                self.assertIn("leg_l_stride", out.get("controls", {}))
                self.assertNotIn("head_pitch", out.get("controls", {}))
            elif mask_name == "arms":
                self.assertIn("arm_l_raise", out.get("controls", {}))
                self.assertIn("hands", out)
                self.assertNotIn("head_pitch", out.get("controls", {}))
            elif mask_name == "head":
                self.assertIn("head_pitch", out.get("controls", {}))
                self.assertIn("face", out)
                self.assertNotIn("arm_l_raise", out.get("controls", {}))
            elif mask_name == "upper":
                self.assertIn("head_pitch", out.get("controls", {}))
                self.assertIn("arm_l_raise", out.get("controls", {}))
                self.assertNotIn("leg_l_stride", out.get("controls", {}))
            elif mask_name == "full":
                self.assertIn("head_pitch", out.get("controls", {}))
                self.assertIn("leg_l_stride", out.get("controls", {}))

    def test_bake_down_and_merge_all_equivalence(self):
        base_poses = [
            {"uid": 10, "time_s": 0.0, "easing": "linear", "pose": {"controls": {"head_pitch": 5.0}}},
            {"uid": 10, "time_s": 2.0, "easing": "linear", "pose": {"controls": {"head_pitch": 15.0}}},
        ]
        layers = [
            {
                "layer_id": 1, "uid": 10, "name": "L1", "mode": "additive", "mask": "full",
                "order": 0, "weight": 1.0,
                "pose_keys": [
                    {"key_id": 1, "time_s": 0.0, "easing": "linear", "pose": {"controls": {"head_pitch": 10.0}}},
                    {"key_id": 2, "time_s": 2.0, "easing": "linear", "pose": {"controls": {"head_pitch": 20.0}}},
                ],
            },
            {
                "layer_id": 2, "uid": 10, "name": "L2", "mode": "additive", "mask": "full",
                "order": 1, "weight": 0.5,
                "pose_keys": [
                    {"key_id": 3, "time_s": 1.0, "easing": "linear", "pose": {"controls": {"head_pitch": 12.0}}},
                ],
            },
        ]

        def _eval_total(ls, bp, t):
            base_p = anim_timeline.evaluate_pose({"poses": bp}, 10, t) or {}
            return anim_layers.evaluate_stack(ls, 10, t, base_p)

        before_samples = [_eval_total(layers, base_poses, t) for t in (0.0, 1.0, 2.0)]

        # Bake L2 down into L1
        rem1, bp1 = anim_layers.bake_layer_down(layers, base_poses, 10, 2)
        self.assertEqual(len(rem1), 1)
        for t, expected in zip((0.0, 1.0, 2.0), before_samples):
            got = _eval_total(rem1, bp1, t)
            self.assertAlmostEqual(got["controls"]["head_pitch"], expected["controls"]["head_pitch"], delta=0.1)

        # Merge all to Base
        rem_all, bp_all = anim_layers.merge_all_to_base(layers, base_poses, 10)
        self.assertEqual(rem_all, [])
        for t, expected in zip((0.0, 1.0, 2.0), before_samples):
            got = _eval_total(rem_all, bp_all, t)
            self.assertAlmostEqual(got["controls"]["head_pitch"], expected["controls"]["head_pitch"], delta=0.1)

    def test_vpk_clip_bodygroup_and_cloth_events(self):
        kv3_root = {
            "m_flDuration": 2.0,
            "m_events": [
                {
                    "_class": "CNmBodyGroupEvent",
                    "m_flStartTime": {"m_flValue": 0.25},
                    "m_flDuration": {"m_flValue": 0.5},
                    "m_groupName": "cloak",
                    "m_nGroupValue": 2,
                },
                {
                    "_class": "CNmClothEvent",
                    "m_flStartTime": {"m_flValue": 0.5},
                    "m_flDuration": {"m_flValue": 0.25},
                    "m_bEnabled": True,
                    "m_flStiffness": 0.65,
                    "m_flDamping": 0.35,
                },
            ],
        }
        parsed = vpk_clip_events.parse_clip_events(kv3_root)
        self.assertIsNotNone(parsed)
        self.assertEqual(len(parsed.body_groups), 1)
        self.assertEqual(parsed.body_groups[0].group_name, "cloak")
        self.assertEqual(parsed.body_groups[0].group_value, 2)
        self.assertAlmostEqual(parsed.body_groups[0].time_s, 0.5, places=6)
        self.assertEqual(len(parsed.cloth), 1)
        self.assertIs(parsed.cloth[0].enabled, True)
        self.assertAlmostEqual(parsed.cloth[0].stiffness, 0.65, places=6)
        self.assertAlmostEqual(parsed.cloth[0].damping, 0.35, places=6)

    def test_dense_anim_wire_and_dolly_json_v33_roundtrip(self):
        bk = rig_pose.key_text(rig_pose.bone_key("head"))
        samples = [
            (0.0, {"root_pos": [0.0, 0.0, 0.0], "root_rot": [0.0, 0.0, 0.0], "bones": {bk: [0.0, 0.0, 0.0]}}),
            (0.5, {"root_pos": [10.0, 0.0, 0.0], "root_rot": [0.0, 30.0, 0.0], "bones": {bk: [0.0, 20.0, 0.0]}}),
            (1.0, {"root_pos": [20.0, 0.0, 0.0], "root_rot": [0.0, 60.0, 0.0], "bones": {bk: [0.0, 40.0, 0.0]}}),
        ]
        stream = dense_anim.build_stream_from_poses(10, samples, fps=2.0)
        wire = dense_anim.pack(4, [stream])
        unpacked = dense_anim.unpack(wire)
        self.assertEqual(unpacked["sequence"], 4)
        self.assertEqual(len(unpacked["streams"]), 1)
        mid = dense_anim.sample_pose(unpacked["streams"][0], 0.25)
        self.assertAlmostEqual(mid["root_pos"][0], 5.0, delta=0.05)
        self.assertAlmostEqual(mid["bones"][bk][1], 10.0, delta=0.1)

        # Full .dolly.json v33 roundtrip with both layers & dense_streams.
        app = _make_stage_app(uid=10)
        app.project.anim_timeline = anim_timeline.validate({
            "duration_s": 5.0,
            "loop": True,
            "layers": [
                {"layer_id": 1, "uid": 10, "name": "L1", "mode": "additive", "mask": "full",
                 "order": 0, "weight": 0.8}
            ],
            "dense_streams": [stream],
        })
        raw = app.project.to_dict()
        self.assertEqual(raw["version"], path.ANIM_LAYERS_FORMAT_VERSION)
        self.assertEqual(raw["version"], 33)
        reloaded = path.Project.from_dict(raw)
        self.assertEqual(len(reloaded.anim_timeline["layers"]), 1)
        self.assertEqual(len(reloaded.anim_timeline["dense_streams"]), 1)
        self.assertAlmostEqual(
            dense_anim.sample_pose(reloaded.anim_timeline["dense_streams"][0], 0.5)["bones"][bk][1],
            20.0,
            delta=0.1,
        )

    def test_replay_lift_clean_base_and_optional_dense_and_blender_export(self):
        app = _make_stage_app(uid=10)
        bk = rig_pose.key_text(rig_pose.bone_key("head"))
        strip = replay_to_stage.HeroBoneStrip(
            uid=10,
            hero_name="haze",
            sample_rate_hz=2.0,
            samples=(
                replay_to_stage.BoneStripSample(time_s=0.0, pose_patch={"bones": {bk: [0.0, 10.0, 0.0]}}),
                replay_to_stage.BoneStripSample(time_s=0.5, pose_patch={"bones": {bk: [0.0, 30.0, 0.0]}}),
            ),
        )
        # Default Replay-Lift v2 stays clean on Base (0 extra layers, no dense stream for tiny strip).
        lifted = replay_to_stage.attach_bone_strips_to_stage_project(app.project, [strip])
        self.assertFalse(lifted.anim_timeline.get("layers"))
        self.assertFalse(lifted.anim_timeline.get("dense_streams"))
        self.assertEqual(len(lifted.anim_timeline.get("poses") or []), 2)

        # Explicit dense stream stores into dense_streams with 0 extra layers.
        lifted_dense = replay_to_stage.attach_bone_strips_to_stage_project(
            app.project, [strip], use_dense_stream=True,
        )
        self.assertFalse(lifted_dense.anim_timeline.get("layers"))
        self.assertEqual(len(lifted_dense.anim_timeline.get("dense_streams") or []), 1)

        # Add an additive layer on top and verify blender_export evaluates dense + layer stack!
        tl = copy.deepcopy(lifted_dense.anim_timeline)
        tl["layers"] = [{
            "layer_id": 1, "uid": 10, "name": "AddYaw", "mode": "additive", "mask": "full",
            "order": 0, "weight": 1.0,
            "pose_keys": [{"key_id": 1, "time_s": 0.0, "easing": "linear",
                           "pose": {"bones": {bk: [0.0, 15.0, 0.0]}}}],
        }]
        _root_keys, bone_keys = blender_export._extract_bone_keyframes(lifted_dense.objects[0], tl, fps=2.0)
        self.assertIn(bk, bone_keys)
        # At frame 0 (t=0): dense 10 deg + additive 15 deg = 25 deg yaw -> quat_wxyz matches euler(0, 25, 0)
        q0 = bone_keys[bk][0]["quat_wxyz"]
        exp_q = anim_layers.euler_deg_to_quat(0.0, 25.0, 0.0)  # xyzw
        self.assertAlmostEqual(q0[0], exp_q[3], delta=1e-2)
        self.assertAlmostEqual(q0[3], exp_q[2], delta=1e-2)

    def test_dispatch_all_18_anim_layer_ops_and_undo_redo(self):
        app = _make_stage_app(uid=10)
        ew = editor_wire

        # 0 Add (additive, upper)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_ADD, 0, 1, 1])
        layers = app.project.anim_timeline["layers"]
        self.assertEqual(len(layers), 1)
        self.assertEqual(layers[0]["layer_id"], 1)
        self.assertIs(layers[0]["active"], True)
        self.assertEqual(layers[0]["mode"], "additive")
        self.assertEqual(layers[0]["mask"], "upper")

        # Undo Add -> back to no layers; Redo -> layer 1 returns
        self.assertTrue(app.undo())
        self.assertFalse(app.project.anim_timeline.get("layers"))
        self.assertTrue(app.redo())
        self.assertEqual(len(app.project.anim_timeline["layers"]), 1)

        # 3 SetMode -> override (0), 4 SetMask -> full (0), 5 SetWeight -> 0.6
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_MODE, 1, 0])
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_MASK, 1, 0])
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_WEIGHT, 1, 0.6])
        l1 = app.project.anim_timeline["layers"][0]
        self.assertEqual(l1["mode"], "override")
        self.assertEqual(l1["mask"], "full")
        self.assertAlmostEqual(l1["weight"], 0.6, places=6)

        # 6 ToggleMute, 7 ToggleSolo, 8 ToggleLock (then unlock)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_TOGGLE_MUTE, 1])
        self.assertIs(app.project.anim_timeline["layers"][0].get("muted"), True)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_TOGGLE_MUTE, 1])
        self.assertFalse(app.project.anim_timeline["layers"][0].get("muted"))
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_TOGGLE_SOLO, 1])
        self.assertIs(app.project.anim_timeline["layers"][0].get("solo"), True)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_TOGGLE_SOLO, 1])
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_TOGGLE_LOCK, 1])
        self.assertIs(app.project.anim_timeline["layers"][0].get("locked"), True)
        with self.assertRaisesRegex(ValueError, "locked"):
            _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_KEY_POSE, 1, 0.5, 1])
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_TOGGLE_LOCK, 1])

        # 10 SetWeightKey & 11 DeleteWeightKey
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_WEIGHT_KEY, 1, 1.0, 0.4, 0])
        self.assertEqual(len(app.project.anim_timeline["layers"][0]["weight_keys"]), 1)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_DELETE_WEIGHT_KEY, 1, 1.0])
        self.assertFalse(app.project.anim_timeline["layers"][0].get("weight_keys"))

        # 16 KeyPose & 17 DeletePoseKey
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_KEY_POSE, 1, 0.5, 1])
        self.assertEqual(len(app.project.anim_timeline["layers"][0]["pose_keys"]), 1)
        kid = app.project.anim_timeline["layers"][0]["pose_keys"][0]["key_id"]
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_DELETE_POSE_KEY, 1, kid])
        self.assertFalse(app.project.anim_timeline["layers"][0].get("pose_keys"))

        # 14 Duplicate, 9 MoveOrder, 2 Select Base & Layer, 15 ResetKeys, 12 BakeDown, 13 MergeAll, 1 Delete
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_KEY_POSE, 1, 0.25, 1])
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_DUPLICATE, 1])
        self.assertEqual(len(app.project.anim_timeline["layers"]), 2)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_MOVE_ORDER, 2, -1])
        orders = {l["layer_id"]: l["order"] for l in app.project.anim_timeline["layers"]}
        self.assertLess(orders[2], orders[1])
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SELECT, 0])
        self.assertFalse(any(l.get("active") for l in app.project.anim_timeline["layers"]))
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SELECT, 2])
        self.assertIs(next(l for l in app.project.anim_timeline["layers"] if l["layer_id"] == 2).get("active"), True)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_RESET_KEYS, 2])
        self.assertFalse(next(l for l in app.project.anim_timeline["layers"] if l["layer_id"] == 2).get("pose_keys"))
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_BAKE_DOWN, 1])
        self.assertEqual(len(app.project.anim_timeline["layers"]), 1)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_ADD, 0, 1, 0])
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_DELETE, 3])
        self.assertEqual(len(app.project.anim_timeline["layers"]), 1)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_MERGE_ALL, 0])
        self.assertFalse(app.project.anim_timeline.get("layers"))

    def test_active_layer_routing_for_controls_bones_details_and_face_pins(self):
        app = _make_stage_app(uid=10)
        app._anim_playhead = 1.25
        # Add active additive layer 1 on character uid 10
        _dispatch(app, "scene_anim_layer", 10, [editor_wire.ANIM_LAYER_OP_ADD, 0, 1, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})

        # 1. Control edit routes onto layer 1 instead of Base
        _dispatch(app, "scene_sandbox_rig_control", 0, [0, 18.0])  # head_pitch = 18
        self.assertEqual(app.project.objects[0].rig_pose, {})
        self.assertFalse(app.project.anim_timeline.get("poses"))
        l1 = app.project.anim_timeline["layers"][0]
        self.assertEqual(len(l1["pose_keys"]), 1)
        self.assertAlmostEqual(l1["pose_keys"][0]["time_s"], 1.25, places=6)
        self.assertAlmostEqual(l1["pose_keys"][0]["pose"]["controls"]["head_pitch"], 18.0, places=6)

        # 2. Bone edit routes onto same layer 1 pose key at playhead 1.25
        bk_int = rig_pose.bone_key("head")
        bk_hex = rig_pose.key_text(bk_int)
        _dispatch(app, "scene_sandbox_rig_bone", 0, [bk_int, 5.0, 12.0, -3.0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        l1 = app.project.anim_timeline["layers"][0]
        self.assertEqual(l1["pose_keys"][0]["pose"]["bones"][bk_hex], [5.0, 12.0, -3.0])

        # 3. Detail edit (face group = 1) routes onto layer 1
        # Pack smile (slot 5 in face group: look_at, head_follow, eye_yaw, eye_pitch, blink, smile, brows, jaw) = 60
        low_word = (128) | (128 << 8) | (128 << 16) | (128 << 24)
        high_word = (128) | ((60 + 128) << 8) | (128 << 16) | (128 << 24)
        _dispatch(app, "scene_sandbox_rig_detail", 0, [1, low_word, high_word, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        l1 = app.project.anim_timeline["layers"][0]
        self.assertEqual(l1["pose_keys"][0]["pose"]["face"]["smile"], 60)

        # 4. Face pins edit (Action 270) routes onto layer 1
        smile_idx = rig_pose.DETAIL_IDS.index("smile")
        pair0 = ((smile_idx + 1) & 0xFF) | (((75 + rig_pose.DETAIL_BIAS) & 0xFF) << 8)
        _dispatch(app, "scene_sandbox_rig_face_pins", 0, [pair0, 0, 0, 0, 1, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose, {})
        l1 = app.project.anim_timeline["layers"][0]
        self.assertEqual(l1["pose_keys"][0]["pose"]["face"]["smile"], 75)

        # 5. Locking the active layer blocks rig edits cleanly without mutating Base
        _dispatch(app, "scene_anim_layer", 10, [editor_wire.ANIM_LAYER_OP_TOGGLE_LOCK, 1])
        with self.assertRaisesRegex(ValueError, "locked"):
            _dispatch(app, "scene_sandbox_rig_control", 0, [0, 25.0])
        self.assertEqual(app.project.objects[0].rig_pose, {})

    def test_collab_crdt_anim_layer_per_key_id_merge(self):
        self.assertIn("anim_layer", collab_protocol.ID_NAMESPACES)
        self.assertTrue(collab_protocol.is_valid_key("anim_layer:10:1"))
        self.assertTrue(collab_protocol.is_valid_key("anim_layer:10:1:k:42"))
        self.assertEqual(collab_protocol.timeline_key(3, "anim_layer:10:1:k:42"), "tl:3:layer:10:1:k:42")
        self.assertEqual(collab_protocol.split_timeline_key("tl:3:layer:10:1:k:42"), (3, "anim_layer:10:1:k:42"))

        doc_a = collab_crdt.CollabDocument(collab_crdt.HybridClock(peer_id=1, now_ms=lambda: 1000))
        doc_b = collab_crdt.CollabDocument(collab_crdt.HybridClock(peer_id=2, now_ms=lambda: 1000))

        base_layer = [{
            "layer_id": 1, "uid": 10, "name": "Gestures", "mode": "additive", "mask": "upper",
            "order": 0, "weight": 1.0,
        }]
        init_ops = doc_a.local_update(collab_crdt.layers_to_crdt_map(base_layer))
        doc_b.apply_ops(init_ops)

        # Peer A adds pose key_id=1 at t=0.5 while Peer B concurrently adds pose key_id=2 at t=1.5.
        layers_a = copy.deepcopy(base_layer)
        layers_a[0]["pose_keys"] = [{"key_id": 1, "time_s": 0.5, "easing": "smooth",
                                     "pose": {"controls": {"head_pitch": 15.0}}}]
        layers_b = copy.deepcopy(base_layer)
        layers_b[0]["pose_keys"] = [{"key_id": 2, "time_s": 1.5, "easing": "smooth",
                                     "pose": {"controls": {"head_yaw": -20.0}}}]

        ops_a = doc_a.local_update(collab_crdt.layers_to_crdt_map(layers_a))
        ops_b = doc_b.local_update(collab_crdt.layers_to_crdt_map(layers_b))

        # Exchange in opposite orders -> identical converged state with BOTH keys preserved!
        doc_a.apply_ops(ops_b)
        doc_b.apply_ops(ops_a)
        self.assertEqual(doc_a.digest(), doc_b.digest())

        merged = collab_crdt.crdt_map_to_layers(doc_a.materialize_stage_state()["anim_layers"])
        self.assertEqual(len(merged), 1)
        pkeys = merged[0]["pose_keys"]
        self.assertEqual([k["key_id"] for k in pkeys], [1, 2])
        self.assertAlmostEqual(pkeys[0]["pose"]["controls"]["head_pitch"], 15.0, places=6)
        self.assertAlmostEqual(pkeys[1]["pose"]["controls"]["head_yaw"], -20.0, places=6)

    def test_pose_key_retime_easing_face_bone_and_active_key_pose_routing(self):
        app = _make_stage_app(uid=10)
        ew = editor_wire
        bk_int = rig_pose.bone_key("pelvis")
        bk_hex = rig_pose.key_text(bk_int)
        smile_idx = rig_pose.DETAIL_IDS.index("smile")
        blink_delta_idx = rig_pose.DETAIL_IDS.index("blink_delta")

        # Add Base pose key first while no layer is active
        _dispatch(app, "scene_anim_pose_key", 0, [0, 0.5, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.anim_timeline["poses"]), 1)

        # Edit Base pose key bone directly via ANIM_LAYER_OP_SET_POSE_KEY_BONE with layer_id=0
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_POSE_KEY_BONE, 0, 0, bk_int, 15.0, -25.0, 5.0])
        self.assertEqual(app.project.anim_timeline["poses"][0]["pose"]["bones"][bk_hex], [15.0, -25.0, 5.0])

        # Add Layer 1 (becomes active) and test + Key Pose (`scene_anim_pose_key` op 0) routing to Layer 1!
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_ADD, 0, 1, 0])
        _dispatch(app, "scene_anim_pose_key", 0, [0, 1.0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.anim_timeline["poses"]), 1)  # Base untouched!
        pkeys = app.project.anim_timeline["layers"][0]["pose_keys"]
        self.assertEqual(len(pkeys), 1)
        kid = pkeys[0]["key_id"]
        self.assertAlmostEqual(pkeys[0]["time_s"], 1.0, places=4)

        # Op 18: Retime layer pose key
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_RETIME_POSE_KEY, 1, kid, 2.25, 0, 0, 0])
        self.assertAlmostEqual(app.project.anim_timeline["layers"][0]["pose_keys"][0]["time_s"], 2.25, places=4)

        # Op 19: Set layer pose key easing (0=linear, 1=smooth, 2=step)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_POSE_KEY_EASING, 1, kid, 2])
        self.assertEqual(app.project.anim_timeline["layers"][0]["pose_keys"][0]["easing"], "step")

        # Op 20: Edit Face & FaceLR + retime on layer pose key
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_POSE_KEY_FACE, 1, kid, smile_idx, 85.0, 1, 2.5])
        pk = app.project.anim_timeline["layers"][0]["pose_keys"][0]
        self.assertEqual(pk["pose"]["face"]["smile"], 85)
        self.assertAlmostEqual(pk["time_s"], 2.5, places=4)
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_POSE_KEY_FACE, 1, kid, blink_delta_idx, 40.0, 0, 0.0])
        self.assertEqual(app.project.anim_timeline["layers"][0]["pose_keys"][0]["pose"]["face_lr"]["blink_delta"], 40)

        # Op 21: Edit Bone Euler on layer pose key
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_SET_POSE_KEY_BONE, 1, kid, bk_int, 42.5, -10.0, 3.0])
        self.assertEqual(app.project.anim_timeline["layers"][0]["pose_keys"][0]["pose"]["bones"][bk_hex], [42.5, -10.0, 3.0])

        # Locked layer blocks + Key Pose routing and layer key edits
        _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_TOGGLE_LOCK, 1])
        with self.assertRaisesRegex(ValueError, "locked"):
            _dispatch(app, "scene_anim_pose_key", 0, [0, 3.0, 0, 0, 0, 0, 0])
        with self.assertRaisesRegex(ValueError, "locked"):
            _dispatch(app, "scene_anim_layer", 10, [ew.ANIM_LAYER_OP_RETIME_POSE_KEY, 1, kid, 3.0])

    def test_dense_stream_retime_and_delete_ops_with_undo_redo(self):
        app = _make_stage_app(uid=10)
        bk = rig_pose.key_text(rig_pose.bone_key("head"))
        stream = dense_anim.build_stream_from_poses(
            10,
            [(0.5, {"bones": {bk: [0.0, 10.0, 0.0]}}), (1.5, {"bones": {bk: [0.0, 30.0, 0.0]}})],
            fps=10.0,
        )
        app.project.anim_timeline = anim_timeline.validate({"duration_s": 8.0, "dense_streams": [stream]})
        app.shot_history = ShotHistory(app.project)

        # Op 5: Retime dense stream for actor uid=10 to 2.25 s.
        _dispatch(app, "scene_anim_timeline", 10, [5, 2.25, 0, 0, 0, 0, 0])
        self.assertAlmostEqual(app.project.anim_timeline["dense_streams"][0]["start_s"], 2.25, places=4)

        # Op 4: Delete dense stream for actor uid=10.
        _dispatch(app, "scene_anim_timeline", 10, [4, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.anim_timeline.get("dense_streams"))

        # Undo restores deleted dense stream at 2.25 s; second Undo restores 0.5 s; Redo deletes again.
        self.assertTrue(app.undo())
        self.assertEqual(len(app.project.anim_timeline["dense_streams"]), 1)
        self.assertAlmostEqual(app.project.anim_timeline["dense_streams"][0]["start_s"], 2.25, places=4)
        self.assertTrue(app.undo())
        self.assertAlmostEqual(app.project.anim_timeline["dense_streams"][0]["start_s"], 0.5, places=4)
        self.assertTrue(app.redo())
        self.assertTrue(app.redo())
        self.assertFalse(app.project.anim_timeline.get("dense_streams"))


if __name__ == "__main__":
    unittest.main()
