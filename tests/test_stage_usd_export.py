"""Unit tests for the pure-stdlib Full-Scene Stage USD (.usda) exporter."""
from __future__ import annotations

import re
import tempfile
import unittest
from pathlib import Path

from dolly import anim_timeline, camera_export, rig_pose, stage_usd_export
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project


def _balanced_delimiters(text: str) -> bool:
    """Verify {}, (), [] are balanced outside quoted strings."""
    stack: list[str] = []
    pairs = {"}": "{", ")": "(", "]": "["}
    in_string = False
    escaped = False
    for ch in text:
        if in_string:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == '"':
                in_string = False
            continue
        if ch == '"':
            in_string = True
        elif ch in "{([":
            stack.append(ch)
        elif ch in "})]":
            if not stack or stack[-1] != pairs[ch]:
                return False
            stack.pop()
    return not in_string and not stack


def _make_base_project() -> Project:
    return Project(
        name="Midtown Showdown",
        keyframes=[
            Keyframe(time=0.0, x=100.0, y=200.0, z=64.0, pitch=-5.0, yaw=30.0, roll=0.0, lens_scale=0.6),
            Keyframe(time=1.0, x=220.0, y=240.0, z=80.0, pitch=-2.0, yaw=45.0, roll=3.0, lens_scale=0.9),
        ],
    )


class TestStageUsdExport(unittest.TestCase):
    def test_header_metadata_and_balanced_braces(self) -> None:
        project = _make_base_project()
        usda, warnings = stage_usd_export.build_stage_usd(
            project, 24.0, width=1920, height=1080, map_name="dl_midtown",
        )
        self.assertEqual(warnings, ["Camera sampled from authored keys, not a recorded view."])
        self.assertTrue(usda.startswith("#usda 1.0\n"))
        self.assertTrue(_balanced_delimiters(usda))
        self.assertIn('upAxis = "Z"', usda)
        self.assertIn("metersPerUnit = 0.0254", usda)
        self.assertIn("framesPerSecond = 24", usda)
        self.assertIn("timeCodesPerSecond = 24", usda)
        self.assertIn("startTimeCode = 0", usda)
        self.assertIn("endTimeCode = 24", usda)
        self.assertIn('string exporter = "deadlock-dolly-stage-usd"', usda)
        self.assertIn('string mapName = "dl_midtown"', usda)
        self.assertIn('string shot = "Midtown Showdown"', usda)

    def test_camera_calibration_parity_with_camera_export(self) -> None:
        project = _make_base_project()
        cam_usda, cam_warnings = camera_export.build_usda(project, 24.0, width=1920, height=1080)
        stage_usda, stage_warnings = stage_usd_export.build_stage_usd(
            project, 24.0, width=1920, height=1080,
        )
        self.assertEqual(stage_warnings, cam_warnings)

        # Extract the Camera prim block from both outputs and compare verbatim.
        cam_match = re.search(r'    def Camera "Camera"\n    \{.*?\n    \}', cam_usda, re.S)
        stage_match = re.search(r'    def Camera "Camera"\n    \{.*?\n    \}', stage_usda, re.S)
        self.assertIsNotNone(cam_match)
        self.assertIsNotNone(stage_match)
        self.assertEqual(stage_match.group(0), cam_match.group(0))

    def test_all_usdlux_light_types_static_and_animated(self) -> None:
        project = _make_base_project()
        project.objects = [
            PlacedObject(
                library_id="omni_light", kind="light", light_type="omni",
                name="Key Omni", uid=10, position=[150.0, 210.0, 120.0],
                angles=[0.0, 0.0, 0.0], color=[1.0, 0.9, 0.7], intensity=5.0,
                radius=800.0, softness=0.25, luminaire_scale=1.5,
            ),
            PlacedObject(
                library_id="spot_light", kind="light", light_type="spot",
                name="Hero Spot", uid=11, position=[180.0, 260.0, 180.0],
                angles=[35.0, -45.0, 0.0], color=[0.8, 0.9, 1.0], intensity=8.0,
                inner_cone=18.0, outer_cone=40.0, softness=0.2,
            ),
            PlacedObject(
                library_id="barn_light", kind="light", light_type="barn",
                name="Soft Barn", uid=12, position=[90.0, 140.0, 150.0],
                angles=[20.0, 60.0, 0.0], color=[1.0, 0.8, 0.6], intensity=4.0,
                scale=2.0, luminaire_scale=1.2,
            ),
            PlacedObject(
                library_id="directional_light", kind="light", light_type="directional",
                name="Midtown Sun", uid=13, position=[100.0, 200.0, 500.0],
                angles=[50.0, 120.0, 0.0], color=[1.0, 0.96, 0.88], intensity=2.5,
                softness=0.1,
            ),
        ]
        # Animate the spot light with move keys.
        project.anim_timeline = anim_timeline.validate({
            "duration_s": 2.0,
            "moves": [
                {
                    "uid": 11, "time_s": 0.0, "easing": "linear",
                    "position": [180.0, 260.0, 180.0], "angles": [35.0, -45.0, 0.0],
                    "scale": 1.0, "visible": True, "intensity": 8.0,
                    "color": [0.8, 0.9, 1.0], "radius": 640.0,
                    "inner_cone": 18.0, "outer_cone": 40.0, "softness": 0.2,
                },
                {
                    "uid": 11, "time_s": 1.0, "easing": "linear",
                    "position": [240.0, 300.0, 200.0], "angles": [40.0, -15.0, 0.0],
                    "scale": 1.0, "visible": False, "intensity": 12.0,
                    "color": [1.0, 0.5, 0.2], "radius": 640.0,
                    "inner_cone": 10.0, "outer_cone": 55.0, "softness": 0.5,
                },
            ],
        })

        usda, _ = stage_usd_export.build_stage_usd(project, 10.0, map_name="dl_midtown")
        self.assertTrue(_balanced_delimiters(usda))
        self.assertIn('def Xform "Lights"', usda)
        self.assertIn('def SphereLight "Key_Omni"', usda)
        self.assertIn('def SphereLight "Hero_Spot"', usda)
        self.assertIn('prepend apiSchemas = ["ShapingAPI"]', usda)
        self.assertIn("float inputs:shaping:cone:angle.timeSamples =", usda)
        self.assertIn("float inputs:shaping:cone:softness.timeSamples =", usda)
        self.assertIn("float inputs:intensity.timeSamples =", usda)
        self.assertIn("color3f inputs:color.timeSamples =", usda)
        self.assertIn("token visibility.timeSamples =", usda)
        self.assertIn('def RectLight "Soft_Barn"', usda)
        self.assertIn("float inputs:width =", usda)
        self.assertIn("float inputs:height =", usda)
        self.assertIn('def DistantLight "Midtown_Sun"', usda)
        self.assertIn("float inputs:angle =", usda)

    def test_vpk_custom_data_annotations_and_zero_embedded_geometry(self) -> None:
        project = _make_base_project()
        project.objects = [
            PlacedObject(
                library_id="stock_prop", kind="prop", name="Newsstand", uid=21,
                model="models/props_street/newsstand_01.vmdl_c",
                position=[130.0, 210.0, 0.0], angles=[0.0, 90.0, 0.0], scale=1.25,
            ),
            PlacedObject(
                library_id="stock_prop", kind="prop", name="Abrams", uid=22,
                model="models/heroes_wip/abrams/abrams.vmdl_c",
                position=[140.0, 220.0, 0.0], angles=[0.0, 180.0, 0.0], scale=1.0,
                rig_pose={"preset": "idle", "controls": {"head_yaw": 20.0}},
            ),
        ]
        project.anim_timeline = anim_timeline.validate({
            "duration_s": 2.0,
            "moves": [
                {"uid": 21, "time_s": 0.0, "easing": "linear",
                 "position": [130.0, 210.0, 0.0], "angles": [0.0, 90.0, 0.0], "scale": 1.0},
                {"uid": 21, "time_s": 1.0, "easing": "linear",
                 "position": [180.0, 210.0, 10.0], "angles": [0.0, 180.0, 0.0], "scale": 1.5},
            ],
        })

        usda, _ = stage_usd_export.build_stage_usd(project, 10.0, map_name="dl_midtown")
        self.assertTrue(_balanced_delimiters(usda))
        # VPK customData annotations present
        self.assertIn('string vpkModelPath = "models/props_street/newsstand_01.vmdl_c"', usda)
        self.assertIn("int dollyUid = 21", usda)
        self.assertIn('string mapName = "dl_midtown"', usda)
        self.assertIn('string vpkModelPath = "models/heroes_wip/abrams/abrams.vmdl_c"', usda)
        self.assertIn("int dollyUid = 22", usda)
        self.assertIn('string heroId = "abrams"', usda)
        # Animated Move track on prop
        self.assertIn('def Xform "Newsstand"', usda)
        self.assertIn("double3 xformOp:translate.timeSamples =", usda)
        self.assertIn("float3 xformOp:scale.timeSamples =", usda)
        # Zero embedded Valve mesh geometry
        self.assertNotIn("def Mesh", usda)
        self.assertNotIn("faceVertexIndices", usda)
        self.assertNotIn("point3f[] points", usda)

    def test_usdskel_rig_and_keyframed_pose_animation(self) -> None:
        project = _make_base_project()
        custom_bone = rig_pose.key_text(rig_pose.bone_key("bip_jaw"))
        project.objects = [
            PlacedObject(
                library_id="stock_prop", kind="prop", name="Haze", uid=31,
                model="models/heroes_wip/haze/haze.vmdl_c",
                position=[100.0, 200.0, 0.0], angles=[0.0, 0.0, 0.0], scale=1.0,
                rig_pose={
                    "preset": "idle",
                    "controls": {"head_yaw": 15.0, "elbow_l": 45.0},
                    "bones": {custom_bone: [10.0, 0.0, 0.0]},
                },
            ),
        ]
        project.anim_timeline = anim_timeline.validate({
            "duration_s": 2.0,
            "poses": [
                {
                    "uid": 31, "time_s": 0.0, "easing": "linear",
                    "pose": {
                        "controls": {"head_yaw": -20.0},
                        "root_pos": [0.0, 0.0, 0.0],
                        "bones": {custom_bone: [0.0, 0.0, 0.0]},
                    },
                },
                {
                    "uid": 31, "time_s": 1.0, "easing": "linear",
                    "pose": {
                        "controls": {"head_yaw": 40.0},
                        "root_pos": [0.0, 0.0, 12.0],
                        "bones": {custom_bone: [25.0, 0.0, 0.0]},
                    },
                },
            ],
        })

        usda, _ = stage_usd_export.build_stage_usd(project, 10.0, map_name="dl_hideout")
        self.assertTrue(_balanced_delimiters(usda))
        self.assertIn('def Xform "Actors"', usda)
        self.assertIn('def SkelRoot "Rig"', usda)
        self.assertIn('def Skeleton "Skeleton"', usda)
        self.assertIn('prepend apiSchemas = ["SkelBindingAPI"]', usda)
        self.assertIn("rel skel:animationSource = </Dolly/Actors/Haze/Rig/Anim>", usda)
        self.assertIn('def SkelAnimation "Anim"', usda)
        self.assertIn(f'"root/bone_{custom_bone}"', usda)
        self.assertIn('"root/pelvis/spine/chest/head"', usda)
        self.assertIn("uniform matrix4d[] bindTransforms =", usda)
        self.assertIn("uniform matrix4d[] restTransforms =", usda)
        self.assertIn("float3[] translations.timeSamples =", usda)
        self.assertIn("quatf[] rotations.timeSamples =", usda)
        # Verify root_pos z=12 appears on final frame (frame 10)
        self.assertIn("10: [(0, 0, 12),", usda)

    def test_static_usdskel_and_ortho_light(self) -> None:
        project = _make_base_project()
        project.objects = [
            PlacedObject(
                library_id="ortho_light", kind="light", light_type="ortho",
                name="Fill Ortho", uid=40, position=[120.0, 180.0, 140.0],
                angles=[15.0, 45.0, 0.0], intensity=3.0,
            ),
            PlacedObject(
                library_id="stock_prop", kind="prop", name="Kelvin", uid=41,
                model="models/heroes_wip/kelvin/kelvin.vmdl_c",
                position=[100.0, 200.0, 0.0], angles=[0.0, 0.0, 0.0], scale=1.0,
                rig_pose={
                    "preset": "idle",
                    "controls": {"spine_twist": 25.0},
                    "clip": {
                        "path": "models/heroes_wip/kelvin/clips/idle.vnmclip_c",
                        "clip_id": rig_pose.clip_id("models/heroes_wip/kelvin/clips/idle.vnmclip_c"),
                        "time": 0.0, "speed": 1.0, "loop": True, "in_place": True, "paused": False,
                    },
                },
            ),
        ]
        usda, _ = stage_usd_export.build_stage_usd(project, 12.0, map_name="dl_midtown")
        self.assertTrue(_balanced_delimiters(usda))
        self.assertIn('def RectLight "Fill_Ortho"', usda)
        self.assertIn('string heroId = "kelvin"', usda)
        self.assertIn('string[] dollyClipPaths = ["models/heroes_wip/kelvin/clips/idle.vnmclip_c"]', usda)
        self.assertIn("float3[] translations = [", usda)
        self.assertIn("quatf[] rotations = [", usda)
        self.assertNotIn("float3[] translations.timeSamples =", usda)

    def test_cameraless_stage_exports_cleanly(self) -> None:
        project = Project(
            name="Draft Stage",
            objects=[
                PlacedObject(
                    library_id="crate", kind="prop", name="Box", uid=1,
                    position=[10.0, 20.0, 30.0], angles=[0.0, 0.0, 0.0], scale=1.0,
                ),
            ],
        )
        usda, warnings = stage_usd_export.build_stage_usd(project, 30.0)
        self.assertTrue(_balanced_delimiters(usda))
        self.assertTrue(any("without a camera" in w for w in warnings))
        self.assertNotIn('def Camera "Camera"', usda)
        self.assertIn('def Xform "Box"', usda)

    def test_deterministic_output_and_unique_names(self) -> None:
        project = _make_base_project()
        project.objects = [
            PlacedObject(library_id="crate", kind="prop", name="123 Crate!", uid=1),
            PlacedObject(library_id="crate", kind="prop", name="123 Crate!", uid=2),
        ]
        first, _ = stage_usd_export.build_stage_usd(project, 24.0)
        second, _ = stage_usd_export.build_stage_usd(project, 24.0)
        self.assertEqual(first, second)
        self.assertIn('def Xform "_123_Crate"', first)
        self.assertIn('def Xform "_123_Crate_2"', first)

    def test_atomic_file_creation_and_overwrite_guard(self) -> None:
        project = _make_base_project()
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "scene.usda"
            warnings = stage_usd_export.export_stage_usd(project, dest, 24.0, map_name="dl_midtown")
            self.assertEqual(warnings, ["Camera sampled from authored keys, not a recorded view."])
            self.assertTrue(dest.is_file())
            content = dest.read_text(encoding="utf-8")
            self.assertTrue(content.startswith("#usda 1.0\n"))
            # No leftover temp files in destination directory.
            self.assertEqual(list(Path(tmp).iterdir()), [dest])

            # Default overwrite=False refuses to clobber existing file.
            with self.assertRaises(FileExistsError):
                stage_usd_export.export_stage_usd(project, dest, 24.0)

            # Explicit overwrite=True replaces atomically.
            stage_usd_export.export_stage_usd(project, dest, 30.0, overwrite=True)
            updated = dest.read_text(encoding="utf-8")
            self.assertIn("framesPerSecond = 30", updated)
            self.assertEqual(list(Path(tmp).iterdir()), [dest])

    def test_dense_easing_bezier_custom_bones_and_non_monotonic_phases_match_reference(self) -> None:
        bone_a = rig_pose.key_text(rig_pose.bone_key("bip_jaw"))
        bone_b = rig_pose.key_text(rig_pose.bone_key("bip_spine_2"))
        project = _make_base_project()
        project.objects = [
            PlacedObject(
                library_id="spot_light", kind="light", light_type="spot",
                name="KeySpot", uid=101, position=[100.0, 200.0, 150.0],
                angles=[25.0, -30.0, 5.0], color=[0.9, 0.8, 0.7], intensity=6.0,
                inner_cone=15.0, outer_cone=45.0, softness=0.25,
            ),
            PlacedObject(
                library_id="stock_prop", kind="prop", name="Abrams", uid=102,
                model="models/heroes_wip/abrams/abrams.vmdl_c",
                position=[120.0, 210.0, 0.0], angles=[0.0, 170.0, 0.0], scale=1.0,
                rig_pose={
                    "preset": "idle",
                    "controls": {"head_yaw": 12.0, "arm_r_raise": 18.0},
                    "bones": {bone_a: [5.0, -3.0, 2.0]},
                },
            ),
        ]
        project.anim_timeline = anim_timeline.validate({
            "duration_s": 4.0,
            "moves": [
                {"uid": 101, "time_s": 0.0, "easing": "smooth", "bezier": [0.23, 0.11, 0.77, 0.93],
                 "position": [100.0, 200.0, 150.0], "angles": [25.0, -170.0, 5.0], "scale": 1.0,
                 "visible": True, "intensity": 4.0, "color": [0.9, 0.8, 0.7],
                 "radius": 640.0, "inner_cone": 15.0, "outer_cone": 45.0, "softness": 0.2},
                {"uid": 101, "time_s": 1.5, "easing": "step",
                 "position": [180.0, 240.0, 190.0], "angles": [40.0, 175.0, -10.0], "scale": 1.5,
                 "visible": False, "intensity": 9.0, "color": [0.4, 0.6, 1.0],
                 "radius": 640.0, "inner_cone": 10.0, "outer_cone": 60.0, "softness": 0.5},
                {"uid": 101, "time_s": 3.0, "easing": "linear",
                 "position": [220.0, 180.0, 140.0], "angles": [10.0, 45.0, 0.0], "scale": 1.2,
                 "visible": True, "intensity": 5.0, "color": [1.0, 0.9, 0.8],
                 "radius": 640.0, "inner_cone": 20.0, "outer_cone": 50.0, "softness": 0.1},
                {"uid": 102, "time_s": 0.0, "easing": "linear",
                 "position": [120.0, 210.0, 0.0], "angles": [0.0, -170.0, 0.0], "scale": 1.0},
                {"uid": 102, "time_s": 2.0, "easing": "smooth",
                 "position": [160.0, 260.0, 10.0], "angles": [10.0, 170.0, -5.0], "scale": 1.1},
            ],
            "poses": [
                {"uid": 102, "time_s": 0.0, "easing": "smooth", "bezier": [0.31, 0.08, 0.68, 0.96],
                 "pose": {
                     "controls": {"head_yaw": -25.0, "arm_l_swing": 20.0, "arm_r_raise": 30.0, "elbow_l": 40.0},
                     "ik": {"pelvis_z": -4.0},
                     "root_pos": [0.0, 0.0, 0.0],
                     "root_rot": [5.0, -10.0, 2.0],
                     "bones": {bone_a: [15.0, -20.0, 10.0], bone_b: [0.0, 25.0, -15.0]},
                 }},
                {"uid": 102, "time_s": 1.5, "easing": "linear",
                 "pose": {
                     "controls": {"head_yaw": 35.0, "arm_l_swing": -15.0, "arm_r_raise": 10.0, "elbow_l": 10.0},
                     "ik": {"pelvis_z": 6.0},
                     "root_pos": [12.0, -6.0, 8.0],
                     "root_rot": [-5.0, 20.0, -4.0],
                     "bones": {bone_a: [-30.0, 40.0, -5.0], bone_b: [20.0, -10.0, 30.0]},
                 }},
                {"uid": 102, "time_s": 3.0, "easing": "step",
                 "pose": {
                     "controls": {"head_yaw": 0.0},
                     "bones": {},
                 }},
            ],
        })

        # Exercise non-monotonic phases (reverse/loop bounce) via explicit Take.
        phases = [0.0, 0.4, 0.9, 1.5, 2.2, 1.1, 3.0, 3.5]
        frames = [
            camera_export.Frame(i, i / 10.0, (100.0, 200.0, 64.0), (-5.0, 30.0, 0.0), 90.0, ph)
            for i, ph in enumerate(phases)
        ]
        take = camera_export.Take(frames=frames, video_frames=len(frames), warnings=[])
        usda, _ = stage_usd_export.build_stage_usd(project, 10.0, take=take)
        self.assertTrue(_balanced_delimiters(usda))

        # Parse exported light intensities & actor skeleton rotations and verify
        # numerical parity against direct anim_timeline evaluation.
        inten_block = re.search(
            r'def SphereLight "KeySpot".*?float inputs:intensity\.timeSamples = \{(.*?)\n            \}',
            usda, re.S,
        )
        self.assertIsNotNone(inten_block)
        exported_int = {
            int(m.group(1)): float(m.group(2))
            for m in re.finditer(r"(\d+):\s*([-+]?\d+(?:\.\d+)?(?:[eE][-+]?\d+)?)", inten_block.group(1))
        }
        for i, ph in enumerate(phases):
            ref = anim_timeline.evaluate_move(project.anim_timeline, 101, ph)
            self.assertAlmostEqual(exported_int[i], ref["intensity"], delta=1e-5)

        rot_block = re.search(
            r'def Xform "Abrams".*?quatf\[\] rotations\.timeSamples = \{(.*?)\n                    \}',
            usda, re.S,
        )
        self.assertIsNotNone(rot_block)
        bone_keys = stage_usd_export._collect_bone_keys(project.objects[1], project.anim_timeline)
        rest_locals = [spec[2] for spec in stage_usd_export._HUMANOID_JOINTS] + [(0.0, 0.0, 0.0)] * len(bone_keys)
        rows = re.findall(r"(\d+):\s*\[(.*?)\],", rot_block.group(1))
        self.assertEqual(len(rows), len(phases))
        for (frame_str, row_text), ph in zip(rows, phases):
            keyed = anim_timeline.evaluate_pose(project.anim_timeline, 102, ph)
            merged = stage_usd_export._merge_pose(project.objects[1].rig_pose, keyed)
            _, ref_rots = stage_usd_export._pose_to_joint_trs(merged, bone_keys, rest_locals)
            quats = [
                tuple(float(x) for x in m.groups())
                for m in re.finditer(
                    r"\(([-+]?[^,]+),\s*([-+]?[^,]+),\s*([-+]?[^,]+),\s*([-+]?[^)]+)\)",
                    row_text,
                )
            ]
            self.assertEqual(len(quats), len(ref_rots))
            for got_q, ref_q in zip(quats, ref_rots):
                # Account for q / -q antipodal equivalence on S^3.
                dot = sum(a * b for a, b in zip(got_q, ref_q))
                sign = -1.0 if dot < 0.0 else 1.0
                for a, b in zip(got_q, ref_q):
                    self.assertAlmostEqual(a, sign * b, delta=1e-5)


if __name__ == "__main__":
    unittest.main()
