"""Unit and headless Blender 5.2/5.3 tests for Wave D1-6 VRF NPR shading & C7-2 polish."""
from __future__ import annotations

import ctypes
import json
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import wave

import numpy as np

from dolly import blender_export, blender_map_builder, blender_scene_script as bss
from dolly.blender_map_builder import (
    ExportedWorld,
    MapEnvironment,
    slice_world_gltf,
    vmat_uses_npr_lighting,
)
from dolly.object_model import PlacedObject
from dolly.path import CameraCut, Keyframe, Project, ShotCamera

BLENDER_52_EXE = Path(r"C:\Program Files\Blender Foundation\Blender 5.2\blender.exe")
REPO_ROOT = Path(__file__).resolve().parents[1]


def _write_test_wav(path: Path, duration_s: float = 0.25, rate: int = 16000) -> Path:
    n_samples = max(1, int(round(duration_s * rate)))
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        frames = bytearray()
        for i in range(n_samples):
            val = int(12000 * math.sin(2.0 * math.pi * 440.0 * i / rate))
            frames.extend(struct.pack("<h", val))
        wf.writeframes(bytes(frames))
    return path


class VrfNprMathAndConstantsTests(unittest.TestCase):
    def test_vrf_npr_constants_match_mit_slang_defaults(self):
        self.assertAlmostEqual(bss.VRF_NPR_DIFFUSE_STEP_SHARPNESS, 0.9, places=6)
        self.assertAlmostEqual(bss.VRF_NPR_DIFFUSE_PBR_BLEND, 0.25, places=6)
        self.assertAlmostEqual(bss.VRF_NPR_DIRECT_LIGHT_WRAP, 0.8, places=6)
        self.assertAlmostEqual(bss.VRF_NPR_PRIMARY_LIGHT_CAMERA_WEIGHT, 0.35, places=6)
        self.assertEqual(bss.VRF_NPR_EXPOSURE_TARGETS, (1.0, 0.5, 0.1))
        self.assertAlmostEqual(bss.VRF_NPR_RIM_FALLOFF, 0.7, places=6)
        self.assertAlmostEqual(bss.VRF_NPR_RIM_WRAP, 0.7, places=6)
        self.assertAlmostEqual(bss.VRF_NPR_RIM_STRENGTH, 2.0, places=6)
        self.assertEqual(bss.VRF_NPR_RIM_UP_RAMP, (0.2, 0.2))
        self.assertAlmostEqual(bss.VRF_SELF_ILLUM_FRESNEL_EXPONENT, 5.0, places=6)

    def test_vrf_npr_step_fixed_points_symmetry_and_steepness(self):
        self.assertAlmostEqual(bss.vrf_npr_step(0.0, 0.9), 0.0, places=6)
        self.assertAlmostEqual(bss.vrf_npr_step(0.5, 0.9), 0.5, places=6)
        self.assertAlmostEqual(bss.vrf_npr_step(1.0, 0.9), 1.0, places=6)
        self.assertAlmostEqual(bss.vrf_npr_step(1.5, 0.9), 1.5, places=6)
        # Sharpness 0.9 bends x < 0.5 tightly toward 0 and x > 0.5 tightly toward 1.
        lo = bss.vrf_npr_step(0.4, 0.9)
        hi = bss.vrf_npr_step(0.6, 0.9)
        self.assertLess(lo, 0.06)
        self.assertGreater(hi, 0.94)
        self.assertAlmostEqual(lo + hi, 1.0, places=6)
        # Zero sharpness is linear identity.
        for x in (0.15, 0.35, 0.73):
            self.assertAlmostEqual(bss.vrf_npr_step(x, 0.0), x, places=6)

    def test_vrf_npr_direct_diffuse_and_citadel_specular(self):
        d0 = bss.vrf_npr_direct_diffuse(0.0)
        d_mid = bss.vrf_npr_direct_diffuse(0.35)
        d1 = bss.vrf_npr_direct_diffuse(1.0)
        self.assertLess(d0, d_mid)
        self.assertLess(d_mid, d1)
        # At NoL=1.0, wrapped=1.0 -> NprStep=1.0 -> 0.625 * 0.75 + 1.0 * 0.25 = 0.71875.
        self.assertAlmostEqual(d1, 0.625 * 0.75 + 0.25, places=6)

        # GetSpecularColorCitadel kills specular on near-black albedo (< 0.04 max channel).
        self.assertEqual(bss.vrf_specular_color_citadel((0.0, 0.0, 0.0), 0.0), (0.0, 0.0, 0.0))
        half_dark = bss.vrf_specular_color_citadel((0.02, 0.01, 0.0), 0.0)
        self.assertAlmostEqual(half_dark[0], 0.02, places=6)
        dielectric = bss.vrf_specular_color_citadel((0.5, 0.3, 0.2), 0.0)
        self.assertEqual(dielectric, (0.04, 0.04, 0.04))
        metal = bss.vrf_specular_color_citadel((0.8, 0.6, 0.2), 1.0)
        self.assertAlmostEqual(metal[0], 0.8, places=6)
        self.assertAlmostEqual(metal[1], 0.6, places=6)
        self.assertAlmostEqual(metal[2], 0.2, places=6)

    def test_vrf_self_illum_fresnel_and_glass_beer_lambert(self):
        # Facing camera (ndotv=1) -> untinted (1, 1, 1); grazing (ndotv=0) -> fresnel tint.
        self.assertEqual(bss.vrf_self_illum_fresnel_mask(1.0, (0.1, 0.4, 0.9)), (1.0, 1.0, 1.0))
        self.assertEqual(bss.vrf_self_illum_fresnel_mask(0.0, (0.1, 0.4, 0.9)), (0.1, 0.4, 0.9))
        mid = bss.vrf_self_illum_fresnel_mask(0.5, (0.0, 0.0, 0.0), exponent=5.0)
        self.assertAlmostEqual(mid[0], 0.5 ** 5.0, places=6)
        # Empty range acts as a hard step at range[0].
        self.assertEqual(bss.vrf_self_illum_fresnel_mask(0.9, (0.2, 0.2, 0.2), mask_range=(0.5, 0.5)), (1.0, 1.0, 1.0))
        self.assertEqual(bss.vrf_self_illum_fresnel_mask(0.5, (0.2, 0.2, 0.2), mask_range=(0.5, 0.5)), (0.2, 0.2, 0.2))

        # Beer-Lambert glass: straight-on (NoV=1) keeps albedo; grazing thickens absorption.
        straight = bss.vrf_glass_beer_lambert((0.5, 0.8, 0.9), 1.0)
        grazing = bss.vrf_glass_beer_lambert((0.5, 0.8, 0.9), 0.2)
        self.assertAlmostEqual(straight[0], 0.5, places=6)
        self.assertAlmostEqual(grazing[0], 0.5 ** 5.0, places=6)
        self.assertLess(grazing[0], straight[0])
        # Clamps floor at 0.01 safely without domain errors.
        clamped = bss.vrf_glass_beer_lambert((0.0, 0.0, 0.0), 0.0)
        self.assertGreaterEqual(clamped[0], 0.0)
        self.assertLessEqual(clamped[0], 1.0)


class MapPropNprAndSheenDetectionTests(unittest.TestCase):
    def test_f_use_npr_lighting_detection_and_rebatch_tagging(self):
        npr_vmat = {"ShaderName": "citadel/pbr.vfx", "IntParams": {"F_USE_NPR_LIGHTING": 1}}
        pbr_vmat = {"ShaderName": "citadel/pbr.vfx", "IntParams": {"F_USE_NPR_LIGHTING": 0}}
        self.assertTrue(bss.vrf_is_npr_vmat(npr_vmat))
        self.assertTrue(vmat_uses_npr_lighting(npr_vmat))
        self.assertFalse(bss.vrf_is_npr_vmat(pbr_vmat))
        self.assertFalse(vmat_uses_npr_lighting(None))

        # Verify rebatched map glTF tags F_USE_NPR_LIGHTING map props and does NOT hijack TEXCOORD_1 as lightmap UV.
        with tempfile.TemporaryDirectory(prefix="dolly-npr-map-") as tmp:
            root = Path(tmp)
            world_dir = root / "world"
            world_dir.mkdir(parents=True, exist_ok=True)
            pos = struct.pack("<9f", -1.0, 1.0, 15.0, 1.0, 1.0, 15.0, 0.0, 3.0, 15.0)
            uv0 = struct.pack("<6f", 0.0, 0.0, 1.0, 0.0, 0.5, 1.0)
            uv1 = struct.pack("<6f", 0.1, 0.1, 0.9, 0.1, 0.5, 0.9)
            blob = pos + uv0 + uv1
            (world_dir / "world.bin").write_bytes(blob)
            doc = {
                "asset": {"version": "2.0"},
                "scene": 0,
                "scenes": [{"nodes": [0]}],
                "nodes": [{"name": "hideout_statue", "mesh": 0}],
                "materials": [{
                    "name": "statue_npr",
                    "extras": {"vmat": {"ShaderName": "pbr.vfx", "IntParams": {"F_USE_NPR_LIGHTING": 1}}},
                }],
                "meshes": [{
                    "name": "statue",
                    "primitives": [{
                        "material": 0,
                        "attributes": {"POSITION": 0, "TEXCOORD_0": 1, "TEXCOORD_1": 2},
                    }],
                }],
                "accessors": [
                    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [-1, 1, 15], "max": [1, 3, 15]},
                    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC2"},
                    {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC2"},
                ],
                "bufferViews": [
                    {"buffer": 0, "byteOffset": 0, "byteLength": len(pos)},
                    {"buffer": 0, "byteOffset": len(pos), "byteLength": len(uv0)},
                    {"buffer": 0, "byteOffset": len(pos) + len(uv0), "byteLength": len(uv1)},
                ],
                "buffers": [{"uri": "world.bin", "byteLength": len(blob)}],
            }
            gltf = world_dir / "world.gltf"
            gltf.write_text(json.dumps(doc), encoding="utf-8")
            exported = ExportedWorld("dl_hideout", "current", gltf, world_dir, gltf, MapEnvironment())
            cams = [{"frame": 0, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 70.0}]
            sliced = slice_world_gltf(exported, cams, [], root / "out", map_mode="strict_frustum")
            r1 = json.loads(sliced.ring1_gltf.read_text(encoding="utf-8"))
            extras = r1["meshes"][0].get("extras") or {}
            self.assertTrue(extras.get("dolly_npr_lighting"))
            self.assertNotIn("dolly_lightmap_uv", extras)

        # Ensure g_tSheen is extracted in blender_map_builder.
        src_bmb = Path(blender_map_builder.__file__).read_text(encoding="utf-8")
        self.assertIn('"g_tSheen"', src_bmb)


class TbbmallocAndHardEdgeCreaseTests(unittest.TestCase):
    def test_tbbmalloc_soft_limit_graceful_noop_and_env_override(self):
        missing = bss.configure_tbbmalloc_soft_heap_limit(
            512 * 1024 * 1024,
            dll_paths=[r"C:\nonexistent\tbbmalloc.dll"],
        )
        self.assertFalse(missing["applied"])
        self.assertEqual(missing["reason"], "not_found")
        self.assertEqual(missing["limit_bytes"], 512 * 1024 * 1024)
        self.assertFalse(bss.release_tbbmalloc_buffers(dll_paths=[r"C:\nonexistent\tbbmalloc.dll"]))

        with patch.dict(os.environ, {"DOLLY_TBBMALLOC_SOFT_LIMIT_MB": "768"}):
            res = bss.configure_tbbmalloc_soft_heap_limit(dll_paths=[r"C:\nonexistent\tbbmalloc.dll"])
            self.assertEqual(res["limit_bytes"], 768 * 1024 * 1024)

    def test_detect_hard_edge_creases_split_shared_and_zero_area_stitch(self):
        # 1. Split-vertex 90-degree crease along edge (0,0,0)-(1,0,0):
        # Face 0 (verts 0,1,2) in XY plane with normal +Z; Face 1 (verts 3,4,5) in XZ plane with normal -Y.
        pos_split = np.array([
            [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 1.0, 0.0],
            [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 0.0, 1.0],
        ], dtype=np.float64)
        nrm_split = np.array([
            [0.0, 0.0, 1.0], [0.0, 0.0, 1.0], [0.0, 0.0, 1.0],
            [0.0, -1.0, 0.0], [0.0, -1.0, 0.0], [0.0, -1.0, 0.0],
        ], dtype=np.float64)
        res_split = bss.detect_hard_edge_creases(pos_split, nrm_split, [(0, 1, 2), (3, 4, 5)])
        self.assertEqual(res_split["split_crease_edges"], 2)
        self.assertIn((0, 1), res_split["sharp_edges"])
        self.assertIn((3, 4), res_split["sharp_edges"])

        # 2. Smooth split UV seam (coincident edge, identical normals, coplanar faces) -> 0 sharp edges.
        pos_smooth = np.array([
            [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 1.0, 0.0],
            [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, -1.0, 0.0],
        ], dtype=np.float64)
        nrm_smooth = np.tile(np.array([[0.0, 0.0, 1.0]]), (6, 1))
        res_smooth = bss.detect_hard_edge_creases(pos_smooth, nrm_smooth, [(0, 1, 2), (4, 3, 5)])
        self.assertEqual(len(res_smooth["sharp_edges"]), 0)

        # 3. Shared-vertex 90-degree crease.
        pos_shared = np.array([
            [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 1.0, 0.0], [0.5, 0.0, 1.0],
        ], dtype=np.float64)
        res_shared = bss.detect_hard_edge_creases(pos_shared, None, [(0, 1, 2), (1, 0, 3)])
        self.assertEqual(res_shared["shared_crease_edges"], 1)
        self.assertIn((0, 1), res_shared["sharp_edges"])

        # 4. Zero-area stitch triangle bridging two 90-degree faces at the crease edge.
        pos_stitch = np.array([
            [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 1.0, 0.0],
            [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 0.0, 1.0],
        ], dtype=np.float64)
        # Degenerate zero-area stitch triangle (0, 1, 3) collapses 0 and 3 at (0,0,0).
        res_stitch = bss.detect_hard_edge_creases(
            pos_stitch, None, [(0, 1, 2), (0, 1, 3), (3, 4, 5)]
        )
        self.assertGreaterEqual(res_stitch["zero_area_stitch_edges"], 2)
        self.assertIn((0, 1), res_stitch["sharp_edges"])
        self.assertIn((3, 4), res_stitch["sharp_edges"])


class StageFxAndVsePayloadTests(unittest.TestCase):
    def test_stage_fx_emitter_payload_generation(self):
        proj = Project(
            name="FxTest",
            anim_timeline={
                "duration_s": 5.0,
                "loop": False,
                "fx": [
                    {
                        "id": 1,
                        "path": "particles/abilities/dynamo/dynamo_singularity.vpcf",
                        "name": "Dynamo Singularity",
                        "start_s": 1.0,
                        "duration_s": 2.5,
                        "uid": 7,
                        "anchor": "chest",
                        "position": [10.0, 0.0, 40.0],
                        "angles": [0.0, 90.0, 0.0],
                        "scale": 1.5,
                        "cp1_radius": 256.0,
                    },
                    {
                        "id": 2,
                        "path": "particles/environmental/alley_dust_smoke.vpcf",
                        "name": "Alley Smoke",
                        "start_s": 0.5,
                        "duration_s": 1.0,
                        "uid": 0,
                        "anchor": "origin",
                        "position": [100.0, -50.0, 0.0],
                        "angles": [0.0, 0.0, 0.0],
                        "scale": 1.0,
                        "cp1_radius": 0.0,
                    },
                ],
            },
        )
        cues = blender_export._extract_stage_fx_cues(proj, 60.0)
        self.assertEqual(len(cues), 2)
        c0, c1 = cues
        self.assertEqual(c0["start_frame"], 60)
        self.assertEqual(c0["end_frame"], 210)
        self.assertEqual(c0["attach_uid"], 7)
        self.assertEqual(c0["attach_anchor"], "chest")
        self.assertTrue(c0["emit_light"])
        self.assertGreater(c0["light_energy"], 200.0)

        self.assertEqual(c1["start_frame"], 30)
        self.assertEqual(c1["end_frame"], 90)
        self.assertFalse(c1["emit_light"])
        self.assertEqual(c1["light_energy"], 0.0)

    def test_vse_strip_layout_generation_cuts_audio_and_channel_collision(self):
        cam0 = ShotCamera(id=0, name="Wide", keyframes=[])
        cam1 = ShotCamera(id=1, name="Close", keyframes=[
            Keyframe(time=0.0, x=200.0, y=0.0, z=90.0, pitch=0.0, yaw=90.0, roll=0.0, fov=50.0),
        ])
        proj = Project(
            name="VseTest",
            keyframes=[
                Keyframe(time=0.0, x=0.0, y=0.0, z=80.0, pitch=0.0, yaw=0.0, roll=0.0, fov=75.0),
                Keyframe(time=2.0, x=80.0, y=0.0, z=80.0, pitch=0.0, yaw=0.0, roll=0.0, fov=75.0),
            ],
            cameras=[cam0, cam1],
            camera_cuts=[
                CameraCut(cam_id=0, start_s=0.0, duration_s=1.0, blend_s=0.25),
                CameraCut(cam_id=1, start_s=1.0, duration_s=1.0, blend_s=0.0),
            ],
            anim_audio={
                "path": "C:/audio/theme.wav",
                "name": "Theme",
                "bus": "music",
                "offset_s": 0.0,
                "duration_s": 2.0,
                "gain_db": -6.0,
                "muted": False,
                "bus_muted": ["voice"],
                "markers": [{"time_s": 1.0, "label": "Drop"}],
                "clips": [
                    {"id": 1, "path": "C:/audio/vo.wav", "name": "Callout", "bus": "voice", "start_s": 0.5, "duration_s": 0.5, "gain_db": 0.0, "muted": False},
                    {"id": 2, "path": "C:/audio/boom1.wav", "name": "Boom 1", "bus": "sfx", "start_s": 1.0, "duration_s": 0.5, "gain_db": 3.0, "muted": False},
                    {"id": 3, "path": "C:/audio/boom2.wav", "name": "Boom 2", "bus": "sfx", "start_s": 1.1, "duration_s": 0.5, "gain_db": 0.0, "muted": False},
                ],
            },
        )
        cam_samples, cam_cuts = blender_export._build_camera_track(proj, 60.0)
        vse = blender_export._build_vse_spec(proj, cam_samples, cam_cuts, 60.0)

        self.assertEqual(len(vse["camera_strips"]), 2)
        self.assertEqual(vse["camera_strips"][0]["camera"], "Wide")
        self.assertEqual(vse["camera_strips"][0]["start_frame"], 0)
        self.assertEqual(vse["camera_strips"][0]["end_frame"], 60)
        self.assertEqual(vse["camera_strips"][0]["blend_frames"], 15)
        self.assertEqual(vse["camera_strips"][1]["camera"], "Close")
        self.assertEqual(vse["camera_strips"][1]["start_frame"], 60)
        self.assertEqual(vse["camera_strips"][1]["end_frame"], 120)

        by_name = {s["name"]: s for s in vse["audio_strips"]}
        self.assertEqual(by_name["Theme"]["channel"], 2)
        self.assertAlmostEqual(by_name["Theme"]["volume"], 10.0 ** (-6.0 / 20.0), places=3)
        self.assertFalse(by_name["Theme"]["muted"])
        # Voice bus is muted via bus_muted.
        self.assertEqual(by_name["Callout"]["channel"], 3)
        self.assertTrue(by_name["Callout"]["muted"])
        # Two overlapping SFX clips are separated onto distinct channels (4 and 5).
        self.assertEqual(by_name["Boom 1"]["channel"], 4)
        self.assertEqual(by_name["Boom 2"]["channel"], 5)
        self.assertEqual(vse["markers"], [{"frame": 60, "label": "Drop"}])


class Dx11CustomMeshHlslVerificationTests(unittest.TestCase):
    def test_dx11_custom_mesh_hlsl_contains_vrf_npr_and_compiles_cleanly(self):
        cpp_path = REPO_ROOT / "native" / "src" / "dolly_custom_mesh_dx11.cpp"
        src = cpp_path.read_text(encoding="utf-8")
        blocks: dict[str, str] = {}
        for name, raw_expr in re.findall(
            r'const char\*\s+(kMeshHlsl|kMsaaHlsl)\s*=\s*((?:R"\(.*?\)"\s*)+);',
            src,
            re.S,
        ):
            parts = re.findall(r'R"\((.*?)\)"', raw_expr, re.S)
            blocks[name] = "".join(parts)
        self.assertIn("kMeshHlsl", blocks)
        self.assertIn("kMsaaHlsl", blocks)

        hlsl = blocks["kMeshHlsl"]
        for token in (
            "g_flNPRDiffuseStepSharpness = 0.9",
            "g_flNPRDiffusePbrBlend = 0.25",
            "g_flNPRDirectLightWrap = 0.8",
            "g_flNPRPrimaryLightCameraWeight = 0.35",
            "g_vNPRExposureTargets = float3(1.0, 0.5, 0.1)",
            "g_flNPRRimLightFalloff = 0.7",
            "g_flNPRRimLightWrap = 0.7",
            "g_flNPRRimLightStrength = 2.0",
            "g_vNPRRimLightUpRamp = float2(0.2, 0.2)",
            "NprStep(",
            "NprDirectDiffuse(",
            "GetSpecularColorCitadel(",
            "NprControlExposure(",
            "NprRimDepthOcclusion(",
            "NprRimFactor(",
            "sceneDepthTex",
        ):
            self.assertIn(token, hlsl)

        if os.name != "nt":
            self.skipTest("d3dcompiler_47.dll compile check requires Windows")
        try:
            d3d = ctypes.WinDLL("d3dcompiler_47.dll")
        except OSError:
            self.skipTest("d3dcompiler_47.dll not present on this Windows runner")

        d3d_compile = d3d.D3DCompile
        d3d_compile.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p,
            ctypes.c_void_p, ctypes.c_void_p,
            ctypes.c_char_p, ctypes.c_char_p,
            ctypes.c_uint, ctypes.c_uint,
            ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p),
        ]
        d3d_compile.restype = ctypes.c_long

        def _release_and_read(ptr: ctypes.c_void_p) -> str:
            if not ptr.value:
                return ""
            vtbl = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
            get_ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vtbl[3])
            get_sz = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vtbl[4])
            rel = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtbl[2])
            msg = ctypes.string_at(get_ptr(ptr), get_sz(ptr)).decode("utf-8", errors="replace")
            rel(ptr)
            return msg

        for name, entry, target in (
            ("kMeshHlsl", "VSMain", "vs_5_0"),
            ("kMeshHlsl", "PSMain", "ps_5_0"),
            ("kMsaaHlsl", "FSQuadVS", "vs_5_0"),
            ("kMsaaHlsl", "SeedDepthPS", "ps_5_0"),
            ("kMsaaHlsl", "ResolveCompositePS", "ps_5_0"),
            ("kMsaaHlsl", "ResolveDepthPS", "ps_5_0"),
        ):
            code = blocks[name].encode("utf-8")
            blob, err = ctypes.c_void_p(), ctypes.c_void_p()
            hr = d3d_compile(
                code, len(code), f"{name}.hlsl".encode("utf-8"),
                None, None, entry.encode("utf-8"), target.encode("utf-8"),
                1 << 14, 0, ctypes.byref(blob), ctypes.byref(err),
            )
            err_msg = _release_and_read(err)
            if blob.value:
                vtbl = ctypes.cast(blob, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
                ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtbl[2])(blob)
            self.assertEqual(hr, 0, msg=f"{name}:{entry} ({target}) failed: {err_msg}")


class HeadlessBlender52SmokeTests(unittest.TestCase):
    def _run_smoke(self, blender_exe: Path) -> None:
        with tempfile.TemporaryDirectory(prefix="dolly-d16-smoke-") as td:
            td_path = Path(td)
            wav_path = _write_test_wav(td_path / "stage_theme.wav")
            sfx_path = _write_test_wav(td_path / "ability_sfx.wav")
            out_blend = td_path / "d16_smoke.blend"
            report_json = td_path / "d16_report.json"
            manifest_json = td_path / "d16_manifest.json"
            probe_py = td_path / "d16_probe.py"

            manifest = {
                "output_blend": str(out_blend),
                "report_path": str(report_json),
                "render_engine": "eevee",
                "map_slug": "dl_hideout_current",
                "world_dir": "",
                "ring1_gltf": "",
                "ring2_gltf": "",
                "occlusion_cull": False,
                "environment": {},
                "camera": {
                    "fps": 60.0,
                    "width": 1280,
                    "height": 720,
                    "samples": [
                        {"frame": 0, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 75.0},
                        {"frame": 120, "position": [120.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 75.0},
                    ],
                    "cuts": [{"frame": 0, "camera": "Wide"}, {"frame": 60, "camera": "Close"}],
                    "initial_camera": "Wide",
                },
                "heroes": [],
                "props": [],
                "lights": [],
                "stage_fx": [
                    {
                        "id": 1,
                        "name": "Dynamo Singularity",
                        "vpcf_path": "particles/abilities/dynamo/dynamo_singularity.vpcf",
                        "start_s": 0.5,
                        "duration_s": 1.0,
                        "start_frame": 30,
                        "end_frame": 90,
                        "attach_uid": 0,
                        "attach_anchor": "origin",
                        "position": [64.0, 0.0, 48.0],
                        "angles": [0.0, 0.0, 0.0],
                        "scale": 1.2,
                        "cp1_radius": 160.0,
                        "emit_light": True,
                        "light_color": [0.72, 0.42, 1.0],
                        "light_energy": 260.0,
                    },
                    {
                        "id": 2,
                        "name": "Dust Drift",
                        "vpcf_path": "particles/environmental/alley_dust_smoke.vpcf",
                        "start_s": 0.0,
                        "duration_s": 0.5,
                        "start_frame": 0,
                        "end_frame": 30,
                        "attach_uid": 0,
                        "attach_anchor": "origin",
                        "position": [32.0, 20.0, 0.0],
                        "angles": [0.0, 0.0, 0.0],
                        "scale": 1.0,
                        "cp1_radius": 0.0,
                        "emit_light": False,
                        "light_color": [1.0, 1.0, 1.0],
                        "light_energy": 0.0,
                    },
                ],
                "vse": {
                    "fps": 60.0,
                    "camera_strips": [
                        {"name": "Cut 01 | Wide", "camera": "Wide", "start_frame": 0, "end_frame": 60, "duration_frames": 60, "blend_frames": 0, "channel": 1},
                        {"name": "Cut 02 | Close", "camera": "Close", "start_frame": 60, "end_frame": 120, "duration_frames": 60, "blend_frames": 10, "channel": 1},
                    ],
                    "audio_strips": [
                        {"name": "Theme", "path": str(wav_path), "bus": "music", "start_frame": 0, "duration_frames": 15, "gain_db": -3.0, "volume": 0.7079, "muted": False, "channel": 2},
                        {"name": "Ability SFX", "path": str(sfx_path), "bus": "sfx", "start_frame": 30, "duration_frames": 15, "gain_db": 0.0, "volume": 1.0, "muted": False, "channel": 4},
                    ],
                    "markers": [{"frame": 30, "label": "FX Hit"}],
                },
            }
            manifest_json.write_text(json.dumps(manifest), encoding="utf-8")

            probe_py.write_text(f"""\
import json, sys
from pathlib import Path
sys.path.insert(0, {str(REPO_ROOT)!r})
import bpy
from dolly import blender_scene_script as bss

# 1. End-to-end assemble_scene (tests tbbmalloc, Stage FX emitters, VSE strips, .blend save)
rep = bss.assemble_scene(Path({str(manifest_json)!r}))
pa = rep["parity_audit"]
assert pa["tbbmalloc_soft_limit_applied"] is True, pa
assert bss.release_tbbmalloc_buffers() is True
assert pa["stage_fx_emitters"] == 2, pa
assert pa["stage_fx_lights"] == 1, pa
assert pa["vse_camera_strips"] == 2, pa
assert pa["vse_audio_strips"] == 2, pa
assert Path({str(out_blend)!r}).is_file()

scene = bpy.context.scene
assert scene.render.use_sequencer is False
se = scene.sequence_editor
strips = list(getattr(se, "strips", None) or se.sequences)
assert len(strips) == 4, [s.name for s in strips]
sound_strips = [s for s in strips if s.type == "SOUND"]
assert len(sound_strips) == 2
assert any(s.get("dolly_audio_bus") == "sfx" and s.channel == 4 for s in sound_strips)
assert any(m.name == "FX Hit" and int(m.frame) == 30 for m in scene.timeline_markers)

fx_col = bpy.data.collections.get("DollyStageFX")
assert fx_col is not None
fx_emps = [o for o in fx_col.objects if o.type == "EMPTY"]
fx_lgts = [o for o in fx_col.objects if o.type == "LIGHT"]
assert len(fx_emps) == 2 and len(fx_lgts) == 1
sing = next(o for o in fx_emps if "Singularity" in o.name)
assert sing["dolly_vpcf"] == "particles/abilities/dynamo/dynamo_singularity.vpcf"

# 2. Material upgrades: F_SHEEN, F_SELF_ILLUM Fresnel (exp 5.0), F_GLASS Beer-Lambert, F_USE_NPR_LIGHTING map prop
def make_mesh_obj(name, vmat):
    m = bpy.data.meshes.new(name)
    m.from_pydata([(0,0,0), (1,0,0), (0,1,0)], [], [(0,1,2)])
    o = bpy.data.objects.new(name, m)
    scene.collection.objects.link(o)
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    mat["vmat"] = vmat
    o.data.materials.append(mat)
    return o, mat

obj_sheen, mat_sheen = make_mesh_obj("velvet_prop", {{
    "ShaderName": "citadel/pbr.vfx",
    "IntParams": {{"F_SHEEN": 1}},
    "VectorParams": {{"g_vSheenColorTint1": [0.9, 0.5, 0.3], "TextureSheen1": [1.0, 1.0, 1.0, 0.35]}},
}})
obj_si, mat_si = make_mesh_obj("rune_fresnel", {{
    "ShaderName": "citadel/pbr.vfx",
    "IntParams": {{"F_SELF_ILLUM": 1}},
    "FloatParams": {{"g_flSelfIllumScale1": 2.0, "g_flSelfIllumFresnelMaskExponent": 5.0}},
    "VectorParams": {{"g_vSelfIllumFresnelMaskTint1": [0.1, 0.3, 0.9], "g_vSelfIllumFresnelMaskRange1": [0.0, 1.0]}},
}})
obj_glass, mat_glass = make_mesh_obj("bottle_glass", {{
    "ShaderName": "citadel/pbr.vfx",
    "IntParams": {{"F_GLASS": 1}},
}})
obj_npr_prop, mat_npr_prop = make_mesh_obj("hideout_mannequin", {{
    "ShaderName": "citadel/pbr.vfx",
    "IntParams": {{"F_USE_NPR_LIGHTING": 1}},
}})
obj_wall, mat_wall = make_mesh_obj("brick_wall", {{
    "ShaderName": "environment_layer.vfx",
    "IntParams": {{}},
}})

st_up = bss._upgrade_source2_materials([obj_sheen, obj_si, obj_glass, obj_npr_prop, obj_wall], pack_images=False)
assert st_up.get("sheen_wired") == 1, st_up
assert st_up.get("self_illum_fresnel_wired") == 1, st_up
assert st_up.get("glass_beer_lambert_wired") == 1, st_up
assert "Dolly | VRF SelfIllum Fresnel" in bpy.data.node_groups
assert "Dolly | VRF Glass Beer-Lambert" in bpy.data.node_groups

bsdf_sh = next(n for n in mat_sheen.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
assert abs(bsdf_sh.inputs["Sheen Weight"].default_value - 1.0) < 1e-4
assert abs(bsdf_sh.inputs["Sheen Roughness"].default_value - 0.35) < 1e-3

npr_st = bss._apply_npr_to_flagged_props(scene, [obj_npr_prop, obj_wall], label="HideoutProps")
assert npr_st["npr_props_objects"] == 1, npr_st
assert npr_st["npr_props_eevee53"] == 1, npr_st
assert mat_npr_prop.get("_dolly_npr_applied") == 1
assert not mat_wall.get("_dolly_npr_applied")
assert "Dolly | VRF NprStep" in bpy.data.node_groups
assert "Dolly | VRF Citadel Specular" in bpy.data.node_groups

# 3. Hard-edge normal preservation without corrupting UVs or vertex weights
m_cr = bpy.data.meshes.new("CreaseMesh")
m_cr.from_pydata(
    [(0,0,0), (1,0,0), (0.5,1,0), (0,0,0), (1,0,0), (0.5,0,1)],
    [],
    [(0,1,2), (3,4,5)],
)
uv_l = m_cr.uv_layers.new(name="UVMap")
orig_uvs = [(0.0, 0.0), (1.0, 0.0), (0.5, 1.0), (0.2, 0.2), (0.8, 0.2), (0.5, 0.9)]
for li, uv in enumerate(orig_uvs):
    uv_l.data[li].uv = uv
o_cr = bpy.data.objects.new("CreaseMesh", m_cr)
scene.collection.objects.link(o_cr)
vg = o_cr.vertex_groups.new(name="pelvis")
vg.add([0, 3], 0.75, "REPLACE")
sh_st = bss._preserve_hard_edge_normals([o_cr])
assert sh_st["sharp_edges_marked"] >= 2, sh_st
assert len(m_cr.vertices) == 6
for li, uv in enumerate(orig_uvs):
    assert abs(uv_l.data[li].uv[0] - uv[0]) < 1e-5
    assert abs(uv_l.data[li].uv[1] - uv[1]) < 1e-5
assert abs(vg.weight(0) - 0.75) < 1e-5
assert abs(vg.weight(3) - 0.75) < 1e-5
print("D16_BLENDER_SMOKE_OK", bpy.app.version)
""", encoding="utf-8")

            proc = subprocess.run(
                [
                    str(blender_exe),
                    "--background",
                    "--factory-startup",
                    "--python-exit-code", "1",
                    "--python", str(probe_py),
                ],
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + "\n" + proc.stderr)
            self.assertIn("D16_BLENDER_SMOKE_OK", proc.stdout, msg=proc.stderr)

    def test_headless_blender_52_smoke(self):
        if not BLENDER_52_EXE.is_file():
            self.skipTest(f"Blender 5.2 not installed at {BLENDER_52_EXE}")
        self._run_smoke(BLENDER_52_EXE)

    def test_headless_blender_53_smoke(self):
        try:
            exe, _ver = blender_export.find_blender()
        except FileNotFoundError:
            self.skipTest("Blender 5.3+ not installed")
        self._run_smoke(exe)


if __name__ == "__main__":
    unittest.main()
