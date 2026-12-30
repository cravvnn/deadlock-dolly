"""Tests for D1-1 Zero-Phase Lookahead POV Smoothing (wire, filter, sidecar, views)."""
from __future__ import annotations

from dataclasses import replace
import math
import mmap
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest import mock

from dolly import cinema, pov_smooth_wire as wire, pov_smoothing as pov
from dolly.process_job import HELPER_POOL, PARSER_MEMORY_LIMIT_BYTES

ROOT = Path(__file__).resolve().parents[1]


def _make_sample(tick: int, pitch: float, yaw: float, roll: float = 0.0, **extra) -> pov.RawViewSample:
    return pov.RawViewSample(tick=tick, pitch=pitch, yaw=yaw, roll=roll, **extra)


class WireAndSchemaTests(unittest.TestCase):
    def test_wire_constants_match_native_header(self):
        from dolly import phys_shake_wire, shot_timing
        header = (ROOT / "native" / "include" / "dolly_pov_smooth_wire.hpp").read_text(encoding="utf-8")
        self.assertIn("kOffset == 2328320", header)
        self.assertIn("sizeof(Wire) == 128", header)
        self.assertIn("sizeof(SidecarHeader) == 32", header)
        self.assertIn("sizeof(SidecarSample) == 16", header)
        self.assertEqual(wire.OFFSET, 2328320)
        self.assertEqual(wire.WIRE_BYTES, 128)
        self.assertEqual(wire.SIDECAR_HEADER_BYTES, 32)
        self.assertEqual(wire.SIDECAR_SAMPLE_BYTES, 16)
        self.assertGreaterEqual(wire.OFFSET, phys_shake_wire.OFFSET + phys_shake_wire.WIRE_BYTES)
        self.assertGreaterEqual(wire.OFFSET, shot_timing.WIRE_OFFSET + shot_timing.BLOCK_BYTES)

    def test_wire_round_trip_and_rejection(self):
        cfg = wire.PovSmoothConfig(
            enabled=True,
            lookahead_ready=True,
            use_sidecar=True,
            shot_lock=True,
            target_slot=5,
            amount=0.75,
            lookahead_ms=160.0,
            small_jitter=0.6,
            flick_guard=0.7,
            shot_strength=0.9,
            steps=0.3,
            landing=0.4,
            lean=0.25,
            limit_deg=20.0,
            tick_rate=64.0,
            sample_count=1024,
            first_tick=100,
            last_tick=1123,
            curve_generation=7,
            sidecar_token="tok_abc123",
        )
        raw = wire.pack(cfg, sequence=14)
        self.assertEqual(len(raw), 128)
        self.assertEqual(raw[:8], b"DLYPOVS1")
        self.assertEqual(struct.unpack_from("<I", raw, 8)[0], 14)

        back = wire.unpack(raw)
        self.assertTrue(back.enabled and back.lookahead_ready and back.use_sidecar and back.shot_lock)
        self.assertEqual(back.target_slot, 5)
        self.assertAlmostEqual(back.amount, 0.75, places=6)
        self.assertAlmostEqual(back.lookahead_ms, 160.0, places=5)
        self.assertAlmostEqual(back.limit_deg, 20.0, places=5)
        self.assertAlmostEqual(back.tick_rate, 64.0, places=5)
        self.assertEqual((back.sample_count, back.first_tick, back.last_tick, back.curve_generation),
                         (1024, 100, 1123, 7))
        self.assertEqual(back.sidecar_token, "tok_abc123")
        self.assertEqual(back.sequence, 14)

        # Odd sequence or bad magic or out-of-range float is rejected.
        for mutate_off, mutate_bytes in (
            (0, b"BADMAGIC"),
            (8, struct.pack("<I", 15)),
            (12, struct.pack("<I", 99)),
            (24, struct.pack("<f", 1.5)),
            (28, struct.pack("<f", 650.0)),
        ):
            bad = bytearray(raw)
            bad[mutate_off:mutate_off + len(mutate_bytes)] = mutate_bytes
            with self.subTest(offset=mutate_off), self.assertRaises(ValueError):
                wire.unpack(bytes(bad))

    def test_v34_json_omits_defaults(self):
        self.assertEqual(wire.POV_SMOOTH_DEFAULT.to_dict(), {})
        self.assertTrue(wire.POV_SMOOTH_DEFAULT.is_default)
        self.assertEqual(wire.PovSmoothConfig.from_dict({}), wire.POV_SMOOTH_DEFAULT)
        self.assertEqual(wire.PovSmoothConfig.from_dict(None), wire.POV_SMOOTH_DEFAULT)

        custom = wire.PovSmoothConfig(enabled=True, amount=0.65, lookahead_ms=180.0, lean=0.4)
        d = custom.to_dict()
        self.assertEqual(set(d), {"enabled", "amount", "lookahead_ms", "lean"})
        self.assertEqual(wire.PovSmoothConfig.from_dict(d), custom)

        with self.assertRaises(ValueError):
            wire.PovSmoothConfig.from_dict({"unknown_key": 1})

    def test_editor_action_279_ops(self):
        cfg = wire.POV_SMOOTH_DEFAULT
        cfg = wire.apply_editor_op(cfg, wire.OP_SET_CORE, [1.0, 0.8, 150.0, 1.0, 0.85, 18.0, 0.0])
        self.assertTrue(cfg.enabled and cfg.shot_lock)
        self.assertAlmostEqual(cfg.amount, 0.8)
        self.assertAlmostEqual(cfg.lookahead_ms, 150.0)
        self.assertAlmostEqual(cfg.shot_strength, 0.85)
        self.assertAlmostEqual(cfg.limit_deg, 18.0)

        cfg = wire.apply_editor_op(cfg, wire.OP_SET_FINE, [0.7, 0.6, 0.2, 0.3, 0.5, 0.0, 0.0])
        self.assertAlmostEqual(cfg.small_jitter, 0.7)
        self.assertAlmostEqual(cfg.flick_guard, 0.6)
        self.assertAlmostEqual(cfg.steps, 0.2)
        self.assertAlmostEqual(cfg.landing, 0.3)
        self.assertAlmostEqual(cfg.lean, 0.5)

        reset = wire.apply_editor_op(cfg, wire.OP_RESET, [])
        self.assertEqual(reset, wire.POV_SMOOTH_DEFAULT)

    def test_sidecar_pack_unpack_and_mmap_publish(self):
        samples = [(100, -5.0, 120.0, 0.5), (101, -4.5, 121.5, 0.25), (102, -4.0, 123.0, 0.0)]
        blob = wire.pack_sidecar(samples, sequence=4, target_slot=3, tick_rate=64.0)
        self.assertEqual(len(blob), 32 + 3 * 16)
        decoded = wire.unpack_sidecar(blob)
        self.assertEqual(decoded["sequence"], 4)
        self.assertEqual(decoded["target_slot"], 3)
        self.assertEqual(decoded["sample_count"], 3)
        self.assertEqual(decoded["first_tick"], 100)
        self.assertAlmostEqual(decoded["tick_rate"], 64.0)
        self.assertEqual(len(decoded["samples"]), 3)
        self.assertAlmostEqual(decoded["samples"][1][2], 121.5, places=5)

        token = f"ut_pov_{os.getpid()}"
        with pov.PovSmoothSidecar(token) as sc:
            meta = sc.publish(samples, target_slot=3, tick_rate=64.0)
            self.assertEqual(meta["sample_count"], 3)
            self.assertEqual(meta["first_tick"], 100)
            self.assertEqual(meta["last_tick"], 102)
            self.assertEqual(meta["sequence"], 2)
            updated = sc.config_with_sidecar(wire.PovSmoothConfig(enabled=True, amount=0.8), meta)
            self.assertTrue(updated.lookahead_ready and updated.use_sidecar)
            self.assertEqual(updated.sidecar_token, token)
            if os.name == "nt":
                # Open the named Windows sidecar mapping and verify its seqlocked payload.
                reader = mmap.mmap(-1, 65536, tagname=sc.mapping_name, access=mmap.ACCESS_READ)
                try:
                    read_back = wire.unpack_sidecar(reader[:len(sc.last_payload)])
                    self.assertEqual(read_back["sequence"], 2)
                    self.assertEqual(read_back["sample_count"], 3)
                finally:
                    reader.close()


class ZeroPhaseSmoothingTests(unittest.TestCase):
    def test_quaternion_matches_source2_angle_vectors(self):
        for pitch, yaw, roll in (
            (0.0, 0.0, 0.0),
            (25.0, -135.0, 12.0),
            (-42.5, 179.0, -8.5),
            (15.0, -179.5, 4.0),
        ):
            q = pov.euler_to_quat(pitch, yaw, roll)
            bp, by, br = pov.quat_to_euler(q)
            self.assertAlmostEqual(bp, pitch, delta=1e-6)
            self.assertAlmostEqual(pov.wrap180(by - yaw), 0.0, delta=1e-6)
            self.assertAlmostEqual(pov.wrap180(br - roll), 0.0, delta=1e-6)
            # Forward vector from quaternion must match cinema.angle_vectors.
            f_ref, _, _ = cinema.angle_vectors(pitch, yaw, roll)
            x, y, z, w = q
            f_q = (1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y + w * z), 2.0 * (x * z - w * y))
            for a, b in zip(f_ref, f_q):
                self.assertAlmostEqual(a, b, delta=1e-6)

    def test_zero_phase_symmetry_on_sine_and_step(self):
        cfg = wire.PovSmoothConfig(
            enabled=True,
            amount=0.85,
            lookahead_ms=160.0,
            small_jitter=0.4,
            flick_guard=0.3,
            shot_lock=False,
            steps=0.0,
            landing=0.0,
            lean=0.0,
            limit_deg=90.0,
            tick_rate=64.0,
        )

        # 1. Pure sine wave: peak stays at exact same index (zero phase lag) and amplitude attenuates.
        n = 257
        mid = n // 2
        sine_samples = [
            _make_sample(i, 0.0, 20.0 * math.sin(2.0 * math.pi * (i - mid) / 64.0))
            for i in range(n)
        ]
        out = pov.smooth_angles(sine_samples, cfg, tick_rate=64.0)
        yaws = [row[2] for row in out]
        # Zero crossing at mid remains exact 0.0 (zero phase lag!).
        self.assertAlmostEqual(yaws[mid], 0.0, delta=1e-6)
        # Anti-symmetry around mid: yaws[mid + k] == -yaws[mid - k].
        for k in range(1, 60):
            self.assertAlmostEqual(yaws[mid + k], -yaws[mid - k], delta=1e-6)
        # Peak amplitude is smoothed below raw 20 deg.
        self.assertLess(max(abs(y) for y in yaws[32:-32]), 18.0)

        # 2. Step input at center: exact symmetry, midpoint sits at half-step, zero overshoot.
        step_samples = [_make_sample(i, 0.0, 0.0 if i < mid else (15.0 if i == mid else 30.0)) for i in range(n)]
        step_out = pov.smooth_angles(step_samples, cfg, tick_rate=64.0)
        step_yaws = [row[2] for row in step_out]
        self.assertAlmostEqual(step_yaws[mid], 15.0, delta=1e-5)
        for k in range(1, 40):
            self.assertAlmostEqual(step_yaws[mid - k] + step_yaws[mid + k], 30.0, delta=1e-5)
        self.assertGreaterEqual(min(step_yaws), -1e-6)
        self.assertLessEqual(max(step_yaws), 30.0 + 1e-6)

        # 3. General asymmetric trajectory: exact time-reversal symmetry!
        asym = [
            _make_sample(i, 8.0 * math.sin(i * 0.13) + 3.0 * math.cos(i * 0.37),
                         -25.0 + 0.4 * i + 12.0 * math.sin(i * 0.21))
            for i in range(120)
        ]
        asym_rev = [_make_sample(i, asym[119 - i].pitch, asym[119 - i].yaw) for i in range(120)]
        fwd_out = pov.smooth_angles(asym, cfg, tick_rate=64.0)
        rev_out = pov.smooth_angles(asym_rev, cfg, tick_rate=64.0)
        for i in range(120):
            self.assertAlmostEqual(fwd_out[i][1], rev_out[119 - i][1], delta=1e-6)
            self.assertAlmostEqual(pov.wrap180(fwd_out[i][2] - rev_out[119 - i][2]), 0.0, delta=1e-6)

    def test_yaw_wrap_across_180_is_shortest_arc(self):
        cfg = wire.PovSmoothConfig(
            enabled=True, amount=0.9, lookahead_ms=140.0, shot_lock=False,
            steps=0.0, landing=0.0, lean=0.0, limit_deg=60.0, tick_rate=64.0,
        )
        samples = [_make_sample(i, 0.0, 175.0 if i < 32 else -175.0) for i in range(64)]
        out = pov.smooth_angles(samples, cfg, tick_rate=64.0)
        # Every smoothed yaw stays near +/-180, never passes through 0.
        for _tk, _p, y, _r in out:
            self.assertGreater(abs(y), 170.0)

    def test_limit_deg_hard_clamp(self):
        cfg = wire.PovSmoothConfig(
            enabled=True, amount=1.0, lookahead_ms=400.0, flick_guard=0.0,
            shot_lock=False, steps=0.0, landing=0.0, lean=0.0, limit_deg=10.0, tick_rate=64.0,
        )
        samples = [_make_sample(i, 0.0, 0.0 if i < 40 else 80.0) for i in range(80)]
        out = pov.smooth_angles(samples, cfg, tick_rate=64.0)
        for s, (_tk, p, y, r) in zip(samples, out):
            q_raw = pov.euler_to_quat(s.pitch, s.yaw, s.roll)
            q_out = pov.euler_to_quat(p, y, r)
            self.assertLessEqual(pov.quat_angle_deg(q_raw, q_out), 10.0 + 1e-4)

    def test_shot_lock_converges_on_fire_and_cast_ticks(self):
        base = wire.PovSmoothConfig(
            enabled=True, amount=1.0, lookahead_ms=260.0, flick_guard=0.0,
            shot_lock=False, shot_strength=1.0, steps=0.0, landing=0.0, lean=0.0,
            limit_deg=90.0, tick_rate=64.0,
        )
        # Quick aim spike to +35 deg yaw right at tick 50 when player shoots.
        samples = [
            _make_sample(i, 0.0, 35.0 * math.exp(-((i - 50) / 3.0) ** 2))
            for i in range(100)
        ]
        unlocked = pov.smooth_angles(samples, base, tick_rate=64.0)
        locked = pov.smooth_angles(
            samples, replace(base, shot_lock=True, shot_strength=1.0),
            fire_ticks=(50,), tick_rate=64.0,
        )
        err_unlocked = abs(unlocked[50][2] - samples[50].yaw)
        err_locked = abs(locked[50][2] - samples[50].yaw)
        self.assertGreater(err_unlocked, 5.0)
        self.assertLess(err_locked, 1e-5)

    def test_small_jitter_and_flick_guard_and_micro_couplings(self):
        # High-frequency micro-jitter is damped more with small_jitter=1.0 than 0.0.
        jitter_samples = [
            _make_sample(i, 0.0, 0.5 * ((-1) ** i)) for i in range(80)
        ]
        cfg_lo = wire.PovSmoothConfig(
            enabled=True, amount=0.6, lookahead_ms=60.0, small_jitter=0.0,
            flick_guard=0.0, shot_lock=False, steps=0.0, landing=0.0, lean=0.0,
        )
        out_lo = pov.smooth_angles(jitter_samples, cfg_lo, tick_rate=64.0)
        out_hi = pov.smooth_angles(jitter_samples, replace(cfg_lo, small_jitter=1.0), tick_rate=64.0)
        rms_lo = math.sqrt(sum(r[2] ** 2 for r in out_lo[15:-15]) / 50.0)
        rms_hi = math.sqrt(sum(r[2] ** 2 for r in out_hi[15:-15]) / 50.0)
        self.assertLess(rms_hi, rms_lo)

        # Flick guard preserves sharp flick amplitude better than flick_guard=0.
        flick_samples = [_make_sample(i, 0.0, 0.0 if i < 40 else (40.0 if i == 40 else 80.0)) for i in range(80)]
        out_fg0 = pov.smooth_angles(flick_samples, replace(cfg_lo, lookahead_ms=200.0, flick_guard=0.0), tick_rate=64.0)
        out_fg1 = pov.smooth_angles(flick_samples, replace(cfg_lo, lookahead_ms=200.0, flick_guard=1.0), tick_rate=64.0)
        self.assertLess(abs(out_fg1[41][2] - 80.0), abs(out_fg0[41][2] - 80.0))

        # Steps, landing, and strafe lean activate cleanly and are 0 when disabled.
        move_samples = []
        for i in range(60):
            air = i < 20
            vz = -380.0 if air else 0.0
            flags = pov.STATE_ALIVE | pov.STATE_CAMERA_VALID | (0 if air else pov.STATE_ON_GROUND)
            # Yaw = 0 -> right is -Y; vy = -280 strafes right!
            move_samples.append(_make_sample(
                i, 0.0, 0.0, 0.0, vx=0.0, vy=-280.0, vz=vz, ground_speed=280.0, state_flags=flags,
            ))
        cfg_plain = wire.PovSmoothConfig(
            enabled=True, amount=0.5, lookahead_ms=80.0, shot_lock=False,
            steps=0.0, landing=0.0, lean=0.0,
        )
        plain = pov.smooth_angles(move_samples, cfg_plain, tick_rate=64.0)
        coupled = pov.smooth_angles(
            move_samples, replace(cfg_plain, steps=0.8, landing=0.8, lean=0.8), tick_rate=64.0,
        )
        self.assertTrue(all(abs(r[1]) < 1e-9 and abs(r[3]) < 1e-9 for r in plain))
        # Landing dip pitches down (+pitch) near tick 20 and strafe lean banks roll (+roll).
        self.assertGreater(coupled[20][1], 0.3)
        self.assertGreater(coupled[40][3], 1.0)


class ViewsExtractionIntegrationTests(unittest.TestCase):
    def test_extract_views_uses_process_job_and_parses_binary(self):
        # Build a synthetic DLYVWS01 payload written by a mocked run_in_job helper.
        payload = bytearray()
        payload.extend(pov.VIEWS_HEADER.pack(pov.VIEWS_MAGIC, pov.VIEWS_ABI, 64.0, 1, 10, 12, 0))
        payload.extend(pov.VIEWS_TRACK_HEADER.pack(2, 71, 3, 1, 10, 12, 0, 0))
        for tk, yaw in ((10, 10.0), (11, 20.0), (12, 30.0)):
            payload.extend(pov.VIEWS_SAMPLE.pack(tk, -5.0, yaw, 0.0, 100.0, 0.0, 0.0, 100.0,
                                                 pov.STATE_ALIVE | pov.STATE_ON_GROUND | pov.STATE_CAMERA_VALID))
        payload.extend(pov.VIEWS_EVENT.pack(11, pov.EVENT_WEAPON_FIRE))

        captured_kwargs = {}

        def fake_run(cmd, **kwargs):
            captured_kwargs.update(kwargs)
            captured_kwargs["cmd"] = list(cmd)
            out_path = Path(cmd[3])
            out_path.write_bytes(bytes(payload))
            return subprocess.CompletedProcess(cmd, 0, b"{}\n", b"")

        with tempfile.TemporaryDirectory() as tmpdir:
            demo = Path(tmpdir) / "sample.dem"
            helper = Path(tmpdir) / "DollyReplayServer.exe"
            demo.write_bytes(b"PBDEMS2\x00")
            helper.write_bytes(b"MZ")
            with mock.patch.object(pov, "run_in_job", side_effect=fake_run):
                bundle = pov.extract_views(demo, slot=2, helper=helper)

        self.assertEqual(captured_kwargs["memory_limit_bytes"], PARSER_MEMORY_LIMIT_BYTES)
        self.assertEqual(captured_kwargs["helper_kind"], "go")
        self.assertIs(captured_kwargs["pool"], HELPER_POOL)
        self.assertEqual(captured_kwargs["cmd"][1], "views")
        self.assertEqual(captured_kwargs["cmd"][-2:], ["--slot", "2"])
        self.assertIn(2, bundle.tracks)
        track = bundle.tracks[2]
        self.assertEqual(len(track.samples), 3)
        self.assertEqual(len(track.events), 1)
        smoothed = pov.smooth_pov_track(track, wire.PovSmoothConfig(enabled=True, amount=0.7))
        self.assertEqual(len(smoothed), 3)

    def test_gimbal_lock_yaw_and_non_finite_resilience(self):
        for pitch in (90.0, -90.0):
            for yaw in (-135.0, -45.0, 0.0, 37.5, 90.0, 150.0):
                q = pov.euler_to_quat(pitch, yaw, 0.0)
                got_p, got_y, got_r = pov.quat_to_euler(q)
                self.assertAlmostEqual(got_p, pitch, places=3)
                self.assertAlmostEqual(got_y, yaw, places=2)
                self.assertAlmostEqual(got_r, 0.0, places=3)
        self.assertEqual(pov.euler_to_quat(float("nan"), 10.0, 0.0), (0.0, 0.0, 0.0, 1.0))
        self.assertEqual(pov.quat_to_euler((float("nan"), 0.0, 0.0, 1.0)), (0.0, 0.0, 0.0))
        self.assertEqual(pov.quat_slerp((0.0, 0.0, 0.0, 1.0), (0.0, 0.0, 0.0, 1.0), float("nan")),
                         (0.0, 0.0, 0.0, 1.0))


if __name__ == "__main__":
    unittest.main()
