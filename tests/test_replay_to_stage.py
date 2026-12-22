"""Stdlib unit tests for L2-01 Replay-to-Stage Static Moment Snapshot."""
from __future__ import annotations

import hashlib
from pathlib import Path
import tempfile
import unittest

from dolly.controller import Controller
from dolly.path import (
    LATEST_FORMAT_VERSION,
    REPLAY_MOMENT_FORMAT_VERSION,
    Project,
)
from dolly.replay_to_stage import (
    BoneStripSample,
    FrozenHeroSnapshot,
    HeroBoneStrip,
    ReplayMomentSnapshot,
    attach_bone_strips_to_stage_project,
    build_stage_project_from_moment,
    normalize_stage_map,
    resolve_hero_display_name,
    resolve_hero_model_path,
    save_stage_moment_project,
    snapshot_from_bridge_status,
)
from dolly import stage_usd_export


class _FakeBridge:
    def __init__(self, status: dict, roster: dict | None = None):
        self._status = status
        self._roster = roster

    def status(self):
        return dict(self._status)

    def editor_roster(self):
        if self._roster is None:
            raise RuntimeError("roster unavailable")
        return dict(self._roster)


class TestHeroModelResolution(unittest.TestCase):
    def test_resolves_codenames_ids_aliases_and_display_names(self):
        self.assertEqual(
            resolve_hero_model_path("hero_atlas"),
            "models/heroes_wip/abrams/abrams.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path("Abrams"),
            "models/heroes_wip/abrams/abrams.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path(hero_id=6),
            "models/heroes_wip/abrams/abrams.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path("hero_orion"),
            "models/heroes_staging/archer/archer.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path("Grey Talon"),
            "models/heroes_staging/archer/archer.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path("Seven"),
            "models/heroes_staging/gigawatt_prisoner/gigawatt_prisoner.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path("Mo & Krill"),
            "models/heroes_staging/digger/digger.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path("Lady Geist"),
            "models/heroes_wip/geist/geist.vmdl_c",
        )
        self.assertEqual(
            resolve_hero_model_path(
                model_path=r"models\dolly_stock\heroes_staging\haze\haze.vmdl"
            ),
            "models/heroes_staging/haze/haze.vmdl_c",
        )
        self.assertEqual(resolve_hero_display_name("hero_atlas"), "Abrams")
        self.assertEqual(resolve_hero_display_name("hero_orion"), "Grey Talon")

    def test_rejects_invalid_custom_traversal_and_prop_paths(self):
        self.assertIsNone(resolve_hero_model_path(model_path="../evil.vmdl_c"))
        self.assertIsNone(resolve_hero_model_path(model_path="custom/heroes/abrams.vmdl_c"))
        self.assertIsNone(resolve_hero_model_path(model_path="addons/mod/haze.vmdl_c"))
        self.assertIsNone(resolve_hero_model_path(model_path="models/error.vmdl_c"))
        self.assertIsNone(resolve_hero_model_path(model_path="models/props_street/barrel_01.vmdl_c"))
        self.assertIsNone(resolve_hero_model_path("unknown_nonexistent_hero"))

    def test_stage_map_normalization(self):
        self.assertEqual(normalize_stage_map("dl_midtown"), "dl_midtown")
        self.assertEqual(normalize_stage_map("street_test"), "dl_midtown")
        self.assertEqual(normalize_stage_map("dl_hideout"), "dl_hideout")
        self.assertEqual(normalize_stage_map("hideout"), "dl_hideout")
        self.assertEqual(normalize_stage_map(""), "dl_midtown")
        self.assertEqual(normalize_stage_map("some_custom_replay_map"), "dl_midtown")


class TestSnapshotFromBridgeStatus(unittest.TestCase):
    def test_captures_camera_and_filters_dead_or_invalid_heroes(self):
        status = {
            "state": "holding",
            "tick": 18432,
            "engine_time": 288.0,
            "demo_name": "match_991234.dem",
            "map_name": "street_test",
            "original_pose": [10.0, 20.0, 30.0, 1.0, 2.0, 3.0, 85.0],
            "applied_pose": [1024.5, -512.25, 220.0, 12.5, -45.0, 2.0, 72.0],
            "applied_fov": 72.0,
            "original_fov": 85.0,
        }
        roster = {
            "available": True,
            "players": [
                {
                    "slot": 0,
                    "hero_id": 6,
                    "hero_name": "hero_atlas",
                    "team": 2,
                    "position": [1200.0, -400.0, 64.0],
                    "angles": [4.0, 135.0, 0.0],
                    "alive": True,
                },
                {
                    "slot": 1,
                    "hero_id": "haze",
                    "model_path": "models/heroes_staging/haze/haze.vmdl_c",
                    "team": 3,
                    "position": [1350.0, -320.0, 64.0],
                    "angles": [0.0, -45.0, 0.0],
                    "alive": False,
                },
                {
                    "slot": 2,
                    "hero_name": "Seven",
                    "team": 3,
                    "position": [980.0, -610.0, 128.0],
                    "yaw": 90.0,
                    "health": 450,
                },
                {
                    "slot": 3,
                    "hero_name": "not_a_real_hero",
                    "model_path": "models/error.vmdl_c",
                    "team": 2,
                    "position": [0.0, 0.0, 0.0],
                    "alive": True,
                },
                {
                    "slot": 4,
                    "hero_name": "Vindicta",
                    "team": 2,
                    "position": [500.0, 500.0, 100.0],
                    "health": 0,
                },
            ],
        }

        snap = snapshot_from_bridge_status(status, roster=roster)
        self.assertEqual(snap.demo_path, "match_991234.dem")
        self.assertEqual(snap.tick, 18432)
        self.assertAlmostEqual(snap.match_time_s, 288.0)
        self.assertEqual(snap.camera_position, (1024.5, -512.25, 220.0))
        self.assertEqual(snap.camera_angles, (12.5, -45.0, 2.0))
        self.assertAlmostEqual(snap.camera_fov, 72.0)

        # Dead (slot 1, slot 4) and invalid (slot 3) filtered out by default.
        self.assertEqual(len(snap.heroes), 2)
        self.assertEqual(snap.heroes[0].hero_name, "Abrams")
        self.assertEqual(snap.heroes[0].model_path, "models/heroes_wip/abrams/abrams.vmdl_c")
        self.assertEqual(snap.heroes[0].position, (1200.0, -400.0, 64.0))
        self.assertEqual(snap.heroes[1].hero_name, "Seven")
        self.assertEqual(snap.heroes[1].angles, (0.0, 90.0, 0.0))

        # include_dead=True keeps dead valid heroes (still skips invalid slot 3).
        snap_with_dead = snapshot_from_bridge_status(status, roster=roster, include_dead=True)
        self.assertEqual(len(snap_with_dead.heroes), 4)
        self.assertEqual([h.slot for h in snap_with_dead.heroes], [0, 1, 2, 4])

    def test_falls_back_to_original_pose_when_applied_zero(self):
        status = {
            "tick": 100,
            "original_pose": [11.0, 22.0, 33.0, -5.0, 60.0, 0.0, 88.0],
            "applied_pose": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
            "original_fov": 88.0,
            "applied_fov": 0.0,
        }
        snap = snapshot_from_bridge_status(status)
        self.assertEqual(snap.camera_position, (11.0, 22.0, 33.0))
        self.assertEqual(snap.camera_angles, (-5.0, 60.0, 0.0))
        self.assertAlmostEqual(snap.camera_fov, 88.0)


class TestBuildStageProjectAndRoundTrip(unittest.TestCase):
    def _sample_snapshot(self, demo_path: str = "match_42.dem") -> ReplayMomentSnapshot:
        return ReplayMomentSnapshot(
            map_name="street_test",
            demo_path=demo_path,
            tick=24000,
            match_time_s=375.0,
            camera_position=(256.0, -128.0, 192.0),
            camera_angles=(10.0, -35.0, 1.5),
            camera_fov=78.0,
            heroes=(
                FrozenHeroSnapshot(
                    slot=0,
                    hero_id=6,
                    hero_name="Abrams",
                    model_path="models/heroes_wip/abrams/abrams.vmdl_c",
                    team=2,
                    position=(400.0, -200.0, 64.0),
                    angles=(8.0, 120.0, 0.0),
                    alive=True,
                    pose_patch={"controls": {"head_yaw": 15.0}},
                    clip_path="models/heroes_wip/abrams/abrams_idle.vnmclip_c",
                    clip_time=0.45,
                ),
                FrozenHeroSnapshot(
                    slot=1,
                    hero_id="haze",
                    hero_name="Haze",
                    model_path="models/heroes_staging/haze/haze.vmdl_c",
                    team=3,
                    position=(520.0, -150.0, 64.0),
                    angles=(-3.0, -60.0, 0.0),
                    alive=True,
                ),
                FrozenHeroSnapshot(
                    slot=2,
                    hero_id=13,
                    hero_name="Haze",
                    model_path="",
                    team=3,
                    position=(600.0, -100.0, 64.0),
                    angles=(0.0, 180.0, 0.0),
                    alive=False,
                ),
            ),
        )

    def test_project_schema_roundtrip_camera_preservation_and_provenance(self):
        snap = self._sample_snapshot()
        project = build_stage_project_from_moment(snap, hold_duration_s=4.0)

        self.assertGreaterEqual(LATEST_FORMAT_VERSION, REPLAY_MOMENT_FORMAT_VERSION)
        self.assertEqual(REPLAY_MOMENT_FORMAT_VERSION, 28)
        self.assertEqual(project.start_tick, 0)
        self.assertEqual(len(project.objects), 2)

        abrams, haze = project.objects
        self.assertTrue(abrams.is_character)
        self.assertEqual(abrams.name, "Abrams")
        self.assertEqual(abrams.position, [400.0, -200.0, 64.0])
        self.assertEqual(abrams.angles, [0.0, 120.0, 0.0])
        self.assertTrue(abrams.include_in_players)
        self.assertIn("clip", abrams.rig_pose)
        self.assertTrue(abrams.rig_pose["clip"]["paused"])
        self.assertAlmostEqual(abrams.rig_pose["clip"]["time"], 0.45)
        self.assertAlmostEqual(abrams.rig_pose["controls"]["head_yaw"], 15.0)

        self.assertEqual(haze.name, "Haze")
        self.assertEqual(haze.position, [520.0, -150.0, 64.0])
        self.assertEqual(haze.angles, [0.0, -60.0, 0.0])

        # Camera locked at exact frozen moment across hold duration.
        self.assertEqual(len(project.keyframes), 2)
        pose_start = project.evaluate(0.0)
        pose_mid = project.evaluate(2.0)
        pose_end = project.evaluate(4.0)
        for sample in (pose_start, pose_mid, pose_end):
            self.assertAlmostEqual(sample["x"], 256.0)
            self.assertAlmostEqual(sample["y"], -128.0)
            self.assertAlmostEqual(sample["z"], 192.0)
            self.assertAlmostEqual(sample["pitch"], 10.0)
            self.assertAlmostEqual(sample["yaw"], -35.0)
            self.assertAlmostEqual(sample["roll"], 1.5)
            self.assertAlmostEqual(sample["fov"], 78.0)

        # to_dict / from_dict round-trip.
        encoded = project.to_dict()
        self.assertEqual(encoded["version"], REPLAY_MOMENT_FORMAT_VERSION)
        self.assertIn("replay_moment", encoded)
        self.assertEqual(encoded["replay_moment"]["source_demo"], "match_42.dem")
        self.assertEqual(encoded["replay_moment"]["source_tick"], 24000)
        self.assertEqual(encoded["replay_moment"]["stage_map"], "dl_midtown")
        self.assertFalse(encoded["replay_moment"]["bone_strips_attached"])

        restored = Project.from_dict(encoded)
        self.assertEqual(restored.to_dict(), encoded)

        # Plain project without replay_moment stays below version 28 and omits key.
        plain = Project(name="Plain")
        plain_dict = plain.to_dict()
        self.assertLess(plain_dict["version"], REPLAY_MOMENT_FORMAT_VERSION)
        self.assertNotIn("replay_moment", plain_dict)

    def test_categorized_stage_save_and_dem_non_mutation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dem_file = root / "match_777.dem"
            payload = b"PBDEMS2\x00" + bytes(range(256)) * 8
            dem_file.write_bytes(payload)
            before_sha = hashlib.sha256(dem_file.read_bytes()).hexdigest()
            before_mtime = dem_file.stat().st_mtime_ns

            snap = self._sample_snapshot(demo_path=str(dem_file))
            project = build_stage_project_from_moment(snap)
            saved = save_stage_moment_project(project, base_root=root)

            self.assertEqual(saved.parent, root / "Shots" / "Stage")
            self.assertTrue(saved.name.endswith(".dolly.json"))
            self.assertTrue(saved.is_file())

            loaded = Project.load(saved)
            self.assertEqual(loaded.replay_moment["source_demo"], str(dem_file))
            self.assertEqual(loaded.replay_moment["source_tick"], 24000)

            # Source .dem is untouched (hash and mtime identical).
            self.assertEqual(hashlib.sha256(dem_file.read_bytes()).hexdigest(), before_sha)
            self.assertEqual(dem_file.stat().st_mtime_ns, before_mtime)

    def test_usd_export_compatibility_static_and_with_l2_02_bone_strips(self):
        snap = self._sample_snapshot()
        project = build_stage_project_from_moment(snap, hold_duration_s=2.0)

        stage_usda, warnings = stage_usd_export.build_stage_usd(
            project, fps=30.0, map_name=project.replay_moment["stage_map"]
        )
        self.assertIn("#usda 1.0", stage_usda)
        self.assertIn("def Camera", stage_usda)
        self.assertIn("models/heroes_wip/abrams/abrams.vmdl_c", stage_usda)
        self.assertIn("models/heroes_staging/haze/haze.vmdl_c", stage_usda)
        self.assertEqual(stage_usda.count("{"), stage_usda.count("}"))

        # Plug L2-02 / L4-08 bone strip seam onto the frozen Stage project.
        strip = HeroBoneStrip(
            slot=0,
            source_start_tick=24000,
            source_end_tick=24128,
            sample_rate_hz=30.0,
            samples=(
                BoneStripSample(
                    time_s=0.0,
                    pose_patch={"controls": {"head_yaw": 10.0, "spine_bend": 5.0}},
                    root_position=(400.0, -200.0, 64.0),
                    root_angles=(0.0, 120.0, 0.0),
                ),
                BoneStripSample(
                    time_s=1.0,
                    pose_patch={"controls": {"head_yaw": -15.0, "spine_bend": 12.0}},
                    root_position=(480.0, -180.0, 64.0),
                    root_angles=(0.0, 135.0, 0.0),
                ),
                BoneStripSample(
                    time_s=2.0,
                    pose_patch={"controls": {"head_yaw": 0.0, "spine_bend": 0.0}},
                    root_position=(560.0, -160.0, 64.0),
                    root_angles=(0.0, 145.0, 0.0),
                ),
            ),
        )
        animated = attach_bone_strips_to_stage_project(project, [strip])
        self.assertTrue(animated.replay_moment["bone_strips_attached"])
        self.assertEqual(animated.replay_moment["source_start_tick"], 24000)
        self.assertEqual(animated.replay_moment["source_end_tick"], 24128)
        self.assertEqual(len(animated.anim_timeline.get("poses", [])), 3)
        self.assertEqual(len(animated.anim_timeline.get("moves", [])), 3)

        # Round-trip animated project and export to USD.
        reloaded = Project.from_dict(animated.to_dict())
        anim_usda, _ = stage_usd_export.build_stage_usd(
            reloaded, fps=30.0, map_name=reloaded.replay_moment["stage_map"]
        )
        self.assertIn("#usda 1.0", anim_usda)
        self.assertIn("SkelAnimation", anim_usda)
        self.assertEqual(anim_usda.count("{"), anim_usda.count("}"))


class TestControllerIntegration(unittest.TestCase):
    def test_controller_freeze_replay_moment_to_stage(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dem_file = root / "live_match.dem"
            dem_bytes = b"PBDEMS2\x00replaydata"
            dem_file.write_bytes(dem_bytes)

            controller = Controller()
            controller._demo = dem_file
            fake_bridge = _FakeBridge(
                status={
                    "state": "holding",
                    "tick": 9600,
                    "engine_time": 150.0,
                    "demo_name": dem_file.name,
                    "applied_pose": [100.0, 200.0, 300.0, 5.0, 45.0, 0.0, 80.0],
                    "applied_fov": 80.0,
                },
                roster={
                    "available": True,
                    "players": [
                        {
                            "slot": 0,
                            "hero_name": "hero_atlas",
                            "team": 2,
                            "position": [150.0, 250.0, 64.0],
                            "angles": [0.0, 90.0, 0.0],
                            "alive": True,
                        }
                    ],
                },
            )
            controller._native_bridge = lambda: fake_bridge

            project, saved = controller.freeze_replay_moment_to_stage(base_root=root)
            self.assertIsNotNone(saved)
            self.assertEqual(saved.parent, root / "Shots" / "Stage")
            self.assertTrue(saved.is_file())
            self.assertEqual(len(project.objects), 1)
            self.assertEqual(project.objects[0].name, "Abrams")
            self.assertEqual(dem_file.read_bytes(), dem_bytes)


if __name__ == "__main__":
    unittest.main()
