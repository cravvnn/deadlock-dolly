"""Unit and live-Blender integration tests for Dolly's clean-room Blender (.blend) exporter."""
from __future__ import annotations

import json
from pathlib import Path
import struct
import tempfile
import unittest

from dolly import blender_export, blender_map_builder
from dolly.blender_map_builder import (
    ExportedWorld,
    MapEnvironment,
    parse_default_ents,
    slice_world_gltf,
)
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project


SAMPLE_VENTS = """\
====0====
classname                      "light_environment"
angles                         [ 42.0, 140.0, 0.0 ]
color                          [ 255, 240, 215 ]
brightness                     2.4
skycolor                       [ 110, 155, 215 ]
skyintensity                   1.1
enabled                        true
====1====
classname                      "env_sky"
skyname                        resource_name:"materials/skybox/midtown_day.vmat"
====2====
classname                      "light_omni2"
origin                         [ 200.0, 0.0, 96.0 ]
angles                         [ 90.0, 0.0, 0.0 ]
color                          [ 255, 180, 110 ]
brightness                     1.5
brightness_lumens              800.0
range                          420.0
castshadows                    1
enabled                        true
====3====
classname                      "light_barn"
origin                         [ 99000.0, 99000.0, 0.0 ]
angles                         [ 0.0, 0.0, 0.0 ]
color                          [ 255, 255, 255 ]
brightness                     2.0
brightness_lumens              600.0
range                          300.0
outer_angle                    75.0
enabled                        true
====4====
classname                      "light_omni2"
origin                         [ 100.0, 0.0, 64.0 ]
enabled                        false
"""


def _write_synthetic_world_gltf(world_dir: Path) -> Path:
    """Write a minimal valid glTF 2.0 world with 3 cube nodes (Ring 1, Ring 2, Ring 3)."""
    world_dir.mkdir(parents=True, exist_ok=True)
    # Single unit triangle mesh [-1,-1,-1]..[1,1,1]
    verts = struct.pack("<9f", -1.0, -1.0, -1.0, 1.0, -1.0, 1.0, 0.0, 1.0, 0.0)
    (world_dir / "world.bin").write_bytes(verts)

    # Camera at Source (0, 0, 80) looking down +X -> glTF Y-up (0, 2.032, 0) looking down +Z!
    # Node 0: In front at glTF (0, 2.0, 20.0) -> Ring 1
    # Node 1: Behind camera at glTF (0, 2.0, -25.0) -> Ring 2 (shadow/reflection shell)
    # Node 2: Far away at glTF (500.0, 0.0, 0.0) -> Ring 3 (omitted)
    doc = {
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0, 1, 2]}],
        "nodes": [
            {"name": "in_front", "mesh": 0, "translation": [0.0, 2.0, 20.0]},
            {"name": "behind_cam", "mesh": 0, "translation": [0.0, 2.0, -25.0]},
            {"name": "far_away", "mesh": 0, "translation": [500.0, 0.0, 0.0]},
        ],
        "meshes": [
            {"name": "tri", "primitives": [{"attributes": {"POSITION": 0}}]},
        ],
        "accessors": [
            {
                "bufferView": 0,
                "componentType": 5126,
                "count": 3,
                "type": "VEC3",
                "min": [-1.0, -1.0, -1.0],
                "max": [1.0, 1.0, 1.0],
            }
        ],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(verts)}],
        "buffers": [{"uri": "world.bin", "byteLength": len(verts)}],
    }
    gltf = world_dir / "world.gltf"
    gltf.write_text(json.dumps(doc), encoding="utf-8")
    return gltf


class CleanRoomMapBuilderTests(unittest.TestCase):
    def test_parse_default_ents_reads_sun_sky_and_enabled_lights(self):
        env = parse_default_ents(SAMPLE_VENTS)
        self.assertEqual(env.sun_angles, (42.0, 140.0, 0.0))
        self.assertAlmostEqual(env.sun_brightness, 2.4, places=2)
        self.assertEqual(env.sky_name, "materials/skybox/midtown_day.vmat")
        self.assertGreater(env.sun_direction_source[2], 0.5)
        # Disabled light #4 is skipped; 2 enabled lights remain.
        self.assertEqual(len(env.lights), 2)
        self.assertEqual(env.lights[0].classname, "light_omni2")
        self.assertAlmostEqual(env.lights[0].lumens, 800.0)
        self.assertEqual(env.lights[1].classname, "light_barn")
        # sRGB -> linear RGB conversion keeps warm lamp colors richly saturated (green < sRGB 180/255).
        self.assertLess(env.lights[0].color[1], 0.55)

    def test_parse_default_ents_preserves_overcast_zero_sun_and_kelvin_lights(self):
        overcast_vents = """\
====0====
classname                      "light_environment"
angles                         [ 50.0, 120.0, 0.0 ]
brightness                     0.0
enabled                        true
====1====
classname                      "env_sky"
skyname                        resource_name:"materials/skybox/disabled_sky.vmat"
startdisabled                  true
====2====
classname                      "env_sky"
skyname                        resource_name:"materials/skybox/winter_active.vmat"
angles                         [ 0.0, 35.0, 0.0 ]
tint_color                     [ 255, 220, 200 ]
brightnessscale                1.25
startdisabled                  false
====3====
classname                      "light_omni2"
origin                         [ 0.0, 0.0, 64.0 ]
colormode                      1
colortemperature               2700.0
brightness_lumens              1200.0
size_params                    [ 16.0, 24.0, 0.1 ]
enabled                        true
====4====
classname                      "env_combined_light_probe_volume"
origin                         [ 128.0, -256.0, 96.0 ]
box_mins                       [ -512.0, -512.0, -128.0 ]
box_maxs                       [ 512.0, 512.0, 256.0 ]
edge_fade_dists                [ 32.0, 32.0, 16.0 ]
angles                         [ 0.0, 90.0, 0.0 ]
array_index                    7
indoor_outdoor_level           1
"""
        env = parse_default_ents(overcast_vents)
        self.assertEqual(env.sun_brightness, 0.0)
        self.assertEqual(env.sky_name, "materials/skybox/winter_active.vmat")
        self.assertAlmostEqual(env.sky_yaw, 35.0, places=2)
        self.assertAlmostEqual(env.sky_brightness_scale, 1.25, places=2)
        self.assertLess(env.sky_tint[2], env.sky_tint[0])
        self.assertEqual(len(env.lights), 1)
        # 2700K warm incandescent light: red > green > blue in linear RGB.
        r, g, b = env.lights[0].color
        self.assertGreater(r, g)
        self.assertGreater(g, b)
        self.assertGreater(env.lights[0].size_m[0], 0.3)
        self.assertEqual(len(env.probes), 1)
        self.assertEqual(env.probes[0].array_index, 7)
        self.assertEqual(env.probes[0].indoor_level, 1)
        self.assertEqual(env.probes[0].box_mins, (-512.0, -512.0, -128.0))
        self.assertEqual(env.probes[0].box_maxs, (512.0, 512.0, 256.0))
        self.assertEqual(env.probes[0].edge_fade_dists, (32.0, 32.0, 16.0))
        self.assertEqual(env.probes[0].angles, (0.0, 90.0, 0.0))

    def test_rebatched_gltf_exports_texcoord4_blend_weights_as_color1(self):
        """Source 2 environment_blend.vfx _TEXCOORD_4 must export as COLOR_1, and unpainted COLOR_0 (0,0,0,0) restores to white."""
        env = parse_default_ents(SAMPLE_VENTS)
        with tempfile.TemporaryDirectory(prefix="dolly-blend-col1-") as tmp:
            root = Path(tmp)
            world_dir = root / "world"
            world_dir.mkdir(parents=True, exist_ok=True)
            pos = struct.pack("<9f", -1.0, 1.0, 20.0, 1.0, 1.0, 20.0, 0.0, 3.0, 20.0)
            # Vertex 0 is unpainted (0,0,0,0) -> must restore to (1,1,1,1); Vertex 1 keeps valid tint.
            col0 = struct.pack("<12f", 0.0, 0.0, 0.0, 0.0, 0.5, 0.4, 0.3, 1.0, 1.0, 1.0, 1.0, 1.0)
            tc4 = struct.pack("<12f", 0.25, 0.0, 0.0, 0.0, 0.5, 0.1, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0)
            blob = pos + col0 + tc4
            (world_dir / "world.bin").write_bytes(blob)
            doc = {
                "asset": {"version": "2.0"},
                "scene": 0,
                "scenes": [{"nodes": [0]}],
                "nodes": [{"name": "wall", "mesh": 0}],
                "materials": [{"name": "brick_blend", "extras": {"vmat": {"ShaderName": "environment_blend.vfx"}}}],
                "meshes": [{
                    "name": "wall",
                    "primitives": [{
                        "material": 0,
                        "attributes": {"POSITION": 0, "COLOR_0": 1, "_TEXCOORD_4": 2},
                    }],
                }],
                "accessors": [
                    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [-1, 1, 20], "max": [1, 3, 20]},
                    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC4"},
                    {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC4"},
                ],
                "bufferViews": [
                    {"buffer": 0, "byteOffset": 0, "byteLength": len(pos)},
                    {"buffer": 0, "byteOffset": len(pos), "byteLength": len(col0)},
                    {"buffer": 0, "byteOffset": len(pos) + len(col0), "byteLength": len(tc4)},
                ],
                "buffers": [{"uri": "world.bin", "byteLength": len(blob)}],
            }
            gltf = world_dir / "world.gltf"
            gltf.write_text(json.dumps(doc), encoding="utf-8")
            exported = ExportedWorld("test_map", "current", gltf, world_dir, gltf, env)
            cam_samples = [{"frame": 0, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 70.0}]
            sliced = slice_world_gltf(
                exported, cam_samples, actor_positions_source=[], out_dir=root / "out",
                map_mode="strict_frustum", visible_margin_u=400.0,
            )
            r1 = json.loads(sliced.ring1_gltf.read_text(encoding="utf-8"))
            prim = r1["meshes"][0]["primitives"][0]
            self.assertIn("COLOR_0", prim["attributes"])
            self.assertIn("COLOR_1", prim["attributes"])
            self.assertEqual(r1["meshes"][0]["extras"].get("dolly_blend_weights_col"), 1)
            out_bin = sliced.ring1_gltf.with_suffix(".bin").read_bytes()
            c0_acc = r1["accessors"][prim["attributes"]["COLOR_0"]]
            c0_bv = r1["bufferViews"][c0_acc["bufferView"]]
            c0_vals = struct.unpack_from("<12f", out_bin, c0_bv["byteOffset"])
            self.assertEqual(c0_vals[:4], (1.0, 1.0, 1.0, 1.0))
            # Source 2 Viewer writes raw sRGB COLOR_0 bytes; rebatcher decodes sRGB 0.5 -> linear ~0.2140.
            self.assertAlmostEqual(c0_vals[4], ((0.5 + 0.055) / 1.055) ** 2.4, places=4)

    def test_stationary_directlight3_prioritized_over_closer_baked_lights(self):
        """Stationary directlight=3 arena floodlights must never be evicted by 50 closer directlight=1 baked lights."""
        from dolly.blender_map_builder import MapEnvironment, MapLightEntity

        baked_lights = tuple(
            MapLightEntity(
                classname="light_omni2",
                origin=(100.0 + i * 5.0, 0.0, 120.0),
                angles=(0.0, 0.0, 0.0),
                color=(1.0, 0.9, 0.8),
                brightness=1.0,
                lumens=250.0,
                range_u=512.0,
                outer_angle=90.0,
                cast_shadows=False,
                directlight=1,
            )
            for i in range(52)
        )
        arena_flood = MapLightEntity(
            classname="light_barn",
            origin=(0.0, 0.0, 2200.0),
            angles=(90.0, 0.0, 0.0),
            color=(0.75, 0.92, 1.0),
            brightness=0.67,
            lumens=62765.0,
            range_u=2500.0,
            outer_angle=95.0,
            cast_shadows=True,
            size_m=(27.4, 29.0),
            area_shape=1,
            directlight=3,
        )
        env = MapEnvironment(lights=baked_lights + (arena_flood,))
        with tempfile.TemporaryDirectory(prefix="dolly-dl3-prio-") as tmp:
            root = Path(tmp)
            world_dir = root / "world"
            gltf = _write_synthetic_world_gltf(world_dir)
            exported = ExportedWorld("test_map", "current", gltf, world_dir, gltf, env)
            cam_samples = [{"frame": 0, "position": [0.0, 0.0, 400.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 70.0}]
            sliced = slice_world_gltf(exported, cam_samples, actor_positions_source=[], out_dir=root / "out")
            self.assertEqual(len(sliced.active_lights), 48)
            self.assertEqual(sliced.active_lights[0].directlight, 3)
            self.assertAlmostEqual(sliced.active_lights[0].lumens, 62765.0)

    def test_parse_and_cull_fog_volumes_volumetric_lights_and_glow_sprites(self):
        """parse_default_ents extracts fog volumes, fog=2 lights, and glow sprites; slice_world_gltf frustum-culls them."""
        sample = """====0====
classname "env_volumetric_fog_volume"
targetname "alley_fog"
origin "[ 600.0, 0.0, 120.0 ]"
angles "[ 0.0, 0.0, 0.0 ]"
box_mins "[ -128.0, -128.0, -96.0 ]"
box_maxs "[ 128.0, 128.0, 96.0 ]"
fogstrength "0.25"
tintcolor "[ 255, 148, 0 ]"
overridetintcolor "true"
shape "1"
====1====
classname "env_volumetric_fog_volume"
targetname "behind_fog"
origin "[ -2400.0, 0.0, 120.0 ]"
box_mins "[ -128.0, -128.0, -96.0 ]"
box_maxs "[ 128.0, 128.0, 96.0 ]"
fogstrength "0.50"
====2====
classname "light_barn"
origin "[ 600.0, 0.0, 200.0 ]"
angles "[ 45.0, 0.0, 0.0 ]"
color "[ 209, 134, 213 ]"
brightness_lumens "6400.0"
range "800.0"
fog "2"
fogstrength "0.28"
====3====
classname "info_particle_system"
effect_name "particles/environmental/street_light_glow_01.vpcf"
origin "[ 500.0, 0.0, 320.0 ]"
tint_cp_color "[ 8, 27, 43 ]"
start_active "true"
====4====
classname "info_particle_system"
effect_name "particles/environmental/street_light_glow_02.vpcf"
origin "[ -1800.0, 0.0, 200.0 ]"
tint_cp_color "[ 50, 37, 28 ]"
start_active "true"
"""
        env = parse_default_ents(sample)
        self.assertEqual(len(env.fog_volumes), 2)
        self.assertEqual(env.fog_volumes[0].shape, 1)
        self.assertTrue(env.fog_volumes[0].override_tint)
        self.assertEqual(len(env.lights), 1)
        self.assertEqual(env.lights[0].fog_mode, 2)
        self.assertAlmostEqual(env.lights[0].fog_strength, 0.28, places=3)
        self.assertEqual(len(env.glow_sprites), 2)
        self.assertTrue(env.glow_sprites[0].is_beam)
        self.assertFalse(env.glow_sprites[1].is_beam)

        with tempfile.TemporaryDirectory(prefix="dolly-atmo-cull-") as tmp:
            root = Path(tmp)
            world_dir = root / "world"
            gltf = _write_synthetic_world_gltf(world_dir)
            exported = ExportedWorld("test_map", "current", gltf, world_dir, gltf, env)
            # Camera at (0, 0, 80) looking down +X (yaw=0) -> keeps +X entities, culls behind-camera -X entities.
            cam_samples = [{"frame": 0, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 70.0}]
            sliced = slice_world_gltf(exported, cam_samples, actor_positions_source=[], out_dir=root / "out")
            self.assertEqual([fv.name for fv in sliced.active_fog_volumes], ["alley_fog"])
            self.assertEqual(len(sliced.active_volumetric_lights), 1)
            self.assertEqual([gs.effect for gs in sliced.active_glow_sprites], ["street_light_glow_01.vpcf"])

    def test_slice_world_gltf_three_rings_and_light_filtering(self):
        env = parse_default_ents(SAMPLE_VENTS)
        with tempfile.TemporaryDirectory(prefix="dolly-gltf-slice-") as tmp:
            root = Path(tmp)
            world_dir = root / "world"
            gltf = _write_synthetic_world_gltf(world_dir)
            exported = ExportedWorld("test_map", "current", gltf, world_dir, gltf, env)
            cam_samples = [{"frame": 0, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 70.0}]

            sliced = slice_world_gltf(
                exported,
                cam_samples,
                actor_positions_source=[[600.0, 0.0, 0.0]],
                out_dir=root / "out",
                map_mode="full_with_shell",
                visible_margin_u=400.0,
                shadow_margin_u=1600.0,
            )
            self.assertEqual(sliced.ring1_nodes, 1)
            self.assertEqual(sliced.ring2_nodes, 1)
            self.assertEqual(sliced.omitted_nodes, 1)
            self.assertIsNotNone(sliced.ring1_gltf)
            self.assertIsNotNone(sliced.ring2_gltf)
            # Only the nearby light_omni2 survives; the light_barn at 99000u is culled.
            self.assertEqual(len(sliced.active_lights), 1)
            self.assertEqual(sliced.active_lights[0].classname, "light_omni2")

            r1 = json.loads(sliced.ring1_gltf.read_text(encoding="utf-8"))
            self.assertEqual([n["name"] for n in r1["nodes"]], ["in_front"])
            r2 = json.loads(sliced.ring2_gltf.read_text(encoding="utf-8"))
            self.assertEqual([n["name"] for n in r2["nodes"]], ["behind_cam"])

    def test_strict_frustum_culls_behind_camera_triangles_inside_single_mesh(self):
        """A single giant mesh spanning front and behind camera keeps ONLY in-frustum triangles."""
        env = parse_default_ents(SAMPLE_VENTS)
        with tempfile.TemporaryDirectory(prefix="dolly-strict-frustum-") as tmp:
            root = Path(tmp)
            world_dir = root / "world"
            world_dir.mkdir(parents=True, exist_ok=True)
            # Camera at Source (0, 0, 80) looking down +X -> glTF Y-up (0, 2.032, 0) looking down +Z.
            # Triangle 0: in front at z = +20m (KEEP)
            # Triangle 1: behind camera at z = -20m (DROP)
            # Triangle 2: far off to the side at x = +80m, z = +10m (DROP)
            verts = struct.pack(
                "<27f",
                -1.0, 1.0, 20.0,   1.0, 1.0, 20.0,   0.0, 3.0, 20.0,
                -1.0, 1.0, -20.0,  1.0, 1.0, -20.0,  0.0, 3.0, -20.0,
                79.0, 1.0, 10.0,  81.0, 1.0, 10.0,  80.0, 3.0, 10.0,
            )
            (world_dir / "world.bin").write_bytes(verts)
            doc = {
                "asset": {"version": "2.0"},
                "scene": 0,
                "scenes": [{"nodes": [0]}],
                "nodes": [{"name": "giant_chunk", "mesh": 0}],
                "meshes": [{"name": "giant_chunk", "primitives": [{"attributes": {"POSITION": 0}}]}],
                "accessors": [{
                    "bufferView": 0,
                    "componentType": 5126,
                    "count": 9,
                    "type": "VEC3",
                    "min": [-1.0, 1.0, -20.0],
                    "max": [81.0, 3.0, 20.0],
                }],
                "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(verts)}],
                "buffers": [{"uri": "world.bin", "byteLength": len(verts)}],
            }
            gltf = world_dir / "world.gltf"
            gltf.write_text(json.dumps(doc), encoding="utf-8")
            exported = ExportedWorld("test_map", "current", gltf, world_dir, gltf, env)
            cam_samples = [{"frame": 0, "position": [0.0, 0.0, 80.0], "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 70.0}]

            sliced = slice_world_gltf(
                exported,
                cam_samples,
                actor_positions_source=[],
                out_dir=root / "out",
                map_mode="strict_frustum",
                visible_margin_u=400.0,
            )
            self.assertIsNotNone(sliced.ring1_gltf)
            self.assertIsNone(sliced.ring2_gltf)
            self.assertEqual(sliced.ring2_nodes, 0)
            r1 = json.loads(sliced.ring1_gltf.read_text(encoding="utf-8"))
            self.assertEqual(len(r1["meshes"]), 1)
            pos_acc = r1["accessors"][r1["meshes"][0]["primitives"][0]["attributes"]["POSITION"]]
            # Only the 3 vertices of the in-front triangle (z = +20m) survive!
            self.assertEqual(pos_acc["count"], 3)
            self.assertGreater(pos_acc["min"][2], 15.0)

    def test_vtex_png_index_resolves_nested_map_pngs_and_prefers_texcache(self):
        from dolly import blender_scene_script

        with tempfile.TemporaryDirectory(prefix="dolly-vtex-idx-") as tmp:
            wdir = Path(tmp)
            nested = wdir / "maps" / "dl_midtown" / "asphalt_road_01b_color_tga_671a371a.png"
            nested.parent.mkdir(parents=True, exist_ok=True)
            nested.write_bytes(b"full")
            cached = wdir / "_texcache_1024" / "asphalt_road_01b_color_tga_671a371a.png"
            cached.parent.mkdir(parents=True, exist_ok=True)
            cached.write_bytes(b"1k")
            lm = wdir / "lightmaps" / "directional_irradiance_sh2_lum.png"
            lm.parent.mkdir(parents=True, exist_ok=True)
            lm.write_bytes(b"lm")

            idx_full = blender_scene_script._build_vtex_png_index(wdir, map_texture_max_size=0)
            idx_1k = blender_scene_script._build_vtex_png_index(wdir, map_texture_max_size=1024)

            vtex = "materials/streets/asphalt_road_01b_color_tga_671a371a.vtex"
            self.assertEqual(
                blender_scene_script._find_vtex_png(wdir, vtex, 0, idx_full),
                nested,
            )
            self.assertEqual(
                blender_scene_script._find_vtex_png(wdir, vtex, 1024, idx_1k),
                cached,
            )
            self.assertIsNone(
                blender_scene_script._find_vtex_png(wdir, "materials/default/default_mask.vtex", 1024, idx_1k)
            )
            self.assertNotIn("directional_irradiance_sh2_lum", idx_full)

            # Parent directories named 'lightmaps' or '_texcache_*' above world_dir must NOT exclude map PNGs.
            nested_root = Path(tmp) / "lightmaps" / "world_dir"
            sample = nested_root / "maps" / "dl_midtown" / "brick_wall_01.png"
            sample.parent.mkdir(parents=True, exist_ok=True)
            sample.write_bytes(b"brick")
            idx_parent = blender_scene_script._build_vtex_png_index(nested_root, map_texture_max_size=0)
            self.assertEqual(
                blender_scene_script._find_vtex_png(nested_root, "materials/brick_wall_01.vtex", 0, idx_parent),
                sample,
            )

            # Secondary textures extracted into extra_textures/ resolve cleanly via _build_vtex_png_index.
            extra_png = wdir / "extra_textures" / "materials" / "glass" / "glass_shop_01_mask1_tga_23c6299c.png"
            extra_png.parent.mkdir(parents=True, exist_ok=True)
            extra_png.write_bytes(b"mask1")
            idx_extra = blender_scene_script._build_vtex_png_index(wdir, map_texture_max_size=0)
            self.assertEqual(
                blender_scene_script._find_vtex_png(
                    wdir, "materials/glass/glass_shop_01_mask1_tga_23c6299c.vtex", 0, idx_extra
                ),
                extra_png,
            )


class BlenderExportLiveTests(unittest.TestCase):
    def test_find_blender_and_assemble_stage_when_installed(self):
        try:
            exe, ver = blender_export.find_blender()
        except FileNotFoundError:
            self.skipTest("Blender 4.2+ not installed on this runner")
        self.assertGreaterEqual(ver, blender_export.MIN_BLENDER_VERSION)
        self.assertTrue(exe.is_file())

        proj = Project(
            name="Unit Test Stage",
            keyframes=[
                Keyframe(time=0.0, x=0.0, y=0.0, z=96.0, pitch=5.0, yaw=0.0, roll=0.0, fov=75.0),
                Keyframe(time=1.0, x=120.0, y=20.0, z=104.0, pitch=2.0, yaw=15.0, roll=0.0, fov=70.0),
            ],
            objects=[
                PlacedObject(
                    library_id="crate",
                    kind="prop",
                    name="Test Hero",
                    model="models/heroes_staging/atlas_detective_v2/atlas_detective.vmdl_c",
                    position=(240.0, 0.0, 0.0),
                    angles=(0.0, 180.0, 0.0),
                ),
            ],
        )
        with tempfile.TemporaryDirectory(prefix="dolly-blend-test-") as tmp:
            out_blend = Path(tmp) / "test_stage.blend"
            result = blender_export.export_project_to_blender(
                proj,
                out_blend,
                game_path="",
                options=blender_export.BlenderExportOptions(
                    render_engine="cycles",
                    map_mode="none",
                    fps=30.0,
                    width=1280,
                    height=720,
                ),
            )
            self.assertTrue(out_blend.is_file())
            self.assertGreater(out_blend.stat().st_size, 10_000)
            self.assertEqual(result.render_engine, "CYCLES")
            self.assertEqual(result.heroes, 1)
            self.assertEqual(result.frame_start, 0)
            self.assertEqual(result.frame_end, 30)

    def test_live_shader_graph_invariants_in_blender(self):
        """Verify overlay translucency remap, emission preservation, single (1-Metallic), and snow metallic."""
        import subprocess

        try:
            exe, _ver = blender_export.find_blender()
        except FileNotFoundError:
            self.skipTest("Blender 5.3+ not installed on this runner")

        repo_root = Path(__file__).resolve().parents[1]
        probe = f"""
import sys, tempfile
from pathlib import Path
sys.path.insert(0, {str(repo_root)!r})
import bpy
from dolly import blender_scene_script as bss

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene

def make_obj(name, vmat, fn):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([(0,0,0),(1,0,0),(0,1,0)], [], [(0,1,2)])
    obj = bpy.data.objects.new(name, mesh)
    scene.collection.objects.link(obj)
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    mat["vmat"] = vmat
    obj.data.materials.append(mat)
    bsdf = next(n for n in mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    fn(mat, mat.node_tree, bsdf)
    return obj, mat, bsdf

img_col = bpy.data.images.new("test_rune_color.png", 4, 4)
img_em = bpy.data.images.new("hero_glow_mask.png", 4, 4)

obj_a, mat_a, bsdf_a = make_obj(
    "rune_overlay",
    {{"ShaderName": "citadel_overlay.vfx", "VectorParams": {{"g_vColorTranslucencyInputRange": [0.1, 0.8, 0, 0], "g_vColorTranslucencyOutputRange": [0.0, 1.0, 0, 0]}}}},
    lambda m, nt, b: (lambda t: (setattr(t, "image", img_col), nt.links.new(t.outputs["Color"], b.inputs["Base Color"]), nt.links.new(t.outputs["Alpha"], b.inputs["Alpha"])))(nt.nodes.new("ShaderNodeTexImage")),
)
obj_b, mat_b, bsdf_b = make_obj(
    "hero_non_flag_em",
    {{"ShaderName": "pbr.vfx", "IntParams": {{}}}},
    lambda m, nt, b: (lambda t: (setattr(t, "image", img_em), nt.links.new(t.outputs["Color"], b.inputs["Emission Color"]), setattr(b.inputs["Emission Strength"], "default_value", 1.2)))(nt.nodes.new("ShaderNodeTexImage")),
)
obj_c, mat_c, bsdf_c = make_obj(
    "zero_scale_em",
    {{"ShaderName": "pbr.vfx", "IntParams": {{"F_SELF_ILLUM": 1}}, "FloatParams": {{"g_flSelfIllumScale1": 0.0}}}},
    lambda m, nt, b: (lambda t: (setattr(t, "image", img_em), nt.links.new(t.outputs["Color"], b.inputs["Emission Color"]), setattr(b.inputs["Emission Strength"], "default_value", 1.0)))(nt.nodes.new("ShaderNodeTexImage")),
)
obj_d, mat_d, bsdf_d = make_obj(
    "solid_em",
    {{"ShaderName": "pbr.vfx", "IntParams": {{"F_SELF_ILLUM": 1}}, "FloatParams": {{"g_flSelfIllumScale1": 2.0}}}},
    lambda m, nt, b: (setattr(b.inputs["Emission Color"], "default_value", (1.0, 0.5, 0.2, 1.0)), setattr(b.inputs["Emission Strength"], "default_value", 1.0)),
)
img_def_mask = bpy.data.images.new("default_mask_tga_344101f8.vtex", 4, 4)
obj_e, mat_e, bsdf_e = make_obj(
    "broadway_neon_sign",
    {{"ShaderName": "pbr.vfx", "IntParams": {{"F_SELF_ILLUM": 1}}, "FloatParams": {{"g_flSelfIllumScale1": 2.65, "g_flSelfIllumAlbedoFactor1": 1.0}}}},
    lambda m, nt, b: (
        (lambda tc, tm: (
            setattr(tc, "image", img_col), nt.links.new(tc.outputs["Color"], b.inputs["Base Color"]),
            setattr(tm, "image", img_def_mask), nt.links.new(tm.outputs["Color"], b.inputs["Emission Color"]),
            setattr(b.inputs["Emission Strength"], "default_value", 0.0),
        ))(nt.nodes.new("ShaderNodeTexImage"), nt.nodes.new("ShaderNodeTexImage"))
    ),
)
bss._upgrade_source2_materials([obj_a, obj_b, obj_c, obj_d, obj_e])
assert bsdf_a.inputs["Alpha"].links[0].from_node.type == "MAP_RANGE"
assert mat_a.surface_render_method == "DITHERED"
assert abs(bsdf_b.inputs["Emission Strength"].default_value - 1.2) < 1e-4
assert abs(bsdf_c.inputs["Emission Strength"].default_value - 0.0) < 1e-4
assert abs(bsdf_d.inputs["Emission Strength"].default_value - 2.0) < 1e-4
assert abs(bsdf_e.inputs["Emission Strength"].default_value - 2.65) < 1e-4
assert bsdf_e.inputs["Emission Color"].links[0].from_node.image == img_col
assert bss._apply_hero_npr_shader(scene, [obj_d], hero_name="Mina")["hero_npr_eevee53"] == 1
npr_grp = next((n for n in mat_d.node_tree.nodes if n.type == "GROUP" and n.node_tree and n.node_tree.name == "Dolly | Deadlock Hero NPR"), None)
assert npr_grp is not None
assert abs(npr_grp.inputs["Emission Strength"].default_value - 2.90) < 1e-3
ctrl_grp = bpy.data.node_groups.get("Dolly | Mina Rim Controls")
assert ctrl_grp is not None and len([n for n in ctrl_grp.nodes if n.type in {{"VALUE", "RGB"}}]) == 9
assert any(s.name == "Environment Tint" and s.in_out == "OUTPUT" for s in ctrl_grp.interface.items_tree)
assert any(n.type == "GROUP" and n.node_tree and n.node_tree.name == "Dolly | Deadlock Hero NPR (Cycles)" for n in mat_d.node_tree.nodes)
obj_hzero, mat_hzero, _ = make_obj(
    "hero_zero_hi_rim",
    {{
        "ShaderName": "pbr.vfx",
        "FloatParams": {{"g_flHighlightTintBrightness1": 0.0}},
        "VectorParams": {{"TextureRimLightMask1": [0.0, 0.0, 0.0, 0.0]}},
    }},
    lambda m, nt, b: None,
)
assert bss._apply_hero_npr_shader(scene, [obj_hzero], hero_name="AbramsTest")["hero_npr_eevee53"] == 1
npr_hz = next(n for n in mat_hzero.node_tree.nodes if n.type == "GROUP" and n.node_tree and n.node_tree.name == "Dolly | Deadlock Hero NPR")
assert max(float(v) for v in npr_hz.inputs["Highlight Tint"].default_value[:3]) < 1e-4
assert not npr_hz.inputs["Rim Strength"].is_linked and abs(float(npr_hz.inputs["Rim Strength"].default_value)) < 1e-4
assert abs(float(npr_hz.inputs["Transmissive Strength"].default_value)) < 1e-4
rim_hz = next(n for n in mat_hzero.node_tree.nodes if n.type == "GROUP" and n.node_tree and n.node_tree.name == "Dolly | Hero NPR Rim")
assert not rim_hz.inputs["Strength"].is_linked and abs(float(rim_hz.inputs["Strength"].default_value)) < 1e-4
cyc_hz = next(n for n in mat_hzero.node_tree.nodes if n.type == "GROUP" and n.node_tree and n.node_tree.name == "Dolly | Deadlock Hero NPR (Cycles)")
assert "Metallic" in cyc_hz.inputs
obj_add, mat_add, _ = make_obj(
    "prof_dynamo_glass",
    {{
        "ShaderName": "pbr.vfx",
        "IntParams": {{"F_ADDITIVE_BLEND": 1, "F_TRANSLUCENT": 1}},
        "FloatParams": {{"g_flAlphaAnglePower1": -1.54, "g_flOpacityScale1": 0.498}},
    }},
    lambda m, nt, b: None,
)
obj_void, mat_void, _ = make_obj(
    "prof_dynamo_void",
    {{
        "ShaderName": "pbr.vfx",
        "IntParams": {{"F_UNLIT": 1}},
        "VectorParams": {{"g_vColorTint1": [0, 0, 0, 0]}},
    }},
    lambda m, nt, b: None,
)
bss._upgrade_source2_materials([obj_add, obj_void], pack_images=False)
assert mat_add.surface_render_method == "BLENDED"
assert any(n.type == "ADD_SHADER" for n in mat_add.node_tree.nodes)
assert any(n.type == "MATH" and n.operation == "POWER" for n in mat_add.node_tree.nodes)
assert bss._apply_hero_npr_shader(scene, [obj_add, obj_void], hero_name="DynamoTest")["hero_npr_eevee53"] == 0
assert sum(1 for n in mat_d.node_tree.nodes if n.type == "FRAME") == 3
if hasattr(bpy.types, "ShaderNodeLightAccumulation"):
    grp_types = {{n.bl_idname for n in npr_grp.node_tree.nodes}}
    assert sum(1 for n in npr_grp.node_tree.nodes if n.bl_idname == "ShaderNodeLightAccumulation") == 2
    assert "ShaderNodeLightEvaluation" in grp_types
    assert "ShaderNodeLightInfo" in grp_types
    assert "ShaderNodeShadowRaycast" in grp_types
    assert sum(1 for n in npr_grp.node_tree.nodes if n.type != "FRAME" and abs(n.location.x) < 1 and abs(n.location.y) < 1) <= 1
rim_tree = bpy.data.node_groups.get("Dolly | Hero NPR Rim")
assert rim_tree is not None and not any(n.type == "MATH" and n.operation == "DIVIDE" for n in rim_tree.nodes)
assert any(n.type == "OUTPUT_MATERIAL" and n.target == "EEVEE" for n in mat_d.node_tree.nodes)
assert any(n.type == "OUTPUT_MATERIAL" and n.target == "CYCLES" for n in mat_d.node_tree.nodes)
bss._configure_render_engine(scene, "eevee", 1280, 720, 60.0)
assert scene.view_settings.view_transform == "Standard"
assert scene.cycles.transparent_max_bounces == 16
assert bss._setup_deadlock_compositor(scene, {{"sky_name": "dl_midtown_winter_01.vmat", "fog_start_u": 1000.0, "fog_end_u": 27000.0}})
assert "Dolly | Hable Filmic Tonemap" in bpy.data.node_groups
assert scene.get("dolly_use_deadlock_tonemap") == 1.0
assert abs(float(scene.get("dolly_tonemap_exposure", 0.0)) - 2.92) < 1e-4
assert "dolly_white_balance_temp" in scene and "dolly_white_balance_tint" in scene
# Verify Hero NPR default is no-Fresnel (Rim Strength == 0.0) and COLOR_0 vertex colors linearize from sRGB.
obj_vc, mat_vc, _ = make_obj("hero_vc_shawl", {{"ShaderName": "pbr.vfx", "IntParams": {{"F_VERTEX_COLOR": 1}}}}, lambda m, nt, b: None)
ca_vc = obj_vc.data.color_attributes.new(name="Color", type="FLOAT_COLOR", domain="CORNER")
for ci in range(len(ca_vc.data)):
    ca_vc.data[ci].color = (0.231, 0.231, 0.231, 1.0)
bss._apply_hero_npr_shader(scene, [obj_vc], hero_name="GeistTest")
rim_ctrl = bpy.data.node_groups.get("Dolly | GeistTest Rim Controls")
assert rim_ctrl is not None and any(n.type == "VALUE" and "Rim Strength" in n.label and abs(n.outputs[0].default_value) < 1e-5 for n in rim_ctrl.nodes)
assert 0.035 <= ca_vc.data[0].color[0] <= 0.055, f"COLOR_0 not linearized: {{ca_vc.data[0].color[0]}}"
with tempfile.TemporaryDirectory() as td:
    dc = bpy.data.images.new("dc.exr", 4, 4, float_buffer=True)
    dc_path = Path(td) / "dc.exr"
    dc.file_format = "OPEN_EXR"
    dc.filepath_raw = str(dc_path)
    dc.save()
    mesh_m = bpy.data.meshes.new("lm_mesh")
    mesh_m.from_pydata([(0,0,0),(1,0,0),(0,1,0)], [], [(0,1,2)])
    for nm in ("UV0", "UV1", "UV2"):
        mesh_m.uv_layers.new(name=nm)
    obj_m = bpy.data.objects.new("lm_mesh", mesh_m)
    col_m = bpy.data.collections.new("TestMap")
    scene.collection.children.link(col_m)
    col_m.objects.link(obj_m)
    mat_m = bpy.data.materials.new("metal_wall")
    mat_m.use_nodes = True
    next(n for n in mat_m.node_tree.nodes if n.type == "BSDF_PRINCIPLED").inputs["Metallic"].default_value = 0.5
    obj_m.data.materials.append(mat_m)
    cnt, _ = bss._apply_source2_baked_lightmaps(scene, col_m, str(dc_path))
    assert cnt == 1
    bsdf_lm = next(n for n in obj_m.material_slots[0].material.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    assert bsdf_lm.inputs["Metallic"].links[0].from_node.type == "GROUP"
    assert bsdf_lm.inputs["Metallic"].links[0].from_node.node_tree.name == "Dolly | Winter Snow"
    sh2_grp = bsdf_lm.inputs["Emission Color"].links[0].from_node
    assert sh2_grp.type == "GROUP" and sh2_grp.node_tree.name.startswith("Dolly | Source 2 BakedSH2")
    em_out_n = next(n for n in sh2_grp.node_tree.nodes if n.type == "GROUP_OUTPUT")
    baked_em_vis = em_out_n.inputs["Emission Color"].links[0].from_node.inputs[0].links[0].from_node
    # BakedSH2 emission must be gated to camera/glossy rays (no Cycles diffuse GI double-bounce).
    vis_gate = baked_em_vis.inputs[3].links[0].from_node
    assert vis_gate.inputs[0].links[0].from_node.type == "LIGHT_PATH"
    baked_em_n = baked_em_vis.inputs[0].links[0].from_node
    fac_node = baked_em_n.inputs[3].links[0].from_node
    assert {{fac_node.inputs[0].links[0].from_node.type, fac_node.inputs[1].links[0].from_node.type}} == {{"GROUP", "MAP_RANGE"}}
    # Verify wood_rough_01_color stays sRGB and F_LAYER1_BIPLANAR uses BOX projection.
    mat_w = bpy.data.materials.new("wood_rough_test")
    mat_w.use_nodes = True
    mat_w["vmat"] = {{"ShaderName": "environment_layer.vfx", "IntParams": {{"F_LAYER1_BIPLANAR": 1}}}}
    nt_w = mat_w.node_tree
    bsdf_w = next(n for n in nt_w.nodes if n.type == "BSDF_PRINCIPLED")
    tex_w = nt_w.nodes.new("ShaderNodeTexImage")
    tex_w.image = bpy.data.images.new("wood_rough_01_color_png.vtex", 16, 16)
    nt_w.links.new(tex_w.outputs["Color"], bsdf_w.inputs["Base Color"])
    obj_w = bpy.data.objects.new("wood_w", mesh_m)
    obj_w.data.materials.append(mat_w)
    bss._upgrade_source2_materials([obj_w], pack_images=False)
    assert tex_w.image.colorspace_settings.name == "sRGB"
    assert tex_w.projection == "BOX"
    # Verify environment_parallax_layered.vfx honors TextureSelfIllumMask2/3=[0,0,0,0] (unlit windows stay unlit).
    mat_px = bpy.data.materials.new("glass_shop_01_unlit")
    mat_px.use_nodes = True
    mat_px["vmat"] = {{
        "ShaderName": "environment_parallax_layered.vfx",
        "FloatParams": {{"g_flEmissiveLevel2": 1.0, "g_flEmissiveLevel3": 0.5}},
        "VectorParams": {{"TextureSelfIllumMask2": [0, 0, 0, 0], "TextureLayer3SelfIllumMask": [0, 0, 0, 0]}},
        "TextureParams": {{"g_tColor2": "test_c2.vtex"}},
    }}
    obj_px = bpy.data.objects.new("px_w", mesh_m)
    obj_px.data.materials.append(mat_px)
    bss._upgrade_source2_materials([obj_px], pack_images=False)
    bsdf_px = next(n for n in mat_px.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    assert abs(bsdf_px.inputs["Emission Strength"].default_value) < 1e-4
    # Verify g_fLayerSelfIllumScale1 wires g_tPacked1 Alpha channel on RGBA packed masks.
    p1_path = Path(td) / "stone_glyph_packed.png"
    p1_img = bpy.data.images.new("stone_glyph_packed.png", 4, 4, alpha=True)
    p1_img.pixels = [1.0, 1.0, 1.0, 0.1] * 16
    p1_img.filepath_raw = str(p1_path)
    p1_img.file_format = "PNG"
    p1_img.save()
    mat_g = bpy.data.materials.new("stone_museum_artifact_01_glow")
    mat_g.use_nodes = True
    mat_g["vmat"] = {{
        "ShaderName": "environment_blend.vfx",
        "FloatParams": {{"g_fLayerSelfIllumScale1": 5.0}},
        "VectorParams": {{"g_vLayerSelfIllumTint1": [0.0, 0.43, 1.0, 0.0]}},
        "TextureParams": {{"g_tPacked1": "materials/stone/stone_glyph_packed.vtex"}},
    }}
    obj_g = bpy.data.objects.new("glyph_w", mesh_m)
    obj_g.data.materials.append(mat_g)
    bss._upgrade_source2_materials([obj_g], world_dir=Path(td), pack_images=False)
    bsdf_g = next(n for n in mat_g.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    assert abs(bsdf_g.inputs["Emission Strength"].default_value - 5.0) < 1e-3
    assert bsdf_g.inputs["Emission Color"].is_linked
    # Verify single-channel Red-only g_tPacked1 (e.g. trade_booth_screen) uses SeparateColor.Red!
    p1r_path = Path(td) / "trade_screen_mask.png"
    p1r_img = bpy.data.images.new("trade_screen_mask.png", 4, 4, alpha=True)
    p1r_img.pixels = [0.85, 0.0, 0.0, 1.0] * 16
    p1r_img.filepath_raw = str(p1r_path)
    p1r_img.file_format = "PNG"
    p1r_img.save()
    mat_tr = bpy.data.materials.new("trade_booth_screen")
    mat_tr.use_nodes = True
    mat_tr["vmat"] = {{
        "ShaderName": "environment_layer.vfx",
        "FloatParams": {{"g_fLayerSelfIllumScale1": 1.028}},
        "TextureParams": {{"g_tPacked1": "materials/trade_screen_mask.vtex"}},
    }}
    obj_tr = bpy.data.objects.new("trade_tr", mesh_m)
    obj_tr.data.materials.append(mat_tr)
    bss._upgrade_source2_materials([obj_tr], world_dir=Path(td), pack_images=False)
    assert any(n.type == "SEPARATE_COLOR" for n in mat_tr.node_tree.nodes)
    # Verify cosmic_veil.vfx wires a camera-ray translucent veil (never an opaque wall or shadow caster).
    obj_veil, mat_veil, _ = make_obj("cosmic_veil", {{"ShaderName": "cosmic_veil.vfx"}}, lambda m, nt, b: None)
    bss._upgrade_source2_materials([obj_veil], pack_images=False)
    assert mat_veil.surface_render_method == "BLENDED"
    assert any(n.type == "LIGHT_PATH" for n in mat_veil.node_tree.nodes)
    assert any(n.type == "BSDF_TRANSPARENT" for n in mat_veil.node_tree.nodes)
    # Verify _bake_snow_sky_heightmap fallback packs a genuine non-zero file-backed image (never blank GENERATED!).
    roof_m = bpy.data.meshes.new("solid_roof")
    roof_m.from_pydata([(0,0,5),(4,0,5),(0,4,5)], [], [(0,1,2)])
    roof_o = bpy.data.objects.new("solid_roof", roof_m)
    col_m.objects.link(roof_o)
    sky_h = bss._bake_snow_sky_heightmap(scene, col_m, {{}}, res=16)
    assert sky_h is not None and sky_h["image"].packed_file is not None and max(sky_h["image"].pixels) > 0.01
    # Verify hero NPR outline material gates Cycles backfacing via ShaderNodeNewGeometry (never black-wraps heroes in Cycles).
    ol_m = bss._get_or_create_hero_outline_material((0.05, 0.02, 0.02))
    assert any(n.type == "NEW_GEOMETRY" for n in ol_m.node_tree.nodes)
    # Verify vehicle/metal parity: F_CLEAR_COAT, crisp non-ground RCB, MCB metal boost (skipped on asphalt),
    # opaque metallic vehicle windshields & emissive lamp globes, no 0.35 emission floor, and high-bloom lamps.
    obj_car, mat_car, bsdf_car = make_obj(
        "classic_car_02_remodel",
        {{"ShaderName": "pbr.vfx", "IntParams": {{"F_CLEAR_COAT": 1}}, "VectorParams": {{"TextureClearCoatRoughness1": [0.078431, 0.078431, 0.078431, 0]}}}},
        lambda m, nt, b: None,
    )
    obj_taxi, mat_taxi, bsdf_taxi = make_obj(
        "vechicle_bus",
        {{"ShaderName": "environment_layer.vfx", "VectorParams": {{"g_vLayerRoughnessContrastBrightness1": [0.468, -0.40, 0, 0]}}}},
        lambda m, nt, b: setattr(b.inputs["Roughness"], "default_value", 0.33),
    )
    obj_chrome, mat_chrome, bsdf_chrome = make_obj(
        "vechicle_bus_metal",
        {{"ShaderName": "environment_layer.vfx", "VectorParams": {{"g_vLayerMetalnessContrastBrightness1": [1.0, 0.5, 0, 0]}}}},
        lambda m, nt, b: setattr(b.inputs["Metallic"], "default_value", 0.4),
    )
    obj_asph, mat_asph, bsdf_asph = make_obj(
        "asphalt_broadway_01",
        {{"ShaderName": "environment_blend.vfx", "VectorParams": {{"g_vLayerRoughnessContrastBrightness1": [0.485, -0.485, 0, 0], "g_vLayerMetalnessContrastBrightness1": [1.0, 0.5, 0, 0]}}}},
        lambda m, nt, b: (setattr(b.inputs["Roughness"], "default_value", 0.30), setattr(b.inputs["Metallic"], "default_value", 0.0)),
    )
    obj_vglass, mat_vglass, bsdf_vglass = make_obj(
        "classic_car_01_glass",
        {{"ShaderName": "pbr.vfx", "IntParams": {{"F_SELF_ILLUM": 1}}, "FloatParams": {{"g_flSelfIllumScale1": 0.15}}}},
        lambda m, nt, b: setattr(b.inputs["Metallic"], "default_value", 0.88),
    )
    obj_lglass, mat_lglass, bsdf_lglass = make_obj(
        "park_lantern_glass_01",
        {{"ShaderName": "pbr.vfx", "IntParams": {{"F_SELF_ILLUM": 1}}, "FloatParams": {{"g_flSelfIllumScale1": 0.957}}}},
        lambda m, nt, b: None,
    )
    obj_lamp, mat_lamp, bsdf_lamp = make_obj(
        "street_lamp_illum_01",
        {{"ShaderName": "pbr.vfx", "IntParams": {{"F_SELF_ILLUM": 1, "F_OVERRIDE_BLOOM_AMOUNT": 1}}, "FloatParams": {{"g_flSelfIllumScale1": 0.638, "g_flOverrideBloomAmount1": 6.12}}}},
        lambda m, nt, b: None,
    )
    obj_smet, mat_smet, bsdf_smet = make_obj(
        "simple_metal_a",
        {{"ShaderName": "environment_simple.vfx"}},
        lambda m, nt, b: (setattr(b.inputs["Metallic"], "default_value", 0.0), setattr(b.inputs["Roughness"], "default_value", 1.0)),
    )
    obj_sprop, mat_sprop, bsdf_sprop = make_obj(
        "simple_prop_painted_01a",
        {{"ShaderName": "environment_simple.vfx"}},
        lambda m, nt, b: (setattr(b.inputs["Metallic"], "default_value", 0.0), setattr(b.inputs["Roughness"], "default_value", 1.0)),
    )
    bss._upgrade_source2_materials([obj_car, obj_taxi, obj_chrome, obj_asph, obj_vglass, obj_lglass, obj_lamp, obj_smet, obj_sprop], pack_images=False)
    assert abs(bsdf_car.inputs["Coat Weight"].default_value - 1.0) < 1e-4
    assert abs(bsdf_car.inputs["Coat Roughness"].default_value - 0.078431) < 1e-3
    assert bsdf_taxi.inputs["Roughness"].default_value < 0.12
    assert abs(bsdf_chrome.inputs["Metallic"].default_value - 0.9) < 1e-4
    assert bsdf_asph.inputs["Roughness"].default_value >= 0.239
    assert abs(bsdf_asph.inputs["Metallic"].default_value - 0.0) < 1e-4
    assert abs(bsdf_vglass.inputs["Alpha"].default_value - 1.0) < 1e-4
    assert abs(bsdf_vglass.inputs["Coat Weight"].default_value - 1.0) < 1e-4
    assert abs(bsdf_vglass.inputs["Emission Strength"].default_value - 0.15) < 1e-4
    assert abs(bsdf_lglass.inputs["Alpha"].default_value - 1.0) < 1e-4
    assert bsdf_lamp.inputs["Emission Strength"].default_value > 2.0
    assert abs(bsdf_smet.inputs["Metallic"].default_value - 0.88) < 1e-3
    assert abs(bsdf_smet.inputs["Roughness"].default_value - 0.28) < 1e-3
    assert abs(bsdf_sprop.inputs["Roughness"].default_value - 0.18) < 1e-3
    assert abs(bsdf_sprop.inputs["Coat Weight"].default_value - 0.65) < 1e-3
            # Verify Dolly | Local Light Probe exposes Roughness socket for brushed-metal street bounce.
    lp_grp = bss._create_local_light_probe_group(bss._create_baked_light_control_group(scene))
    assert any(s.name == "Roughness" and s.in_out == "INPUT" for s in lp_grp.interface.items_tree)
    # Verify post-exposure dual-stage Deadlock Bloom & Hable Exposure=1.0 in compositor.
    comp_ng = scene.compositing_node_group
    assert sum(1 for n in comp_ng.nodes if n.type == "GLARE") == 2
    assert abs(float(scene.get("dolly_bloom_strength", 0.0)) - 0.15) < 1e-4
    hable_n = next(n for n in comp_ng.nodes if n.type == "GROUP" and n.node_tree and "Hable" in n.node_tree.name)
    assert abs(float(hable_n.inputs["Exposure"].default_value) - 1.0) < 1e-4
    # Verify BVH-occluded volumetric fog volumes, fog=2 volumetric lights, and streetlamp glow sprites.
    cam_d = bpy.data.cameras.new("TestCam")
    cam_o = bpy.data.objects.new("TestCam", cam_d)
    cam_o.location = (0.0, 0.0, 2.0)
    scene.collection.objects.link(cam_o)
    scene.camera = cam_o
    # Build a solid occluder wall at x = +5m blocking a behind-wall glow sprite at x = +15m (Source y = +590u).
    wall_m = bpy.data.meshes.new("WallOccluder")
    wall_m.from_pydata([(5,-10,-5),(5,10,-5),(5,10,15),(5,-10,15)], [], [(0,1,2,3)])
    wall_o = bpy.data.objects.new("WallOccluder", wall_m)
    col_m.objects.link(wall_o)
    atmo = bss._setup_volumetric_atmosphere(
        scene,
        {{
            "active_fog_volumes": [{{
                "name": "alley_fog",
                "origin": [0.0, 100.0, 80.0],
                "angles": [0.0, 0.0, 0.0],
                "box_mins": [-100.0, -100.0, -80.0],
                "box_maxs": [100.0, 100.0, 80.0],
                "fog_strength": 0.5,
                "tint_color": [1.0, 0.5, 0.8],
                "override_tint": True,
                "shape": 0,
            }}],
            "active_volumetric_lights": [{{
                "classname": "light_barn",
                "origin": [0.0, 100.0, 120.0],
                "angles": [45.0, 0.0, 0.0],
                "color": [0.9, 0.4, 0.8],
                "lumens": 4000.0,
                "range_u": 600.0,
                "outer_angle": 100.0,
                "fog_mode": 2,
                "fog_strength": 0.25,
            }}],
            "active_glow_sprites": [
                {{"effect": "street_light_glow_01.vpcf", "origin": [0.0, 100.0, 140.0], "tint_color": [0.2, 0.5, 0.9], "is_beam": True}},
                {{"effect": "street_light_glow_02.vpcf", "origin": [0.0, 590.0, 80.0], "tint_color": [0.9, 0.7, 0.4], "is_beam": False}},
            ],
        }},
        cam_o,
        col_m,
    )
    assert atmo["vol_fog_volumes"] == 1
    assert atmo["vol_lights"] == 1
    assert atmo["light_glow_sprites"] == 1  # Behind-wall sprite at x=+15m occluded by wall at x=+5m!
    assert "Dolly | Atmosphere Controls" in bpy.data.node_groups
    assert "Dolly | Volumetric Fog Volume" in bpy.data.node_groups
    assert "Dolly | Light Glow Sprite" in bpy.data.node_groups
    assert abs(float(scene.get("dolly_volumetric_fog_density", 0.0)) - 1.0) < 1e-4
    assert abs(float(scene.get("dolly_light_glow_strength", 0.0)) - 1.0) < 1e-4
    vl_obj = next(o for o in bpy.data.collections["DollyVolumetricFog"].objects if o.type == "LIGHT")
    assert abs(vl_obj.data.diffuse_factor) < 1e-4 and abs(vl_obj.data.volume_factor - 1.0) < 1e-4
    assert (not vl_obj.visible_diffuse) and (not vl_obj.visible_glossy) and (not vl_obj.visible_transmission)
    assert vl_obj.visible_volume_scatter and vl_obj.data.shadow_soft_size >= 0.5
    gl_obj = next(o for o in bpy.data.collections["DollyLightGlows"].objects if o.type == "MESH")
    assert gl_obj.data.materials[0].surface_render_method == "BLENDED"
print("OK_INVARIANTS")
"""
        proc = subprocess.run(
            [str(exe), "--background", "--factory-startup", "--python-exit-code", "1", "--python-expr", probe],
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + "\n" + proc.stderr)
        self.assertIn("OK_INVARIANTS", proc.stdout, msg=proc.stderr)

    def test_extract_hidden_bodygroup_mesh_indices_from_vmdl_data(self) -> None:
        """Non-default Source 2 m_refMeshGroupMasks entries (e.g. Seven StormCloud skeleton) are flagged."""
        from dolly import blender_map_builder as bmb

        sample_kv3 = """
        {
            m_nDefaultMeshGroupMask = 1
            m_refMeshGroupMasks = [ 1, 2, 4, 1 ]
        }
        """
        hidden = bmb._parse_hidden_bodygroup_mesh_indices(sample_kv3)
        self.assertEqual(hidden, {1, 2})
        # When default mask is 0 (show all), nothing is hidden.
        self.assertEqual(
            bmb._parse_hidden_bodygroup_mesh_indices("m_nDefaultMeshGroupMask = 0\nm_refMeshGroupMasks = [ 1, 2 ]"),
            set(),
        )

    def test_actor_and_stage_prop_shadow_casting_live_render(self) -> None:
        """Spawned DollyHeroes and DollyProps cast real shadows onto BakedSH2 floors in EEVEE & Cycles."""
        import subprocess

        try:
            exe, ver = blender_export.find_blender()
        except FileNotFoundError as exc:
            self.skipTest(str(exc))
        if exe is None:
            self.skipTest("Blender not installed locally")
        if ver and ver < (4, 2, 0):
            self.skipTest(f"Blender {ver} predates 4.2+")

        script_path = Path(blender_export.__file__).resolve().parent / "blender_scene_script.py"
        probe = f"""
import importlib.util, tempfile
from pathlib import Path
import bpy
import numpy as np

spec = importlib.util.spec_from_file_location("bss", r"{script_path}")
bss = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bss)

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.resolution_x = 160
scene.render.resolution_y = 120
scene.render.resolution_percentage = 100

cam_d = bpy.data.cameras.new("Cam")
cam_o = bpy.data.objects.new("Cam", cam_d)
cam_o.location = (0.0, -7.5, 4.5)
cam_o.rotation_euler = (1.02, 0.0, 0.0)
scene.collection.objects.link(cam_o)
scene.camera = cam_o

map_col = bss._ensure_collection(scene, "DollyMap")
heroes_col = bss._ensure_collection(scene, "DollyHeroes")
props_col = bss._ensure_collection(scene, "DollyProps")
map_lights_col = bss._ensure_collection(scene, "DollyMapLights")

# Build a BakedSH2 floor plane + overhead static roof (proves blocker_collection shines through roofs!).
with tempfile.TemporaryDirectory() as td:
    dc = bpy.data.images.new("sh2_dc.exr", 4, 4, float_buffer=True)
    dc.pixels = [0.65, 0.65, 0.72, 1.0] * 16
    dc_path = Path(td) / "sh2_dc.exr"
    dc.file_format = "OPEN_EXR"
    dc.filepath_raw = str(dc_path)
    dc.save()

    bpy.ops.mesh.primitive_plane_add(size=18.0, location=(0.0, 0.0, 0.0))
    floor = bpy.context.active_object
    floor.name = "BakedFloor"
    for nm in ("UV1", "UV2"):
        floor.data.uv_layers.new(name=nm)
    bss._move_to_collection(floor, map_col)
    fmat = bpy.data.materials.new("FloorMat")
    fmat.use_nodes = True
    bsdf = next(n for n in fmat.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    bsdf.inputs["Base Color"].default_value = (0.75, 0.75, 0.80, 1.0)
    bsdf.inputs["Roughness"].default_value = 0.8
    floor.data.materials.append(fmat)

    bpy.ops.mesh.primitive_plane_add(size=24.0, location=(0.0, 0.0, 9.0))
    roof = bpy.context.active_object
    roof.name = "StaticMapRoof"
    bss._move_to_collection(roof, map_col)

    cnt, _ = bss._apply_source2_baked_lightmaps(scene, map_col, str(dc_path), default_snow=0.0)
    assert cnt == 1

    # 1. With ZERO heroes and ZERO props, actor shadow light is NOT created.
    empty_st = bss._setup_actor_shadow_casting(
        scene, {{}}, map_col=map_col, heroes_col=heroes_col, props_col=props_col, map_lights_col=map_lights_col
    )
    assert empty_st["actor_shadow_light"] is False
    assert bpy.data.objects.get("Dolly | Actor Shadow Light") is None

    # 2. Render per-engine baseline floor (no actors) in BOTH EEVEE 5.3 and Cycles 5.3.
    baselines = {{}}
    for eng in ("BLENDER_EEVEE", "CYCLES"):
        scene.render.engine = eng
        if eng == "CYCLES":
            scene.cycles.samples = 12
            scene.cycles.use_denoising = False
        else:
            scene.eevee.taa_render_samples = 12
        base_png = str(Path(td) / f"base_{{eng}}.png")
        scene.render.filepath = base_png
        bpy.ops.render.render(write_still=True)
        im0 = bpy.data.images.load(base_png, check_existing=False)
        px0 = np.empty(im0.size[0] * im0.size[1] * 4, dtype=np.float32)
        im0.pixels.foreach_get(px0)
        baselines[eng] = px0.reshape(im0.size[1], im0.size[0], 4)[:, :, :3].copy()
        bpy.data.images.remove(im0)

    # 3. Spawn a Hero in DollyHeroes (left, x=-2.2) AND a Stage Prop in DollyProps (right, x=+2.2)!
    bpy.ops.mesh.primitive_cube_add(size=1.2, location=(-2.2, 0.0, 1.4))
    hero_obj = bpy.context.active_object
    hero_obj.name = "TestHero"
    bss._move_to_collection(hero_obj, heroes_col)
    hmat = bpy.data.materials.new("HeroMat")
    hmat.use_nodes = True
    hero_obj.data.materials.append(hmat)
    bss._apply_hero_npr_shader(scene, [hero_obj], hero_name="ShadowHero")

    bpy.ops.mesh.primitive_cube_add(size=1.2, location=(2.2, 0.0, 1.4))
    prop_obj = bpy.context.active_object
    prop_obj.name = "TestStageProp"
    bss._move_to_collection(prop_obj, props_col)
    pmat = bpy.data.materials.new("PropMat")
    pmat.use_nodes = True
    prop_obj.data.materials.append(pmat)

    st = bss._setup_actor_shadow_casting(
        scene, {{}}, map_col=map_col, heroes_col=heroes_col, props_col=props_col,
        map_lights_col=map_lights_col, lightmap_dc_exr=str(dc_path)
    )
    assert st["actor_shadow_light"] is True
    assert st["actor_shadow_casters"] == 2
    assert hero_obj.visible_shadow is True
    assert prop_obj.visible_shadow is True

    # 4. Save and RELOAD the .blend to guarantee DollyShadowCasters & drivers persist cleanly!
    blend_path = str(Path(td) / "actor_shadows.blend")
    bpy.ops.wm.save_as_mainfile(filepath=blend_path, compress=False)
    bpy.ops.wm.open_mainfile(filepath=blend_path)
    scene = bpy.context.scene
    shd_light = bpy.data.objects.get("Dolly | Actor Shadow Light")
    assert shd_light is not None and shd_light.data.type == "SPOT"
    assert shd_light.light_linking.blocker_collection is not None
    assert shd_light.light_linking.blocker_collection.name == "DollyShadowCasters"
    child_names = {{c.name for c in shd_light.light_linking.blocker_collection.children}}
    assert {{"DollyHeroes", "DollyProps"}}.issubset(child_names)
    assert shd_light.light_linking.receiver_collection is not None
    assert shd_light.light_linking.receiver_collection.name == "DollyMap"

    # 5. Render in BOTH EEVEE 5.3 and Cycles 5.3 after reload and verify BOTH hero & prop cast visible shadows!
    for eng in ("BLENDER_EEVEE", "CYCLES"):
        scene.render.engine = eng
        if eng == "CYCLES":
            scene.cycles.samples = 12
            scene.cycles.use_denoising = False
        else:
            scene.eevee.taa_render_samples = 16
        out_png = str(Path(td) / f"out_{{eng}}.png")
        scene.render.filepath = out_png
        bpy.ops.render.render(write_still=True)
        im = bpy.data.images.load(out_png, check_existing=False)
        px = np.empty(im.size[0] * im.size[1] * 4, dtype=np.float32)
        im.pixels.foreach_get(px)
        arr = px.reshape(im.size[1], im.size[0], 4)[:, :, :3].copy()
        bpy.data.images.remove(im)
        a0 = baselines[eng]
        # Unshadowed center floor between hero and prop stays radiometrically stable!
        center_base = float(a0[20:42, 72:88].mean())
        center_now = float(arr[20:42, 72:88].mean())
        assert abs(center_now - center_base) < 0.04, f"{{eng}}: unshadowed floor drifted {{center_base:.3f}} -> {{center_now:.3f}}"
        # Floor directly beneath hero (left half) and Stage prop (right half) both darken clearly!
        hero_drop = float((a0[15:65, 10:70] - arr[15:65, 10:70]).mean(axis=2).max())
        prop_drop = float((a0[15:65, 90:150] - arr[15:65, 90:150]).mean(axis=2).max())
        assert hero_drop > 0.05, f"{{eng}}: hero shadow too weak ({{hero_drop:.3f}})"
        assert prop_drop > 0.05, f"{{eng}}: stage prop shadow too weak ({{prop_drop:.3f}})"
print("OK_ACTOR_SHADOWS")
"""
        proc = subprocess.run(
            [str(exe), "--background", "--factory-startup", "--python-exit-code", "1", "--python-expr", probe],
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + "\n" + proc.stderr)
        self.assertIn("OK_ACTOR_SHADOWS", proc.stdout, msg=proc.stderr)

    def test_hero_auto_rig_zero_drift_and_kinematics_in_blender(self) -> None:
        """Clean-room hero auto-rigger builds zero-drift IK/FK, Foot Roll, Finger Curl, Eye Look-At, and N-panel UI."""
        import subprocess

        try:
            exe, ver = blender_export.find_blender()
        except FileNotFoundError as exc:
            self.skipTest(str(exc))
        if exe is None:
            self.skipTest("Blender not installed locally")
        if ver and ver < (4, 2, 0):
            self.skipTest(f"Blender {ver} predates 4.2+")

        repo_root = str(Path(__file__).resolve().parents[1])
        probe = f"""
import sys, math
sys.path.insert(0, {repo_root!r})
import bpy
from mathutils import Vector, Euler
from dolly import blender_hero_rig as bhr

def q_deg(q0, q1):
    if q0.dot(q1) < 0.0:
        q1 = -q1
    return math.degrees(q0.rotation_difference(q1).angle)

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
arm_d = bpy.data.armatures.new("TestHeroArm")
arm = bpy.data.objects.new("TestHeroArm", arm_d)
scene.collection.objects.link(arm)
bpy.context.view_layer.objects.active = arm
arm.select_set(True)
bpy.ops.object.mode_set(mode="EDIT")
eb = arm_d.edit_bones

# Build a synthetic Source 2 glTF hero skeleton (+Z up, -Y forward, +X left) with arbitrary glTF bone tails.
spec = [
    ("pelvis", (0.0, 0.0, 1.15), (0.0, -0.1, 1.15), None),
    ("spine_0", (0.0, 0.0, 1.25), (0.0, -0.1, 1.25), "pelvis"),
    ("spine_1", (0.0, 0.02, 1.55), (0.0, -0.1, 1.55), "spine_0"),
    ("neck_0", (0.0, 0.02, 1.82), (0.0, -0.1, 1.80), "spine_1"),
    ("head", (0.0, -0.02, 1.98), (0.0, -0.12, 1.98), "neck_0"),
    ("eye_0_L", (0.04, -0.09, 2.04), (0.08, -0.09, 2.04), "head"),
    ("eye_0_R", (-0.04, -0.09, 2.04), (-0.08, -0.09, 2.04), "head"),
    ("jaw_0", (0.0, -0.06, 1.92), (0.0, -0.12, 1.90), "head"),
    ("glasses_main_0", (0.0, -0.10, 2.04), (0.0, -0.14, 2.04), "head"),
    ("coat_0", (0.0, 0.14, 1.00), (0.0, 0.18, 0.70), "pelvis"),
    ("weapon_hand_R", (-0.48, -0.10, 1.25), (-0.48, -0.25, 1.25), "hand_R"),
]
for side, s in (("L", 1.0), ("R", -1.0)):
    spec.extend([
        (f"clavicle_{{side}}", (0.04*s, 0.0, 1.76), (0.08*s, -0.1, 1.76), "spine_1"),
        (f"arm_upper_{{side}}", (0.20*s, 0.02, 1.72), (0.20*s, -0.08, 1.72), f"clavicle_{{side}}"),
        (f"arm_lower_{{side}}", (0.36*s, 0.06, 1.44), (0.32*s, -0.06, 1.44), f"arm_upper_{{side}}"),
        (f"arm_lower_{{side}}_TWIST", (0.42*s, 0.00, 1.32), (0.40*s, -0.06, 1.32), f"arm_lower_{{side}}"),
        (f"hand_{{side}}", (0.48*s, -0.04, 1.22), (0.46*s, -0.10, 1.20), f"arm_lower_{{side}}"),
        (f"finger_index_0_{{side}}", (0.50*s, -0.10, 1.15), (0.48*s, -0.14, 1.12), f"hand_{{side}}"),
        (f"finger_index_1_{{side}}", (0.51*s, -0.14, 1.10), (0.50*s, -0.17, 1.08), f"finger_index_0_{{side}}"),
        (f"finger_index_2_{{side}}", (0.51*s, -0.17, 1.06), (0.51*s, -0.19, 1.04), f"finger_index_1_{{side}}"),
        (f"leg_upper_{{side}}", (0.14*s, 0.0, 1.08), (0.14*s, 0.12, 1.08), "pelvis"),
        (f"leg_lower_{{side}}", (0.16*s, -0.05, 0.62), (0.16*s, 0.20, 0.65), f"leg_upper_{{side}}"),
        (f"ankle_{{side}}", (0.17*s, 0.04, 0.16), (0.17*s, -0.08, 0.24), f"leg_lower_{{side}}"),
        (f"ball_{{side}}", (0.18*s, -0.08, 0.04), (0.18*s, -0.10, 0.14), f"ankle_{{side}}"),
    ])
created = {{}}
for nm, hd, tl, _ in spec:
    b = eb.new(nm)
    b.head = Vector(hd)
    b.tail = Vector(tl)
    created[nm] = b
for nm, _, _, par in spec:
    if par and par in created:
        created[nm].parent = created[par]
bpy.ops.object.mode_set(mode="OBJECT")
bpy.context.view_layer.update()

mw = arm.matrix_world
before_pos = {{pb.name: (mw @ pb.head).copy() for pb in arm.pose.bones}}
before_rot = {{pb.name: (mw @ pb.matrix).to_quaternion().copy() for pb in arm.pose.bones}}

st = bhr.build_hero_control_rig(scene, arm, hero_name="TestHero", has_baked_animation=False)
bpy.context.view_layer.update()
assert st["rigged"] is True
assert set(st["limbs"]) == {{"arm_L", "arm_R", "leg_L", "leg_R"}}
assert st["has_eyes"] is True and st["has_jaw"] is True
assert hasattr(bpy.types, "DOLLY_PT_rig_main")
assert "dolly_rig_ui.py" in bpy.data.texts and bpy.data.texts["dolly_rig_ui.py"].use_module

# Zero rest-pose drift across all Source 2 deform bones
for bname, p0 in before_pos.items():
    pb = arm.pose.bones[bname]
    assert ((mw @ pb.head) - p0).length < 1e-3, f"rest pos drift on {{bname}}"
    assert q_deg(before_rot[bname], (mw @ pb.matrix).to_quaternion()) < 0.2, f"rest rot drift on {{bname}}"

# Clean default layer visibility
assert arm_d.collections["Main"].is_visible
assert arm_d.collections["Arms IK"].is_visible
assert arm_d.collections["Legs IK"].is_visible
assert not arm_d.collections["Deform (Source 2)"].is_visible
assert not arm_d.collections["Mechanism"].is_visible
assert not arm_d.collections["Cloth & Hair"].is_visible
assert not arm_d.collections["Face Detail"].is_visible
assert "CTRL_Face_glasses_main_0" in arm_d.collections["Face Detail"].bones

# IK Arm move + zero-pop FK_TO_IK & IK_TO_FK snapping
hand_pb = arm.pose.bones["hand_L"]
h0 = (mw @ hand_pb.head).copy()
arm.pose.bones["CTRL_Hand_IK_L"].location = Vector((0.0, 0.20, 0.15))
bpy.context.view_layer.update()
h1 = (mw @ hand_pb.head).copy()
assert (h1 - h0).length > 0.12
bpy.ops.dolly.rig_snap_limb(limb_key="arm_L", direction="FK_TO_IK", switch_after=True)
assert ((mw @ hand_pb.head) - h1).length < 0.003
bpy.ops.dolly.rig_snap_limb(limb_key="arm_L", direction="IK_TO_FK", switch_after=True)
assert ((mw @ hand_pb.head) - h1).length < 0.003
bpy.ops.dolly.rig_reset_pose(selected_only=False)
bpy.context.view_layer.update()

# 3-stage Foot Roll positive lifts
a0 = (mw @ arm.pose.bones["ankle_L"].head).copy()
b0 = (mw @ arm.pose.bones["ball_L"].head).copy()
fr = arm.pose.bones["CTRL_FootRoll_L"]
fr.rotation_euler = Euler((math.radians(30.0), 0.0, 0.0), "XYZ")
bpy.context.view_layer.update()
assert (mw @ arm.pose.bones["ankle_L"].head).z - a0.z > 0.02
fr.rotation_euler = Euler((math.radians(-25.0), 0.0, 0.0), "XYZ")
bpy.context.view_layer.update()
assert (mw @ arm.pose.bones["ball_L"].head).z - b0.z > 0.03
bpy.ops.dolly.rig_reset_pose(selected_only=False)
bpy.context.view_layer.update()

# Master Finger Curl & Eye Look-At
q_f0 = (mw @ arm.pose.bones["finger_index_1_L"].matrix).to_quaternion().copy()
arm.pose.bones["CTRL_Fingers_Curl_L"].rotation_euler = Euler((math.radians(55.0), 0.0, 0.0), "XYZ")
bpy.context.view_layer.update()
assert q_deg(q_f0, (mw @ arm.pose.bones["finger_index_1_L"].matrix).to_quaternion()) > 60.0
q_e0 = (mw @ arm.pose.bones["eye_0_L"].matrix).to_quaternion().copy()
arm.pose.bones["CTRL_Eyes_Target"].location = Vector((0.18, 0.0, 0.0))
bpy.context.view_layer.update()
assert q_deg(q_e0, (mw @ arm.pose.bones["eye_0_L"].matrix).to_quaternion()) > 10.0

# Snap Controls to Game Pose (animated Source 2 deform -> Control Rig takeover)
bpy.ops.dolly.rig_reset_pose(selected_only=False)
arm["dolly_rig_influence"] = 0.0
arm.update_tag()
arm.pose.bones["spine_0"].rotation_mode = "XYZ"
arm.pose.bones["spine_0"].rotation_euler = Euler((0.0, 0.0, math.radians(18.0)), "XYZ")
bpy.context.view_layer.update()
h_game = (mw @ hand_pb.head).copy()
bpy.ops.dolly.rig_snap_to_game_pose()
assert abs(float(arm["dolly_rig_influence"]) - 1.0) < 1e-4
assert ((mw @ hand_pb.head) - h_game).length < 0.005
print("OK_HERO_RIG")
"""
        proc = subprocess.run(
            [str(exe), "--background", "--factory-startup", "--python-exit-code", "1", "--python-expr", probe],
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + "\n" + proc.stderr)
        self.assertIn("OK_HERO_RIG", proc.stdout, msg=proc.stderr)

    def test_export_replay_to_blender_uses_keyword_only_lift_and_unpacks_tuple(self):
        from unittest.mock import patch

        calls = {}
        lifted = Project(name="Lifted", keyframes=[])

        class _FakeController:
            def lift_replay_span_to_stage(self, *, filter_mode="near_camera", save=True,
                                          include_scene_entities=True, camera_source="live_f9",
                                          replay_keyframes=None):
                calls["lift"] = {
                    "filter_mode": filter_mode,
                    "save": save,
                    "include_scene_entities": include_scene_entities,
                    "camera_source": camera_source,
                    "replay_keyframes": replay_keyframes,
                }
                return lifted, None

        kfs = [
            Keyframe(time=0.0, x=1.0, y=2.0, z=3.0, pitch=0.0, yaw=0.0, roll=0.0, fov=90.0),
            Keyframe(time=1.0, x=5.0, y=6.0, z=7.0, pitch=0.0, yaw=10.0, roll=0.0, fov=90.0),
        ]
        proj = Project(name="ReplayShot", keyframes=kfs)
        sentinel = object()

        with patch.object(blender_export, "export_project_to_blender", return_value=sentinel) as mock_exp:
            res = blender_export.export_replay_to_blender(
                _FakeController(),
                proj,
                Path("out.blend"),
                game_path=Path("C:/Deadlock"),
                options=blender_export.BlenderExportOptions(replay_hero_filter="all"),
            )

        self.assertIs(res, sentinel)
        self.assertEqual(calls["lift"]["filter_mode"], "all")
        self.assertFalse(calls["lift"]["save"])
        self.assertTrue(calls["lift"]["include_scene_entities"])
        self.assertEqual(calls["lift"]["camera_source"], "camera_path")
        self.assertEqual(len(calls["lift"]["replay_keyframes"]), 2)
        self.assertEqual(len(lifted.keyframes), 2)
        mock_exp.assert_called_once()

    def test_wave0_b15_b19_blender_export_fixes(self):
        """Regression tests for B15 (flat anim_timeline + FNV-1a bones), B16 (DOF), B17 (roll sign),
        B18 (skybox override VPK), and B19 (plumes/fog volumes, multi-cam replay copy, GUI context,
        Blender 5.3 F-curve batching + Timeline Markers)."""
        from unittest.mock import patch
        from types import SimpleNamespace as NS
        import subprocess
        from dolly import anim_timeline, blender_scene_script, camera_export, rig_pose, seasonal_map
        from dolly.gui import DollyApp
        from dolly.path import CameraCut, CvarTrack, ShotCamera, SpeedKey, TrackKey

        # B17: _source_pyr_to_basis in BOTH blender_scene_script and blender_map_builder matches camera_export.angle_vectors.
        for pyr in ((12.0, 45.0, 25.0), (-20.0, -130.0, -35.0), (0.0, 90.0, 90.0)):
            ref_f, ref_r, ref_u = camera_export.angle_vectors(*pyr)
            for mod in (blender_scene_script, blender_map_builder):
                got_f, got_r, got_u = mod._source_pyr_to_basis(*pyr)
                for a, b in zip(ref_f + ref_r + ref_u, got_f + got_r + got_u):
                    self.assertAlmostEqual(a, b, places=9, msg=f"{mod.__name__} roll parity failed for {pyr}")

        # B15: flat anim_timeline moves + poses with FNV-1a bone key [pitch, yaw, roll] lists.
        head_hex = rig_pose.key_text(rig_pose.bone_key("head"))
        hero = PlacedObject(
            library_id="haze", kind="prop", name="Haze",
            model="models/heroes_staging/haze/haze.vmdl_c",
            position=(10.0, 20.0, 30.0), angles=(0.0, 90.0, 0.0), scale=1.0, uid=7,
            rig_pose={"preset": "idle", "bones": {head_hex: [5.0, 10.0, 0.0]}},
        )
        tl = anim_timeline.validate({
            "duration_s": 2.0,
            "loop": False,
            "moves": [
                {"uid": 7, "time_s": 0.0, "position": [10.0, 20.0, 30.0], "angles": [0.0, 90.0, 0.0], "scale": 1.0},
                {"uid": 7, "time_s": 1.0, "position": [90.0, 20.0, 30.0], "angles": [0.0, 135.0, 0.0], "scale": 1.2},
            ],
            "poses": [
                {"uid": 7, "time_s": 0.0, "pose": {"bones": {head_hex: [0.0, 0.0, 0.0]}}},
                {"uid": 7, "time_s": 1.0, "pose": {"bones": {head_hex: [15.0, -25.0, 5.0]}}},
            ],
        })
        root_keys, bone_keys = blender_export._extract_bone_keyframes(hero, tl, 60.0)
        self.assertEqual([rk["frame"] for rk in root_keys], [0, 60])
        self.assertEqual(root_keys[1]["position"], [90.0, 20.0, 30.0])
        self.assertIn(head_hex, bone_keys)
        self.assertEqual([bk["frame"] for bk in bone_keys[head_hex]], [0, 60])
        self.assertEqual(len(bone_keys[head_hex][1]["quat_wxyz"]), 4)
        self.assertEqual(blender_scene_script._fnv1a_bone_key_hex("head"), head_hex)

        # B16: camera DOF wired through camera_export.depth_of_field().
        dof_proj = Project(
            name="DofShot",
            keyframes=[
                Keyframe(time=0.0, x=0.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=15.0, fov=60.0),
                Keyframe(time=1.0, x=100.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=15.0, fov=60.0),
            ],
            tracks=[
                CvarTrack("r_depth_of_field", [TrackKey(0.0, 1)]),
                CvarTrack("r_citadel_depthoffield_enable", [TrackKey(0.0, 1)]),
                CvarTrack("r_citadel_depthoffield_focus_distance", [TrackKey(0.0, 300.0)]),
                CvarTrack("r_citadel_depthoffield_aperture_diameter", [TrackKey(0.0, 2.0)]),
            ],
        )
        cam_samples, _cuts = blender_export._build_camera_track(dof_proj, 30.0)
        self.assertTrue(all(s["dof_enabled"] for s in cam_samples))
        self.assertAlmostEqual(cam_samples[0]["focus_distance_u"], 300.0, places=3)
        self.assertLess(cam_samples[0]["fstop"], 3.0)

        # B18: classic_no_snow staging calls build_skybox_override_vpk (not nonexistent write_skybox_vpk).
        self.assertTrue(callable(getattr(seasonal_map, "build_skybox_override_vpk", None)))
        self.assertNotIn("write_skybox_vpk", Path(blender_map_builder.__file__).read_text(encoding="utf-8"))

        # B19: GUI scene context resolves Hideout map_name + comp aspect; export_replay_to_blender preserves multi-cam/tracks/speed.
        fake_app = NS(controller=NS(_stage_map="dl_hideout", standard_aspect=9.0 / 16.0), project=Project())
        map_name, comp_w, comp_h = DollyApp._blender_scene_context(fake_app)
        self.assertEqual(map_name, "dl_hideout")
        self.assertGreater(comp_h, comp_w)

        cam1_kfs = [
            Keyframe(time=0.0, x=0.0, y=0.0, z=80.0, pitch=0.0, yaw=0.0, roll=0.0, fov=75.0),
            Keyframe(time=1.0, x=40.0, y=0.0, z=80.0, pitch=0.0, yaw=0.0, roll=0.0, fov=75.0),
        ]
        cam1 = ShotCamera(id=0, name="Wide", keyframes=[])
        cam2 = ShotCamera(id=1, name="Close", keyframes=[
            Keyframe(time=0.0, x=200.0, y=50.0, z=120.0, pitch=-10.0, yaw=90.0, roll=20.0, fov=45.0),
            Keyframe(time=1.0, x=220.0, y=50.0, z=120.0, pitch=-10.0, yaw=90.0, roll=20.0, fov=45.0),
        ])
        mc_proj = Project(
            name="MultiCam",
            keyframes=list(cam1_kfs),
            cameras=[cam1, cam2],
            camera_cuts=[
                CameraCut(cam_id=0, start_s=0.0, duration_s=0.5),
                CameraCut(cam_id=1, start_s=0.5, duration_s=0.5),
            ],
            tracks=list(dof_proj.tracks),
            speed_keys=[SpeedKey(time_s=0.0, speed=1.0), SpeedKey(time_s=1.0, speed=0.5)],
            objects=[
                PlacedObject(library_id="plume", kind="plume", name="Smoke", model="",
                             position=(0.0, 0.0, 50.0), angles=(0.0, 0.0, 0.0), uid=9),
                PlacedObject(library_id="fog_volume", kind="fog_volume", name="Fog", model="",
                             position=(0.0, 0.0, 50.0), angles=(0.0, 0.0, 0.0),
                             inner_cone=1.0, outer_cone=1.0, uid=10),
            ],
        )
        lifted = Project(name="Lifted", keyframes=[])
        class _FakeCtrl:
            def lift_replay_span_to_stage(self, **_kw):
                return lifted, None
        with patch.object(blender_export, "export_project_to_blender", return_value=None):
            blender_export.export_replay_to_blender(_FakeCtrl(), mc_proj, Path("mc.blend"), game_path=Path("C:/Deadlock"))
        lifted.validate()
        self.assertEqual(len(lifted.cameras), 2)
        self.assertEqual(len(lifted.camera_cuts), 2)
        self.assertEqual(len(lifted.tracks), 4)
        self.assertEqual(len(lifted.speed_keys), 2)

        # Headless Blender 5.3 integration: verify _build_camera batched F-curves, DOF, CONSTANT cut hold, and Timeline Markers.
        try:
            blender_exe, _ver = blender_export.find_blender()
        except FileNotFoundError:
            return
        with tempfile.TemporaryDirectory(prefix="dolly-w05-blend-") as td:
            out_blend = Path(td) / "mc.blend"
            res = blender_export.export_project_to_blender(
                mc_proj,
                out_blend,
                game_path=Path(td),
                options=blender_export.BlenderExportOptions(map_mode="none", fps=30.0),
            )
            self.assertEqual(res.props, 0)  # B19: plume & fog_volume not misclassified as props
            probe = (
                "import bpy, json\n"
                "s = bpy.context.scene\n"
                "cam = s.camera\n"
                "markers = [(m.name, m.frame, m.camera.name if m.camera else None) for m in s.timeline_markers]\n"
                "from bpy_extras import anim_utils\n"
                "cb = anim_utils.action_get_channelbag_for_slot(cam.animation_data.action, cam.animation_data.action_slot)\n"
                "loc_fc = next(f for f in cb.fcurves if f.data_path == 'location' and f.array_index == 0)\n"
                "consts = [int(kp.co[0]) for kp in loc_fc.keyframe_points if kp.interpolation == 'CONSTANT']\n"
                "print('W05_CHECK:' + json.dumps({'dof': cam.data.dof.use_dof, 'markers': markers, 'consts': consts}))\n"
            )
            proc = subprocess.run(
                [str(blender_exe), "--background", str(out_blend), "--python-expr", probe],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + "\n" + proc.stderr)
            line = next(l for l in proc.stdout.splitlines() if l.startswith("W05_CHECK:"))
            info = json.loads(line.split("W05_CHECK:", 1)[1])
            self.assertTrue(info["dof"])
            self.assertTrue(len(info["markers"]) >= 2, msg=info)
            self.assertTrue(len(info["consts"]) >= 1, msg=info)


if __name__ == "__main__":
    unittest.main()
