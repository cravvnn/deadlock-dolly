"""Tests for D1-2 Unified Physical Camera Shake & Timeline Knocks (wire, math parity, export)."""
from __future__ import annotations

from dataclasses import replace
import math
from pathlib import Path
import struct
import unittest

from dolly import camera_export, cinema, phys_shake_wire as pw
from dolly.path import CameraCut, Keyframe, Project, ShotCamera

ROOT = Path(__file__).resolve().parents[1]

# Exact golden reference table mirrored in native/tests/cinema_tests.cpp.
PHYSICAL_SHAKE_REFERENCE = (
    ("handheld", None, 1.25, 90.0, 0.0, None,
     (0.21149081756165186, 0.1309874487068954, -0.07905139713339696,
      0.11204023128129066, 0.10061020403009419, 0.030310677158188314)),
    ("handheld", None, 1.25, 45.0, 0.0, None,
     (0.21149081756165186, 0.1309874487068954, -0.07905139713339696,
      0.04640858332812889, 0.04167411102238924, 0.012555093563633983)),
    ("handheld", {"match_fov": False}, 1.25, 45.0, 0.0, None,
     (0.21149081756165186, 0.1309874487068954, -0.07905139713339696,
      0.11204023128129068, 0.1006102040300942, 0.030310677158188318)),
    ("breath", {"seed": 42}, 3.75, 75.0, 0.0, None,
     (-0.03442643501509654, -0.07705011313065838, -0.4825125650671528,
      0.15006322405688377, 0.048667626420509855, 0.0013695223175109864)),
    ("walk", {"seed": 7}, 2.125, 90.0, 310.0, (120.0, -85.0, 40.0),
     (0.9604657081507725, 0.9077713465991767, -2.033515922882205,
      0.5909576213273803, 0.03510052757407855, 0.6929484671606826)),
    ("impact", {"seed": 99}, 4.5, 110.0, 420.0, (-300.0, 260.0, -180.0),
     (1.3166223760932905, -0.3559487527463495, 0.7452563841942642,
      -0.5387298169802412, 0.18273662107681443, -1.9664175560911688)),
)

KNOCKS_ALL_REFERENCE = (
    0.3487459058924056, -2.5407125860042115, 2.9303447352485277,
    1.7798632677611166, -0.3835988611978029, -1.943717469181854,
)

SPRING_REFERENCE = (
    (100.0, -50.0, 25.0),
    (110.93671632761864, -39.06328367238136, 18.16455229523835),
    (133.35419462757753, -16.64580537242247, 4.153628357764047),
    (125.04215287534993, 20.821410405294806, -17.35591243956155),
)


def _key(t: float, x: float = 0.0, y: float = 0.0, z: float = 64.0,
         pitch: float = 0.0, yaw: float = 0.0, roll: float = 0.0, fov: float = 90.0):
    lens_scale = math.tan(math.radians(fov) / 2.0) / (16.0 / 9.0)
    return Keyframe(time=t, x=x, y=y, z=z, pitch=pitch, yaw=yaw, roll=roll,
                    fov=fov, aspect_ratio=16.0 / 9.0, lens_scale=lens_scale)


class WireAndJsonTests(unittest.TestCase):
    def test_wire_constants_match_native_header(self):
        from dolly import pov_smooth_wire, shot_timing
        header = (ROOT / "native" / "include" / "dolly_phys_shake_wire.hpp").read_text(encoding="utf-8")
        self.assertIn("kOffset == 2327808", header)
        self.assertIn("sizeof(Wire) == 512", header)
        self.assertIn("sizeof(KnockWire) == 20", header)
        self.assertEqual(pw.OFFSET, 2327808)
        self.assertEqual(pw.WIRE_BYTES, 512)
        self.assertEqual(pw.KNOCK_STRUCT.size, 20)
        # Verify zero SHM overlap with DLYTME01 and DLYPOVS1.
        self.assertGreaterEqual(pw.OFFSET, shot_timing.WIRE_OFFSET + shot_timing.BLOCK_BYTES)
        self.assertLessEqual(pw.OFFSET + pw.WIRE_BYTES, pov_smooth_wire.OFFSET)

    def test_wire_round_trip_and_rejection(self):
        knocks = (
            pw.Knock(time=1.0, strength=1.5, duration=0.5, kind="rattle", seed=11),
            pw.Knock(time=2.5, strength=2.0, duration=0.8, kind="push", seed=22),
            pw.Knock(time=4.0, strength=1.25, duration=0.35, kind="jolt", seed=33),
        )
        cfg = replace(
            cinema.physical_recipe("walk"),
            seed=77,
            apply_mask=pw.APPLY_PATHS | pw.APPLY_PREVIEW,
            knocks=knocks,
        )
        blob = pw.pack(cfg, sequence=24)
        self.assertEqual(len(blob), 512)
        self.assertEqual(blob[:8], b"DLYPSHK1")
        self.assertEqual(struct.unpack_from("<I", blob, 8)[0], 24)

        back = pw.unpack(blob)
        self.assertEqual(back.sequence, 24)
        self.assertTrue(back.enabled and back.match_fov and back.physical_mode)
        self.assertEqual(back.apply_mask, pw.APPLY_PATHS | pw.APPLY_PREVIEW)
        self.assertAlmostEqual(back.amount, 0.9, places=5)
        self.assertAlmostEqual(back.weight_kg, 2.2, places=5)
        self.assertAlmostEqual(back.steps, 1.15, places=5)
        self.assertEqual(back.seed, 77)
        self.assertEqual(len(back.knocks), 3)
        self.assertEqual(back.knocks[1].kind, "push")
        self.assertAlmostEqual(back.knocks[2].duration, 0.35, places=5)

        for off, raw_bytes in (
            (0, b"NOTPSHK1"),
            (8, struct.pack("<I", 25)),
            (12, struct.pack("<I", 2)),
            (60, struct.pack("<I", 17)),
            (24, struct.pack("<f", 5.0)),
            (48, struct.pack("<f", 0.05)),
        ):
            bad = bytearray(blob)
            bad[off:off + len(raw_bytes)] = raw_bytes
            with self.subTest(offset=off), self.assertRaises(ValueError):
                pw.unpack(bytes(bad))

    def test_v34_json_omits_defaults(self):
        self.assertEqual(pw.PHYSICAL_SHAKE_DEFAULT.to_dict(), {})
        self.assertTrue(pw.PHYSICAL_SHAKE_DEFAULT.is_default)
        self.assertEqual(pw.PhysicalShakeConfig.from_dict({}), pw.PHYSICAL_SHAKE_DEFAULT)
        self.assertEqual(pw.PhysicalShakeConfig.from_dict(None), pw.PHYSICAL_SHAKE_DEFAULT)

        cfg = replace(
            cinema.physical_recipe("handheld"),
            knocks=(pw.Knock(time=1.5, strength=1.2, duration=0.4, kind="jolt", seed=9),),
        )
        d = cfg.to_dict()
        self.assertNotIn("match_fov", d)
        self.assertNotIn("apply_mask", d)
        self.assertNotIn("seed", d)
        self.assertEqual(pw.PhysicalShakeConfig.from_dict(d), cfg)

    def test_editor_action_280_ops(self):
        cfg = pw.PHYSICAL_SHAKE_DEFAULT
        cfg = pw.apply_editor_op(cfg, pw.OP_APPLY_RECIPE, [3.0])  # Walk
        self.assertTrue(cfg.enabled and cfg.physical_mode)
        self.assertAlmostEqual(cfg.steps, 1.15)
        cfg = pw.apply_editor_op(cfg, pw.OP_SET_PARAMS, [1.2, 6.0, 0.5, 0.8, 0.7, 0.4, 0.3])
        self.assertAlmostEqual(cfg.weight_kg, 6.0)
        cfg = pw.apply_editor_op(cfg, pw.OP_SET_FLAGS, [1.0, 0.0, 0.25, float(pw.APPLY_PATHS), 55.0])
        self.assertFalse(cfg.match_fov)
        self.assertEqual(cfg.seed, 55)
        cfg = pw.apply_editor_op(cfg, pw.OP_ADD_KNOCK, [2.0, 2.0, 1.8, 0.4, 17.0])
        self.assertEqual(len(cfg.knocks), 1)
        self.assertEqual(cfg.knocks[0].kind, "jolt")
        # Updating within 50 ms replaces in place.
        cfg = pw.apply_editor_op(cfg, pw.OP_ADD_KNOCK, [2.02, 1.0, 1.5, 0.6, 18.0])
        self.assertEqual(len(cfg.knocks), 1)
        self.assertEqual(cfg.knocks[0].kind, "push")
        cfg = pw.apply_editor_op(cfg, pw.OP_DELETE_KNOCK, [0.0])
        self.assertEqual(cfg.knocks, ())
        cfg = pw.apply_editor_op(cfg, pw.OP_ADD_KNOCK, [1.0, 0.0, 1.0, 0.3, 3.0])
        cfg = pw.apply_editor_op(cfg, pw.OP_CLEAR_KNOCKS, [])
        self.assertEqual(cfg.knocks, ())
        # Starting from default/off, OP_ADD_KNOCK and OP_SET_PARAMS engage physical_mode + enabled,
        # and OP_DELETE_KNOCK tolerates non-finite payloads safely.
        fresh = pw.apply_editor_op(pw.PHYSICAL_SHAKE_DEFAULT, pw.OP_ADD_KNOCK, [0.5, 1.0, 1.0, 0.4, 2.0])
        self.assertTrue(fresh.enabled and fresh.physical_mode and len(fresh.knocks) == 1)
        self.assertEqual(pw.apply_editor_op(fresh, pw.OP_DELETE_KNOCK, [float("nan")]), fresh)
        params_only = pw.apply_editor_op(pw.PHYSICAL_SHAKE_DEFAULT, pw.OP_SET_PARAMS, [0.8, 3.0, 0.2, 0.0, 0.6, 0.5, 0.3])
        self.assertTrue(params_only.enabled and params_only.physical_mode)


class PhysicalMathAndParityTests(unittest.TestCase):
    def test_matches_golden_native_reference(self):
        for preset, overrides, t, fov, gs, acc, expected in PHYSICAL_SHAKE_REFERENCE:
            with self.subTest(preset=preset, fov=fov, overrides=overrides):
                cfg = cinema.physical_recipe(preset)
                if overrides:
                    cfg = replace(cfg, **overrides)
                got = cinema.evaluate_physical_shake(cfg, t, fov, gs, acc)
                for a, b in zip(got, expected):
                    self.assertAlmostEqual(a, b, delta=1e-12)

        knocks_cfg = pw.PhysicalShakeConfig(
            enabled=True, match_fov=True, physical_mode=True, amount=0.0, momentum=0.0, steps=0.0,
            weight_kg=2.5, seed=1,
            knocks=(
                pw.Knock(time=1.0, strength=1.5, duration=0.6, kind="rattle", seed=11),
                pw.Knock(time=1.0, strength=1.2, duration=0.8, kind="push", seed=22),
                pw.Knock(time=1.0, strength=2.0, duration=0.4, kind="jolt", seed=33),
            ),
        )
        got_k = cinema.evaluate_physical_shake(knocks_cfg, 1.12, 90.0, 0.0, None)
        for a, b in zip(got_k, KNOCKS_ALL_REFERENCE):
            self.assertAlmostEqual(a, b, delta=1e-12)

        sf = cinema.PhysicalSpringFilter()
        got_s = (
            sf.step((100.0, -50.0, 25.0), 0.0, 3.0),
            sf.step((300.0, 150.0, -100.0), 1.0 / 60.0, 3.0),
            sf.step((300.0, 150.0, -100.0), 1.0 / 60.0, 3.0),
            sf.step((0.0, 0.0, 0.0), 0.05, 3.0),
        )
        for step_got, step_exp in zip(got_s, SPRING_REFERENCE):
            for a, b in zip(step_got, step_exp):
                self.assertAlmostEqual(a, b, delta=1e-12)

    def test_match_fov_scales_rotations_by_tan_half_fov(self):
        cfg = cinema.physical_recipe("handheld")
        v90 = cinema.evaluate_physical_shake(cfg, 2.3, fov_deg=90.0)
        v30 = cinema.evaluate_physical_shake(cfg, 2.3, fov_deg=30.0)
        v120 = cinema.evaluate_physical_shake(cfg, 2.3, fov_deg=120.0)
        # Position channels remain unchanged across FOV.
        for i in range(3):
            self.assertAlmostEqual(v90[i], v30[i], delta=1e-12)
            self.assertAlmostEqual(v90[i], v120[i], delta=1e-12)
        # Rotational channels scale exactly by tan(fov / 2).
        r30 = math.tan(math.radians(30.0) * 0.5)
        r120 = math.tan(math.radians(120.0) * 0.5)
        for i in range(3, 6):
            self.assertAlmostEqual(v30[i], v90[i] * r30, delta=1e-12)
            self.assertAlmostEqual(v120[i], v90[i] * r120, delta=1e-12)
        # With match_fov=False, 30 deg matches 90 deg identically.
        no_fov = cinema.evaluate_physical_shake(replace(cfg, match_fov=False), 2.3, fov_deg=30.0)
        for a, b in zip(no_fov, v90):
            self.assertAlmostEqual(a, b, delta=1e-12)

    def test_knock_impulse_bounds_and_decay(self):
        for kind in pw.KNOCK_KINDS:
            with self.subTest(kind=kind):
                cfg = pw.PhysicalShakeConfig(
                    enabled=True, amount=0.0, momentum=0.0, steps=0.0,
                    knocks=(pw.Knock(time=2.0, strength=1.5, duration=0.5, kind=kind, seed=7),),
                )
                self.assertEqual(cinema.evaluate_physical_shake(cfg, 1.999), (0.0,) * 6)
                self.assertEqual(cinema.evaluate_physical_shake(cfg, 2.501), (0.0,) * 6)
                # Smoothly returns to exact zero at end of duration.
                end_v = cinema.evaluate_physical_shake(cfg, 2.5)
                for c in end_v:
                    self.assertAlmostEqual(c, 0.0, delta=1e-12)
                # Peak energy in early portion exceeds late tail.
                early = max(abs(c) for c in cinema.evaluate_physical_shake(cfg, 2.06))
                late = max(abs(c) for c in cinema.evaluate_physical_shake(cfg, 2.45))
                self.assertGreater(early, 0.5)
                self.assertGreater(early, late * 3.0)

    def test_steps_and_momentum_and_weight_physics(self):
        # Steps stay silent when ground_speed == 0 and activate when moving.
        step_only = pw.PhysicalShakeConfig(enabled=True, amount=0.0, momentum=0.0, steps=1.2)
        self.assertEqual(cinema.evaluate_physical_shake(step_only, 1.3, ground_speed=0.0), (0.0,) * 6)
        moving = cinema.evaluate_physical_shake(step_only, 1.3, ground_speed=300.0)
        self.assertGreater(max(abs(c) for c in moving), 0.5)

        # Momentum responds with opposite position lag and physically signed roll/pitch.
        mom_only = pw.PhysicalShakeConfig(enabled=True, amount=0.0, steps=0.0, momentum=1.0, weight_kg=2.5)
        fwd_acc = cinema.evaluate_physical_shake(mom_only, 1.0, vel_accel=(0.0, 500.0, 0.0))
        self.assertLess(fwd_acc[1], -1.0)  # lags backward (-dy)
        self.assertLess(fwd_acc[3], -1.0)  # nose pitches up (-dp)

        # Heavier rig reduces high-frequency hands tremor.
        hands_light = pw.PhysicalShakeConfig(enabled=True, amount=1.0, sway=0.0, breathing=0.0, hands=1.0, weight_kg=0.5)
        hands_heavy = replace(hands_light, weight_kg=15.0)
        rms_light = math.sqrt(sum(
            sum(c * c for c in cinema.evaluate_physical_shake(hands_light, i * 0.03))
            for i in range(100)
        ) / 100.0)
        rms_heavy = math.sqrt(sum(
            sum(c * c for c in cinema.evaluate_physical_shake(hands_heavy, i * 0.03))
            for i in range(100)
        ) / 100.0)
        self.assertLess(rms_heavy, rms_light * 0.5)

    def test_legacy_evaluate_shake_backward_compatible(self):
        # Legacy evaluate_shake values remain bit-for-bit untouched.
        got = cinema.evaluate_shake("handheld", 1.0, 1.0, 1, 0.5)
        expected = (
            0.16890171597811413, 0.038850240582359856, 0.1386996075233186,
            0.057864198131883274, 0.1545165915004283, 0.013730712799572742,
        )
        for a, b in zip(got, expected):
            self.assertAlmostEqual(a, b, delta=1e-12)


class CameraExportPhysicalShakeTests(unittest.TestCase):
    def test_jsx_and_usda_export_apply_physical_shake_and_knocks(self):
        proj_plain = Project(
            name="PhysExport",
            keyframes=[_key(0.0, x=0.0, fov=60.0), _key(2.0, x=400.0, fov=60.0)],
        )
        plain_take = camera_export.sample_camera(proj_plain, 30)
        plain_jsx, _ = camera_export.build_jsx(proj_plain, 30)
        plain_usda, _ = camera_export.build_usda(proj_plain, 30)

        # Attach physical_shake + a timeline knock (simulating Project.physical_shake in v34).
        proj_phys = Project(
            name="PhysExport",
            keyframes=[_key(0.0, x=0.0, fov=60.0), _key(2.0, x=400.0, fov=60.0)],
        )
        proj_phys.physical_shake = replace(
            cinema.physical_recipe("walk"),
            knocks=(pw.Knock(time=1.0, strength=2.0, duration=0.4, kind="jolt", seed=5),),
        )
        phys_take = camera_export.sample_camera(proj_phys, 30)
        phys_jsx, _ = camera_export.build_jsx(proj_phys, 30)
        phys_usda, _ = camera_export.build_usda(proj_phys, 30)

        # Frame at t = 1.033s (during Jolt knock) differs markedly from plain export.
        idx = 31
        diff_pos = max(abs(a - b) for a, b in zip(plain_take.frames[idx].position, phys_take.frames[idx].position))
        diff_ang = max(abs(a - b) for a, b in zip(plain_take.frames[idx].angles, phys_take.frames[idx].angles))
        self.assertGreater(diff_pos, 1.0)
        self.assertGreater(diff_ang, 1.0)
        self.assertNotEqual(plain_jsx, phys_jsx)
        self.assertNotEqual(plain_usda, phys_usda)
        self.assertIn("Dolly camera", phys_jsx)
        self.assertIn("#usda 1.0", phys_usda)

    def test_master_cuts_export_applies_physical_shake(self):
        cam0_keys = [_key(0.0, x=0.0), _key(2.0, x=200.0)]
        cam0 = ShotCamera(id=0, name="Cam A", keyframes=[])
        cam1 = ShotCamera(id=1, name="Cam B", keyframes=[_key(0.0, y=50.0), _key(2.0, y=250.0)])
        proj = Project(
            name="MasterPhys",
            keyframes=cam0_keys,
            cameras=[cam0, cam1],
            camera_cuts=[
                CameraCut(cam_id=0, start_s=0.0, duration_s=1.0),
                CameraCut(cam_id=1, start_s=1.0, duration_s=1.0),
            ],
        )
        base_take = camera_export.sample_camera(proj, 30)
        proj.physical_shake = pw.PhysicalShakeConfig(
            enabled=True, physical_mode=True, amount=0.0, steps=0.0, momentum=0.0,
            knocks=(pw.Knock(time=1.2, strength=2.0, duration=0.4, kind="push", seed=4),),
        )
        knock_take = camera_export.sample_camera(proj, 30)
        # Before knock (t=0.5s, frame 15) identical; during knock (t=1.3s, frame 39) displaced!
        self.assertEqual(base_take.frames[15].position, knock_take.frames[15].position)
        self.assertNotEqual(base_take.frames[39].position, knock_take.frames[39].position)


if __name__ == "__main__":
    unittest.main()
