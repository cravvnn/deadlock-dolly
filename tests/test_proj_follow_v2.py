"""Tests for Projectile-Follow v2 & Attach ADS Sub-Framing (DLYPRJ02)."""
from __future__ import annotations

import math
import struct
import unittest

from dolly import proj_follow_wire as pfw


def _smoothstep01(u: float) -> float:
    c = max(0.0, min(1.0, u))
    return c * c * (3.0 - 2.0 * c)


class _PyProjFollowV2Model:
    """Reference state machine mirroring native/include/dolly_proj_follow_runtime.hpp."""

    def __init__(self) -> None:
        self.phase = "idle"
        self.source = "none"
        self.tracked_slot = 0
        self.elapsed = 0.0
        self.weight = 0.0
        self.last_cd = [0.0, 0.0, 0.0, 0.0]
        self.primed = [False, False, False, False]
        self.cast_age = [1e9, 1e9, 1e9, 1e9]

    def observe_cooldowns(self, cds: tuple[float, float, float, float], dt: float) -> int:
        detected = 0
        for i in range(4):
            self.cast_age[i] = min(1e9, self.cast_age[i] + dt)
            if self.primed[i] and cds[i] > self.last_cd[i] + 0.15:
                self.cast_age[i] = 0.0
                detected = i + 1
            self.last_cd[i] = cds[i]
            self.primed[i] = True
        return detected

    def match_slot(self, cfg: pfw.ProjFollowV2Settings, explicit_slot: int,
                   require_recent: bool = False) -> int:
        if 1 <= explicit_slot <= 4:
            return explicit_slot if cfg.slot_allowed(explicit_slot) else -1
        best_slot = 0
        best_age = 0.75 + 1e-6
        for i in range(4):
            slot = i + 1
            if self.cast_age[i] <= best_age and cfg.slot_allowed(slot):
                best_age = self.cast_age[i]
                best_slot = slot
        if best_slot > 0:
            return best_slot
        for i in range(4):
            if self.cast_age[i] <= 0.75 and not cfg.slot_allowed(i + 1):
                return -1
        if (cfg.slot_mask & pfw.SLOT_ALL) == pfw.SLOT_ALL and not require_recent:
            return 0
        return -1

    def step(self, cfg: pfw.ProjFollowV2Settings, dt: float, *,
             entity_spawned: bool = False, entity_alive: bool = False,
             entity_slot: int = 0, particle_valid: bool = False,
             particle_slot: int = 0, return_to_hero: bool = True) -> tuple[str, float]:
        if self.phase in ("blend_in", "following"):
            alive = entity_alive if self.source == "entity" else (cfg.particle_fallback and particle_valid)
            if alive:
                if self.phase == "blend_in":
                    self.elapsed += dt
                    u = min(1.0, self.elapsed / max(1e-4, cfg.blend_in_s))
                    self.weight = _smoothstep01(u)
                    if u >= 1.0:
                        self.phase = "following"
                        self.elapsed = 0.0
                        self.weight = 1.0
                else:
                    self.weight = 1.0
                return (self.phase, self.weight)
            self.elapsed = 0.0
            if not return_to_hero or cfg.hold_s > 1e-4:
                self.phase = "hold"
            elif cfg.blend_out_s > 1e-4:
                self.phase = "blend_out"
            else:
                self.phase = "idle"
                self.source = "none"
                self.weight = 0.0
                return (self.phase, self.weight)

        if self.phase == "idle":
            if entity_spawned:
                slot = self.match_slot(cfg, entity_slot, False)
                if slot >= 0:
                    self.source = "entity"
                    self.tracked_slot = slot
                    self.elapsed = 0.0
                    self.phase = "blend_in" if cfg.blend_in_s > 1e-4 else "following"
                    self.weight = 0.0 if self.phase == "blend_in" else 1.0
                    return (self.phase, self.weight)
            if cfg.particle_fallback and particle_valid:
                slot = self.match_slot(cfg, particle_slot, True)
                if slot >= 0:
                    self.source = "particle"
                    self.tracked_slot = slot
                    self.elapsed = 0.0
                    self.phase = "blend_in" if cfg.blend_in_s > 1e-4 else "following"
                    self.weight = 0.0 if self.phase == "blend_in" else 1.0
                    return (self.phase, self.weight)
            return ("idle", 0.0)

        if self.phase == "hold":
            self.elapsed += dt
            if return_to_hero and self.elapsed >= cfg.hold_s:
                overshoot = max(0.0, self.elapsed - cfg.hold_s)
                if cfg.blend_out_s > 1e-4:
                    self.phase = "blend_out"
                    self.elapsed = overshoot
                    u = min(1.0, self.elapsed / max(1e-4, cfg.blend_out_s))
                    self.weight = 1.0 - _smoothstep01(u)
                    if u >= 1.0:
                        self.phase = "idle"
                        self.source = "none"
                    return (self.phase, self.weight)
                self.phase = "idle"
                self.source = "none"
                self.weight = 0.0
                return (self.phase, self.weight)
            self.weight = 1.0
            return ("hold", 1.0)

        if self.phase == "blend_out":
            self.elapsed += dt
            u = min(1.0, self.elapsed / max(1e-4, cfg.blend_out_s))
            self.weight = 1.0 - _smoothstep01(u)
            if u >= 1.0:
                self.phase = "idle"
                self.source = "none"
            return (self.phase, self.weight)

        return (self.phase, self.weight)


class ProjFollowV2WireTests(unittest.TestCase):
    def test_dlyprj02_offset_size_and_round_trip(self):
        self.assertEqual(pfw.OFFSET, 2327680)
        self.assertEqual(pfw.WIRE_SIZE, 128)
        self.assertTrue(pfw.PROJ_FOLLOW_V2_DEFAULT.is_default())

        cfg = pfw.ProjFollowV2Settings(
            slot_mask=pfw.SLOT_1 | pfw.SLOT_4,
            blend_in_s=0.30,
            blend_out_s=0.45,
            hold_s=0.75,
            particle_fallback=False,
            attach_aiming=True,
            aiming_zoom_game=False,
            aiming_fov=52.5,
            aiming_offset=(18.0, 6.5, -4.0),
            aiming_rotate=(-2.0, 1.5, 0.5),
            aiming_blend_s=0.22,
            aiming_hold_s=0.15,
            invert_map=True,
        )
        self.assertFalse(cfg.is_default())
        self.assertTrue(cfg.slot_allowed(1))
        self.assertFalse(cfg.slot_allowed(2))
        self.assertFalse(cfg.slot_allowed(3))
        self.assertTrue(cfg.slot_allowed(4))
        self.assertFalse(cfg.slot_allowed(0))  # unknown slot rejected when filtered

        buf = pfw.pack_proj_follow_v2(cfg, seq=11)  # odd seq masked to 10
        self.assertEqual(len(buf), 128)
        self.assertEqual(buf[:8], b"DLYPRJ02")
        self.assertEqual(struct.unpack_from("<I", buf, 8)[0], 10)

        dec = pfw.unpack_proj_follow_v2(buf)
        self.assertEqual(dec["sequence"], 10)
        self.assertEqual(dec["abi"], 1)
        s = dec["settings"]
        self.assertEqual(s.slot_mask, pfw.SLOT_1 | pfw.SLOT_4)
        self.assertAlmostEqual(s.blend_in_s, 0.30, places=4)
        self.assertAlmostEqual(s.blend_out_s, 0.45, places=4)
        self.assertAlmostEqual(s.hold_s, 0.75, places=4)
        self.assertFalse(s.particle_fallback)
        self.assertTrue(s.attach_aiming)
        self.assertFalse(s.aiming_zoom_game)
        self.assertAlmostEqual(s.aiming_fov, 52.5, places=4)
        for a, b in zip(s.aiming_offset, cfg.aiming_offset):
            self.assertAlmostEqual(a, b, places=4)
        for a, b in zip(s.aiming_rotate, cfg.aiming_rotate):
            self.assertAlmostEqual(a, b, places=4)
        self.assertAlmostEqual(s.aiming_blend_s, 0.22, places=4)
        self.assertAlmostEqual(s.aiming_hold_s, 0.15, places=4)
        self.assertTrue(s.invert_map)

    def test_json_round_trip_and_clamping(self):
        cfg = pfw.ProjFollowV2Settings.from_dict({
            "slot_mask": 0,  # 0 falls back to SLOT_ALL matching C++
            "blend_in_s": 99.0,
            "blend_out_s": -2.0,
            "hold_s": 4.25,
            "particle_fallback": True,
            "attach_aiming": True,
            "aiming_fov": 250.0,
            "aiming_offset": [999.0, -999.0, math.nan],
            "aiming_rotate": [200.0, -200.0, 12.5],
            "aiming_blend_s": 0.25,
            "aiming_hold_s": 0.12,
            "invert_map": True,
        })
        self.assertEqual(cfg.slot_mask, pfw.SLOT_ALL)
        self.assertEqual(cfg.blend_in_s, 5.0)
        self.assertEqual(cfg.blend_out_s, 0.0)
        self.assertEqual(cfg.aiming_fov, 150.0)
        self.assertEqual(cfg.aiming_offset, (500.0, -500.0, 0.0))
        self.assertEqual(cfg.aiming_rotate, (180.0, -180.0, 12.5))
        reloaded = pfw.ProjFollowV2Settings.from_dict(cfg.to_dict())
        self.assertEqual(reloaded, cfg)

    def test_rejects_corrupt_wire(self):
        with self.assertRaises(ValueError):
            pfw.unpack_proj_follow_v2(b"short")
        good = bytearray(pfw.pack_proj_follow_v2(pfw.PROJ_FOLLOW_V2_DEFAULT, seq=2))
        struct.pack_into("<I", good, 8, 5)  # odd sequence
        with self.assertRaises(ValueError):
            pfw.unpack_proj_follow_v2(good)
        bad_float = bytearray(pfw.pack_proj_follow_v2(pfw.PROJ_FOLLOW_V2_DEFAULT, seq=2))
        struct.pack_into("<f", bad_float, 24, float("nan"))
        with self.assertRaises(ValueError):
            pfw.unpack_proj_follow_v2(bad_float)


class ProjFollowV2StateMachineTests(unittest.TestCase):
    def test_slot_filter_blend_in_hold_blend_out_transitions(self):
        cfg = pfw.ProjFollowV2Settings(
            slot_mask=pfw.SLOT_4,
            blend_in_s=0.20,
            hold_s=0.30,
            blend_out_s=0.20,
            particle_fallback=True,
        )
        m = _PyProjFollowV2Model()
        # Prime cooldowns.
        m.observe_cooldowns((0.0, 0.0, 0.0, 0.0), 0.05)
        # Cast slot 1 (disallowed) -> spawned projectile ignored.
        self.assertEqual(m.observe_cooldowns((8.0, 0.0, 0.0, 0.0), 0.05), 1)
        phase, w = m.step(cfg, 0.05, entity_spawned=True)
        self.assertEqual(phase, "idle")
        self.assertEqual(w, 0.0)

        # Cast slot 4 (allowed) -> enters blend_in -> following -> hold -> blend_out -> idle.
        self.assertEqual(m.observe_cooldowns((7.9, 0.0, 0.0, 60.0), 0.05), 4)
        phase, w = m.step(cfg, 0.05, entity_spawned=True)
        self.assertEqual(phase, "blend_in")
        self.assertEqual(m.tracked_slot, 4)

        phase, w = m.step(cfg, 0.10, entity_alive=True)
        self.assertEqual(phase, "blend_in")
        self.assertAlmostEqual(w, 0.5, places=4)

        phase, w = m.step(cfg, 0.10, entity_alive=True)
        self.assertEqual(phase, "following")
        self.assertEqual(w, 1.0)

        # Impact / despawn -> hold for 0.30s.
        phase, w = m.step(cfg, 0.10, entity_alive=False)
        self.assertEqual(phase, "hold")
        self.assertEqual(w, 1.0)
        phase, w = m.step(cfg, 0.10, entity_alive=False)
        self.assertEqual(phase, "hold")

        # Hold expires -> blend_out -> idle.
        phase, w = m.step(cfg, 0.10, entity_alive=False)
        self.assertEqual(phase, "blend_out")
        phase, w = m.step(cfg, 0.10, entity_alive=False)
        self.assertEqual(phase, "blend_out")
        self.assertAlmostEqual(w, 0.5, places=4)
        phase, w = m.step(cfg, 0.10, entity_alive=False)
        self.assertEqual(phase, "idle")
        self.assertAlmostEqual(w, 0.0, places=4)

    def test_particle_fallback_requires_recent_cast_and_flag(self):
        cfg_on = pfw.ProjFollowV2Settings(slot_mask=pfw.SLOT_ALL, particle_fallback=True, blend_in_s=0.0)
        cfg_off = pfw.ProjFollowV2Settings(slot_mask=pfw.SLOT_ALL, particle_fallback=False, blend_in_s=0.0)

        m = _PyProjFollowV2Model()
        m.observe_cooldowns((0.0, 0.0, 0.0, 0.0), 0.05)
        # Ambient VFX with NO recent cast -> does NOT hijack camera.
        phase, _ = m.step(cfg_on, 0.05, particle_valid=True)
        self.assertEqual(phase, "idle")

        # Recent cast on slot 2 with particle_fallback=False -> ignored.
        m.observe_cooldowns((0.0, 12.0, 0.0, 0.0), 0.05)
        phase, _ = m.step(cfg_off, 0.05, particle_valid=True)
        self.assertEqual(phase, "idle")

        # With particle_fallback=True -> locks onto particle trajectory!
        phase, w = m.step(cfg_on, 0.05, particle_valid=True)
        self.assertEqual(phase, "following")
        self.assertEqual(m.source, "particle")
        self.assertEqual(m.tracked_slot, 2)
        self.assertEqual(w, 1.0)


if __name__ == "__main__":
    unittest.main()
