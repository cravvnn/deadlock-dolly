"""Drop 6 Track B (C7-1 & C7-2) unit and live headless Blender 5.2.1 LTS tests."""
from __future__ import annotations

import json
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import tracemalloc
import unittest

import numpy as np

from dolly import (
    blender_export,
    blender_hero_rig,
    blender_map_builder,
    blender_scene_script,
    scene_bake,
    stage_usd_export,
)
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project

BLENDER_52_EXE = Path(r"C:\Program Files\Blender Foundation\Blender 5.2\blender.exe")


def _resolve_test_blender() -> Path | None:
    if BLENDER_52_EXE.is_file():
        return BLENDER_52_EXE
    try:
        exe, _ver = blender_export.find_blender()
        return exe
    except FileNotFoundError:
        return None


def _identity_mat4(tx: float = 0.0, ty: float = 0.0, tz: float = 0.0) -> tuple[float, ...]:
    return (
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        tx, ty, tz, 1.0,
    )


def _make_synthetic_scene_bake() -> scene_bake.SceneBake:
    joint_names = ("pelvis", "spine_0", "head", "arm_upper_L")
    parents = (-1, 0, 1, 1)
    bind_mats = (
        _identity_mat4(0.0, 0.0, 38.0),
        _identity_mat4(0.0, 0.0, 48.0),
        _identity_mat4(0.0, 0.0, 62.0),
        _identity_mat4(0.0, 10.0, 56.0),
    )
    # Give arm_upper_L a 90-degree Z rest rotation so we test rest-space translation rotation (Finding #7).
    rot_z90_row = (
        0.0, 1.0, 0.0, 0.0,
        -1.0, 0.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 10.0, 8.0, 1.0,
    )
    rest_mats = (
        _identity_mat4(0.0, 0.0, 38.0),
        _identity_mat4(0.0, 0.0, 10.0),
        _identity_mat4(0.0, 0.0, 14.0),
        rot_z90_row,
    )
    morph_names = ("jawOpen", "lipCornerPullerL", "eyeClosedAndLidRaiserL")
    colliders = (
        scene_bake.ClothCollider(
            bone_index=0,
            p0=(10.0, 2.0, -4.0),
            p1=(10.0, 2.0, 10.0),
            r0=9.0,
            r1=7.5,
        ),
    )
    frame_count = 5
    joint_samples = []
    morph_weights = []
    for f in range(frame_count):
        ang = math.radians(f * 10.0)
        q_head = (0.0, 0.0, math.sin(ang * 0.5), math.cos(ang * 0.5))
        joint_samples.append([
            (0.0, 0.0, 38.0 + f * 0.5, 0.0, 0.0, 0.0, 1.0),
            (0.0, 0.0, 10.0, 0.0, 0.0, 0.0, 1.0),
            (0.0, 0.0, 14.0, *q_head),
            (10.0, 10.0, 8.0, 0.0, math.sin(ang * 0.5), 0.0, math.cos(ang * 0.5)),
        ])
        u = f / float(frame_count - 1)
        morph_weights.append([0.8 * u, 0.6 * u, -0.5 * u])

    actor = scene_bake.ActorBake(
        uid=10,
        joint_names=joint_names,
        parent_indices=parents,
        bind_matrices=bind_mats,
        rest_matrices=rest_mats,
        morph_names=morph_names,
        colliders=colliders,
        joint_samples=joint_samples,
        morph_weights=morph_weights,
    )
    prop_xf = scene_bake.XformBake(
        uid=20,
        samples=[(100.0 + f * 12.0, 200.0, 48.0, 0.0, f * 15.0, 0.0, 1.0) for f in range(frame_count)],
        visible=[True, True, True, False, True],
    )
    light_xf = scene_bake.XformBake(
        uid=30,
        samples=[(50.0 + f * 5.0, 100.0, 150.0, 30.0, -45.0, 0.0, 1.0) for f in range(frame_count)],
        visible=[True, True, True, True, False],
    )
    return scene_bake.SceneBake(
        version=scene_bake.BAKE_VERSION,
        frame_count=frame_count,
        fps=10.0,
        start_s=0.0,
        actors={10: actor},
        xforms={20: prop_xf, 30: light_xf},
    )


class Drop6SceneBakeAndUsdTests(unittest.TestCase):
    def test_dlybak01_binary_roundtrip_and_graceful_fallback(self) -> None:
        bake = _make_synthetic_scene_bake()
        blob = scene_bake.serialize_bake(bake)
        self.assertTrue(blob.startswith(b"DLYBAK01"))

        parsed = scene_bake.parse_bake(blob)
        self.assertEqual(parsed.version, 1)
        self.assertEqual(parsed.frame_count, 5)
        self.assertAlmostEqual(parsed.fps, 10.0, places=5)
        self.assertIn(10, parsed.actors)
        self.assertIn(20, parsed.xforms)
        self.assertIn(30, parsed.xforms)

        actor = parsed.actors[10]
        self.assertEqual(actor.joint_names, ("pelvis", "spine_0", "head", "arm_upper_L"))
        self.assertEqual(
            actor.usd_joint_paths(),
            ["pelvis", "pelvis/spine_0", "pelvis/spine_0/head", "pelvis/spine_0/arm_upper_L"],
        )
        self.assertEqual(actor.morph_names, ("jawOpen", "lipCornerPullerL", "eyeClosedAndLidRaiserL"))
        self.assertEqual(len(actor.colliders), 1)
        self.assertEqual(actor.colliders[0].bone_index, 0)
        self.assertAlmostEqual(actor.colliders[0].r0, 9.0, places=5)
        self.assertAlmostEqual(actor.morph_weights[4][0], 0.8, places=5)
        self.assertEqual(parsed.xforms[20].visible, [True, True, True, False, True])

        # Graceful None when VPK/game_path is unavailable.
        proj = Project(
            name="NoVpk",
            objects=[PlacedObject(library_id="crate", kind="prop", name="Box", uid=1)],
        )
        self.assertIsNone(scene_bake.bake_project(proj, game_path="", fps=24.0))

    def test_stage_usd_1to1_with_synthetic_scene_bake(self) -> None:
        bake = _make_synthetic_scene_bake()
        proj = Project(
            name="BakedShot",
            keyframes=[
                Keyframe(time=0.0, x=0.0, y=0.0, z=80.0, pitch=0.0, yaw=0.0, roll=0.0, fov=75.0),
                Keyframe(time=0.4, x=40.0, y=0.0, z=80.0, pitch=0.0, yaw=10.0, roll=0.0, fov=75.0),
            ],
            objects=[
                PlacedObject(
                    library_id="stock_prop", kind="prop", name="Abrams", uid=10,
                    model="models/heroes_wip/abrams/abrams.vmdl_c",
                    position=[100.0, 200.0, 0.0], angles=[0.0, 0.0, 0.0], scale=1.0,
                ),
                PlacedObject(
                    library_id="stock_prop", kind="prop", name="HeldBook", uid=20,
                    model="models/props_street/book_01.vmdl_c",
                    position=[0.0, 0.0, 0.0], angles=[0.0, 0.0, 0.0], scale=1.0,
                ),
                PlacedObject(
                    library_id="spot_light", kind="light", light_type="spot",
                    name="TrackSpot", uid=30, position=[50.0, 100.0, 150.0],
                    angles=[30.0, -45.0, 0.0], intensity=6.0,
                ),
            ],
        )
        usda, _warnings = stage_usd_export.build_stage_usd(proj, 10.0, scene_bake=bake)
        # Real .vnmskel_c hierarchy paths + blendShapes + blendShapeWeights
        self.assertIn('"pelvis/spine_0/head"', usda)
        self.assertIn('"pelvis/spine_0/arm_upper_L"', usda)
        self.assertIn('uniform token[] blendShapes = ["jawOpen", "lipCornerPullerL", "eyeClosedAndLidRaiserL"]', usda)
        self.assertIn("float[] blendShapeWeights.timeSamples =", usda)
        self.assertIn("4: [0.8, 0.6, -0.5]", usda)
        # Constrained prop & animated light exact world timeSamples + visibility
        # (Stage USD shifts world coordinates relative to camera frame 0 origin (0, 0, 80))
        self.assertIn('def Xform "HeldBook"', usda)
        self.assertIn("4: (148, 200, -32)", usda)
        self.assertIn('3: "invisible"', usda)
        self.assertIn('def SphereLight "TrackSpot"', usda)
        self.assertIn("double3 xformOp:translate.timeSamples =", usda)
        self.assertIn('4: "invisible"', usda)


class Drop6MapBuilderAndMemoryTests(unittest.TestCase):
    def test_foliage_alpha_coverage_binary_search_preserves_leaf_density(self) -> None:
        from PIL import Image

        # Construct a 256x256 sparse thin-leaf foliage alpha mask (~22% coverage)
        # where naive Lanczos blurs thin twigs below 0.5 and destroys coverage.
        rng = np.random.default_rng(42)
        rgba = np.zeros((256, 256, 4), dtype=np.uint8)
        rgba[:, :, 1] = 150  # leafy green
        alpha = np.zeros((256, 256), dtype=np.uint8)
        # Thin 1-2px horizontal/vertical twigs & leaf clusters
        for y in range(2, 254, 6):
            for x in range(2, 254, 6):
                if rng.random() < 0.65:
                    alpha[y:y + 2, x:x + 3] = 255
        rgba[:, :, 3] = alpha
        full_cov = float(np.mean((alpha / 255.0) >= 0.5))
        self.assertGreater(full_cov, 0.08)

        im = Image.fromarray(rgba, mode="RGBA")
        naive = im.resize((64, 64), Image.Resampling.LANCZOS)
        naive_cov = float(np.mean((np.asarray(naive)[:, :, 3] / 255.0) >= 0.5))

        preserved = blender_map_builder._downscale_alpha_coverage(im, 64, 64, alpha_ref=0.5)
        pres_cov = float(np.mean((np.asarray(preserved)[:, :, 3] / 255.0) >= 0.5))

        self.assertLess(abs(pres_cov - full_cov), 0.03, msg=f"full={full_cov:.3f} preserved={pres_cov:.3f}")
        self.assertLess(abs(pres_cov - full_cov), abs(naive_cov - full_cov))

    def test_spatial_index_streaming_rebatch_ram_and_cut_aware_sampling(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dolly-spx-") as td:
            root = Path(td)
            wdir = root / "world"
            wdir.mkdir(parents=True, exist_ok=True)
            # Build 20 separate spatial cell meshes to exercise spatial index + streaming rebatch.
            verts = struct.pack("<9f", -1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 2.0, 0.0)
            (wdir / "world.bin").write_bytes(verts)
            nodes = []
            for i in range(20):
                nodes.append({"name": f"block_{i}", "mesh": 0, "translation": [float((i % 5) * 4.0), 1.5, float(8.0 + (i // 5) * 6.0)]})
            doc = {
                "asset": {"version": "2.0"},
                "scene": 0,
                "scenes": [{"nodes": list(range(20))}],
                "nodes": nodes,
                "materials": [{"name": "wall_mat"}],
                "meshes": [{"name": "tri", "primitives": [{"material": 0, "attributes": {"POSITION": 0}}]}],
                "accessors": [{
                    "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                    "min": [-1.0, 0.0, 0.0], "max": [1.0, 2.0, 0.0],
                }],
                "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(verts)}],
                "buffers": [{"uri": "world.bin", "byteLength": len(verts)}],
            }
            wgltf = wdir / "world.gltf"
            wgltf.write_text(json.dumps(doc), encoding="utf-8")

            spx1 = blender_map_builder.build_or_load_spatial_index(wgltf)
            self.assertFalse(spx1["from_cache"])
            self.assertTrue((wdir / "world_spatial_index.bin").is_file())
            self.assertEqual(len(spx1["mesh_nodes"]), 20)

            spx2 = blender_map_builder.build_or_load_spatial_index(wgltf)
            self.assertTrue(spx2["from_cache"])
            self.assertEqual(len(spx2["mesh_nodes"]), 20)

            exported = blender_map_builder.ExportedWorld(
                "test_map", "current", wgltf, wdir, wgltf, blender_map_builder.MapEnvironment()
            )
            cam_samples = [{"frame": 0, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 75.0}]
            tracemalloc.start()
            try:
                sliced = blender_map_builder.slice_world_gltf(
                    exported, cam_samples, [], root / "out", map_mode="strict_frustum", visible_margin_u=600.0
                )
                _cur, peak = tracemalloc.get_traced_memory()
            finally:
                tracemalloc.stop()
            self.assertIsNotNone(sliced.ring1_gltf)
            self.assertGreater(sliced.ring1_nodes, 0)
            self.assertLess(peak, 32 * 1024 * 1024)

            # Read-only NTFS hardlink helper preserves content and sets read-only mode.
            src_tex = wdir / "src.png"
            dst_tex = root / "ext" / "dst.png"
            src_tex.write_bytes(b"PNG_DATA")
            self.assertTrue(blender_map_builder._hardlink_readonly(src_tex, dst_tex))
            self.assertTrue(dst_tex.is_file())
            self.assertEqual(dst_tex.read_bytes(), b"PNG_DATA")
            # Restore write permission before TemporaryDirectory cleanup on Windows.
            os.chmod(src_tex, 0o666)
            os.chmod(dst_tex, 0o666)

        # Cut-aware + angular-velocity sampling captures BOTH sides of a hard cut in 120 frames.
        dense_cam = []
        for f in range(120):
            if f < 60:
                dense_cam.append({"frame": f, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": f * 0.5, "roll": 0.0, "fov": 70.0})
            else:
                dense_cam.append({"frame": f, "position": [1000.0, 500.0, 120.0], "pitch": -10.0, "yaw": 120.0 + (f - 60) * 1.5, "roll": 0.0, "fov": 50.0})
        picked = blender_map_builder._select_frustum_camera_samples(dense_cam, max_samples=32)
        picked_frames = {s["frame"] for s in picked}
        self.assertIn(0, picked_frames)
        self.assertIn(119, picked_frames)
        self.assertIn(59, picked_frames)
        self.assertIn(60, picked_frames)
        self.assertLessEqual(len(picked), 32)

    def test_downscale_cached_png_overwrites_readonly_file(self) -> None:
        from PIL import Image

        with tempfile.TemporaryDirectory(prefix="dolly-ro-png-") as td:
            root = Path(td)
            wdir = root / "world"
            wdir.mkdir(parents=True, exist_ok=True)
            src = wdir / "leaf_color.png"
            rgba = np.zeros((128, 128, 4), dtype=np.uint8)
            rgba[:, :, 1] = 180
            rgba[16:112, 16:112, 3] = 255
            Image.fromarray(rgba, mode="RGBA").save(src, format="PNG")

            # Seed a cached downscaled PNG and mark it read-only (0o444) as _externalize_map_assets does.
            first = blender_map_builder._downscale_cached_png(
                src, wdir, 64, preserve_alpha_coverage=False,
            )
            self.assertNotEqual(first, src)
            self.assertTrue(first.is_file())
            os.chmod(first, 0o444)
            try:
                # Re-running with preserve_alpha_coverage=True must regenerate & replace the 0o444 PNG cleanly.
                second = blender_map_builder._downscale_cached_png(
                    src, wdir, 64, preserve_alpha_coverage=True, alpha_ref=0.5,
                )
                self.assertEqual(second, first)
                ac_marker = first.with_suffix(first.suffix + ".ac")
                self.assertTrue(ac_marker.is_file(), "alpha-coverage marker should be written after replacing read-only cache")
            finally:
                if first.exists():
                    os.chmod(first, 0o666)

    def test_keep_centers_and_actor_positions_decimation(self) -> None:
        # 2,000 replay frames clustered along a 10m walk collapse cleanly to a handful of voxels.
        dense_native = [np.array([i * 0.005, 0.0, 1.0], dtype=np.float32) for i in range(2000)]
        decimated = blender_scene_script._decimate_keep_centers(dense_native, cell_m=2.0)
        self.assertLess(len(decimated), 20)
        self.assertGreaterEqual(len(decimated), 5)

        dense_src = [[i * 1.0, 0.0, 0.0] for i in range(1000)]
        dec_src = blender_export._decimate_actor_positions(dense_src, cell_u=80.0)
        self.assertLess(len(dec_src), 20)
        self.assertGreaterEqual(len(dec_src), 10)


class Drop6HeadlessBlender52Tests(unittest.TestCase):
    def test_foliage_fog_isolation_volumetric_end_morphs_and_colliders_in_blender_52(self) -> None:
        exe = _resolve_test_blender()
        if exe is None:
            self.skipTest("Blender 5.2+ not installed")

        repo_root = str(Path(__file__).resolve().parents[1])
        bake = _make_synthetic_scene_bake()
        with tempfile.TemporaryDirectory(prefix="dolly-drop6-b52-") as td:
            bake_file = Path(td) / "scene_bake.bin"
            scene_bake.save_bake(bake, bake_file)
            # Build a tiny valid glTF prop so _build_stage_props runs end-to-end with visible=False keyframes.
            prop_bin = Path(td) / "prop.bin"
            prop_verts = struct.pack("<9f", 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0)
            prop_bin.write_bytes(prop_verts)
            prop_gltf = Path(td) / "prop.gltf"
            prop_gltf.write_text(json.dumps({
                "asset": {"version": "2.0"},
                "scene": 0,
                "scenes": [{"nodes": [0]}],
                "nodes": [{"name": "PropTri", "mesh": 0}],
                "meshes": [{"name": "PropTri", "primitives": [{"attributes": {"POSITION": 0}}]}],
                "accessors": [{
                    "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                    "min": [0.0, 0.0, 0.0], "max": [1.0, 1.0, 0.0],
                }],
                "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(prop_verts)}],
                "buffers": [{"uri": "prop.bin", "byteLength": len(prop_verts)}],
            }), encoding="utf-8")

            probe = f"""
import sys, math, tempfile
from pathlib import Path
sys.path.insert(0, {repo_root!r})
import bpy
from mathutils import Matrix, Vector
from dolly import blender_scene_script as bss
from dolly import blender_hero_rig as bhr

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
print("BLENDER_VER:", bpy.app.version_string)

# 1. Foliage shader fidelity: CameraData alpha boost + Translucent backlighting masked by alpha (Finding #2)
leaf_img = bpy.data.images.new("oak_foliage_color.png", 4, 4, alpha=True)
mesh_f = bpy.data.meshes.new("TreeCrown")
mesh_f.from_pydata([(0,0,0),(1,0,0),(0,1,0)], [], [(0,1,2)])
for nm in ("UV0", "UV1", "UV2"):
    mesh_f.uv_layers.new(name=nm)
obj_f = bpy.data.objects.new("TreeCrown", mesh_f)
map_col = bss._ensure_collection(scene, "DollyMap")
map_col.objects.link(obj_f)
mat_f = bpy.data.materials.new("tree_foliage_leaves")
mat_f.use_nodes = True
mat_f["vmat"] = {{
    "ShaderName": "foliage.vfx",
    "IntParams": {{"F_ALPHA_TEST": 1, "F_TRANSMISSIVE_BACKFACE_NDOTL": 1}},
    "FloatParams": {{"g_flAlphaTestReference1": 0.5, "g_flTransmissiveStrength": 0.28}},
}}
nt_f = mat_f.node_tree
bsdf_f = next(n for n in nt_f.nodes if n.type == "BSDF_PRINCIPLED")
tex_f = nt_f.nodes.new("ShaderNodeTexImage")
tex_f.image = leaf_img
nt_f.links.new(tex_f.outputs["Color"], bsdf_f.inputs["Base Color"])
obj_f.data.materials.append(mat_f)

st_f = bss._upgrade_source2_materials([obj_f], pack_images=False)
node_types_f = {{n.type for n in mat_f.node_tree.nodes}}
assert "CAMERA" in node_types_f, f"Missing ShaderNodeCameraData: {{node_types_f}}"
assert "MAP_RANGE" in node_types_f, f"Missing alpha boost MapRange: {{node_types_f}}"
assert "BSDF_TRANSLUCENT" in node_types_f, f"Missing foliage Translucent BSDF: {{node_types_f}}"
assert st_f.get("foliage_wired", 0) == 1

# Finding #2: MixShader Fac must be multiplied by effective alpha so transparent pixels stay 0% translucent!
mix_f = next(n for n in mat_f.node_tree.nodes if n.type == "MIX_SHADER" and n.label == "Foliage Backlight Mix")
assert mix_f.inputs["Fac"].is_linked, "Foliage MixShader Fac must be linked to alpha-masked strength"
fac_mul = mix_f.inputs["Fac"].links[0].from_node
assert fac_mul.type == "MATH" and fac_mul.operation == "MULTIPLY", f"Expected MULTIPLY node on Fac, got {{fac_mul.type}}"
eff_alpha_sock = bsdf_f.inputs["Alpha"].links[0].from_socket
assert fac_mul.inputs[0].is_linked and fac_mul.inputs[0].links[0].from_socket == eff_alpha_sock, "Fac MULTIPLY must read effective alpha socket"
assert abs(float(fac_mul.inputs[1].default_value) - 0.28) < 1e-4, f"Expected trans_str=0.28, got {{fac_mul.inputs[1].default_value}}"

# Wire BakedSH2 on the foliage crown and verify visible_shadow becomes False!
dc = bpy.data.images.new("dc_fol.exr", 4, 4, float_buffer=True)
dc_path = Path({td!r}) / "dc_fol.exr"
dc.file_format = "OPEN_EXR"
dc.filepath_raw = str(dc_path)
dc.save()
cnt_lm, _ = bss._apply_source2_baked_lightmaps(scene, map_col, str(dc_path))
assert cnt_lm == 1
assert obj_f.visible_shadow is False, "BakedSH2 foliage crown must disable cast shadows"

# 1b. Finding #1: _build_stage_props with animated visible=False keyframes (no const_frames TypeError!)
props_col = bss._ensure_collection(scene, "DollyProps")
n_p = bss._build_stage_props(
    [
        {{
            "uid": 20,
            "name": "VisibilityProp",
            "glb_path": {str(prop_gltf)!r},
            "moves": [
                {{"frame": 0, "position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0], "visible": True}},
                {{"frame": 10, "position": [40.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0], "visible": False}},
                {{"frame": 20, "position": [80.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0], "visible": True}},
            ],
        }}
    ],
    props_col,
)
assert n_p == 1
prop_root = bpy.data.objects["DollyProp | VisibilityProp"]
scene.frame_set(0); bpy.context.view_layer.update()
assert prop_root.hide_render is False and prop_root.hide_viewport is False
scene.frame_set(10); bpy.context.view_layer.update()
assert prop_root.hide_render is True and prop_root.hide_viewport is True
scene.frame_set(20); bpy.context.view_layer.update()
assert prop_root.hide_render is False and prop_root.hide_viewport is False

# 2. Cycles Stage light fog isolation + Finding #1 (visible=False keyframes) + Finding #9 (Emission Color == 1,1,1,1)
#    + Finding #10 (volumetric_fog twin parented to lobj + mirrored animated visibility & energy)
lights_col = bss._ensure_collection(scene, "DollyLights")
n_l = bss._build_stage_lights(
    [
        {{
            "uid": 30,
            "name": "HeroKeySpot",
            "kind": "SPOT",
            "position": [50.0, 100.0, 150.0],
            "pitch": 30.0, "yaw": -45.0, "roll": 0.0,
            "color": [1.0, 0.85, 0.7],
            "energy": 500.0,
            "inner_cone": 15.0, "outer_cone": 40.0,
            "softness": 0.3, "radius": 600.0,
            "cast_shadows": True,
            "volumetric_fog": True,
            "luminaire_scale": 1.2,
            "moves": [
                {{"frame": 0, "position": [50.0, 100.0, 150.0], "angles": [30.0, -45.0, 0.0], "energy": 500.0, "visible": True}},
                {{"frame": 10, "position": [70.0, 100.0, 155.0], "angles": [27.0, -37.0, 0.0], "energy": 700.0, "visible": False}},
                {{"frame": 20, "position": [90.0, 100.0, 160.0], "angles": [25.0, -30.0, 0.0], "energy": 900.0, "visible": True}},
            ],
        }}
    ],
    lights_col,
    scene=scene,
)
assert n_l == 1
key_obj = bpy.data.objects["DollyLight | HeroKeySpot"]
assert abs(float(key_obj.data.volume_factor)) < 1e-5
assert key_obj.visible_volume_scatter is False
assert key_obj.data.use_nodes is True
ltypes = {{n.type for n in key_obj.data.node_tree.nodes}}
assert "LIGHT_PATH" in ltypes and "MAP_RANGE" in ltypes
mr_l = next(n for n in key_obj.data.node_tree.nodes if n.type == "MAP_RANGE")
assert mr_l.interpolation_type == "SMOOTHSTEP"
assert key_obj.animation_data is not None and key_obj.animation_data.action is not None

# Finding #9: Emission node Color must be white (1,1,1,1) because ldata.color already tints the light.
em_l = next(n for n in key_obj.data.node_tree.nodes if n.type == "EMISSION")
em_col = tuple(float(c) for c in em_l.inputs["Color"].default_value)
assert all(abs(c - 1.0) < 1e-5 for c in em_col), f"Stage light Emission Color squared color: {{em_col}}"
assert abs(float(key_obj.data.color[1]) - 0.85) < 1e-4

vol_twin = bpy.data.objects.get("DollyLightVol | HeroKeySpot")
assert vol_twin is not None
assert abs(float(vol_twin.data.volume_factor) - 1.0) < 1e-5
assert abs(float(vol_twin.data.diffuse_factor)) < 1e-5
assert vol_twin.visible_volume_scatter is True
assert vol_twin.light_linking.receiver_collection is not None
assert vol_twin.light_linking.receiver_collection.name == "DollyVolumetricFog"

# Finding #10: volumetric twin must be parented to lobj with identity local xform and mirror visibility & energy!
assert vol_twin.parent == key_obj, "volumetric twin must be parented to lobj"
assert vol_twin.location.length < 1e-5, f"vol_twin local location must be (0,0,0), got {{vol_twin.location}}"
assert abs(float(vol_twin.rotation_quaternion.w) - 1.0) < 1e-5
scene.frame_set(0); bpy.context.view_layer.update()
assert key_obj.hide_render is False and vol_twin.hide_render is False
assert abs(float(vol_twin.data.energy) - 500.0 * 0.35) < 1e-3
scene.frame_set(10); bpy.context.view_layer.update()
assert key_obj.hide_render is True and key_obj.hide_viewport is True
assert vol_twin.hide_render is True and vol_twin.hide_viewport is True
scene.frame_set(20); bpy.context.view_layer.update()
assert key_obj.hide_render is False and vol_twin.hide_render is False
assert (vol_twin.matrix_world.to_translation() - key_obj.matrix_world.to_translation()).length < 1e-4, "vol_twin must track animated lobj position"
assert abs(float(vol_twin.data.energy) - 900.0 * 0.35) < 1e-3, f"vol_twin animated energy mismatch: {{vol_twin.data.energy}}"

# 3. Dynamic EEVEE volumetric_end scales from fog volumes / shot distance (not hardcoded 150.0)
vol_end_near = bss._update_eevee_volumetric_end(
    scene,
    {{
        "active_fog_volumes": [{{
            "origin": [200.0, 0.0, 64.0],
            "box_mins": [-128.0, -128.0, -64.0],
            "box_maxs": [128.0, 128.0, 64.0],
        }}],
        "fog_end_u": 2500.0,
    }},
    {{"samples": [{{"position": [0.0, 0.0, 64.0]}}]}},
)
assert abs(vol_end_near - 150.0) > 10.0
assert abs(float(scene.eevee.volumetric_end) - vol_end_near) < 1e-3

vol_end_far = bss._update_eevee_volumetric_end(
    scene,
    {{"active_fog_volumes": [], "fog_end_u": 16000.0}},
    {{"samples": [{{"position": [0.0, 0.0, 64.0]}}]}},
)
assert vol_end_far > 350.0
assert abs(float(scene.eevee.volumetric_end) - vol_end_far) < 1e-3

# 4. Consume scene_bake.bin: baked bone F-curves + .vmorf_c shape-key F-curves (zero Python drivers!) + PHYS colliders
loaded_bake = bss._load_scene_bake({str(bake_file)!r})
assert loaded_bake is not None and 10 in loaded_bake.actors
arm_d = bpy.data.armatures.new("TestBakedHero")
arm_o = bpy.data.objects.new("TestBakedHero", arm_d)
scene.collection.objects.link(arm_o)
bpy.context.view_layer.objects.active = arm_o
arm_o.select_set(True)
bpy.ops.object.mode_set(mode="EDIT")
eb = arm_d.edit_bones
for nm, hd, tl, par in (
    ("pelvis", (0,0,0.96), (0,0,1.10), None),
    ("spine_0", (0,0,1.22), (0,0,1.40), "pelvis"),
    ("head", (0,0,1.57), (0,0,1.78), "spine_0"),
    ("arm_upper_L", (0.25,0,1.42), (0.50,0,1.42), "spine_0"),
):
    b = eb.new(nm)
    b.head = Vector(hd)
    b.tail = Vector(tl)
    if par:
        b.parent = eb[par]
bpy.ops.object.mode_set(mode="OBJECT")

face_m = bpy.data.meshes.new("HeroFace")
face_m.from_pydata([(0,0,1.6),(0.1,0,1.6),(0,0.1,1.7)], [], [(0,1,2)])
face_o = bpy.data.objects.new("HeroFace", face_m)
face_o.parent = arm_o
scene.collection.objects.link(face_o)
face_o.shape_key_add(name="Basis", from_mix=False)
for mname in ("jawOpen", "lipCornerPullerL", "eyeClosedAndLidRaiserL"):
    kb = face_o.shape_key_add(name=mname, from_mix=False)
    kb.slider_min = -1.0
    kb.slider_max = 1.0

bst = bss._apply_actor_bake_to_hero(
    scene, arm_o, [face_o], loaded_bake.actors[10], "AbramsTest", fps=10.0, bake_fps=10.0
)
assert bst["baked_bones"] == 4, f"Expected 4 baked bones, got {{bst}}"
assert bst["baked_morphs"] == 3, f"Expected 3 baked morphs, got {{bst}}"
assert bst["cloth_colliders"] == 1, f"Expected 1 collider, got {{bst}}"

# Finding #7: arm_upper_L has +90 deg Z rest rotation and +10u parent-space X delta ->
# inv_rest_rot (-90 deg Z) rotates (+10, 0, 0) to (0, -10, 0) * SOURCE_METRES in pose-bone local rest space!
scene.frame_set(0); bpy.context.view_layer.update()
arm_pb = arm_o.pose.bones["arm_upper_L"]
expected_dp = Vector((0.0, -10.0 * bss.SOURCE_METRES, 0.0))
assert (arm_pb.location - expected_dp).length < 1e-4, f"Expected rest-space dp={{expected_dp}}, got {{arm_pb.location}}"

# Verify zero Python drivers on shape keys (pure F-curves!) and animated value at frame 4
sk = face_o.data.shape_keys
assert sk.animation_data is not None and sk.animation_data.action is not None
assert len(sk.animation_data.drivers) == 0
scene.frame_set(4)
bpy.context.view_layer.update()
assert abs(float(sk.key_blocks["jawOpen"].value) - 0.8) < 1e-3
assert abs(float(sk.key_blocks["lipCornerPullerL"].value) - 0.6) < 1e-3

# Finding #8: hidden COLLISION proxy capsule in DollyClothColliders sits at bone HEAD (not tail!)
# and uses bone-local scale without world (y, -x, z) swizzle.
col_grp = bpy.data.collections.get("DollyClothColliders")
assert col_grp is not None and len(col_grp.objects) == 1
cap = col_grp.objects[0]
assert cap.hide_viewport is True and cap.hide_render is True
assert cap.parent == arm_o and cap.parent_type == "BONE" and cap.parent_bone == "pelvis"
assert any(m.type == "COLLISION" for m in cap.modifiers)
assert len(cap.data.polygons) > 10
pelvis_bone = arm_o.data.bones["pelvis"]
expected_inv = Matrix.Translation((0.0, -float(pelvis_bone.length), 0.0))
assert (cap.matrix_parent_inverse.to_translation() - expected_inv.to_translation()).length < 1e-5
# Unhide temporarily so Blender's depsgraph evaluates cap.matrix_world on the hidden proxy object.
cap.hide_viewport = False
bpy.context.view_layer.update()
pelvis_head_world = (arm_o.matrix_world @ arm_o.pose.bones["pelvis"].matrix).to_translation()
assert (cap.matrix_world.to_translation() - pelvis_head_world).length < 1e-4, (
    f"Collider must sit at pelvis head {{pelvis_head_world}}, got {{cap.matrix_world.to_translation()}}"
)
cap.hide_viewport = True
mean_x = sum(v.co.x for v in cap.data.vertices) / len(cap.data.vertices)
mean_y = sum(v.co.y for v in cap.data.vertices) / len(cap.data.vertices)
assert abs(mean_x - 10.0 * bss.SOURCE_METRES) < 1e-3, f"Collider p0.x swizzled: mean_x={{mean_x}}"
assert abs(mean_y - 2.0 * bss.SOURCE_METRES) < 1e-3, f"Collider p0.y swizzled: mean_y={{mean_y}}"

# Verify DOLLY_PT_rig_main script includes Face / Morphs panel section
bhr.embed_rig_ui_script(scene)
assert "Face / Morphs" in bpy.data.texts["dolly_rig_ui.py"].as_string()

print("OK_DROP6_BLENDER52")
"""
            proc = subprocess.run(
                [str(exe), "--background", "--factory-startup", "--python-exit-code", "1", "--python-expr", probe],
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + "\n" + proc.stderr)
            self.assertIn("OK_DROP6_BLENDER52", proc.stdout, msg=proc.stderr)


if __name__ == "__main__":
    unittest.main()
