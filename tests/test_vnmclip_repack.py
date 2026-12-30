"""Tests for template-backed .vnmclip_c repacker, VPK v2 builder, and clip event helpers."""
from __future__ import annotations

import math
from pathlib import Path
import tempfile
import unittest

from dolly import kv3_writer, panorama_assets, source2_assets, vnmclip_repack, vpk_clip_events
from dolly.vnmclip_repack import (
    BonePose,
    MAX_ALLOWED_ROTATION_ERROR_DEG,
    build_vpk_v2_bytes,
    decode_donor_clip,
    decode_float16,
    decode_quat48,
    encode_float16,
    encode_quat48,
    export_stage_animation_mod,
    is_forbidden_skeleton_path,
    list_vpk_archive_paths,
    quat_angle_deg,
    quat_mul,
    quat_normalize,
    read_donor_skeleton,
    repack_vnmclip_bytes,
    resample_pose_frames,
    validate_repacked_clip,
)

DEADLOCK_VPK = Path(r"B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk")
DEADLOCK_ROOT = Path(r"B:\SteamLibrary\steamapps\common\Deadlock")

# Five real stock Deadlock clips spanning idle, run, ability, additive, and emote.
REAL_STOCK_CLIPS: tuple[tuple[str, str], ...] = (
    ("idle", "models/heroes_staging/haze/clips/hideout_stand_idle.vnmclip_c"),
    ("run", "models/heroes_staging/haze/clips/hideout_run_n.vnmclip_c"),
    ("ability", "models/heroes_staging/haze/clips/ability_bullet_flurry.vnmclip_c"),
    ("additive", "models/heroes_staging/haze/clips/aim_hideout_idle.vnmclip_c"),
    ("emote", "models/heroes_staging/haze/clips/ui_hero_emote_01.vnmclip_c"),
)


def _axis_angle_quat(ax: float, ay: float, az: float, deg: float) -> tuple[float, float, float, float]:
    rad = math.radians(deg) * 0.5
    n = math.sqrt(ax * ax + ay * ay + az * az) or 1.0
    s = math.sin(rad) / n
    return quat_normalize((ax * s, ay * s, az * s, math.cos(rad)))


class TestVnmClipRepackMathAndEvents(unittest.TestCase):
    def test_quat48_and_float16_accuracy(self) -> None:
        max_err = 0.0
        axes = ((1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 2, -3), (-2, 1, 0.5))
        for ax, ay, az in axes:
            for deg in range(-180, 181, 15):
                q = _axis_angle_quat(ax, ay, az, float(deg))
                w0, w1, w2 = encode_quat48(q)
                q2 = decode_quat48(w0, w1, w2)
                err = quat_angle_deg(q, q2)
                max_err = max(max_err, err)
        self.assertLess(max_err, 0.02, f"Quat48 error too high: {max_err} deg")

        for start, length, val in ((-50.0, 100.0, 12.345), (0.0, 2.5, 2.5), (1.0, 0.5, 1.0)):
            u = encode_float16(val, start, length)
            dec = decode_float16(u, start, length)
            self.assertLess(abs(dec - val), max(1e-3, length / 65535.0))

    def test_vpk_v2_refuses_vnmskel_entries(self) -> None:
        self.assertTrue(is_forbidden_skeleton_path("models/heroes_staging/haze/haze.vnmskel_c"))
        self.assertTrue(is_forbidden_skeleton_path("models/heroes_staging/haze/haze.vnmskel"))
        self.assertFalse(is_forbidden_skeleton_path("models/heroes_staging/haze/clips/idle.vnmclip_c"))
        with self.assertRaises(ValueError):
            build_vpk_v2_bytes(
                {
                    "models/heroes_staging/haze/clips/idle.vnmclip_c": b"clip",
                    "models/heroes_staging/haze/haze.vnmskel_c": b"skel",
                }
            )

    def test_evaluate_clip_events_at_time_bodygroups_and_cloth(self) -> None:
        root = {
            "m_flDuration": 2.0,
            "m_events": [
                {
                    "_class": "CNmBodyGroupEvent",
                    "m_flStartTime": {"m_flValue": 0.25},  # 0.5s
                    "m_flDuration": {"m_flValue": 0.5},    # 1.0s (0.5..1.5s)
                    "m_groupName": "cloak",
                    "m_nGroupValue": 2,
                    "m_choiceName": "tattered",
                },
                {
                    "_class": "CNmClothEvent",
                    "m_flStartTime": {"m_flValue": 0.1},   # 0.2s
                    "m_flDuration": {"m_flValue": 0.4},    # 0.8s (0.2..1.0s)
                    "m_bEnabled": True,
                    "m_flStiffness": 2.0,
                    "m_flDamping": 1.5,
                    "m_flSpeedIn": 10.0,
                    "m_flSpeedOut": 10.0,
                    "m_vertexSetName": "cape_lower",
                    "m_effectName": "dash_stiffen",
                },
                {
                    "_class": "CNmClothEvent",
                    "m_flStartTime": {"m_flValue": 0.75},  # 1.5s
                    "m_flDuration": {"m_flValue": 0.2},    # 0.4s (1.5..1.9s)
                    "m_bEnabled": False,
                },
            ],
        }
        events = vpk_clip_events.parse_clip_events(root)
        self.assertIsNotNone(events)

        s0 = vpk_clip_events.evaluate_clip_events_at_time(events, 0.05)
        self.assertEqual(s0.body_groups, {})
        self.assertIsNone(s0.cloth_enabled)
        self.assertAlmostEqual(s0.cloth_stiffness_scale, 1.0)

        # Mid-span of cloth stiffen + bodygroup active at t=0.6s
        s1 = vpk_clip_events.evaluate_clip_events_at_time(events, 0.6)
        self.assertEqual(s1.body_groups, {"cloak": 2})
        self.assertEqual(s1.body_group_choices, {"cloak": "tattered"})
        self.assertTrue(s1.cloth_enabled)
        self.assertAlmostEqual(s1.cloth_stiffness_scale, 2.0, places=4)
        self.assertAlmostEqual(s1.cloth_damping_scale, 1.5, places=4)
        self.assertEqual(s1.active_cloth_effects, ("dash_stiffen",))
        self.assertEqual(s1.active_cloth_vertex_sets, ("cape_lower",))

        # Halfway through ramp-in at t=0.25s (elapsed 0.05 * speed_in 10.0 = 0.5)
        s_ramp = vpk_clip_events.evaluate_clip_events_at_time(events, 0.25)
        self.assertAlmostEqual(s_ramp.cloth_stiffness_blend, 0.5, places=4)
        self.assertAlmostEqual(s_ramp.cloth_stiffness_scale, 1.5, places=4)

        # Disable cloth span at t=1.6s (bodygroup ended at 1.5s)
        s2 = vpk_clip_events.evaluate_clip_events_at_time(events, 1.6)
        self.assertEqual(s2.body_groups, {})
        self.assertFalse(s2.cloth_enabled)


@unittest.skipUnless(DEADLOCK_VPK.is_file(), "Deadlock pak01_dir.vpk not installed")
class TestVnmClipRepackRealDeadlockVpk(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.archive = source2_assets.StockArchive.open(DEADLOCK_VPK)

    def test_repack_five_real_stock_deadlock_clips_end_to_end(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dolly-c81-vpk-") as tmpdir:
            tmp = Path(tmpdir)
            for category, clip_path in REAL_STOCK_CLIPS:
                with self.subTest(category=category, clip=clip_path):
                    donor_raw = self.archive.read(clip_path)
                    donor = decode_donor_clip(donor_raw)
                    skeleton = read_donor_skeleton(self.archive, donor.skeleton_id)
                    self.assertIsNotNone(skeleton)

                    # Construct a distinct edited animation at a DIFFERENT frame rate/count
                    # (e.g. 60 Hz over donor duration) to prove Hard Rule 1 resampling & donor lock.
                    edited_count = max(12, int(round(donor.duration_s * 60.0)) + 1)
                    if edited_count == donor.frame_count:
                        edited_count += 7
                    edited_times = [
                        i * donor.duration_s / float(edited_count - 1)
                        for i in range(edited_count)
                    ]
                    resampled_base = resample_pose_frames(
                        donor.frames,
                        [
                            i * donor.duration_s / float(max(1, donor.frame_count - 1))
                            for i in range(donor.frame_count)
                        ],
                        edited_count,
                        donor.duration_s,
                    )

                    # Apply a smooth procedural Stage arm/spine pose edit on non-additive clips
                    # (or subtle additive delta on additive clips).
                    edited_frames: list[list[BonePose]] = []
                    spin_idx = min(3, donor.track_count - 1)
                    for f, row in enumerate(resampled_base):
                        phase = 2.0 * math.pi * f / float(max(1, edited_count - 1))
                        delta_q = _axis_angle_quat(0.0, 0.0, 1.0, 12.0 * math.sin(phase))
                        new_row = list(row)
                        orig = new_row[spin_idx]
                        new_row[spin_idx] = BonePose(
                            (orig.position[0] + 0.5 * math.sin(phase), orig.position[1], orig.position[2]),
                            quat_normalize(quat_mul(orig.rotation, delta_q)),
                            orig.scale,
                        )
                        edited_frames.append(new_row)

                    out_vpk = tmp / f"mod_{category}_dir.vpk"
                    report = export_stage_animation_mod(
                        project=None,
                        hero_uid=1,
                        donor_clip_path=clip_path,
                        output_vpk_path=out_vpk,
                        game_root=DEADLOCK_ROOT,
                        pose_frames=edited_frames,
                        pose_times=edited_times,
                    )

                    # Hard Rule 1: Frame count, duration, and effective FPS strictly locked to donor.
                    self.assertTrue(report.passed)
                    self.assertEqual(report.frame_count, donor.frame_count)
                    self.assertAlmostEqual(report.duration_s, donor.duration_s, places=5)
                    self.assertEqual(report.track_count, donor.track_count)
                    self.assertEqual(report.event_count, donor.event_count)

                    # Hard Rule 2: Quantization rotation error strictly < 0.15 deg.
                    self.assertLess(
                        report.max_rotation_error_deg,
                        MAX_ALLOWED_ROTATION_ERROR_DEG,
                        f"{category} rotation error {report.max_rotation_error_deg} deg",
                    )

                    # Hard Rule 3: Byte-valid VPK v2 with exact donor path and zero .vnmskel_c entries.
                    self.assertTrue(out_vpk.is_file())
                    entries = list_vpk_archive_paths(out_vpk)
                    self.assertEqual(entries, [clip_path])
                    self.assertFalse(any(is_forbidden_skeleton_path(p) for p in entries))

                    # Read repacked clip back through panorama_assets (CRC32 checked) and verify KV3.
                    extracted = panorama_assets.read_vpk_entry(out_vpk, clip_path)
                    repacked = decode_donor_clip(extracted)
                    self.assertEqual(repacked.frame_count, donor.frame_count)
                    self.assertAlmostEqual(repacked.duration_s, donor.duration_s, places=5)
                    self.assertEqual(repacked.is_additive, donor.is_additive)
                    self.assertEqual(
                        kv3_writer.unwrap_kv(repacked.doc.root["m_events"]),
                        kv3_writer.unwrap_kv(donor.doc.root["m_events"]),
                    )
                    self.assertEqual(
                        kv3_writer.unwrap_kv(repacked.doc.root["m_syncTrack"]),
                        kv3_writer.unwrap_kv(donor.doc.root["m_syncTrack"]),
                    )

    def test_ik_and_weapon_bones_baked_from_named_stage_pose(self) -> None:
        clip_path = "models/heroes_staging/haze/clips/hideout_stand_idle.vnmclip_c"
        donor = decode_donor_clip(self.archive.read(clip_path))
        skeleton = read_donor_skeleton(self.archive, donor.skeleton_id)
        self.assertIsNotNone(skeleton)

        # Drive only hand_R / arm_upper_R by name; verify IK_* / weapon_* tracks get baked cleanly.
        hand_idx = next(
            (i for i, n in enumerate(skeleton.names) if n.lower() == "hand_r"),
            -1,
        )
        self.assertGreaterEqual(hand_idx, 0)
        named_frames = []
        for f in range(donor.frame_count):
            base = donor.frames[f][hand_idx]
            rot = quat_normalize(quat_mul(base.rotation, _axis_angle_quat(0.0, 1.0, 0.0, 20.0)))
            named_frames.append({skeleton.names[hand_idx]: BonePose(base.position, rot, base.scale)})

        with tempfile.TemporaryDirectory(prefix="dolly-c81-ik-") as tmpdir:
            out_vpk = Path(tmpdir) / "haze_ik_dir.vpk"
            report = export_stage_animation_mod(
                project=None,
                hero_uid=1,
                donor_clip_path=clip_path,
                output_vpk_path=out_vpk,
                game_root=DEADLOCK_ROOT,
                pose_frames=named_frames,
            )
            self.assertTrue(report.passed)
            self.assertLess(report.max_rotation_error_deg, MAX_ALLOWED_ROTATION_ERROR_DEG)
            # Haze's skeleton contains IK / weapon bones that should be baked when not explicitly driven.
            self.assertTrue(
                len(report.baked_ik_bones) > 0 or len(report.baked_weapon_bones) > 0,
                f"Expected IK or weapon bones to bake on Haze skeleton: {skeleton.names}",
            )

    def test_validate_repacked_clip_detects_donor_tampering(self) -> None:
        clip_path = "models/heroes_staging/haze/clips/ability_bullet_flurry.vnmclip_c"
        donor = decode_donor_clip(self.archive.read(clip_path))
        good_bytes = repack_vnmclip_bytes(donor, donor.frames)
        ok = validate_repacked_clip(good_bytes, donor, donor.frames)
        self.assertTrue(ok.passed)
        self.assertLess(ok.max_rotation_error_deg, MAX_ALLOWED_ROTATION_ERROR_DEG)

        # Corrupt duration in DATA block and verify validator catches it.
        tampered_doc = donor.doc.copy()
        tampered_doc.root["m_flDuration"] = kv3_writer.kv_double(donor.duration_s * 5.0)
        tampered_bytes = kv3_writer.write_resource_kv3(donor.raw_bytes, tampered_doc)
        bad = validate_repacked_clip(tampered_bytes, donor, donor.frames)
        self.assertFalse(bad.passed)
        self.assertTrue(any("Duration drift" in e for e in bad.errors))


class VpkPathHardeningTests(unittest.TestCase):
    def test_vpk_rejects_traversal_nul_duplicates_and_sneaky_vnmskel(self) -> None:
        from dolly.vnmclip_repack import build_vpk_v2_bytes, is_forbidden_skeleton_path
        for bad_path in (
            "models/heroes_staging/haze/haze.vnmskel_c.",
            "models/heroes_staging/haze/./haze.vnmskel_c",
            "models/heroes_staging/haze/../haze.vnmskel_c",
            "models/heroes_staging/haze/haze.vnmskel_c\x00.vnmclip_c",
            "models//heroes_staging/haze/clip.vnmclip_c",
            "C:/models/clip.vnmclip_c",
        ):
            with self.subTest(bad_path=bad_path):
                with self.assertRaises(ValueError):
                    build_vpk_v2_bytes({bad_path: b"data"})
        self.assertTrue(is_forbidden_skeleton_path("models/heroes/haze/haze.vnmskel_c."))
        with self.assertRaises(ValueError):
            build_vpk_v2_bytes({
                "models/heroes/haze/run.vnmclip_c": b"a",
                "MODELS/Heroes/Haze/run.vnmclip_c": b"b",
            })


if __name__ == "__main__":
    unittest.main()
