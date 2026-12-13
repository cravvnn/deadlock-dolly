"""Offline unit tests for dolly.mocap_retarget (.bvh / .glb / .gltf retargeter)."""
from __future__ import annotations

import base64
import json
import math
from pathlib import Path
import struct
import tempfile
import unittest

from dolly import anim_timeline, mocap_retarget as mr, rig_pose
from dolly.object_model import PlacedObject
from dolly.path import Project

HAZE = "models/heroes_staging/haze/haze.vmdl_c"


def bkey(name: str) -> str:
    return rig_pose.key_text(rig_pose.bone_key(name))


def make_bvh(
    *,
    rot_order: tuple[str, str, str] = ("Zrotation", "Xrotation", "Yrotation"),
    frame_time: float = 1.0 / 30.0,
    frames: list[list[float]],
    hips_name: str = "mixamorig:Hips",
    spine_name: str = "mixamorig:Spine",
    arm_name: str = "mixamorig:LeftArm",
    thigh_name: str = "mixamorig:LeftUpLeg",
    foot_name: str = "mixamorig:LeftFoot",
) -> str:
    r0, r1, r2 = rot_order
    lines = [
        "HIERARCHY",
        f"ROOT {hips_name}",
        "{",
        "  OFFSET 0.0 90.0 0.0",
        f"  CHANNELS 6 Xposition Yposition Zposition {r0} {r1} {r2}",
        f"  JOINT {spine_name}",
        "  {",
        "    OFFSET 0.0 15.0 0.0",
        f"    CHANNELS 3 {r0} {r1} {r2}",
        f"    JOINT {arm_name}",
        "    {",
        "      OFFSET 15.0 20.0 0.0",
        f"      CHANNELS 3 {r0} {r1} {r2}",
        "      End Site",
        "      {",
        "        OFFSET 25.0 0.0 0.0",
        "      }",
        "    }",
        "  }",
        f"  JOINT {thigh_name}",
        "  {",
        "    OFFSET 10.0 -10.0 0.0",
        f"    CHANNELS 3 {r0} {r1} {r2}",
        f"    JOINT {foot_name}",
        "    {",
        "      OFFSET 0.0 -80.0 0.0",
        f"      CHANNELS 3 {r0} {r1} {r2}",
        "      End Site",
        "      {",
        "        OFFSET 0.0 -5.0 10.0",
        "      }",
        "    }",
        "  }",
        "}",
        "MOTION",
        f"Frames: {len(frames)}",
        f"Frame Time: {frame_time:.6f}",
    ]
    for row in frames:
        lines.append(" ".join(f"{v:.5f}" for v in row))
    return "\n".join(lines) + "\n"


def build_synthetic_gltf_and_bin(
    *,
    rest_arm_quat: tuple[float, float, float, float] = (0.0, 0.0, 0.0, 1.0),
    frame_arm_quats: list[tuple[float, float, float, float]],
    times: list[float],
    root_translations: list[tuple[float, float, float]] | None = None,
    interpolation: str = "LINEAR",
) -> tuple[dict, bytes]:
    """Build a valid minimal glTF 2.0 dict + binary buffer for testing GLB and glTF."""
    buf = bytearray()

    def _pack_floats(values: list[float], acc_type: str, count: int) -> tuple[int, dict, dict]:
        while len(buf) % 4:
            buf.append(0)
        offset = len(buf)
        buf.extend(struct.pack(f"<{len(values)}f", *values))
        bv = {"buffer": 0, "byteOffset": offset, "byteLength": len(values) * 4}
        acc = {"bufferView": -1, "componentType": 5126, "count": count, "type": acc_type}
        return offset, bv, acc

    buffer_views: list[dict] = []
    accessors: list[dict] = []

    def add_acc(values: list[float], acc_type: str, count: int) -> int:
        _off, bv, acc = _pack_floats(values, acc_type, count)
        bv_idx = len(buffer_views)
        buffer_views.append(bv)
        acc["bufferView"] = bv_idx
        acc_idx = len(accessors)
        accessors.append(acc)
        return acc_idx

    time_acc = add_acc(times, "SCALAR", len(times))
    arm_flat = [c for q in frame_arm_quats for c in q]
    arm_acc = add_acc(arm_flat, "VEC4", len(frame_arm_quats))

    channels = [
        {"sampler": 0, "target": {"node": 1, "path": "rotation"}},
    ]
    samplers = [
        {"input": time_acc, "interpolation": interpolation, "output": arm_acc},
    ]

    if root_translations is not None:
        trans_flat = [c for p in root_translations for c in p]
        trans_acc = add_acc(trans_flat, "VEC3", len(root_translations))
        samplers.append({"input": time_acc, "interpolation": "LINEAR", "output": trans_acc})
        channels.append({"sampler": 1, "target": {"node": 0, "path": "translation"}})

    gltf = {
        "asset": {"version": "2.0"},
        "nodes": [
            {
                "name": "DEF-hips",
                "translation": [0.0, 1.0, 0.0],
                "rotation": [0.0, 0.0, 0.0, 1.0],
                "children": [1, 2],
            },
            {
                "name": "DEF-upper_arm.L",
                "translation": [0.2, 0.4, 0.0],
                "rotation": list(rest_arm_quat),
            },
            {
                "name": "DEF-foot.L",
                "translation": [0.1, -1.0, 0.0],
                "rotation": [0.0, 0.0, 0.0, 1.0],
            },
        ],
        "skins": [{"joints": [0, 1, 2]}],
        "animations": [{"name": "TestTake", "channels": channels, "samplers": samplers}],
        "buffers": [{"byteLength": len(buf)}],
        "bufferViews": buffer_views,
        "accessors": accessors,
    }
    return gltf, bytes(buf)


def pack_glb(gltf: dict, bin_data: bytes) -> bytes:
    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4:
        json_bytes += b" "
    bin_padded = bytes(bin_data) + (b"\x00" * ((4 - len(bin_data) % 4) % 4))
    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_padded)
    header = struct.pack("<4sII", b"glTF", 2, total_len)
    c_json = struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
    c_bin = struct.pack("<II", len(bin_padded), 0x004E4942) + bin_padded
    return header + c_json + c_bin


class BoneMappingTests(unittest.TestCase):
    def test_mixamo_rokoko_rigify_vrm_and_deadlock_mappings(self):
        cases = {
            # Mixamo
            "mixamorig:Hips": "pelvis",
            "mixamorig1:Spine": "spine_0",
            "mixamorig:Spine1": "spine_1",
            "mixamorig:Spine2": "spine_2",
            "mixamorig:Neck": "neck_0",
            "mixamorig:Head": "head",
            "mixamorig:LeftShoulder": "clavicle_L",
            "mixamorig:LeftArm": "arm_upper_L",
            "mixamorig:LeftForeArm": "arm_lower_L",
            "mixamorig:LeftHand": "hand_L",
            "mixamorig:RightUpLeg": "leg_upper_R",
            "mixamorig:RightLeg": "leg_lower_R",
            "mixamorig:RightFoot": "ankle_R",
            "mixamorig:RightToeBase": "ball_R",
            "mixamorig:LeftHandIndex1": "finger_index_0_L",
            "mixamorig:RightHandPinky3": "finger_pinky_2_R",
            # Rokoko
            "Hip": "pelvis",
            "Chest": "spine_1",
            "UpperChest": "spine_2",
            "LeftUpperArm": "arm_upper_L",
            "LeftLowerArm": "arm_lower_L",
            "LeftThigh": "leg_upper_L",
            "LeftShin": "leg_lower_L",
            "RightToe": "ball_R",
            # Blender Rigify
            "DEF-hips": "pelvis",
            "DEF-spine": "spine_0",
            "DEF-spine.001": "spine_1",
            "DEF-spine.002": "spine_2",
            "DEF-spine.003": "spine_3",
            "DEF-neck": "neck_0",
            "DEF-head": "head",
            "DEF-shoulder.R": "clavicle_R",
            "DEF-upper_arm.L": "arm_upper_L",
            "DEF-forearm.L": "arm_lower_L",
            "DEF-hand.R": "hand_R",
            "DEF-thigh.L": "leg_upper_L",
            "DEF-shin.R": "leg_lower_R",
            "DEF-foot.L": "ankle_L",
            "DEF-toe.L": "ball_L",
            "DEF-f_index.01.L": "finger_index_0_L",
            "DEF-thumb.02.R": "finger_thumb_1_R",
            # VRM
            "leftUpperLeg": "leg_upper_L",
            "rightLowerLeg": "leg_lower_R",
            "leftToes": "ball_L",
            "leftIndexProximal": "finger_index_0_L",
            "rightLittleDistal": "finger_pinky_2_R",
            "J_Bip_L_UpperArm": "arm_upper_L",
            "J_Bip_R_Hand": "hand_R",
            # Direct Deadlock passthrough
            "pelvis": "pelvis",
            "arm_upper_L": "arm_upper_L",
            "ankle_R": "ankle_R",
        }
        for src, expected_dl in cases.items():
            with self.subTest(src=src):
                hit = mr.map_bone_name(src)
                self.assertIsNotNone(hit)
                dl_name, key_hex = hit
                self.assertEqual(dl_name, expected_dl)
                self.assertEqual(key_hex, bkey(expected_dl))

    def test_user_json_bone_overrides_dict_and_file(self):
        joints = ["CustomRoot", "mixamorig:LeftArm", "CustomWing", "IgnoreMe"]
        overrides = {
            "CustomRoot": "pelvis",
            "CustomWing": "arm_upper_R",
            "mixamorig:LeftArm": "",  # explicit unmap
        }
        mapped, bone_keys, unmapped = mr.map_skeleton_bones(joints, bone_overrides=overrides)
        self.assertEqual(mapped, {"CustomRoot": "pelvis", "CustomWing": "arm_upper_R"})
        self.assertEqual(bone_keys["pelvis"], bkey("pelvis"))
        self.assertEqual(bone_keys["arm_upper_R"], bkey("arm_upper_R"))
        self.assertIn("mixamorig:LeftArm", unmapped)
        self.assertIn("IgnoreMe", unmapped)

        with tempfile.TemporaryDirectory() as tmp:
            override_file = Path(tmp) / "bone_map.json"
            override_file.write_text(
                json.dumps({"bone_overrides": overrides}), encoding="utf-8"
            )
            mapped2, _, unmapped2 = mr.map_skeleton_bones(joints, bone_overrides=override_file)
            self.assertEqual(mapped2, mapped)
            self.assertEqual(unmapped2, unmapped)


class QuaternionConventionTests(unittest.TestCase):
    def test_quat_delta_and_dolly_angle_roundtrip(self):
        # Known rest orientation + 30 deg yaw around Y-up (+Y -> Z-up +Z yaw)
        q_rest = mr.quat_axis_angle((1.0, 0.0, 0.0), math.radians(25.0))
        q_local_delta = mr.quat_axis_angle((0.0, 1.0, 0.0), math.radians(30.0))
        q_frame = mr.quat_mul(q_rest, q_local_delta)

        # Zero delta when frame == rest
        zero_angles = mr.quat_to_dolly_angles(mr.yup_quat_to_dolly_zup(mr.quat_delta(q_rest, q_rest)))
        self.assertEqual(zero_angles, [0.0, 0.0, 0.0])

        # Exact +30 deg Dolly yaw
        delta = mr.quat_delta(q_rest, q_frame)
        angles = mr.quat_to_dolly_angles(mr.yup_quat_to_dolly_zup(delta))
        self.assertAlmostEqual(angles[0], 0.0, places=1)
        self.assertAlmostEqual(angles[1], 30.0, places=1)
        self.assertAlmostEqual(angles[2], 0.0, places=1)

        # Round-trip against anim_timeline._angles_quat (mirrors native dolly_rig_pose.cpp)
        test_angles = [22.5, -45.0, 15.0]
        q_expected = anim_timeline._angles_quat(test_angles)
        recovered = mr.quat_to_dolly_angles(q_expected)
        for a, b in zip(test_angles, recovered):
            self.assertAlmostEqual(a, b, places=1)

    def test_bvh_euler_channel_orders(self):
        # Verify ZXY, XYZ, YXZ produce distinct composed quaternions matching right-to-left order
        q_zxy = mr.euler_channels_to_quat([("Zrotation", 30.0), ("Xrotation", 45.0), ("Yrotation", 20.0)])
        q_xyz = mr.euler_channels_to_quat([("Xrotation", 45.0), ("Yrotation", 20.0), ("Zrotation", 30.0)])
        q_yxz = mr.euler_channels_to_quat([("Yrotation", 20.0), ("Xrotation", 45.0), ("Zrotation", 30.0)])
        self.assertNotAlmostEqual(q_zxy[0], q_xyz[0], places=3)
        self.assertNotAlmostEqual(q_zxy[1], q_yxz[1], places=3)
        # Single-axis rotation matches regardless of order
        q_single = mr.euler_channels_to_quat([("Yrotation", 0.0), ("Xrotation", 35.0), ("Zrotation", 0.0)])
        angles = mr.quat_to_dolly_angles(mr.yup_quat_to_dolly_zup(q_single))
        self.assertAlmostEqual(angles[0], 35.0, places=1)  # +X in Y-up -> +Y pitch in Z-up


class BvhParserAndFootLockTests(unittest.TestCase):
    def test_parse_bvh_channel_orders_and_retarget(self):
        # 3 frames at 10 Hz: arm pitches +40 deg (Xrotation in Y-up -> pitch in Z-up)
        for order in (
            ("Zrotation", "Xrotation", "Yrotation"),
            ("Xrotation", "Yrotation", "Zrotation"),
            ("Yrotation", "Xrotation", "Zrotation"),
        ):
            with self.subTest(order=order):
                def _rot_vals(x_deg: float) -> list[float]:
                    return [x_deg if ch == "Xrotation" else 0.0 for ch in order]

                frames = [
                    # hips pos(0,90,0) + rot(0,0,0), spine(0,0,0), arm(x), thigh(0), foot(0)
                    [0.0, 90.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, *_rot_vals(0.0), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
                    [0.0, 90.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, *_rot_vals(40.0), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
                    [0.0, 90.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, *_rot_vals(0.0), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
                ]
                bvh_text = make_bvh(rot_order=order, frame_time=0.1, frames=frames)
                clip = mr.parse_bvh_text(bvh_text)
                self.assertEqual(clip.source_format, "bvh")
                self.assertEqual(len(clip.joints), 5)
                self.assertEqual(len(clip.frames), 3)

                res = mr.retarget_mocap(clip, sample_hz=10.0, foot_lock=True, rdp_tolerance_deg=0.1)
                self.assertEqual(res.mapped_bones["mixamorig:LeftArm"], "arm_upper_L")
                arm_key = bkey("arm_upper_L")
                peak = res.keys[1].pose["bones"][arm_key]
                self.assertAlmostEqual(peak[0], 40.0, places=1)
                self.assertAlmostEqual(peak[1], 0.0, places=1)
                self.assertAlmostEqual(peak[2], 0.0, places=1)

    def test_foot_lock_clamps_penetrating_foot_above_floor(self):
        # Rest hips at Y=90, thigh offset -10, foot offset -80 => rest foot Y = 0.0 (Z=0.0).
        # Frame 1 dips hips to Y=78 => raw foot Z = -12.0 (penetrates floor_z=0.0).
        frames = [
            [0.0, 90.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
            [0.0, 78.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
            [0.0, 95.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
        ]
        clip = mr.parse_bvh_text(make_bvh(frame_time=0.2, frames=frames))

        locked = mr.retarget_mocap(clip, sample_hz=5.0, foot_lock=True, floor_z=0.0, rdp_tolerance_deg=0.0)
        self.assertAlmostEqual(locked.keys[1].foot_z_before, -12.0, places=3)
        self.assertGreaterEqual(locked.keys[1].foot_z_after, 0.0)
        # Raw root_pos Z delta was -12.0, clamped lift +12.0 => net root_pos Z = 0.0 (omitted)
        self.assertAlmostEqual(locked.keys[1].pose.get("root_pos", [0, 0, 0])[2], 0.0, places=3)
        # Frame 2 (Y=95, foot Z=+5) stays unclamped at +5
        self.assertAlmostEqual(locked.keys[2].pose["root_pos"][2], 5.0, places=3)

        unlocked = mr.retarget_mocap(clip, sample_hz=5.0, foot_lock=False, floor_z=0.0, rdp_tolerance_deg=0.0)
        self.assertAlmostEqual(unlocked.keys[1].pose["root_pos"][2], -12.0, places=3)
        self.assertAlmostEqual(unlocked.keys[1].foot_z_after, -12.0, places=3)


class GlbAndGltfParserTests(unittest.TestCase):
    def test_glb_rest_pose_delta_and_rigify_mapping(self):
        # Node rest rotation is +20 deg around +Y; frame 1 adds +35 deg around +Y (total 55 deg).
        # Delta must be +35 deg yaw in Dolly, NOT 55 deg!
        q_rest = mr.quat_axis_angle((0.0, 1.0, 0.0), math.radians(20.0))
        q_f1 = mr.quat_axis_angle((0.0, 1.0, 0.0), math.radians(55.0))
        gltf, bin_data = build_synthetic_gltf_and_bin(
            rest_arm_quat=q_rest,
            frame_arm_quats=[q_rest, q_f1, q_rest],
            times=[0.0, 0.5, 1.0],
            root_translations=[(0.0, 1.0, 0.0), (0.0, 0.85, 0.0), (0.0, 1.0, 0.0)],
        )
        glb_bytes = pack_glb(gltf, bin_data)
        clip = mr.parse_glb_bytes(glb_bytes, source_name="rigify_take.glb")
        self.assertEqual(clip.source_format, "glb")
        self.assertAlmostEqual(clip.duration_s, 1.0, places=4)

        res = mr.retarget_mocap(clip, sample_hz=4.0, foot_lock=True, floor_z=0.0, rdp_tolerance_deg=0.1)
        self.assertEqual(res.mapped_bones["DEF-hips"], "pelvis")
        self.assertEqual(res.mapped_bones["DEF-upper_arm.L"], "arm_upper_L")
        self.assertEqual(res.mapped_bones["DEF-foot.L"], "ankle_L")

        # Frame 0 matches rest pose -> zero delta for arm
        arm_k = bkey("arm_upper_L")
        self.assertNotIn(arm_k, res.keys[0].pose.get("bones", {}))
        # Midpoint t=0.5 has +35 deg yaw delta
        mid_key = min(res.keys, key=lambda k: abs(k.time_s - 0.5))
        self.assertAlmostEqual(mid_key.pose["bones"][arm_k][1], 35.0, places=1)
        # Foot dipped to -0.15 -> foot_lock clamped it >= 0.0
        self.assertGreaterEqual(mid_key.foot_z_after, 0.0)

    def test_standalone_gltf_data_uri_and_external_bin(self):
        q_rest = (0.0, 0.0, 0.0, 1.0)
        q_f1 = mr.quat_axis_angle((1.0, 0.0, 0.0), math.radians(45.0))
        gltf, bin_data = build_synthetic_gltf_and_bin(
            rest_arm_quat=q_rest,
            frame_arm_quats=[q_rest, q_f1],
            times=[0.0, 0.5],
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # 1. Embedded data URI
            gltf_uri = json.loads(json.dumps(gltf))
            b64 = base64.b64encode(bin_data).decode("ascii")
            gltf_uri["buffers"][0]["uri"] = f"data:application/octet-stream;base64,{b64}"
            uri_path = root / "embedded.gltf"
            uri_path.write_text(json.dumps(gltf_uri), encoding="utf-8")
            clip_uri = mr.load_mocap(uri_path)
            self.assertEqual(clip_uri.source_format, "gltf")
            res_uri = mr.retarget_mocap(clip_uri, sample_hz=4.0, rdp_tolerance_deg=0.1)
            self.assertAlmostEqual(res_uri.keys[-1].pose["bones"][bkey("arm_upper_L")][0], 45.0, places=1)

            # 2. External .bin file
            bin_path = root / "anim.bin"
            bin_path.write_bytes(bin_data)
            gltf_ext = json.loads(json.dumps(gltf))
            gltf_ext["buffers"][0]["uri"] = "anim.bin"
            ext_path = root / "external.gltf"
            ext_path.write_text(json.dumps(gltf_ext), encoding="utf-8")
            clip_ext = mr.load_mocap(ext_path)
            res_ext = mr.retarget_mocap(clip_ext, sample_hz=4.0, rdp_tolerance_deg=0.1)
            self.assertAlmostEqual(res_ext.keys[-1].pose["bones"][bkey("arm_upper_L")][0], 45.0, places=1)

            # 3. Path traversal in external URI must be rejected
            gltf_bad = json.loads(json.dumps(gltf))
            gltf_bad["buffers"][0]["uri"] = "../secret.bin"
            bad_path = root / "bad.gltf"
            bad_path.write_text(json.dumps(gltf_bad), encoding="utf-8")
            with self.assertRaises(ValueError):
                mr.load_mocap(bad_path)

    def test_gltf_cubicspline_interpolation(self):
        q0 = (0.0, 0.0, 0.0, 1.0)
        q1 = mr.quat_axis_angle((0.0, 0.0, 1.0), math.radians(60.0))
        zero = (0.0, 0.0, 0.0, 0.0)
        # CUBICSPLINE packs [in_tangent, value, out_tangent] per keyframe
        gltf, bin_data = build_synthetic_gltf_and_bin(
            rest_arm_quat=q0,
            frame_arm_quats=[zero, q0, zero, zero, q1, zero],
            times=[0.0, 0.5],
            interpolation="CUBICSPLINE",
        )
        clip = mr.parse_glb_bytes(pack_glb(gltf, bin_data))
        res = mr.retarget_mocap(clip, sample_hz=4.0, rdp_tolerance_deg=0.1)
        # +Z in Y-up -> +X roll in Z-up
        self.assertAlmostEqual(res.keys[-1].pose["bones"][bkey("arm_upper_L")][2], 60.0, places=1)


class TimelineBudgetAndStageImportTests(unittest.TestCase):
    def _make_dense_multi_bone_bvh(self, num_frames: int = 200, frame_time: float = 0.05) -> str:
        """Build a 24-bone Mixamo BVH with sinusoidal motion across 200 frames (>4800 raw rows)."""
        joints = [
            "mixamorig:Hips", "mixamorig:Spine", "mixamorig:Spine1", "mixamorig:Spine2",
            "mixamorig:Neck", "mixamorig:Head",
            "mixamorig:LeftShoulder", "mixamorig:LeftArm", "mixamorig:LeftForeArm", "mixamorig:LeftHand",
            "mixamorig:RightShoulder", "mixamorig:RightArm", "mixamorig:RightForeArm", "mixamorig:RightHand",
            "mixamorig:LeftUpLeg", "mixamorig:LeftLeg", "mixamorig:LeftFoot", "mixamorig:LeftToeBase",
            "mixamorig:RightUpLeg", "mixamorig:RightLeg", "mixamorig:RightFoot", "mixamorig:RightToeBase",
            "mixamorig:LeftHandIndex1", "mixamorig:RightHandIndex1",
        ]
        lines = [
            "HIERARCHY",
            f"ROOT {joints[0]}",
            "{",
            "  OFFSET 0 90 0",
            "  CHANNELS 6 Xposition Yposition Zposition Zrotation Xrotation Yrotation",
        ]
        for j in joints[1:]:
            lines.extend([
                f"  JOINT {j}",
                "  {",
                "    OFFSET 0 5 0",
                "    CHANNELS 3 Zrotation Xrotation Yrotation",
                "    End Site { OFFSET 0 1 0 }",
                "  }",
            ])
        lines.extend([
            "}",
            "MOTION",
            f"Frames: {num_frames}",
            f"Frame Time: {frame_time:.6f}",
        ])
        for f in range(num_frames):
            t = f * frame_time
            row = [0.0, 90.0, 0.0]
            for j_idx in range(len(joints)):
                phase = t * 2.5 + j_idx * 0.3
                row.extend([
                    math.sin(phase) * 25.0,
                    math.cos(phase * 1.3) * 30.0,
                    math.sin(phase * 0.7) * 15.0,
                ])
            lines.append(" ".join(f"{v:.3f}" for v in row))
        return "\n".join(lines) + "\n"

    def test_import_mocap_respects_anim_timeline_budgets_and_does_not_mutate_project(self):
        hero_a = PlacedObject(library_id="stock_prop", model=HAZE, kind="prop", name="Haze", uid=7)
        hero_b = PlacedObject(library_id="stock_prop", model=HAZE, kind="prop", name="Abrams", uid=9)
        # Pre-populate hero_b with 20 pose keys (each 10 bones = 200 rows)
        existing_tl: dict = {}
        for i in range(20):
            bones = {bkey(f"finger_index_{i % 3}_L"): [float(i + 1), 0.0, 0.0]}
            for b_idx in range(9):
                bones[bkey(f"spine_{b_idx % 4}")] = [float((i + b_idx) % 20 + 1), 0.0, 0.0]
            existing_tl, _ = anim_timeline.capture_pose(
                existing_tl, 9, round(i * 0.2, 2), {"bones": bones}
            )
        project = Project(name="MocapStage", objects=[hero_a, hero_b], anim_timeline=existing_tl)
        original_snapshot = json.dumps(project.anim_timeline, sort_keys=True)

        with tempfile.TemporaryDirectory() as tmp:
            bvh_path = Path(tmp) / "dense_mixamo.bvh"
            bvh_path.write_text(self._make_dense_multi_bone_bvh(num_frames=200, frame_time=0.05),
                                encoding="utf-8")
            updated_tl = mr.import_mocap_to_stage_project(
                project,
                7,
                bvh_path,
                start_s=1.0,
                max_duration_s=10.0,
                sample_hz=20.0,
                foot_lock=True,
            )

        # Single-Undo contract: original project must remain untouched
        self.assertEqual(json.dumps(project.anim_timeline, sort_keys=True), original_snapshot)

        # Strict anim_timeline budget compliance
        validated = anim_timeline.validate(updated_tl)
        poses = validated["poses"]
        self.assertLessEqual(len(poses), anim_timeline.MAX_POSE_KEYS)
        total_rows = sum(rig_pose.row_count(k["pose"]) + ("cloth" in k) for k in poses)
        self.assertLessEqual(total_rows, anim_timeline.MAX_POSE_ROWS)

        # Other character's keys are untouched
        hero_b_keys = [k for k in poses if k["uid"] == 9]
        self.assertEqual(len(hero_b_keys), 20)

        # Imported character's keys start at >= 1.0s and fit inside duration_s
        hero_a_keys = [k for k in poses if k["uid"] == 7]
        self.assertGreaterEqual(len(hero_a_keys), 2)
        self.assertAlmostEqual(min(k["time_s"] for k in hero_a_keys), 1.0, places=3)
        self.assertLessEqual(max(k["time_s"] for k in hero_a_keys), validated["duration_s"])

        # DLYANM01 binary pack + unpack round-trips without error
        packed = anim_timeline.pack(2, validated, project.objects)
        unpacked = anim_timeline.unpack(packed)
        self.assertIsNotNone(unpacked)
        self.assertEqual(len(unpacked["timeline"]["poses"]), len(poses))


if __name__ == "__main__":
    unittest.main()
