"""Tests for W1-7b Lens Warp optics (DLYPFX03), W1-8 HUD Presets, and Dual Dead-Eyes Follow."""
from __future__ import annotations

import unittest

from dolly import editor_wire, hud_presets, native_effects, post_fx, screenshot
from dolly.follow_camera import FollowSettings
from dolly.path import (
    CINEMA_CRAFT_FORMAT_VERSION,
    LATEST_FORMAT_VERSION,
    AttachKey,
    Keyframe,
    Project,
)


class PostFxOpticsTests(unittest.TestCase):
    def test_default_omits_optics_and_preserves_wire_size(self):
        d = post_fx.POST_FX_DEFAULT.to_dict()
        self.assertNotIn("optics", d)
        self.assertEqual(post_fx.OPTICS_WIRE.size, 128)
        self.assertEqual(post_fx.OPTICS_WIRE_OFFSET, 2327328)

    def test_optics_wire_roundtrip_and_validation(self):
        p = post_fx.PostFx(
            moustache_enabled=True, warp_k1=-0.22, warp_k2=0.14,
            glass_edge_enabled=True, edge_ca=0.65, edge_softness=0.4,
            glass_rim=0.5, barrel_ring=0.35, still_warp=False,
        )
        raw = p.pack_optics_wire(12)
        self.assertEqual(len(raw), 128)
        dec = post_fx.unpack_optics_wire(raw)
        self.assertTrue(dec["moustache_enabled"])
        self.assertTrue(dec["glass_edge_enabled"])
        self.assertFalse(dec["still_warp"])
        self.assertAlmostEqual(dec["warp_k1"], -0.22, places=5)
        self.assertAlmostEqual(dec["warp_k2"], 0.14, places=5)
        self.assertAlmostEqual(dec["edge_ca"], 0.65, places=5)
        self.assertAlmostEqual(dec["barrel_ring"], 0.35, places=5)

    def test_still_project_preserves_post_fx(self):
        p = post_fx.PostFx(warp_mode="fisheye", warp_strength=0.6, still_warp=True)
        k0 = Keyframe(time=0.0, x=0.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0)
        k1 = Keyframe(time=2.0, x=10.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0)
        proj = Project(name="s", keyframes=[k0, k1], post_fx=p)
        st = screenshot.still_project(proj, k0, 100)
        self.assertEqual(st.post_fx, p)


class HudPresetsTests(unittest.TestCase):
    def test_non_color_plate_forces_clean(self):
        hp = hud_presets.HudPresets(follows_camera_kind=True, free="broadcast", path="pov_full",
                                    follow="broadcast", pov="pov_full")
        self.assertEqual(hp.resolve("pov", plate="color"), "pov_full")
        for plate in ("world", "players", "effects", "sky", "depth"):
            self.assertEqual(hp.resolve("pov", plate=plate), "clean")

    def test_pov_full_guards_own_health_without_verified_hero(self):
        t_unverified = hud_presets.preset_cvar_targets("pov_full", allow_own_health=False)
        self.assertEqual(t_unverified["citadel_hud_hide_own_health"], 1.0)
        t_verified = hud_presets.preset_cvar_targets("pov_full", allow_own_health=True)
        self.assertEqual(t_verified["citadel_hud_hide_own_health"], 0.0)
        self.assertEqual(t_verified["r_drawviewmodel"], 1.0)

    def test_follow_reserved_pack_unpack_roundtrip(self):
        hp = hud_presets.HudPresets(follows_camera_kind=True, free="clean", path="clean_killfeed",
                                    follow="broadcast", pov="pov_full")
        packed = hp.pack_follow_reserved(base_options=0x3)
        self.assertEqual(packed & 0x3, 0x3)
        self.assertEqual(hud_presets.HudPresets.unpack_follow_reserved(packed), hp)
        raw = editor_wire.pack_follow(2, FollowSettings(), available=True, hud_presets=hp)
        self.assertEqual(len(raw), editor_wire.FOLLOW_CONFIG.size)

    def test_schema_v30_default_omitted_roundtrip(self):
        k0 = Keyframe(time=0.0, x=0.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0)
        k1 = Keyframe(time=2.0, x=10.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0)
        base = Project(name="plain", keyframes=[k0, k1])
        self.assertNotIn("hud_presets", base.to_dict())
        self.assertLess(base.to_dict()["version"], CINEMA_CRAFT_FORMAT_VERSION)

        hp = hud_presets.HudPresets(follows_camera_kind=True, follow="broadcast")
        proj = Project(name="with-hud", keyframes=[k0, k1], hud_presets=hp)
        d = proj.to_dict()
        self.assertEqual(d["version"], CINEMA_CRAFT_FORMAT_VERSION)
        self.assertEqual(LATEST_FORMAT_VERSION, CINEMA_CRAFT_FORMAT_VERSION)
        loaded = Project.from_dict(d)
        self.assertEqual(loaded.hud_presets, hp)


class DeadEyesAttachTests(unittest.TestCase):
    def test_dead_eyes_and_free_aim_wire_v5_and_abi7(self):
        att = AttachKey(handle=1234, entity_id=5, model="models/heroes_staging/atlas/atlas.vmdl",
                        point="eyes", orientation_mode="free", dead_eyes_mode="ragdoll")
        k0 = Keyframe(time=0.0, x=0.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0,
                      source="attach", attach=att)
        k1 = Keyframe(time=2.0, x=10.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0,
                      source="attach", attach=att)
        proj = Project(name="de", keyframes=[k0, k1])
        d = proj.to_dict()
        self.assertEqual(d["version"], CINEMA_CRAFT_FORMAT_VERSION)
        loaded = Project.from_dict(d)
        self.assertEqual(loaded.keyframes[0].attach.orientation_mode, "free")
        self.assertEqual(loaded.keyframes[0].attach.dead_eyes_mode, "ragdoll")

        block = native_effects.compile_attach(proj)
        self.assertTrue(block.startswith(b"DLYATT01"))
        import struct
        _magic, version, _res, count = struct.unpack_from("<8s3I", block, 0)
        self.assertEqual(version, 5)
        self.assertEqual(count, 1)
        _b, _e, flags = struct.unpack_from("<ddI", block, 20)
        self.assertEqual(flags & (64 | 128), 64 | 128)

        wire_names = ("scene_node", "owner", "player_origin", "player_angles",
                      "eye_offset", "eye_angles", "scene_child", "scene_sibling")
        offsets = {name: 0x100 + i * 8 for i, name in enumerate(wire_names)}
        offsets["life_state"] = 0x328
        att_cfg = editor_wire.pack_attach(2, offsets, {
            "handle": 1234, "entity_id": 5, "point": 0, "orientation_mode": "free",
            "dead_eyes_mode": "ragdoll",
        })
        self.assertEqual(len(att_cfg), editor_wire.ATTACH_CONFIG.size)
        _m, _s, abi, _fl, ls_off = struct.unpack_from("<8s4I", att_cfg, 0)
        self.assertEqual(abi, 7)
        self.assertEqual(ls_off, 0x328)

    def test_still_warp_hold_honors_still_run_with_layer_queue(self):
        from types import SimpleNamespace
        from dolly import editor_publication, post_fx

        app = SimpleNamespace(
            _still_run=object(),
            _base_capture=object(),
            _layer_queue=[("players", "capture")],
            _active_layer_take=None,
            project=Project(post_fx=post_fx.PostFx(still_warp=True)),
        )
        # C6: Color pass during high-res still keeps warp when still_warp=True
        self.assertFalse(editor_publication.post_fx_warp_hold(app))
        # Players pass during high-res still holds warp off so matte aligns
        app._active_layer_take = ("players", "capture")
        self.assertTrue(editor_publication.post_fx_warp_hold(app))
        # Disabling still_warp holds warp off on Color still too
        app._active_layer_take = None
        app.project = Project(post_fx=post_fx.PostFx(still_warp=False))
        self.assertTrue(editor_publication.post_fx_warp_hold(app))


if __name__ == "__main__":
    unittest.main()
