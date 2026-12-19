"""Unit tests for Animated Replay-to-Stage Bone Strip Lift (L4-08 + L2-02)."""
from __future__ import annotations

import json
import math
from pathlib import Path
import unittest

from dolly import anim_timeline, replay_lift, rig_pose


def _make_sample_payload(sample_count: int = 35, *, moving: bool = True) -> dict:
    bone_key_arm = rig_pose.key_text(rig_pose.bone_key("arm_lower_L"))
    bone_key_spine = rig_pose.key_text(rig_pose.bone_key("spine_01"))
    heroes = []
    for h_idx, (handle, model, base_x) in enumerate([
        (101, "models/heroes_wip/abrams/abrams.vmdl", 100.0),
        (102, "models/heroes_wip/haze/haze.vmdl", 3500.0),
    ]):
        samples = []
        for i in range(sample_count):
            t = 12.0 + i / 15.0
            dx = (i * 8.0) if moving else 0.0
            # Curve the path slightly so RDP retains intermediate vertices.
            dy = (math.sin(i * 0.25) * 40.0) if moving else 0.0
            samples.append({
                "tick": 1000 + i * 4,
                "time_s": round(t, 4),
                "origin": [base_x + dx, 20.0 + dy, 0.0],
                "angles": [0.0, (45.0 + i * 2.0) % 360.0, 0.0],
                "pose_bones": {
                    bone_key_arm: [round(10.0 + i * 1.5, 2), 0.0, 0.0],
                    bone_key_spine: [round(5.0 + i * 0.3, 2), 2.0, 0.0],
                },
            })
        heroes.append({
            "handle": handle,
            "entity_index": h_idx + 1,
            "model_path": model,
            "bone_count": 64,
            "sample_count": sample_count,
            "raw_validation": {
                "total_samples": sample_count,
                "finite_samples": sample_count,
                "unit_quat_samples": sample_count,
                "non_zero_motion_samples": (sample_count - 1) if moving else 0,
                "max_bone_motion_u": 6.2 if moving else 0.0,
                "max_root_motion_u": 9.4 if moving else 0.0,
            },
            "samples": samples,
        })
    return {
        "version": replay_lift.FORMAT_VERSION,
        "request_id": 5001,
        "demo_name": "replays/129326179.dem",
        "start_tick": 1000,
        "end_tick": 1000 + (sample_count - 1) * 4,
        "sample_hz": 15,
        "tick_rate": 64.0,
        "filter_mode": 0,
        "camera": {
            "valid": True,
            "position": [80.0, 0.0, 120.0],
            "angles": [10.0, 15.0, 0.0],
            "fov": 85.0,
        },
        "heroes": heroes,
    }


class ReplayLiftTests(unittest.TestCase):
    def test_resolve_lift_span_prefers_loop_region_and_clamps(self) -> None:
        start, end, src = replay_lift.resolve_lift_span(
            5000, 64.0, loop_in=4800, loop_out=5100
        )
        self.assertEqual((start, end, src), (4800, 5100, "loop"))

        # Allow spans > 10s without premature truncation (e.g. 31.25s = 2000 ticks).
        start, end, src = replay_lift.resolve_lift_span(
            5000, 64.0, loop_in=1000, loop_out=3000
        )
        self.assertEqual((start, end, src), (1000, 3000, "loop"))

        # Still clamp extreme spans above MAX_SPAN_SECONDS (300s = 19200 ticks).
        start, end, src = replay_lift.resolve_lift_span(
            5000, 64.0, loop_in=1000, loop_out=30000
        )
        self.assertEqual(src, "loop")
        self.assertEqual(start, 1000)
        self.assertEqual(end - start, int(round(replay_lift.MAX_SPAN_SECONDS * 64.0)))

    def test_resolve_lift_span_defaults_to_3s_window(self) -> None:
        start, end, src = replay_lift.resolve_lift_span(1000, 64.0)
        self.assertEqual(src, "default")
        self.assertEqual(end - start, 192)
        self.assertEqual(start, 1000 - 96)

    def test_write_lift_request_is_atomic_and_clamped(self) -> None:
        import tempfile
        with tempfile.TemporaryDirectory() as td:
            req_id, req_path, out_file = replay_lift.write_lift_request(
                request_id=77,
                start_tick=200,
                end_tick=400,
                sample_hz=99,
                filter_mode="Selected",
                selected_handle=1234,
                cache_dir=td,
            )
            self.assertEqual(req_id, 77)
            self.assertTrue(req_path.exists())
            text = req_path.read_text(encoding="utf-8")
            self.assertIn("id=77", text)
            self.assertIn(f"sample_hz={replay_lift.MAX_SAMPLE_HZ}", text)
            self.assertIn("filter_mode=1", text)
            self.assertIn("selected_handle=1234", text)
            self.assertIn(f"output_path={out_file}", text)

    def test_validate_lift_oracle_pass_and_fail(self) -> None:
        ok_payload = _make_sample_payload(35, moving=True)
        res = replay_lift.validate_lift_oracle(ok_payload, min_samples=31)
        self.assertTrue(res["ok"])
        self.assertEqual(res["passing_hero_count"], 2)

        static_payload = _make_sample_payload(35, moving=False)
        res_static = replay_lift.validate_lift_oracle(static_payload, min_samples=31)
        self.assertFalse(res_static["ok"])

        short_payload = _make_sample_payload(12, moving=True)
        res_short = replay_lift.validate_lift_oracle(short_payload, min_samples=31)
        self.assertFalse(res_short["ok"])

    def test_hero_filter_near_selected_all(self) -> None:
        payload = _make_sample_payload(20, moving=True)
        cam = payload["camera"]["position"]

        near = replay_lift.filter_lifted_heroes(payload["heroes"], cam, filter_mode="near_camera")
        self.assertEqual([h["handle"] for h in near], [101])

        selected = replay_lift.filter_lifted_heroes(
            payload["heroes"], cam, filter_mode="selected", selected_handle=102
        )
        self.assertEqual([h["handle"] for h in selected], [102])

        all_h = replay_lift.filter_lifted_heroes(payload["heroes"], cam, filter_mode="all")
        self.assertEqual([h["handle"] for h in all_h], [101, 102])

    def test_rdp_decimation_reduces_collinear_points(self) -> None:
        straight = [
            {"time_s": i * 0.1, "origin": [i * 10.0, 0.0, 0.0], "angles": [0.0, 90.0, 0.0]}
            for i in range(25)
        ]
        kept = replay_lift.rdp_decimate_move_samples(straight)
        self.assertEqual(kept, [0, 24])

    def test_build_stage_project_from_lift_populates_move_and_pose_tracks(self) -> None:
        payload = _make_sample_payload(31, moving=True)
        project = replay_lift.build_stage_project_from_lift(
            payload,
            name="Midtown Clash Lift",
            filter_mode="near_camera",
        )
        project.validate()
        self.assertEqual(len(project.objects), 1)
        self.assertTrue(project.replay_moment["bone_strips_attached"])
        self.assertEqual(project.replay_moment["source_start_tick"], 1000)

        tl = project.anim_timeline
        self.assertTrue(tl)
        uid = project.objects[0].uid
        pose_keys = [k for k in tl.get("poses", []) if k.get("uid") == uid]
        move_keys = [k for k in tl.get("moves", []) if k.get("uid") == uid]
        self.assertGreaterEqual(len(pose_keys), 10)
        self.assertGreaterEqual(len(move_keys), 3)
        self.assertLess(len(move_keys), 31)  # RDP decimated

        # Round-trip JSON load/save works cleanly.
        import tempfile
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "lifted.dolly.json"
            project.save(p)
            data = json.loads(p.read_text(encoding="utf-8"))
            self.assertIn("anim_timeline", data)
            self.assertIn("replay_moment", data)

    def test_build_stage_project_lifts_moving_f9_camera_samples(self) -> None:
        payload = _make_sample_payload(25, moving=True)
        payload["camera_samples"] = [
            {
                "tick": 1000 + i * 4,
                "time_s": 10.0 + i * 0.1,
                "position": [i * 15.0, math.sin(i * 0.3) * 80.0, 120.0 + i * 2.0],
                "angles": [8.0, i * 4.5, 0.0],
                "fov": 85.0 + i * 0.5,
            }
            for i in range(25)
        ]
        project = replay_lift.build_stage_project_from_lift(
            payload,
            filter_mode="near_camera",
            camera_source="live_f9",
        )
        project.validate()
        self.assertGreaterEqual(len(project.keyframes), 3)
        self.assertLess(len(project.keyframes), 25)
        self.assertEqual(project.replay_moment["camera_source"], "live_f9")
        self.assertAlmostEqual(project.keyframes[0].fov, 85.0, places=2)
        self.assertAlmostEqual(project.keyframes[-1].fov, 97.0, places=2)

    def test_build_stage_project_copies_replay_campath_when_selected(self) -> None:
        from dolly.path import Keyframe
        payload = _make_sample_payload(20, moving=True)
        replay_keys = [
            Keyframe(time=2.0, x=10.0, y=20.0, z=100.0, pitch=5.0, yaw=45.0, roll=2.0, fov=70.0),
            Keyframe(time=5.0, x=200.0, y=50.0, z=140.0, pitch=12.0, yaw=90.0, roll=-3.0, fov=60.0),
            Keyframe(time=8.0, x=400.0, y=-10.0, z=110.0, pitch=4.0, yaw=135.0, roll=0.0, fov=75.0),
        ]
        project = replay_lift.build_stage_project_from_lift(
            payload,
            filter_mode="near_camera",
            camera_source="campath",
            replay_keyframes=replay_keys,
        )
        project.validate()
        self.assertEqual(len(project.keyframes), 3)
        self.assertEqual(project.replay_moment["camera_source"], "campath")
        self.assertAlmostEqual(project.keyframes[0].time, 0.0, places=3)
        self.assertAlmostEqual(project.keyframes[1].time, 3.0, places=3)
        self.assertAlmostEqual(project.keyframes[2].time, 6.0, places=3)
        self.assertAlmostEqual(project.keyframes[1].roll, -3.0, places=2)
        self.assertAlmostEqual(project.keyframes[2].fov, 75.0, places=2)

    def test_build_stage_project_slices_replay_campath_1_to_1_in_window(self) -> None:
        from dolly.path import Keyframe
        payload = _make_sample_payload(45, moving=True)
        # _make_sample_payload starts at t0 = 12.0s and spans ~2.933s (to 14.933s).
        t0 = 12.0
        replay_keys = [
            Keyframe(time=t0 - 5.0, x=0.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0, fov=90.0),
            Keyframe(time=t0 + 0.5, x=10.0, y=20.0, z=100.0, pitch=5.0, yaw=45.0, roll=1.0, fov=70.0),
            Keyframe(time=t0 + 2.0, x=200.0, y=50.0, z=140.0, pitch=12.0, yaw=90.0, roll=-2.0, fov=60.0),
            Keyframe(time=t0 + 12.0, x=900.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0, fov=90.0),
        ]
        project = replay_lift.build_stage_project_from_lift(
            payload,
            filter_mode="near_camera",
            camera_source="campath",
            replay_keyframes=replay_keys,
        )
        project.validate()
        self.assertEqual(len(project.keyframes), 2)
        self.assertAlmostEqual(project.keyframes[0].time, 0.5, places=3)
        self.assertAlmostEqual(project.keyframes[1].time, 2.0, places=3)

    def test_editor_wire_packs_replay_lift_state_without_abi_shift(self) -> None:
        from dolly import editor_wire
        packed = editor_wire.pack_config(2, 0, 0, {"replay_lift_state": 2})
        self.assertEqual(len(packed), editor_wire.CONFIG.size)
        with self.assertRaises(ValueError):
            editor_wire.pack_config(2, 0, 0, {"replay_lift_state": 5})

    def test_stage_bone_camera_appends_bone_following_keyframes(self) -> None:
        from dolly import camera_rigs
        payload = _make_sample_payload(20, moving=True)
        project = replay_lift.build_stage_project_from_lift(payload, filter_mode="near_camera")
        hero_uid = project.objects[0].uid
        keys = camera_rigs.build_stage_bone_camera_keyframes(
            project,
            hero_uid=hero_uid,
            start_s=0.5,
            duration_s=2.0,
            offsets=(-80.0, 10.0, 14.0, 5.0, 0.0, 0.0),
            lock_vertical_aim=True,
            bone_z_offset=64.0,
            sample_hz=10.0,
        )
        self.assertGreaterEqual(len(keys), 10)
        self.assertAlmostEqual(keys[0].time, 0.5, places=3)
        self.assertAlmostEqual(keys[-1].time, 2.5, places=3)
        self.assertNotAlmostEqual(keys[0].x, keys[-1].x, places=1)
        self.assertAlmostEqual(keys[0].pitch, 5.0, places=2)

    def test_transition_replay_to_stage_in_place_handles_fast_replay_and_no_snow(self) -> None:
        from dolly.controller import Controller

        for no_snow in (True, False):
            ctrl = Controller.__new__(Controller)
            calls: list[str] = []
            ctrl._classic_map_no_snow = no_snow
            ctrl._stage_map = None
            ctrl._native_active = True
            ctrl._native_manual = True
            ctrl._game_ui_visible = False

            class _FakeBridge:
                def configure_editor(self, **kw):
                    calls.append(f"configure_editor:{kw.get('stage')}")

            bridge = _FakeBridge()
            ctrl._native_bridge = lambda: bridge
            ctrl._alive = lambda: True
            ctrl._fast_active = lambda: True
            ctrl._close_fast_replay = lambda: calls.append("close_fast_replay")
            ctrl._request = lambda cmd, **kw: calls.append(f"req:{cmd}")
            ctrl._enter_stage_map = lambda b, ce=None: calls.append(f"enter_stage_map:{ctrl._stage_map}")
            ctrl._apply_seasonal_snow_disabled = lambda **kw: calls.append("apply_no_snow")
            ctrl._publish_stage_weather_map = lambda b: calls.append("publish_weather")
            ctrl.probe = lambda: calls.append("probe")
            ctrl.status = lambda: {"stage": True, "stage_map": ctrl._stage_map}

            res = ctrl.transition_replay_to_stage_in_place(stage_map="dl_midtown")
            self.assertEqual(res["stage_map"], "dl_midtown")
            self.assertIn("close_fast_replay", calls)
            self.assertIn("req:demo_stop", calls)
            self.assertIn("enter_stage_map:dl_midtown", calls)
            self.assertLess(calls.index("close_fast_replay"), calls.index("enter_stage_map:dl_midtown"))
            if no_snow:
                self.assertIn("apply_no_snow", calls)
                self.assertGreater(calls.index("apply_no_snow"), calls.index("enter_stage_map:dl_midtown"))
            else:
                self.assertNotIn("apply_no_snow", calls)

    def test_lift_replay_span_fast_stream_uses_play_and_engine_tick(self) -> None:
        import tempfile
        from unittest import mock
        from dolly.controller import Controller

        with tempfile.TemporaryDirectory() as td:
            ctrl = Controller.__new__(Controller)
            ctrl._stage = None
            ctrl._demo_workspace = None
            events: list[tuple] = []
            written_req: dict[str, object] = {}

            class _FakeFast:
                def current(self):
                    return {"tick": 12000}

                def settle_scrub(self, *, paused=False):
                    events.append(("settle_scrub", paused))

                def seek(self, tick, *, wait=True):
                    events.append(("seek", tick, wait))
                    return tick

                def play(self, rate=None):
                    events.append(("play", rate))
                    # Simulate native writing the .dlylift output once unpaused.
                    out_file = written_req["out_file"]
                    out_file.write_text(json.dumps(_make_sample_payload(35)), encoding="utf-8")
                    return {}

                def pause(self):
                    events.append(("pause",))
                    return {}

            class _FakeBridge:
                def __init__(self):
                    self.calls = 0

                def status(self):
                    self.calls += 1
                    # Synthetic stream demo.tick differs completely from logical match tick 12000.
                    return {"tick": 179430 if self.calls > 1 else 623, "tick_rate": 64.0}

                def heartbeat(self):
                    pass

            bridge = _FakeBridge()
            ctrl._fast = _FakeFast()
            ctrl._native_bridge = lambda: bridge
            ctrl._fast_active = lambda: True

            real_write = replay_lift.write_lift_request

            def _capture_write(**kw):
                kw["cache_dir"] = td
                req_id, req_path, out_file = real_write(**kw)
                written_req["start_tick"] = kw["start_tick"]
                written_req["end_tick"] = kw["end_tick"]
                written_req["req_path"] = req_path
                written_req["out_file"] = out_file
                return req_id, req_path, out_file

            with mock.patch("dolly.replay_lift.write_lift_request", side_effect=_capture_write):
                project, _ = ctrl.lift_replay_span_to_stage(save=False, timeout_s=5.0)

            self.assertEqual(events[0], ("settle_scrub", True))
            self.assertEqual(events[1], ("seek", 12000 - 96 - 8, True))
            self.assertEqual(events[2], ("play", 1.0))
            self.assertEqual(events[-1], ("pause",))
            # Native request must use the post-seek synthetic engine tick (179430), NOT logical 11904.
            self.assertEqual(written_req["start_tick"], 179430)
            self.assertEqual(written_req["end_tick"], 179430 + 192 + 8)
            self.assertFalse(written_req["req_path"].exists())
            self.assertGreaterEqual(sum(1 for obj in project.objects if obj.is_character), 1)

    def test_lift_brings_over_guardians_troopers_and_nearby_props_around_player(self) -> None:
        import tempfile
        from dolly import replay_lift, replay_to_stage, rig_pose

        bkey1 = f"{rig_pose.bone_key('arm_lower_L'):08x}"
        bkey2 = f"{rig_pose.bone_key('spine_1'):08x}"

        # Verify write_lift_request emits scene entity flags cleanly.
        with tempfile.TemporaryDirectory() as td:
            _, req_path, _ = replay_lift.write_lift_request(
                request_id=777,
                start_tick=100,
                end_tick=260,
                cache_dir=td,
                include_scene_entities=True,
                max_scene_entities=20,
                scene_radius=3000.0,
            )
            txt = req_path.read_text(encoding="utf-8")
            self.assertIn("include_scene_entities=1", txt)
            self.assertIn("max_scene_entities=20", txt)
            self.assertIn("scene_radius=3000.0", txt)

        # Build a .dlylift payload containing 1 hero + nearby Guardian (rigged & animated),
        # moving Amber Trooper, static Gold Crate right by the hero, and a faraway crate (>1800u).
        payload = {
            "version": 1,
            "request_id": 777,
            "demo_name": "replays/match_99.dem",
            "start_tick": 1000,
            "end_tick": 1128,
            "sample_hz": 10,
            "tick_rate": 64.0,
            "filter_mode": 1,
            "camera": {"valid": True, "position": [0.0, -400.0, 480.0], "angles": [5.0, 90.0, 0.0], "fov": 90.0},
            "camera_samples": [
                {"tick": 1000, "time_s": 10.0, "position": [0.0, -400.0, 480.0], "angles": [5.0, 90.0, 0.0], "fov": 90.0},
                {"tick": 1128, "time_s": 12.0, "position": [20.0, -380.0, 480.0], "angles": [5.0, 88.0, 0.0], "fov": 90.0},
            ],
            "heroes": [{
                "handle": 42,
                "entity_index": 42,
                "model_path": "models/heroes_staging/atlas_detective_v2/atlas_detective.vmdl",
                "samples": [
                    {"tick": 1000, "time_s": 10.0, "origin": [0.0, 0.0, 384.0], "angles": [0.0, 90.0, 0.0], "pose_bones": {bkey1: [5.0, 0.0, 0.0]}},
                    {"tick": 1128, "time_s": 12.0, "origin": [120.0, 0.0, 384.0], "angles": [0.0, 95.0, 0.0], "pose_bones": {bkey1: [25.0, 0.0, 0.0]}},
                ],
            }],
            "scene_entities": [
                {
                    "handle": 201,
                    "kind": "guardian",
                    "designer_name": "npc_boss_tier1",
                    "model_path": "models/npc/boss_tier_01_brazier_guardian/boss_tier_01_brazier_guardian.vmdl",
                    "priority": 1,
                    "has_skeleton": True,
                    "samples": [
                        {"tick": 1000, "time_s": 10.0, "origin": [350.0, 200.0, 384.0], "angles": [0.0, 180.0, 0.0], "pose_bones": {bkey2: [2.0, 0.0, 0.0]}},
                        {"tick": 1128, "time_s": 12.0, "origin": [350.0, 200.0, 384.0], "angles": [0.0, 180.0, 0.0], "pose_bones": {bkey2: [22.0, 0.0, 0.0]}},
                    ],
                },
                {
                    "handle": 202,
                    "kind": "trooper",
                    "designer_name": "npc_trooper",
                    "model_path": "models/npc_units/troopers/amber_trooper_01/amber_trooper_01.vmdl",
                    "priority": 2,
                    "has_skeleton": True,
                    "samples": [
                        {"tick": 1000, "time_s": 10.0, "origin": [180.0, 40.0, 384.0], "angles": [0.0, 90.0, 0.0], "pose_bones": {}},
                        {"tick": 1128, "time_s": 12.0, "origin": [260.0, 40.0, 384.0], "angles": [0.0, 90.0, 0.0], "pose_bones": {}},
                    ],
                },
                {
                    "handle": 203,
                    "kind": "breakable",
                    "designer_name": "citadel_breakable_prop",
                    "model_path": "models/props_gameplay/gold_crate.vmdl",
                    "priority": 3,
                    "has_skeleton": False,
                    "samples": [
                        {"tick": 1000, "time_s": 10.0, "origin": [-80.0, 60.0, 384.0], "angles": [4.0, 32.0, -2.0]},
                        {"tick": 1128, "time_s": 12.0, "origin": [-80.0, 60.0, 384.0], "angles": [4.0, 32.0, -2.0]},
                    ],
                },
                {
                    "handle": 204,
                    "kind": "breakable",
                    "designer_name": "citadel_breakable_prop",
                    "model_path": "models/props_gameplay/gold_crate.vmdl",
                    "priority": 3,
                    "has_skeleton": False,
                    "samples": [
                        {"tick": 1000, "time_s": 10.0, "origin": [6500.0, 6500.0, 384.0], "angles": [0.0, 0.0, 0.0]},
                    ],
                },
            ],
        }

        proj = replay_lift.build_stage_project_from_lift(payload, selected_handle=42)
        names = [o.name for o in proj.objects]
        self.assertIn("Guardian", names)
        self.assertIn("Amber Trooper", names)
        self.assertIn("Gold Crate", names)
        # Faraway crate (6500u > 1800u prop radius) is excluded!
        self.assertEqual(len(proj.objects), 4)

        by_name = {o.name: o for o in proj.objects}
        # Guardian preserves exact position & has pose keys in anim_timeline (0 wasted Move keys since stationary).
        guard = by_name["Guardian"]
        self.assertEqual(guard.model, "models/npc/boss_tier_01_brazier_guardian/boss_tier_01_brazier_guardian.vmdl_c")
        self.assertFalse(guard.include_in_players)
        self.assertEqual(len(proj.replay_moment.get("scene_entities") or []), 3)

        # Static Gold Crate preserves pitch/roll and does NOT consume Move keys.
        crate = by_name["Gold Crate"]
        self.assertAlmostEqual(crate.angles[0], 4.0, places=2)
        self.assertAlmostEqual(crate.angles[2], -2.0, places=2)
        tl = proj.anim_timeline or {}
        crate_moves = [m for m in tl.get("moves", []) if m.get("uid") == crate.uid]
        trooper_moves = [m for m in tl.get("moves", []) if m.get("uid") == by_name["Amber Trooper"].uid]
        self.assertEqual(len(crate_moves), 0)
        self.assertGreaterEqual(len(trooper_moves), 2)
        # Guardian has solved pose keys attached cleanly!
        guard_poses = [p for p in tl.get("poses", []) if p.get("uid") == guard.uid]
        self.assertGreaterEqual(len(guard_poses), 1)
        # Also verify fallback model resolution works from designer name alone.
        self.assertEqual(
            replay_to_stage.resolve_scene_entity_model_path("", designer_name="npc_boss_tier1"),
            "models/npc/boss_tier_01_brazier_guardian/boss_tier_01_brazier_guardian.vmdl_c",
        )


if __name__ == "__main__":
    unittest.main()
