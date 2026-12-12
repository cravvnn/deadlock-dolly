"""Unit tests for localized fog volumes (L3-11): model, persistence, wire, SDF math, and capability gate."""
from __future__ import annotations

import math
import unittest

from dolly import definitions, fog_volumes, native_capabilities, object_library, object_picker, object_wire
from dolly.object_model import PlacedObject
from dolly.path import Project


class FogVolumeModelAndWireTests(unittest.TestCase):
    def test_mapping_size_is_unchanged(self):
        # Zero shared-memory size change: fog volumes compose on DLYSCN01 rows.
        self.assertEqual(object_wire.SCENE_SANDBOX.size, 25640)
        self.assertEqual(object_wire.SCENE_FX_FILTER_MAPPING_BYTES, 2297856)
        self.assertEqual(object_library.FOG_VOLUME_ID, "fog_volume")
        self.assertEqual(object_library.OBJECT_IDS.index("fog_volume"), 16)
        self.assertTrue(object_library.is_fog_volume_id("fog_volume"))

    def test_fog_volume_json_and_placed_object_round_trip(self):
        vol = fog_volumes.FogVolume(
            shape="sphere",
            position=[120.0, -45.0, 88.0],
            angles=[0.0, 35.0, 0.0],
            half_extents=[300.0, 240.0, 150.0],
            scale=1.25,
            density=1.4,
            color=[0.6, 0.72, 0.9],
            edge_falloff=0.45,
            height_falloff=0.6,
            visible=True,
            uid=42,
            name="Alley Haze",
        )
        raw = vol.to_dict()
        loaded = fog_volumes.FogVolume.from_dict(raw)
        self.assertEqual(loaded, vol)

        placed = vol.to_placed_object()
        self.assertTrue(placed.is_fog_volume)
        self.assertFalse(placed.is_light or placed.is_plume or placed.is_character)
        reconstructed = fog_volumes.FogVolume.from_placed_object(placed)
        self.assertEqual(reconstructed.shape, "sphere")
        self.assertEqual(reconstructed.position, [120.0, -45.0, 88.0])
        self.assertAlmostEqual(reconstructed.half_extents[0], 300.0, places=4)
        self.assertAlmostEqual(reconstructed.half_extents[1], 240.0, places=4)
        self.assertAlmostEqual(reconstructed.half_extents[2], 150.0, places=4)
        self.assertAlmostEqual(reconstructed.density, 1.4, places=4)
        self.assertAlmostEqual(reconstructed.edge_falloff, 0.45, places=4)
        self.assertAlmostEqual(reconstructed.height_falloff, 0.6, places=4)

    def test_project_persistence_and_dlyscn01_wire_round_trip(self):
        proj = object_picker.place_fog_volume(
            Project(name="FogTest"),
            [200.0, -100.0, 64.0],
            shape="box",
            half_extents=(320.0, 160.0, 96.0),
            density=1.2,
            color=(0.7, 0.8, 0.9),
            edge_falloff=0.4,
            height_falloff=0.5,
            angles=(0.0, 45.0, 0.0),
            name="Midtown Mist",
        )
        self.assertEqual(object_picker.fog_volume_count(proj), 1)
        data = proj.to_dict()
        reloaded = Project.from_dict(data)
        self.assertEqual(reloaded.objects[0], proj.objects[0])
        self.assertEqual(data["objects"][0]["kind"], "fog_volume")
        self.assertAlmostEqual(data["objects"][0]["fog_height_falloff"], 0.5)

        wire = object_wire.pack_sandbox(2, proj.objects)
        self.assertEqual(len(wire), object_wire.SCENE_SANDBOX.size)
        unpacked = object_wire.unpack_sandbox(wire)
        row = unpacked["objects"][0]
        self.assertEqual(row["library_id"], "fog_volume")
        self.assertTrue(row["flags"] & object_wire.SCENE_SANDBOX_ROW_FLAG_FOG_VOLUME)
        self.assertFalse(row["flags"] & object_wire.SCENE_SANDBOX_ROW_FLAG_LIGHT)
        self.assertFalse(row["flags"] & object_wire.SCENE_SANDBOX_ROW_FLAG_PLUME)
        hf_q = (row["flags"] & object_wire.SCENE_SANDBOX_ROW_FOG_HEIGHT_MASK) >> object_wire.SCENE_SANDBOX_ROW_FOG_HEIGHT_SHIFT
        self.assertAlmostEqual(hf_q / 255.0, 0.5, places=2)
        self.assertAlmostEqual(row["intensity"], 1.2, places=5)
        self.assertAlmostEqual(row["radius"], 320.0, places=4)
        self.assertAlmostEqual(row["inner_cone"], 0.5, places=4)
        self.assertAlmostEqual(row["outer_cone"], 0.3, places=4)
        self.assertAlmostEqual(row["softness"], 0.4, places=5)

    def test_validation_rejects_invalid_fog_volume(self):
        with self.assertRaises(ValueError):
            fog_volumes.FogVolume(shape="cone").validate()
        with self.assertRaises(ValueError):
            fog_volumes.FogVolume(density=5.0).validate()
        with self.assertRaises(ValueError):
            fog_volumes.FogVolume(half_extents=[8.0, 128.0, 128.0]).validate()
        with self.assertRaises(ValueError):
            fog_volumes.FogVolume(edge_falloff=1.5).validate()
        with self.assertRaises(ValueError):
            fog_volumes.FogVolume(height_falloff=-0.1).validate()
        # Reject model path on a fog volume PlacedObject
        placed = fog_volumes.FogVolume().to_placed_object()
        placed.model = "models/props_street/citi_crate_01.vmdl_c"
        with self.assertRaises(ValueError):
            placed.validate()

    def test_max_fog_volume_cap(self):
        proj = Project(name="CapTest")
        for idx in range(object_library.MAX_FOG_VOLUMES):
            proj = object_picker.place_fog_volume(proj, [float(idx * 10), 0.0, 0.0])
        self.assertEqual(object_picker.fog_volume_count(proj), object_library.MAX_FOG_VOLUMES)
        with self.assertRaises(ValueError):
            object_picker.place_fog_volume(proj, [0.0, 0.0, 0.0])


class FogVolumeSdfMathTests(unittest.TestCase):
    def test_box_sdf_inside_outside_and_falloff(self):
        vol = fog_volumes.FogVolume(
            shape="box",
            position=[0.0, 0.0, 0.0],
            half_extents=[100.0, 100.0, 100.0],
            density=1.0,
            edge_falloff=0.5,
            height_falloff=0.0,
        )
        # Center is well past the 50u feather -> full density.
        self.assertAlmostEqual(fog_volumes.evaluate_sdf_density(vol, (0.0, 0.0, 0.0)), 1.0, places=5)
        # Mid-feather (25u inside boundary at x=75) -> smoothstep(0, 50, 25) == 0.5.
        self.assertAlmostEqual(fog_volumes.evaluate_sdf_density(vol, (75.0, 0.0, 0.0)), 0.5, places=5)
        # Boundary and outside -> 0.
        self.assertEqual(fog_volumes.evaluate_sdf_density(vol, (100.0, 0.0, 0.0)), 0.0)
        self.assertEqual(fog_volumes.evaluate_sdf_density(vol, (120.0, 0.0, 0.0)), 0.0)

    def test_sphere_sdf_and_height_falloff(self):
        vol = fog_volumes.FogVolume(
            shape="sphere",
            position=[10.0, 20.0, 30.0],
            half_extents=[100.0, 100.0, 100.0],
            density=2.0,
            edge_falloff=0.25,
            height_falloff=0.5,
        )
        d_low = fog_volumes.evaluate_sdf_density(vol, (10.0, 20.0, -20.0))
        d_mid = fog_volumes.evaluate_sdf_density(vol, (10.0, 20.0, 30.0))
        d_high = fog_volumes.evaluate_sdf_density(vol, (10.0, 20.0, 80.0))
        self.assertGreater(d_low, d_mid)
        self.assertGreater(d_mid, d_high)
        self.assertGreater(d_high, 0.0)
        # Outside corner of bounding box (outside sphere) -> 0.
        self.assertEqual(fog_volumes.evaluate_sdf_density(vol, (90.0, 100.0, 30.0)), 0.0)

    def test_rotated_box_sdf(self):
        # 90-degree yaw swaps X and Y extents.
        vol = fog_volumes.FogVolume(
            shape="box",
            position=[0.0, 0.0, 0.0],
            angles=[0.0, 90.0, 0.0],
            half_extents=[200.0, 40.0, 40.0],
            density=1.0,
            edge_falloff=0.05,
            height_falloff=0.0,
        )
        # Along world Y (150u) is inside the rotated long axis.
        self.assertGreater(fog_volumes.evaluate_sdf_density(vol, (0.0, 150.0, 0.0)), 0.9)
        # Along world X (150u) is outside the rotated narrow axis.
        self.assertEqual(fog_volumes.evaluate_sdf_density(vol, (150.0, 0.0, 0.0)), 0.0)


class NativeFogCapabilityGateTests(unittest.TestCase):
    BUILD_6913_CLIENT = "64f021e1dbead528f175ee20504493d6788c31566e536c9e2df93ef4942a940d"
    BUILD_6913_SCENE = "b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769"

    def test_build_6913_bundled_pin_falls_back_until_live_verified(self):
        pin = definitions.fog_volume_profile_for(self.BUILD_6913_CLIENT, self.BUILD_6913_SCENE,
                                                 document=definitions.EMPTY)
        self.assertIsNotNone(pin)
        self.assertEqual(pin.build, 6913)
        self.assertFalse(pin.live_verified)

        choice = native_capabilities.select_fog_volume_backend(
            {"native_fog_volume": {"state": "ready", "reason": "none"}},
            client_sha256=self.BUILD_6913_CLIENT,
            scenesystem_sha256=self.BUILD_6913_SCENE,
            definitions=definitions.EMPTY,
        )
        self.assertEqual(choice["backend"], "dx11_sdf")
        self.assertEqual(choice["reason"], "unverified_build")
        self.assertEqual(choice["build"], 6913)

    def test_verified_remote_pin_selects_native_first_and_falls_back_on_error(self):
        doc = definitions.parse({
            "format": 1,
            "native_abi": 4,
            "fog_volume": {
                "profiles": [{
                    "build": 6913,
                    "client_sha256": self.BUILD_6913_CLIENT,
                    "scenesystem_sha256": self.BUILD_6913_SCENE,
                    "live_verified": True,
                }]
            },
        })
        ready_report = {"native_fog_volume": {"state": "ready", "reason": "none"}}
        choice = native_capabilities.select_fog_volume_backend(
            ready_report,
            client_sha256=self.BUILD_6913_CLIENT,
            scenesystem_sha256=self.BUILD_6913_SCENE,
            definitions=doc,
        )
        self.assertEqual(choice["backend"], "native")
        self.assertEqual(choice["reason"], "verified_native")
        self.assertEqual(choice["entity_class"], "env_volumetric_fog_volume")

        # Runtime unavailable -> graceful DX11 SDF fallback.
        unavail = native_capabilities.select_fog_volume_backend(
            {"native_fog_volume": {"state": "unavailable", "reason": "signature_mismatch"}},
            client_sha256=self.BUILD_6913_CLIENT,
            scenesystem_sha256=self.BUILD_6913_SCENE,
            definitions=doc,
        )
        self.assertEqual(unavail["backend"], "dx11_sdf")
        self.assertEqual(unavail["reason"], "native_unavailable")

        # Unknown future Deadlock build -> graceful DX11 SDF fallback.
        future = native_capabilities.select_fog_volume_backend(
            ready_report,
            client_sha256="0" * 64,
            scenesystem_sha256="1" * 64,
            definitions=doc,
        )
        self.assertEqual(future["backend"], "dx11_sdf")
        self.assertEqual(future["reason"], "build_not_pinned")

        # Explicit fallback override.
        forced = native_capabilities.select_fog_volume_backend(
            ready_report,
            client_sha256=self.BUILD_6913_CLIENT,
            scenesystem_sha256=self.BUILD_6913_SCENE,
            definitions=doc,
            force_fallback=True,
        )
        self.assertEqual(forced["backend"], "dx11_sdf")
        self.assertEqual(forced["reason"], "fallback_forced")


if __name__ == "__main__":
    unittest.main()
