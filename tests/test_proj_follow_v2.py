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


class ProjFollowV3AndPovBakeTests(unittest.TestCase):
    def test_v3_owner_angle_and_offsets_round_trip(self):
        cfg = pfw.ProjFollowV2Settings(
            slot_mask=pfw.SLOT_2 | pfw.SLOT_3,
            allow_other_owners=True,
            camera_angle=pfw.ANGLE_FRONT,
            side_offset=75.0,
            owner_entity_offset=0x528,
            pawn_controller_offset=0x10B0,
        )
        self.assertFalse(cfg.is_default())
        buf = pfw.pack_proj_follow_v2(cfg, seq=4)
        self.assertEqual(len(buf), 128)
        dec = pfw.unpack_proj_follow_v2(buf)["settings"]
        self.assertTrue(dec.allow_other_owners)
        self.assertEqual(dec.camera_angle, pfw.ANGLE_FRONT)
        self.assertAlmostEqual(dec.side_offset, 75.0, places=4)
        self.assertEqual(dec.owner_entity_offset, 0x528)
        self.assertEqual(dec.pawn_controller_offset, 0x10B0)

        # JSON omits runtime offsets and restores framing fields cleanly.
        d = cfg.to_dict()
        self.assertNotIn("owner_entity_offset", d)
        restored = pfw.ProjFollowV2Settings.from_dict(d)
        self.assertTrue(restored.allow_other_owners)
        self.assertEqual(restored.camera_angle, pfw.ANGLE_FRONT)
        self.assertAlmostEqual(restored.side_offset, 75.0, places=4)

    def test_simplify_pov_samples_rdp_preserves_turns_and_yaw_wrap(self):
        # Straight line with 25 samples -> collapses cleanly to 2 endpoints.
        straight = [
            {"time": i * 0.1, "applied_pose": [i * 10.0, 0.0, 64.0, 0.0, 0.0, 0.0],
             "applied_fov": 90.0}
            for i in range(25)
        ]
        out_line = pfw.simplify_pov_samples_to_keyframes(straight, 2.4, pos_tol=4.0, angle_tol=1.5)
        self.assertEqual(len(out_line), 2)
        self.assertAlmostEqual(out_line[0]["time"], 0.0)
        self.assertAlmostEqual(out_line[-1]["time"], 2.4)

        # Sharp 90-degree turn across +/-180 yaw wrap preserves apex keyframe.
        corner = []
        for i in range(11):
            corner.append({"time": i * 0.1,
                           "applied_pose": [i * 20.0, 0.0, 64.0, 0.0, 179.0, 0.0],
                           "applied_fov": 90.0})
        for i in range(1, 11):
            corner.append({"time": (10 + i) * 0.1,
                           "applied_pose": [200.0, i * 20.0, 64.0, -5.0, -179.0, 0.0],
                           "applied_fov": 85.0})
        out_turn = pfw.simplify_pov_samples_to_keyframes(corner, 2.0, pos_tol=4.0, angle_tol=1.5)
        self.assertGreaterEqual(len(out_turn), 3)
        self.assertLessEqual(len(out_turn), 8)
        self.assertTrue(any(abs(k["x"] - 200.0) < 1e-3 and abs(k["y"]) < 1e-3 for k in out_turn))

    def test_simplify_pov_samples_deduplicates_clamped_end_timestamps(self):
        # Samples extending past requested duration must not emit duplicate time==dur keyframes.
        samples = [
            {"time": i * 0.25, "applied_pose": [i * 40.0, (i % 2) * 30.0, 64.0, 0.0, 0.0, 0.0],
             "applied_fov": 90.0}
            for i in range(12)  # 0.0 .. 2.75 s
        ]
        baked = pfw.simplify_pov_samples_to_keyframes(samples, 1.0, pos_tol=2.0, angle_tol=1.0)
        self.assertGreaterEqual(len(baked), 2)
        times = [k["time"] for k in baked]
        self.assertEqual(times, sorted(times))
        for a, b in zip(times, times[1:]):
            self.assertGreater(b - a, 1e-4, f"Duplicate/non-monotonic timestamp: {times}")

    def test_attach_camera_query_forwards_owner_and_controller_to_proj_follow_publish(self):
        from types import SimpleNamespace
        from dolly import attach_camera, editor_publication

        class StubCtrl:
            def __init__(self):
                self.cmds = []

            def _request(self, cmd, **_kw):
                self.cmds.append(cmd)
                if "CGameSceneNode" in cmd:
                    return (
                        "0 16 CGameSceneNode m_pOwner CEntityInstance*\n"
                        "0 80 CGameSceneNode m_pChild CGameSceneNode*\n"
                        "0 88 CGameSceneNode m_pNextSibling CGameSceneNode*\n"
                        "0 208 CGameSceneNode m_vecAbsOrigin VectorWS\n"
                        "0 220 CGameSceneNode m_angAbsRotation QAngle\n"
                    )
                if "C_BaseModelEntity" in cmd:
                    return "0 2048 C_BaseModelEntity m_vecViewOffset CNetworkViewOffsetVector\n"
                if "C_CitadelPlayerPawn" in cmd:
                    return "0 5376 C_CitadelPlayerPawn m_angEyeAngles QAngle\n"
                if "C_BaseEntity" in cmd:
                    return (
                        "0 808 C_BaseEntity m_pGameSceneNode CGameSceneNode*\n"
                        "0 840 C_BaseEntity m_lifeState uint8\n"
                        "0 1320 C_BaseEntity m_hOwnerEntity CHandle<C_BaseEntity>\n"
                    )
                if "C_BasePlayerPawn" in cmd:
                    return "0 4272 C_BasePlayerPawn m_hController CHandle<CBasePlayerController>\n"
                return ""

        stub = StubCtrl()
        fields = attach_camera.query_field_offsets(stub)
        self.assertIn("schema_dump_binding C_BasePlayerPawn", stub.cmds)
        self.assertNotIn("schema_detailed_class_layout C_BasePlayerPawn", stub.cmds)
        self.assertEqual(fields.get("owner_entity"), 1320)
        self.assertEqual(fields.get("pawn_controller"), 4272)

        published = []

        class StubBridge:
            def configure_proj_follow_v2(self, cfg):
                published.append(cfg)
                return 2

        app = SimpleNamespace(
            project=SimpleNamespace(proj_follow_v2=pfw.PROJ_FOLLOW_V2_DEFAULT),
            controller=SimpleNamespace(_attach_offsets=None),
            attach_fields=fields,
        )
        seq = editor_publication.publish_proj_follow_v2(app, bridge=StubBridge(), force=True)
        self.assertEqual(seq, 2)
        self.assertEqual(published[-1].owner_entity_offset, 1320)
        self.assertEqual(published[-1].pawn_controller_offset, 4272)

    def test_target_lock_dispatch_uses_op_set_target_and_bake_not_true_pov(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch, killfeed_wire as kfw

        pov_toggles = []
        published_kf = []

        class Var:
            def __init__(self, v=""):
                self.v = v

            def set(self, v):
                self.v = v

            def get(self):
                return self.v

        app = SimpleNamespace(
            project=SimpleNamespace(
                kill_feed=kfw.KILLFEED_DEFAULT,
                proj_follow_v2=pfw.PROJ_FOLLOW_V2_DEFAULT,
            ),
            controller=SimpleNamespace(toggle_true_pov=lambda **kw: pov_toggles.append(kw)),
            status_text=Var(),
            camera_tree=None,
            busy=False,
            playing=False,
            _selection_index=lambda *_a: None,
        )

        class StubBridge:
            def configure_killfeed(self, cfg, **_kw):
                published_kf.append(cfg)
                return 2

            def configure_proj_follow_v2(self, _cfg):
                return 2

        ev = {"action": "set_projectile_follow_v2",
              "value": float(pfw.OP_SET_TARGET_AND_BAKE),
              "pose": [412.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]}
        editor_dispatch.dispatch(app, ev, bridge=StubBridge(), publish=lambda: None)
        self.assertEqual(pov_toggles, [])
        self.assertEqual(app.project.kill_feed.projectile_target, 412)
        self.assertTrue(published_kf)

    def test_play_path_and_start_video_dispatch_read_event_value(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch

        class Var:
            def __init__(self, v="Camera path"):
                self.v = v

            def set(self, v):
                self.v = v

            def get(self):
                return self.v

        calls = []

        def make_app(follow=False):
            return SimpleNamespace(
                video_source=Var("Camera path"),
                controller=SimpleNamespace(status=lambda: {"stage_map": "", "game_follow_active": follow}),
                _play=lambda: calls.append("play"),
                _preview_pov=lambda: calls.append("preview_pov"),
                _start_video_recording=lambda: calls.append("start_video"),
                busy=False,
                playing=False,
            )

        app = make_app(follow=False)
        editor_dispatch.dispatch(app, {"action": "play_path", "value": 0.0}, bridge=None, publish=lambda: None)
        self.assertEqual(calls, ["play"])
        self.assertEqual(app.video_source.get(), "Camera path")

        calls.clear()
        app = make_app(follow=True)
        editor_dispatch.dispatch(app, {"action": "play_path", "value": 1.0}, bridge=None, publish=lambda: None)
        self.assertEqual(calls, ["preview_pov"])
        self.assertEqual(app.video_source.get(), "Player POV")

        calls.clear()
        app = make_app(follow=True)
        editor_dispatch.dispatch(app, {"action": "start_video", "value": 0.0}, bridge=None, publish=lambda: None)
        self.assertEqual(calls, ["start_video"])
        self.assertEqual(app.video_source.get(), "Camera path")

        calls.clear()
        app = make_app(follow=True)
        editor_dispatch.dispatch(app, {"action": "start_video", "value": 1.0}, bridge=None, publish=lambda: None)
        self.assertEqual(calls, ["start_video"])
        self.assertEqual(app.video_source.get(), "Player POV")


if __name__ == "__main__":
    unittest.main()
