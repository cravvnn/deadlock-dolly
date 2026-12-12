"""Tests for L2-14 Ragdoll Pose Settle Capture (dolly/ragdoll_settle.py)."""
from __future__ import annotations

import copy
from dataclasses import dataclass, field
import math
import unittest

from dolly import anim_timeline, editor_dispatch, object_picker, ragdoll_settle, rig_pose
from dolly.ragdoll_settle import (
    CallableHeightSurface,
    CompositeSurface,
    FlatFloorSurface,
    HUMANOID_JOINTS,
    JOINT_INDEX,
    MapGridSurface,
    RagdollConfig,
    SlopedRampSurface,
    StairSurface,
    WallPlaneSurface,
    settle_ragdoll,
    settle_ragdoll_to_timeline,
)


def _all_finite_vec3(v) -> bool:
    return len(v) == 3 and all(isinstance(c, (int, float)) and math.isfinite(c) for c in v)


class RagdollPhysicsTests(unittest.TestCase):
    def test_gravity_drop_onto_flat_floor_settles(self):
        floor_z = 12.0
        surface = FlatFloorSurface(floor_z)
        result = settle_ragdoll(
            origin=(100.0, -50.0, floor_z + 40.0),
            yaw=35.0,
            surface=surface,
        )
        self.assertTrue(result.settled)
        self.assertGreater(result.steps_run, 10)
        self.assertLessEqual(result.steps_run, RagdollConfig().max_steps)

        # Every joint stays at or above floor_z + radius (within solver tolerance).
        for spec in HUMANOID_JOINTS:
            pos = result.joint_positions[spec.name]
            self.assertTrue(_all_finite_vec3(pos))
            self.assertGreaterEqual(pos[2], floor_z + spec.radius - 0.5)

        # Pelvis collapsed down from its elevated drop height onto the floor region.
        pelvis_z = result.joint_positions["pelvis"][2]
        self.assertLess(pelvis_z, floor_z + 25.0)
        self.assertLess(result.max_bone_length_error, 0.02)

    def test_stair_and_ledge_draping(self):
        # Upper landing for x <= 0 at z = 28; lower floor for x > 0 at z = 0.
        ledge = StairSurface.ledge(edge_x=0.0, upper_z=28.0, lower_z=0.0, upper_side="neg_x")
        # Spawn near the ledge edge with backward pitch spin so torso/pelvis rest on
        # the upper step while legs drape down over the edge toward the lower step.
        result = settle_ragdoll(
            origin=(-12.0, 0.0, 28.0),
            yaw=0.0,
            surface=ledge,
            impulse=(10.0, 0.0, 0.0),
            angular_velocity=(0.0, -90.0, 0.0),
            config=RagdollConfig(max_steps=480),
        )
        self.assertTrue(result.settled)
        pelvis = result.joint_positions["pelvis"]
        foot_l = result.joint_positions["foot_l"]
        foot_r = result.joint_positions["foot_r"]
        min_foot_z = min(foot_l[2], foot_r[2])
        # Pelvis rests on the upper ledge while feet drape over the edge onto lower elevation.
        self.assertGreaterEqual(pelvis[2], 28.0 + 5.5)
        self.assertGreater(pelvis[2], min_foot_z + 10.0)
        self.assertGreater(max(foot_l[0], foot_r[0]), 0.0)
        for spec in HUMANOID_JOINTS:
            pos = result.joint_positions[spec.name]
            self.assertGreaterEqual(pos[2], spec.radius - 0.5)
        self.assertLess(result.max_bone_length_error, 0.025)

    def test_staircase_multi_step_settle(self):
        stairs = StairSurface.staircase(
            start_x=0.0,
            step_run=18.0,
            step_rise=10.0,
            step_count=4,
            base_z=0.0,
            descending=True,
        )
        result = settle_ragdoll(
            origin=(-8.0, 0.0, 42.0),
            yaw=0.0,
            surface=stairs,
            impulse=(95.0, 0.0, 0.0),
            config=RagdollConfig(max_steps=480),
        )
        self.assertTrue(result.settled)
        self.assertGreater(result.root_position[0], -4.0)
        self.assertLess(result.max_bone_length_error, 0.025)

    def test_sloped_ramp_and_wall_composite_surface(self):
        ramp = SlopedRampSurface.from_grade(base_z=0.0, slope_x=-0.25, slope_y=0.0)
        wall = WallPlaneSurface(origin=(60.0, 0.0, 0.0), normal=(-1.0, 0.0, 0.0))
        composite = CompositeSurface((ramp, wall))
        result = settle_ragdoll(
            origin=(20.0, 0.0, 10.0),
            yaw=0.0,
            surface=composite,
            impulse=(220.0, 0.0, 40.0),
            config=RagdollConfig(max_steps=480),
        )
        # No joint penetrates past the wall at x = 60.
        for spec in HUMANOID_JOINTS:
            pos = result.joint_positions[spec.name]
            self.assertLessEqual(pos[0], 60.0 - spec.radius + 0.75)
            ramp_z = ramp.height_at(pos[0], pos[1])
            self.assertGreaterEqual(pos[2], ramp_z + spec.radius * 0.7 - 1.0)

    def test_knockback_impulse_trajectory_and_spin(self):
        surface = FlatFloorSurface(0.0)
        static_res = settle_ragdoll(origin=(0.0, 0.0, 0.0), yaw=0.0, surface=surface)
        knock_res = settle_ragdoll(
            origin=(0.0, 0.0, 0.0),
            yaw=0.0,
            surface=surface,
            impulse=(320.0, 80.0, 140.0),
            angular_velocity=(45.0, 90.0, 120.0),
            config=RagdollConfig(max_steps=480),
        )
        self.assertTrue(knock_res.settled)
        # Knockback carries the body significantly along +X and +Y.
        self.assertGreater(knock_res.root_position[0], static_res.root_position[0] + 40.0)
        self.assertGreater(knock_res.root_position[1], static_res.root_position[1] + 10.0)
        self.assertLess(knock_res.max_bone_length_error, 0.02)

    def test_bone_length_preservation_and_joint_limits(self):
        surface = FlatFloorSurface(0.0)
        result = settle_ragdoll(
            origin=(0.0, 0.0, 20.0),
            yaw=15.0,
            surface=surface,
            impulse=(180.0, -60.0, 60.0),
            angular_velocity=(30.0, -80.0, 50.0),
        )
        # Every bone length stays within 2% of its exact rest length.
        self.assertLess(result.max_bone_length_error, 0.02)
        for spec in HUMANOID_JOINTS:
            if spec.parent is None:
                continue
            p_spec = HUMANOID_JOINTS[JOINT_INDEX[spec.parent]]
            rest_len = math.dist(spec.rest_pos, p_spec.rest_pos)
            actual_len = result.bone_lengths[spec.name]
            self.assertAlmostEqual(actual_len, rest_len, delta=rest_len * 0.025)

        # Emitted rig_pose controls and bone angles must be valid and within limits.
        validated = rig_pose.validate(result.rig_pose_patch)
        self.assertEqual(validated, result.rig_pose_patch)
        for name, deg in validated.get("controls", {}).items():
            low, high = rig_pose.CONTROL_RANGES[name]
            self.assertGreaterEqual(deg, low)
            self.assertLessEqual(deg, high)
        for angles in validated.get("bones", {}).values():
            for angle in angles:
                self.assertLessEqual(abs(angle), rig_pose.BONE_ANGLE_LIMIT)

    def test_deterministic_reproducibility(self):
        surface = StairSurface.ledge(edge_x=10.0, upper_z=20.0, lower_z=0.0)
        kwargs = dict(
            origin=(-4.0, 12.0, 24.0),
            yaw=22.5,
            surface=surface,
            impulse=(140.0, -35.0, 50.0),
            angular_velocity=(20.0, -40.0, 15.0),
        )
        run_a = settle_ragdoll(**kwargs)
        run_b = settle_ragdoll(**kwargs)
        self.assertEqual(run_a.joint_positions, run_b.joint_positions)
        self.assertEqual(run_a.rig_pose_patch, run_b.rig_pose_patch)
        self.assertEqual(run_a.root_position, run_b.root_position)
        self.assertEqual(run_a.root_yaw, run_b.root_yaw)
        self.assertEqual(run_a.steps_run, run_b.steps_run)
        self.assertEqual(run_a.final_kinetic_energy, run_b.final_kinetic_energy)

    def test_nan_inf_and_extreme_impulse_safety(self):
        surface = FlatFloorSurface(0.0)
        nan = float("nan")
        inf = float("inf")
        cases = [
            dict(origin=(nan, inf, -inf), yaw=nan, impulse=(nan, inf, -inf), angular_velocity=(inf, nan, 0.0)),
            dict(origin=(0.0, 0.0, 5.0), yaw=0.0, impulse=(1e9, -1e9, 1e9), angular_velocity=(1e8, -1e8, 1e8)),
        ]
        for kwargs in cases:
            res = settle_ragdoll(surface=surface, config=RagdollConfig(max_steps=180), **kwargs)
            self.assertTrue(_all_finite_vec3(res.root_position))
            self.assertTrue(math.isfinite(res.root_yaw))
            self.assertTrue(math.isfinite(res.final_kinetic_energy))
            self.assertTrue(math.isfinite(res.final_max_speed))
            for pos in res.joint_positions.values():
                self.assertTrue(_all_finite_vec3(pos))
            # Output pose always passes strict rig_pose.validate.
            rig_pose.validate(res.rig_pose_patch)

    def test_map_grid_surface_adapter_and_callable_surface(self):
        # 4x4 MapGrid (cell_units=32) with two floor layers and a solid wall on x=3.
        width, height = 4, 4
        floor_z = []
        air_map = []
        for gy in range(height):
            for gx in range(width):
                if gx == 3:
                    floor_z.append((64.0, -1e6, -1e6, -1e6))
                    air_map.append(255)  # solid wall
                elif gx == 0:
                    floor_z.append((120.0, 32.0, -1e6, -1e6))  # bridge + street
                    air_map.append(127)
                else:
                    floor_z.append((32.0, -1e6, -1e6, -1e6))
                    air_map.append(127)
        grid_dict = {
            "width": width,
            "height": height,
            "origin_x": 0.0,
            "origin_y": 0.0,
            "cell_units": 32.0,
            "floor_z": floor_z,
            "street_z": [32.0] * (width * height),
            "air_map": air_map,
            "street_z_median": 32.0,
        }
        grid_surf = MapGridSurface.from_map_grid(grid_dict)
        # Actor near street height picks the 32.0 floor rather than the 120.0 overpass.
        self.assertEqual(grid_surf.floor_height_at(10.0, 10.0, 40.0), 32.0)
        # Actor above the overpass picks 120.0.
        self.assertEqual(grid_surf.floor_height_at(10.0, 10.0, 130.0), 120.0)

        res = settle_ragdoll(
            origin=(70.0, 48.0, 36.0),
            yaw=0.0,
            surface=grid_surf,
            impulse=(180.0, 0.0, 0.0),
        )
        self.assertTrue(res.settled)
        for spec in HUMANOID_JOINTS:
            pos = res.joint_positions[spec.name]
            self.assertGreaterEqual(pos[2], 32.0 + spec.radius - 0.75)

        # CallableHeightSurface smoke check.
        call_surf = CallableHeightSurface(lambda x, y, z: 5.0)
        call_res = settle_ragdoll(origin=(0.0, 0.0, 15.0), surface=call_surf)
        self.assertTrue(call_res.settled)
        self.assertGreaterEqual(call_res.root_position[2], 4.0)


class RagdollTimelineIntegrationTests(unittest.TestCase):
    def test_settle_ragdoll_to_timeline_round_trip_and_immutability(self):
        original = {}
        original_snapshot = copy.deepcopy(original)

        updated, result = settle_ragdoll_to_timeline(
            original,
            uid=7,
            time_s=2.5,
            origin=(120.0, 45.0, 18.0),
            yaw=90.0,
            surface=FlatFloorSurface(0.0),
            impulse=(110.0, 0.0, 30.0),
        )
        # Input timeline was not mutated (Undo-safe).
        self.assertEqual(original, original_snapshot)

        # Validated timeline contains one Pose key and one Move key at t=2.5.
        validated = anim_timeline.validate(updated)
        self.assertEqual(validated, updated)
        self.assertEqual(len(validated["poses"]), 1)
        self.assertEqual(len(validated["moves"]), 1)
        pose_key = validated["poses"][0]
        move_key = validated["moves"][0]
        self.assertEqual(pose_key["uid"], 7)
        self.assertEqual(pose_key["time_s"], 2.5)
        self.assertEqual(move_key["uid"], 7)
        self.assertEqual(move_key["time_s"], 2.5)
        self.assertEqual(move_key["position"], list(result.root_position))
        self.assertEqual(move_key["angles"], [0.0, result.root_yaw, 0.0])

        # Pose key validates cleanly with rig_pose.validate and packs/unpacks over DLYANM01.
        rig_pose.validate(pose_key["pose"])
        packed = anim_timeline.pack(2, validated)
        unpacked = anim_timeline.unpack(packed)
        self.assertIsNotNone(unpacked)
        self.assertEqual(len(unpacked["timeline"]["poses"]), 1)
        self.assertEqual(len(unpacked["timeline"]["moves"]), 1)

    def test_editor_dispatch_settle_actor_ragdoll_single_undo_step(self):
        @dataclass
        class _StatusVar:
            text: str = ""
            def set(self, value: str) -> None:
                self.text = value

        @dataclass
        class _DummyProject:
            objects: list = field(default_factory=list)
            anim_timeline: dict = field(default_factory=dict)

            def validate(self) -> None:
                pass

        @dataclass
        class _DummyApp:
            project: _DummyProject
            _scene_selected: int = 0
            _anim_playhead: float = 1.25
            status_text: _StatusVar = field(default_factory=_StatusVar)
            dirty_count: int = 0
            refresh_count: int = 0
            publish_count: int = 0

            def _mark_dirty(self) -> None:
                self.dirty_count += 1

            def _refresh_objects(self) -> None:
                self.refresh_count += 1

        hero = object_picker.PlacedObject(
            uid=11,
            library_id="stock_prop",
            position=[10.0, 20.0, 15.0],
            angles=[0.0, 45.0, 0.0],
            scale=1.0,
            kind="stock_prop",
            model="models/heroes_wip/abrams/abrams.vmdl",
            name="Abrams",
            rig_pose={"preset": rig_pose.POSED},
        )
        app = _DummyApp(project=_DummyProject(objects=[hero]))
        published = []
        result = editor_dispatch.settle_actor_ragdoll(
            app,
            surface=FlatFloorSurface(0.0),
            impulse=(90.0, 0.0, 20.0),
            publish=lambda: published.append(True),
        )
        self.assertTrue(result.settled)
        # Single atomic Undo step: _mark_dirty and publish called exactly once.
        self.assertEqual(app.dirty_count, 1)
        self.assertEqual(len(published), 1)
        self.assertIn("Ragdoll settled for Abrams", app.status_text.text)

        tl = anim_timeline.validate(app.project.anim_timeline)
        self.assertEqual(len(tl["poses"]), 1)
        self.assertEqual(len(tl["moves"]), 1)
        self.assertEqual(tl["poses"][0]["uid"], 11)
        self.assertEqual(tl["poses"][0]["time_s"], 1.25)
        self.assertEqual(app.project.objects[0].position, list(result.root_position))
        self.assertEqual(rig_pose.validate(app.project.objects[0].rig_pose), result.rig_pose_patch)


if __name__ == "__main__":
    unittest.main()
