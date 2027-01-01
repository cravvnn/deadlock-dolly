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
        self.assertGreaterEqual(LATEST_FORMAT_VERSION, CINEMA_CRAFT_FORMAT_VERSION)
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


class LiveHudAndBoneUxTests(unittest.TestCase):
    def test_sync_live_hud_preset_applies_broadcast_and_restores_user_originals(self):
        from dolly.controller import Controller
        from dolly.hud_presets import HudPresets

        ctrl = Controller()
        cvars = {
            "citadel_hud_visible": 1.0,
            "citadel_hide_replay_hud": 0.0,
            "hud_free_cursor": 0.0,
            "citadel_hud_hide_own_health": 0.0,
            "r_drawviewmodel": 1.0,
        }
        ctrl._session = object()
        ctrl._demo = "match.dem"
        ctrl._stage_map = None
        ctrl._native_manual = True
        ctrl._alive = lambda: True
        ctrl._require_connection = lambda: None
        ctrl._own_health_hud_value = lambda: cvars["citadel_hud_hide_own_health"]
        ctrl._verify_game_ui_values = lambda vals: None

        def fake_req(cmd):
            parts = [p.strip() for p in cmd.split(";") if p.strip()]
            out = []
            for p in parts:
                toks = p.split()
                name = toks[0]
                if len(toks) > 1:
                    cvars[name] = float(toks[1])
                out.append(f"{name} = {cvars[name]}")
            return "\n".join(out)

        ctrl._request = fake_req

        # 1) Enabling HUD follows camera kind with Free=Broadcast shows Broadcast HUD
        #    while keeping citadel_hud_hide_own_health safely hidden (1.0) under native flight.
        hp_bcast = HudPresets(follows_camera_kind=True, free="broadcast", follow="clean")
        res = ctrl.sync_live_hud_preset("free", hp_bcast, hero_verified=False)
        self.assertEqual(res, "broadcast")
        self.assertEqual(cvars["citadel_hud_visible"], 1.0)
        self.assertEqual(cvars["citadel_hud_hide_own_health"], 1.0)
        self.assertEqual(cvars["r_drawviewmodel"], 0.0)
        self.assertEqual(ctrl._playback_restore.get("r_drawviewmodel"), 1.0)

        # 2) Switching to Follow=Clean hides HUD without overwriting saved originals.
        res2 = ctrl.sync_live_hud_preset("follow", hp_bcast, hero_verified=False)
        self.assertEqual(res2, "clean")
        self.assertEqual(cvars["citadel_hud_visible"], 0.0)
        self.assertEqual(ctrl._playback_restore.get("citadel_hud_visible"), 1.0)

        # 3) Toggling HUD follows camera kind OFF restores user originals cleanly.
        ctrl._native_manual = False
        ctrl._verify_health_hud_handoff = lambda: None
        ctrl.sync_live_hud_preset("free", hp_bcast.with_enabled(False), hero_verified=False)
        self.assertEqual(cvars["citadel_hud_visible"], 1.0)
        self.assertEqual(cvars["r_drawviewmodel"], 1.0)
        self.assertIsNone(ctrl._active_hud_preset)

    def test_prepare_pov_recording_applies_full_hud_on_color_and_clean_on_aux_plates(self):
        from types import SimpleNamespace
        from dolly.controller import Controller
        from dolly.hud_presets import HudPresets

        ctrl = Controller()
        cvars = {
            "citadel_hud_visible": 1.0,
            "citadel_hide_replay_hud": 0.0,
            "hud_free_cursor": 0.0,
            "citadel_hud_hide_own_health": 0.0,
            "r_drawviewmodel": 0.0,
        }
        bridge = SimpleNamespace(status=lambda: {"paused": True, "frame_count": 10, "tick": 500})
        ctrl._session = object()
        ctrl._demo = "match.dem"
        ctrl._stage_map = None
        ctrl._follow_active = True
        ctrl._game_ui_visible = False
        ctrl._alive = lambda: True
        ctrl._require_connection = lambda: None
        ctrl._require_recording_bridge = lambda _msg: bridge
        ctrl._require_demo = lambda **_kw: {"tick": 500}
        ctrl._wait_paused_native_view = lambda *_a, **_kw: None
        ctrl._own_health_hud_value = lambda: cvars["citadel_hud_hide_own_health"]
        ctrl._verify_health_hud_handoff = lambda: None
        ctrl._verify_game_ui_values = lambda vals: None

        def fake_req(cmd):
            parts = [p.strip() for p in cmd.split(";") if p.strip()]
            out = []
            for p in parts:
                toks = p.split()
                name = toks[0]
                if name == "demo_pause":
                    continue
                if len(toks) > 1:
                    cvars[name] = float(toks[1])
                out.append(f"{name} = {cvars[name]}")
            return "\n".join(out)

        ctrl._request = fake_req

        hp = HudPresets(follows_camera_kind=True, pov="pov_full")
        pov_proj = Project(
            name="Player POV",
            start_tick=500,
            hud_presets=hp,
            keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0), Keyframe(2.0, 0, 0, 0, 0, 0, 0)],
        )

        # Color plate keeps Full HUD visible with own-health & viewmodel enabled.
        ctrl.prepare_pov_recording(pov_proj, plate="color")
        self.assertEqual(cvars["citadel_hud_visible"], 1.0)
        self.assertEqual(cvars["citadel_hide_replay_hud"], 1.0)
        self.assertEqual(cvars["citadel_hud_hide_own_health"], 0.0)
        self.assertEqual(cvars["r_drawviewmodel"], 1.0)
        self.assertEqual(ctrl._active_hud_preset, "pov_full")
        # User's original HUD values remain safely preserved in _game_ui_restore.
        self.assertEqual(ctrl._game_ui_restore["citadel_hud_visible"], 1.0)
        self.assertEqual(ctrl._playback_restore["r_drawviewmodel"], 0.0)

        # Auxiliary plate (e.g., players matte) must force clean HUD even with POV=Full HUD.
        ctrl._pov_active = False
        ctrl.prepare_pov_recording(pov_proj, plate="players")
        self.assertEqual(cvars["citadel_hud_visible"], 0.0)
        self.assertEqual(cvars["citadel_hud_hide_own_health"], 1.0)
        self.assertEqual(cvars["r_drawviewmodel"], 0.0)
        self.assertEqual(ctrl._active_hud_preset, "clean")

        # When HUD follows camera mode is OFF, legacy hidden HUD behavior is preserved.
        ctrl._pov_active = False
        pov_proj_off = Project(
            name="Player POV",
            start_tick=500,
            hud_presets=hp.with_enabled(False),
            keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0), Keyframe(2.0, 0, 0, 0, 0, 0, 0)],
        )
        ctrl.prepare_pov_recording(pov_proj_off, plate="color")
        self.assertEqual(cvars["citadel_hud_visible"], 0.0)
        self.assertEqual(cvars["citadel_hud_hide_own_health"], 1.0)

    def test_attach_cycle_target_honors_direction_and_no_forced_picker(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch

        players = [
            {"handle": 10, "entity_index": 1, "model_path": "models/heroes_staging/atlas/atlas.vmdl"},
            {"handle": 20, "entity_index": 2, "model_path": "models/heroes_staging/haze/haze.vmdl"},
            {"handle": 30, "entity_index": 3, "model_path": "models/heroes_staging/bebop/bebop.vmdl"},
        ]
        k0 = Keyframe(time=0.0, x=0.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0,
                      source="attach", attach=AttachKey(handle=20, entity_id=2, model=players[1]["model_path"]))
        proj = Project(name="t", keyframes=[k0])
        committed = []
        status = SimpleNamespace(set=lambda msg: None)
        app = SimpleNamespace(
            busy=False, playing=False, project=proj, attach_roster={"players": players},
            status_text=status, camera_tree=None,
            _selection_index=lambda _t: 0,
            _shot_edit_ready=lambda: True,
            _commit_camera=lambda keys, _t: committed.append(keys[0].attach.handle),
            controller=SimpleNamespace(_native_bridge=lambda: None),
        )
        # Value -1 must cycle backward (index 1 -> 0, handle 10)
        editor_dispatch.dispatch(
            app, {"action": "attach_cycle_target", "value": -1.0, "pose": ()}, None, publish=lambda: None
        )
        self.assertEqual(committed[-1], 10)
        # Value +1 must cycle forward (index 1 -> 2, handle 30)
        editor_dispatch.dispatch(
            app, {"action": "attach_cycle_target", "value": 1.0, "pose": ()}, None, publish=lambda: None
        )
        self.assertEqual(committed[-1], 30)

    def test_bone_camera_attach_keeps_hud_clean_across_attach_detach_reattach(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch, gui
        from dolly.controller import Controller
        from dolly.follow_camera import FollowSettings, MODE_HERO_CHASE, MODE_PLAYER_VIEW
        from dolly.hud_presets import HudPresets
        from dolly.native_effects import model_token

        ctrl = Controller()
        cvars = {
            "citadel_hud_visible": 0.0,
            "citadel_hide_replay_hud": 1.0,
            "hud_free_cursor": 0.0,
            "citadel_hud_hide_own_health": 1.0,
            "r_drawviewmodel": 0.0,
        }
        ctrl._session = object()
        ctrl._demo = "match.dem"
        ctrl._stage_map = None
        ctrl._game_ui_visible = False
        ctrl._native_manual = True
        ctrl._alive = lambda: True
        ctrl._require_connection = lambda: None
        ctrl._own_health_hud_value = lambda: cvars["citadel_hud_hide_own_health"]
        ctrl._verify_health_hud_handoff = lambda: (_ for _ in ()).throw(RuntimeError("native active"))

        def fake_req(cmd):
            parts = [p.strip() for p in cmd.split(";") if p.strip()]
            out = []
            for p in parts:
                toks = p.split()
                name = toks[0]
                if len(toks) > 1:
                    cvars[name] = float(toks[1])
                out.append(f"{name} = {cvars[name]}")
            return "\n".join(out)

        ctrl._request = fake_req

        model_path = "models/heroes_staging/warden/warden.vmdl"
        k0 = Keyframe(
            time=0.0, x=0.0, y=0.0, z=0.0, pitch=0.0, yaw=0.0, roll=0.0, aspect_ratio=1.0,
            source="attach",
            attach=AttachKey(handle=100, entity_id=81, model=model_path, point="bone", bone="head"),
        )
        proj = Project(name="bone", keyframes=[k0], hud_presets=HudPresets())
        bridge = SimpleNamespace(_editor_attach_sequence=4)

        class Var:
            def __init__(self, v=""):
                self.v = v

            def set(self, v):
                self.v = v

            def get(self):
                return self.v

        app = SimpleNamespace(
            project=proj,
            controller=ctrl,
            preview_attach=False,
            _attach_snap_pending=True,
            _attach_snap_context={"project": proj, "index": 0, "key": k0, "bridge": bridge},
            _attach_snap_started=0.0,
            camera_tree=None,
            video_source=Var("Camera path"),
            status_text=Var(),
            playing=False,
            _selection_index=lambda _t: 0,
            _mark_dirty=lambda: None,
            _refresh_attach_card=lambda _k: None,
            _publish_editor=lambda: None,
            _submit=lambda _label, fn, *_a: fn(),
        )
        ctrl._native_bridge = lambda: bridge

        snap_result = {
            "valid": True,
            "sequence": 2,
            "config_sequence": 4,
            "handle": 100,
            "entity_index": 81,
            "model": model_token(model_path),
            "point": 2,
            "offset": (10.0, 20.0, 30.0, 0.0, 0.0, 0.0),
        }

        # 1) Attach via Bone Camera / Bone Picker snap: default HUD must stay hidden (No HUD).
        gui.DollyApp._attach_result_changed(app, snap_result)
        self.assertTrue(app.preview_attach)
        self.assertEqual(cvars["citadel_hud_visible"], 0.0)
        self.assertEqual(cvars["r_drawviewmodel"], 0.0)
        self.assertEqual(cvars["citadel_hud_hide_own_health"], 1.0)
        self.assertEqual(editor_dispatch._active_live_hud_kind(app), ("follow", False))

        # 2) Free camera with video_source="Player POV" (Follow off) must stay "free", not "pov".
        app.preview_attach = False
        app.video_source.set("Player POV")
        self.assertEqual(editor_dispatch._active_live_hud_kind(app), ("free", False))

        # 3) Hero Chase with video_source="Player POV" must stay "follow", not "pov".
        ctrl._follow_active = True
        ctrl._follow_settings = FollowSettings(mode=MODE_HERO_CHASE)
        self.assertEqual(editor_dispatch._active_live_hud_kind(app), ("follow", False))

        # 4) Player POV Follow maps to ("pov", True).
        ctrl._follow_settings = FollowSettings(mode=MODE_PLAYER_VIEW)
        self.assertEqual(editor_dispatch._active_live_hud_kind(app), ("pov", True))


if __name__ == "__main__":
    unittest.main()
