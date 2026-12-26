"""Drop 5 Track A tests: Replay-Lift v2 (C4-1 Ragdolls + C4-2 145 Particles & 450 Tracers).

Zero-PIL test suite covering:
- DLYFX001 backward compatibility + DLYFX003 64-cue overflow (96 total cues)
- .dlylift v1 & v2 compatibility + include_ragdolls request option
- Hero death->ragdoll handoff (3-axis pitch/yaw/roll preservation)
- Standalone ragdoll scene entities (3-axis angles, pose strips, toggle)
- FastReplay.lift_fx_span IPC call
- 145 Replay particle pinning to Stage actor uids/anchors + RDP-decimated CP0..CP3 tracks
- 450 GE_FireBullets ballistic tracer cues (explicit + hero fallback + muzzle pinning)
- DLYFX002 (128 tracks / 512 keys) and 96-cue budget enforcement under heavy combat spans
- lift_summary metadata roundtrip and C++/Python layout parity
"""
from __future__ import annotations

import json
import math
from pathlib import Path
import struct
import tempfile
import unittest

from dolly import anim_timeline, fast_replay, replay_lift, replay_to_stage, rig_pose, stage_fx
from dolly.path import Project

ROOT = Path(__file__).resolve().parents[1]


class StageFxExtWireTests(unittest.TestCase):
    def test_dlyfx001_invariant_and_dlyfx003_layout_parity(self) -> None:
        self.assertEqual(stage_fx.WIRE_BASE_CUES, 32)
        self.assertEqual(stage_fx.EXT_MAX_CUES, 64)
        self.assertEqual(stage_fx.MAX_FX_CUES, 96)
        self.assertEqual(stage_fx.BLOCK_BYTES, 7704)
        self.assertEqual(stage_fx.EXT_MAGIC, b"DLYFX003")
        self.assertEqual(stage_fx.EXT_ABI, 1)
        self.assertEqual(stage_fx.EXT_OFFSET, 2383872)
        self.assertEqual(stage_fx.EXT_PAGE_BYTES, 16384)
        self.assertEqual(stage_fx.EXT_BLOCK_BYTES, 15384)

        fx_hdr = (ROOT / "native" / "include" / "dolly_stage_fx.hpp").read_text(encoding="utf-8")
        for token in (
            "kExtWireMagic[8] = {'D', 'L', 'Y', 'F', 'X', '0', '0', '3'}",
            "kExtWireAbi = 1",
            "kExtMaxCues = 64",
            "kMaxCuesTotal = kMaxCues + kExtMaxCues",
            "kExtOffset = 2383872",
            "kExtPageBytes = 16384",
            "sizeof(ExtWireBlock) == 15384",
            "merge_stage_fx_configs",
        ):
            self.assertIn(token, fx_hdr)

    def test_pack_and_pack_ext_split_96_cues_cleanly(self) -> None:
        cues = []
        for idx in range(96):
            cues, _ = stage_fx.add_cue(
                cues,
                f"particles/abilities/test/fx_{idx:02d}.vpcf",
                start_s=float(idx) * 0.25,
                duration_s=1.0,
                position=(float(idx * 10), 0.0, 64.0),
            )
        self.assertEqual(len(cues), 96)
        with self.assertRaises(ValueError):
            stage_fx.add_cue(cues, "particles/abilities/test/fx_96.vpcf")

        base_raw = stage_fx.pack(4, cues)
        self.assertEqual(len(base_raw), 7704)
        base_dec = stage_fx.unpack(base_raw)
        self.assertEqual(base_dec["sequence"], 4)
        self.assertEqual(len(base_dec["cues"]), 32)
        self.assertEqual([c["id"] for c in base_dec["cues"]], list(range(1, 33)))

        # Both pack_ext(cues, sequence=...) and pack_ext(sequence, cues) work.
        ext_raw = stage_fx.pack_ext(cues, sequence=6)
        ext_raw_alt = stage_fx.pack_ext(6, cues)
        self.assertEqual(ext_raw, ext_raw_alt)
        self.assertEqual(len(ext_raw), 15384)
        self.assertEqual(ext_raw[:8], b"DLYFX003")

        ext_dec = stage_fx.unpack_ext(ext_raw)
        self.assertEqual(ext_dec["sequence"], 6)
        self.assertEqual(len(ext_dec["cues"]), 64)
        self.assertEqual([c["id"] for c in ext_dec["cues"]], list(range(33, 97)))
        self.assertEqual(ext_dec["cues"][0]["path"], "particles/abilities/test/fx_32.vpcf")
        self.assertEqual(ext_dec["cues"][-1]["path"], "particles/abilities/test/fx_95.vpcf")

        # Zeroed ext block returns None; odd sequence or bad magic rejected.
        self.assertIsNone(stage_fx.unpack_ext(bytes(stage_fx.EXT_BLOCK_BYTES)))
        bad_seq = bytearray(ext_raw)
        struct.pack_into("<I", bad_seq, 8, 7)
        with self.assertRaises(ValueError):
            stage_fx.unpack_ext(bytes(bad_seq))
        bad_magic = bytearray(ext_raw)
        bad_magic[:8] = b"DLYFX001"
        with self.assertRaises(ValueError):
            stage_fx.unpack_ext(bytes(bad_magic))

        # Base-only list (<=32 cues) yields empty DLYFX003 count=0.
        ext_empty = stage_fx.unpack_ext(stage_fx.pack_ext(cues[:10], sequence=2))
        self.assertEqual(ext_empty["cues"], [])


class ReplayLiftV2RagdollAndFxTests(unittest.TestCase):
    def _v2_payload_with_ragdoll(self) -> dict:
        bkey_arm = rig_pose.key_text(rig_pose.bone_key("arm_lower_L"))
        bkey_spine = rig_pose.key_text(rig_pose.bone_key("spine_01"))
        return {
            "version": 2,
            "request_id": 9001,
            "demo_name": "replays/drop5_fight.dem",
            "start_tick": 2000,
            "end_tick": 2192,
            "sample_hz": 15,
            "tick_rate": 64.0,
            "filter_mode": 2,
            "camera": {
                "valid": True,
                "position": [0.0, -300.0, 200.0],
                "angles": [8.0, 90.0, 0.0],
                "fov": 90.0,
            },
            "heroes": [
                {
                    "handle": 1001,
                    "entity_index": 41,
                    "model_path": "models/heroes_wip/haze/haze.vmdl",
                    "bone_count": 64,
                    "sample_count": 4,
                    "samples": [
                        {
                            "tick": 2000,
                            "time_s": 31.25,
                            "origin": [100.0, 0.0, 64.0],
                            "angles": [12.0, 90.0, -8.0],
                            "pose_bones": {bkey_arm: [10.0, 0.0, 0.0]},
                        },
                        {
                            "tick": 2064,
                            "time_s": 32.25,
                            "origin": [140.0, 10.0, 64.0],
                            "angles": [15.0, 95.0, -5.0],
                            "pose_bones": {bkey_arm: [25.0, 0.0, 0.0]},
                        },
                        {
                            "tick": 2128,
                            "time_s": 33.25,
                            "origin": [165.0, 25.0, 32.0],
                            "angles": [72.5, 110.0, -38.0],
                            "is_ragdoll": True,
                            "pose_bones": {bkey_arm: [85.0, 12.0, -10.0]},
                        },
                        {
                            "tick": 2192,
                            "time_s": 34.25,
                            "origin": [180.0, 30.0, 10.0],
                            "angles": [88.0, 115.0, -64.0],
                            "is_ragdoll": True,
                            "pose_bones": {bkey_arm: [95.0, 20.0, -15.0]},
                        },
                    ],
                },
                {
                    "handle": 1002,
                    "entity_index": 42,
                    "model_path": "models/heroes_wip/abrams/abrams.vmdl",
                    "bone_count": 64,
                    "sample_count": 2,
                    "samples": [
                        {
                            "tick": 2000,
                            "time_s": 31.25,
                            "origin": [-120.0, 50.0, 64.0],
                            "angles": [0.0, 10.0, 0.0],
                            "pose_bones": {bkey_spine: [5.0, 0.0, 0.0]},
                        },
                        {
                            "tick": 2192,
                            "time_s": 34.25,
                            "origin": [-60.0, 60.0, 64.0],
                            "angles": [0.0, 25.0, 0.0],
                            "pose_bones": {bkey_spine: [18.0, 0.0, 0.0]},
                        },
                    ],
                },
            ],
            "scene_entities": [
                {
                    "handle": 5001,
                    "entity_index": 5001,
                    "kind": "ragdoll",
                    "designer_name": "C_ClientRagdoll",
                    "model_path": "models/heroes_wip/dynamo/dynamo.vmdl",
                    "priority": 1,
                    "has_skeleton": True,
                    "spawn_time_s": 32.0,
                    "despawn_time_s": 34.25,
                    "samples": [
                        {
                            "tick": 2048,
                            "time_s": 32.0,
                            "origin": [220.0, -40.0, 40.0],
                            "angles": [42.0, 130.0, 27.5],
                            "pose_bones": {bkey_spine: [30.0, 5.0, -12.0]},
                        },
                        {
                            "tick": 2192,
                            "time_s": 34.25,
                            "origin": [245.0, -50.0, 8.0],
                            "angles": [84.0, 145.0, 61.0],
                            "pose_bones": {bkey_spine: [65.0, 10.0, -25.0]},
                        },
                    ],
                }
            ],
        }

    def test_v1_and_v2_lift_files_load_and_request_writes_include_ragdolls(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p1 = Path(td) / "v1.dlylift"
            p2 = Path(td) / "v2.dlylift"
            p3 = Path(td) / "v3.dlylift"
            p1.write_text(json.dumps({"version": 1, "heroes": []}), encoding="utf-8")
            p2.write_text(json.dumps({"version": 2, "heroes": []}), encoding="utf-8")
            p3.write_text(json.dumps({"version": 3, "heroes": []}), encoding="utf-8")
            self.assertEqual(replay_lift.load_lift_file(p1)["version"], 1)
            self.assertEqual(replay_lift.load_lift_file(p2)["version"], 2)
            with self.assertRaises(ValueError):
                replay_lift.load_lift_file(p3)

            _, req_path, _ = replay_lift.write_lift_request(
                request_id=44, start_tick=100, end_tick=300,
                include_ragdolls=True, cache_dir=td,
            )
            self.assertIn("include_ragdolls=1", req_path.read_text(encoding="utf-8"))
            _, req_path2, _ = replay_lift.write_lift_request(
                request_id=45, start_tick=100, end_tick=300,
                include_ragdolls=False, cache_dir=td,
            )
            self.assertIn("include_ragdolls=0", req_path2.read_text(encoding="utf-8"))

    def test_ragdoll_handoff_and_scene_ragdoll_preserve_full_3axis_angles(self) -> None:
        payload = self._v2_payload_with_ragdoll()
        project = replay_lift.build_stage_project_from_lift(payload, include_ragdolls=True)
        project.validate()

        by_name = {obj.name: obj for obj in project.objects}
        self.assertIn("Haze", by_name)
        self.assertIn("Abrams", by_name)
        self.assertIn("Dynamo (Ragdoll)", by_name)

        haze = by_name["Haze"]
        # Alive first frame stays yaw-only.
        self.assertEqual(haze.angles[0], 0.0)
        self.assertAlmostEqual(haze.angles[1], 90.0, places=2)
        self.assertEqual(haze.angles[2], 0.0)

        moves = [m for m in project.anim_timeline.get("moves", []) if m.get("uid") == haze.uid]
        self.assertGreaterEqual(len(moves), 3)
        # Ragdoll frames preserve full 3-axis (pitch, yaw, roll)!
        rag_moves = [m for m in moves if abs(m["angles"][0]) > 10.0 and abs(m["angles"][2]) > 10.0]
        self.assertGreaterEqual(len(rag_moves), 2)
        self.assertAlmostEqual(rag_moves[-1]["angles"][0], 88.0, places=2)
        self.assertAlmostEqual(rag_moves[-1]["angles"][2], -64.0, places=2)

        # Standalone ragdoll scene entity preserves full 3-axis angles + pose strip.
        dyn_rag = by_name["Dynamo (Ragdoll)"]
        self.assertAlmostEqual(dyn_rag.angles[0], 42.0, places=2)
        self.assertAlmostEqual(dyn_rag.angles[1], 130.0, places=2)
        self.assertAlmostEqual(dyn_rag.angles[2], 27.5, places=2)
        rag_poses = [p for p in project.anim_timeline.get("poses", []) if p.get("uid") == dyn_rag.uid]
        self.assertGreaterEqual(len(rag_poses), 2)

        # lift_summary tracks heroes + ragdolls (Haze death handoff + Dynamo ragdoll = 2).
        summary = project.replay_moment["lift_summary"]
        self.assertEqual(summary["heroes"], 2)
        self.assertEqual(summary["ragdolls"], 2)
        self.assertEqual(summary["scene_entities"], 1)

        # include_ragdolls=False excludes standalone ragdoll scene entities.
        no_rag = replay_lift.build_stage_project_from_lift(payload, include_ragdolls=False)
        self.assertNotIn("Dynamo (Ragdoll)", [o.name for o in no_rag.objects])

    def test_fx_span_particles_145_and_tracers_450_pinning_cp_tracks_and_budget(self) -> None:
        payload = self._v2_payload_with_ragdoll()
        fx_span = {
            "start_tick": 2000,
            "end_tick": 2192,
            "tick_rate": 64.0,
            "particles": [
                # Attached hero beam on Haze (handle 1001) with moving CP1.
                {
                    "index": 1,
                    "name_hash": 111,
                    "path": "particles/abilities/haze/haze_sleep_dagger.vpcf",
                    "start_tick": 2016,
                    "end_tick": 2144,
                    "entity_handle": 1001,
                    "attach_type": 4,
                    "attachment_name": "attach_hand_R",
                    "offset": [4.0, -2.0, 1.5],
                    "cp_samples": [
                        {"tick": 2016, "cp": 1, "pos": [100.0, 0.0, 80.0]},
                        {"tick": 2048, "cp": 1, "pos": [250.0, 50.0, 80.0]},
                        {"tick": 2080, "cp": 1, "pos": [400.0, 100.0, 80.0]},
                        {"tick": 2112, "cp": 1, "pos": [550.0, 20.0, 95.0]},
                    ],
                },
                # Hidden particle (should be dropped by fx_hidden_paths).
                {
                    "index": 2,
                    "name_hash": 222,
                    "path": "particles/abilities/dynamo/dynamo_singularity.vpcf",
                    "start_tick": 2000,
                    "end_tick": 2100,
                    "entity_handle": 1002,
                    "attach_type": 0,
                    "cp_samples": [{"tick": 2000, "cp": 0, "pos": [0.0, 0.0, 64.0]}],
                },
                # Moving world projectile (unattached) -> CP0 track + world origin.
                {
                    "index": 3,
                    "name_hash": 333,
                    "path": "particles/abilities/bebop/bebop_hook.vpcf",
                    "start_tick": 2032,
                    "end_tick": 2160,
                    "entity_handle": 0xFFFFFF,
                    "attach_type": 0,
                    "cp_samples": [
                        {"tick": 2032, "cp": 0, "pos": [0.0, 0.0, 70.0]},
                        {"tick": 2064, "cp": 0, "pos": [150.0, 40.0, 72.0]},
                        {"tick": 2128, "cp": 0, "pos": [300.0, 10.0, 70.0]},
                    ],
                },
            ],
            "tracers": [
                # Explicit tracer_path from Haze (handle 1001, muzzle 2 -> muzzle_r).
                {
                    "tick": 2032,
                    "origin": [100.0, 0.0, 110.0],
                    "angles": [0.0, 90.0, 0.0],
                    "shooter_entity": 1001,
                    "tracer_hash": 444,
                    "tracer_path": "particles/weapon_fx/haze/haze_tracer.vpcf",
                    "max_range": 1000.0,
                    "muzzle_number": 2,
                },
                # Hero fallback tracer from Abrams (handle 1002, no explicit tracer_path).
                {
                    "tick": 2064,
                    "origin": [-120.0, 50.0, 110.0],
                    "angles": [0.0, 0.0, 0.0],
                    "shooter_entity": 1002,
                    "max_range": 9999.0,  # clamped to 3500
                    "muzzle_number": 0,
                },
                # Unmatched world shooter -> world origin + default tracer.
                {
                    "tick": 2096,
                    "origin": [500.0, 500.0, 120.0],
                    "angles": [0.0, 180.0, 0.0],
                    "shooter_entity": 0,
                    "max_range": 100.0,  # clamped to 600
                    "muzzle_number": 0,
                },
            ],
        }

        project = replay_lift.build_stage_project_from_lift(
            payload,
            fx_span=fx_span,
            include_fx=True,
            fx_hidden_paths={"particles/abilities/dynamo/dynamo_singularity.vpcf"},
        )
        project.validate()

        by_name = {obj.name: obj for obj in project.objects}
        haze_uid = by_name["Haze"].uid
        abrams_uid = by_name["Abrams"].uid

        cues = project.anim_timeline.get("fx", [])
        # 2 non-hidden particles + 3 tracers = 5 cues.
        self.assertEqual(len(cues), 5)
        self.assertEqual(project.replay_moment["lift_summary"]["fx_cues"], 2)
        self.assertEqual(project.replay_moment["lift_summary"]["tracer_cues"], 3)

        # Verify Haze ability cue is pinned to Haze's Stage uid + hand_r + exact offset + CP1 track.
        haze_fx = next(c for c in cues if c["path"] == "particles/abilities/haze/haze_sleep_dagger.vpcf")
        self.assertEqual(haze_fx["uid"], haze_uid)
        self.assertEqual(haze_fx["anchor"], "hand_r")
        self.assertEqual(haze_fx["position"], [4.0, -2.0, 1.5])
        self.assertIn("1", haze_fx["cp_tracks"])
        self.assertGreaterEqual(len(haze_fx["cp_tracks"]["1"]["keys"]), 2)

        # Verify hidden Dynamo cue was filtered out.
        self.assertFalse(any("dynamo_singularity" in c["path"] for c in cues))

        # Verify world moving projectile has CP0 track.
        hook_fx = next(c for c in cues if c["path"] == "particles/abilities/bebop/bebop_hook.vpcf")
        self.assertEqual(hook_fx["uid"], 0)
        self.assertIn("0", hook_fx["cp_tracks"])

        # Verify Haze tracer: pinned to muzzle_r, duration 0.15s, ballistic CP1 along +Y (yaw=90) * 1000.
        haze_tr = next(c for c in cues if c["path"] == "particles/weapon_fx/haze/haze_tracer.vpcf")
        self.assertEqual(haze_tr["uid"], haze_uid)
        self.assertEqual(haze_tr["anchor"], "muzzle_r")
        self.assertAlmostEqual(haze_tr["duration_s"], 0.15, places=3)
        cp1_haze = haze_tr["cp_tracks"]["1"]["keys"][0]["value"]
        self.assertAlmostEqual(cp1_haze[0], 100.0, places=1)
        self.assertAlmostEqual(cp1_haze[1], 1000.0, places=1)
        self.assertAlmostEqual(cp1_haze[2], 110.0, places=1)

        # Verify Abrams fallback tracer: atlas_tracer, clamped range 3500 along +X (yaw=0).
        abrams_tr = next(c for c in cues if c["uid"] == abrams_uid and "tracer" in c["path"])
        self.assertEqual(abrams_tr["path"], "particles/weapon_fx/atlas/atlas_tracer.vpcf")
        self.assertEqual(abrams_tr["anchor"], "muzzle")
        cp1_abrams = abrams_tr["cp_tracks"]["1"]["keys"][0]["value"]
        self.assertAlmostEqual(cp1_abrams[0], -120.0 + 3500.0, places=1)

        # Verify world tracer: default_tracer, clamped range 600 along -X (yaw=180).
        world_tr = next(c for c in cues if c["uid"] == 0 and c["path"] == replay_lift.DEFAULT_TRACER_PATH)
        cp1_world = world_tr["cp_tracks"]["1"]["keys"][0]["value"]
        self.assertAlmostEqual(cp1_world[0], 500.0 - 600.0, places=1)

        # Project roundtrips cleanly through JSON save/load.
        with tempfile.TemporaryDirectory() as td:
            out_path = Path(td) / "drop5_lifted.dolly.json"
            project.save(out_path)
            loaded = Project.load(out_path)
            self.assertEqual(loaded.replay_moment["lift_summary"], project.replay_moment["lift_summary"])
            self.assertEqual(len(loaded.anim_timeline["fx"]), 5)

    def test_heavy_fx_span_respects_96_cues_and_dlyfx002_128_tracks_512_keys_budget(self) -> None:
        # Stress with 145 particles (each with 20 CP0 + 20 CP1 samples) + 450 tracers.
        particles = []
        for i in range(145):
            cp_samples = []
            for k in range(20):
                cp_samples.append({
                    "tick": 2000 + k * 5,
                    "cp": 0,
                    "pos": [float(i * 10 + k * 5), math.sin(k * 0.5) * 40.0, 64.0],
                })
                cp_samples.append({
                    "tick": 2000 + k * 5,
                    "cp": 1,
                    "pos": [float(i * 10 + k * 8), math.cos(k * 0.5) * 40.0, 120.0],
                })
            particles.append({
                "index": i + 1,
                "name_hash": 1000 + i,
                "path": f"particles/abilities/stress/fx_{i:03d}.vpcf",
                "start_tick": 2000,
                "end_tick": 2192,
                "entity_handle": 0xFFFFFF,
                "attach_type": 0,
                "cp_samples": cp_samples,
            })
        tracers = [
            {
                "tick": 2000 + (i % 192),
                "origin": [float(i), 0.0, 100.0],
                "angles": [0.0, float(i % 360), 0.0],
                "shooter_entity": 0,
                "max_range": 1500.0,
            }
            for i in range(450)
        ]

        cues, fx_n, tr_n = replay_lift.build_lifted_fx_cues(
            {"particles": particles, "tracers": tracers, "tick_rate": 64.0},
            start_tick=2000,
            span_s=3.0,
            tick_rate=64.0,
        )
        self.assertEqual(len(cues), stage_fx.MAX_FX_CUES)
        self.assertGreater(fx_n, 0)
        self.assertGreater(tr_n, 0)
        total_tracks = sum(len(c.get("cp_tracks", {})) for c in cues)
        total_keys = sum(
            len(tr["keys"])
            for c in cues
            for tr in c.get("cp_tracks", {}).values()
        )
        self.assertLessEqual(total_tracks, stage_fx.MAX_CP_TRACKS)
        self.assertLessEqual(total_keys, stage_fx.MAX_CP_KEYS)

        # All 96 cues + CP tracks pack into DLYFX001 + DLYFX003 + DLYFX002 without error!
        self.assertEqual(len(stage_fx.pack(2, cues)), stage_fx.BLOCK_BYTES)
        self.assertEqual(len(stage_fx.pack_ext(cues, sequence=2)), stage_fx.EXT_BLOCK_BYTES)
        self.assertEqual(len(stage_fx.pack_cp(2, cues)), stage_fx.CP_BLOCK_BYTES)

    def test_fast_replay_lift_fx_span_calls_ipc_op(self) -> None:
        recorded: list[tuple] = []

        class _FakeClient:
            running = True

            def request(self, op: str, *, ordered: bool = True, **fields) -> dict:
                recorded.append((op, ordered, fields))
                return {
                    "ok": True,
                    "op": op,
                    "lift_fx": {
                        "start_tick": fields["start_tick"],
                        "end_tick": fields["end_tick"],
                        "particles": [{"path": "particles/abilities/haze/haze_smoke.vpcf"}],
                        "tracers": [],
                    },
                }

        fr = fast_replay.FastReplay.__new__(fast_replay.FastReplay)
        fr.client = _FakeClient()
        fr._closed = False
        res = fr.lift_fx_span(1000, 1256, max_particles=145, max_tracers=450)
        self.assertEqual(len(recorded), 1)
        op, ordered, fields = recorded[0]
        self.assertEqual(op, "lift_fx_span")
        self.assertFalse(ordered)
        self.assertEqual(fields, {
            "start_tick": 1000,
            "end_tick": 1256,
            "max_particles": 145,
            "max_tracers": 450,
        })
        self.assertEqual(len(res["particles"]), 1)

    def test_native_cpp_headers_expose_drop5_symbols(self) -> None:
        lift_hdr = (ROOT / "native" / "include" / "dolly_replay_lift.hpp").read_text(encoding="utf-8")
        self.assertIn("kFormatVersion = 2", lift_hdr)
        self.assertIn("include_ragdolls", lift_hdr)
        self.assertIn("is_ragdoll", lift_hdr)
        self.assertIn("spawn_time_s", lift_hdr)
        self.assertIn("despawn_time_s", lift_hdr)

        attach_hdr = (ROOT / "native" / "src" / "dolly_attach_runtime.hpp").read_text(encoding="utf-8")
        self.assertIn("walk_ragdoll_entities", attach_hdr)
        self.assertIn("is_ragdoll_designer_name", attach_hdr)

    def test_odd_serial_14bit_network_handle_pins_to_actor_and_stage_fx_edit_95(self) -> None:
        # P0-1: Networked CEntityHandle uses 14-bit index + serial<<14; odd serial sets bit 14.
        # In-memory CEntityIdentity::m_EHandle uses 15-bit index + serial<<15.
        ent_idx = 85
        in_mem_handle = (3 << 15) | ent_idx  # 15-bit packed handle
        net_odd_handle = (5 << 14) | ent_idx  # 14-bit packed handle with odd serial (bit 14 = 1)
        payload = {
            "version": 2,
            "demo_name": "odd_serial.dem",
            "tick_rate": 64.0,
            "start_tick": 1000,
            "end_tick": 1128,
            "camera": {"origin": [0.0, 0.0, 200.0], "angles": [0.0, 0.0, 0.0], "fov": 75.0},
            "heroes": [
                {
                    "handle": in_mem_handle,
                    "entity_index": ent_idx,
                    "model_path": "models/heroes_staging/haze/haze.vmdl",
                    "samples": [
                        {"tick": 1000, "time_s": 10.0, "origin": [50.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "is_ragdoll": False},
                        {"tick": 1128, "time_s": 12.0, "origin": [90.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "is_ragdoll": False},
                    ],
                },
            ],
            "scene_entities": [],
        }
        fx_span = {
            "particles": [
                {
                    "index": 1,
                    "name_hash": 101,
                    "path": "particles/abilities/haze/haze_sleep_dagger.vpcf",
                    "start_tick": 1010,
                    "end_tick": 1080,
                    "entity_handle": net_odd_handle,
                    "attach_type": 5,
                    "attachment_name": "hand_r",
                    "cp_samples": [{"tick": 1010, "cp": 0, "pos": [0.0, 0.0, 0.0]}],
                },
            ],
            "tracers": [
                {
                    "tick": 1020,
                    "origin": [50.0, 0.0, 100.0],
                    "angles": [0.0, 0.0, 0.0],
                    "shooter_entity": net_odd_handle,
                    "tracer_path": "particles/weapon_fx/haze/haze_tracer.vpcf",
                    "max_range": 900.0,
                    "muzzle_number": 0,
                },
            ],
        }
        proj = replay_lift.build_stage_project_from_lift(payload, fx_span=fx_span, include_fx=True)
        haze_uid = proj.objects[0].uid
        cues = proj.anim_timeline.get("fx", [])
        self.assertEqual(len(cues), 2)
        for c in cues:
            self.assertEqual(c["uid"], haze_uid)

        # P1-2: stage_fx.valid_action allows editing overflow cue indices 32..95.
        self.assertTrue(stage_fx.valid_action(1, 95, [stage_fx.EDIT_DELETE, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(stage_fx.valid_action(1, 96, [stage_fx.EDIT_DELETE, 0, 0, 0, 0, 0, 0]))

    def test_replay_lift_to_stage_dispatch_uses_stage_map_and_adopt_loaded_project(self) -> None:
        from types import SimpleNamespace
        from dolly import editor_dispatch

        class _Var:
            def __init__(self, v=""):
                self._v = v
            def set(self, v):
                self._v = v
            def get(self):
                return self._v

        lifted_calls = []
        transitions = []
        adopted = []
        fake_proj = Project(name="Lifted Test")

        class _Ctrl:
            _stage_map = None
            _replay_lift_state = 0

            def lift_replay_span_to_stage(self, **kwargs):
                lifted_calls.append(kwargs)
                return fake_proj, Path("C:/tmp/lifted.dolly.json")

            def transition_replay_to_stage_in_place(self, *, stage_map="dl_midtown"):
                transitions.append(stage_map)
                return {"stage": True}

        app = SimpleNamespace(
            controller=_Ctrl(),
            project=Project(name="Replay"),
            status_text=_Var(),
            _adopt_loaded_project=lambda proj, fp: adopted.append((proj.name, fp)),
            _submit=lambda _label, fn, complete=None: complete(fn()) if complete else fn(),
        )
        pubs = []
        bridge = SimpleNamespace()

        # Op 0: Lift to Stage in Replay (controller has _stage_map=None, no stage_session attr).
        handled = editor_dispatch.dispatch(
            app,
            {"action": "replay_lift_to_stage", "value": 0.0, "pose": [0, 0, 0, 0, 0, 0, 0]},
            bridge,
            publish=lambda: pubs.append(True),
        )
        self.assertTrue(handled)
        self.assertEqual(len(lifted_calls), 1)
        self.assertEqual(app.controller._replay_lift_state, 2)

        # Op 10: Open in Stage calls _adopt_loaded_project (not nonexistent _load_project).
        handled_open = editor_dispatch.dispatch(
            app,
            {"action": "replay_lift_to_stage", "value": 10.0, "pose": [0, 0, 0, 0, 0, 0, 0]},
            bridge,
            publish=lambda: pubs.append(True),
        )
        self.assertTrue(handled_open)
        self.assertEqual(transitions, ["dl_midtown"])
        self.assertEqual(adopted, [("Lifted Test", Path("C:/tmp/lifted.dolly.json"))])
        self.assertEqual(app.controller._replay_lift_state, 0)

    def test_ragdoll_transition_cap_never_exceeds_max_move_keys(self) -> None:
        # P1-4: Dense noisy samples + mid-span ragdoll transition stay <= 256 move keys.
        samples = []
        for i in range(400):
            samples.append({
                "tick": 2000 + i,
                "time_s": 20.0 + i * 0.05,
                "origin": [float(i * 15), math.sin(i * 1.1) * 40.0, float((i % 3) * 10)],
                "angles": [float(i % 45) if i >= 200 else 0.0, float((i * 19) % 360), 0.0],
                "is_ragdoll": i >= 200,
            })
        payload = {
            "version": 2,
            "demo_name": "rag_cap.dem",
            "tick_rate": 64.0,
            "start_tick": 2000,
            "end_tick": 2400,
            "camera": {"origin": [0.0, 0.0, 200.0], "angles": [0.0, 0.0, 0.0], "fov": 75.0},
            "heroes": [
                {
                    "handle": 1001,
                    "entity_index": 1,
                    "model_path": "models/heroes_staging/haze/haze.vmdl",
                    "samples": samples,
                },
            ],
            "scene_entities": [],
        }
        proj = replay_lift.build_stage_project_from_lift(payload)
        proj.validate()
        moves = proj.anim_timeline.get("moves", [])
        self.assertLessEqual(len(moves), 256)
        # Ragdoll handoff frame at t = 200 * 0.05 = 10.0s must be preserved!
        self.assertTrue(any(abs(m["time_s"] - 10.0) < 1e-4 for m in moves))

    def test_zero_pil_in_track_a_files(self) -> None:
        import ast

        for rel in (
            "dolly/fast_replay.py",
            "dolly/stage_fx.py",
            "dolly/replay_lift.py",
            "dolly/replay_to_stage.py",
            "tests/test_drop5_replay_lift_v2.py",
        ):
            tree = ast.parse((ROOT / rel).read_text(encoding="utf-8"), filename=rel)
            for node in ast.walk(tree):
                if isinstance(node, ast.Import):
                    for alias in node.names:
                        self.assertFalse(alias.name == "PIL" or alias.name.startswith("PIL."), rel)
                elif isinstance(node, ast.ImportFrom):
                    mod = node.module or ""
                    self.assertFalse(mod == "PIL" or mod.startswith("PIL."), rel)


if __name__ == "__main__":
    unittest.main()
