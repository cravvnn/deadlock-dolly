"""Integration tests for Wave D1 + C8-1 + Interactive Map Editing Python hubs."""
from __future__ import annotations

import copy
from dataclasses import replace
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from dolly import (
    cinema,
    edit_order,
    editor_dispatch,
    editor_publication,
    editor_session,
    editor_wire,
    film as film_mod,
    map_edits,
    native_bridge,
    object_model,
    path,
    phys_shake_wire,
    pov_smooth_wire,
    pov_smoothing,
    proj_follow_wire,
    vnmclip_repack,
    vpk_clip_events,
)
from dolly.shot_history import ShotHistory

ROOT = Path(__file__).resolve().parents[1]


class _FakeStatusText:
    def __init__(self) -> None:
        self.value = ""

    def set(self, text: str) -> None:
        self.value = str(text)

    def get(self) -> str:
        return self.value


def _make_bridge():
    buf = bytearray(native_bridge.MAPPING_BYTES)

    def _factory(_name, size):
        assert size == len(buf)
        return buf

    bridge = native_bridge.NativeBridge.create(
        mapping_factory=_factory,
        start_heartbeat=False,
        token="0123456789abcdef0123456789abcdef",
    )
    return bridge, buf


def _make_app(project: path.Project | None = None, bridge=None):
    proj = project if project is not None else path.Project(
        name="WaveD1Shot",
        keyframes=[
            path.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
            path.Keyframe(4.0, 200.0, 0.0, 64.0, 0.0, 45.0, 0.0),
        ],
    )
    history = ShotHistory(proj)
    status_text = _FakeStatusText()
    controller = SimpleNamespace(
        _stage_map="dl_midtown",
        _demo=None,
        status=lambda: {"game_running": True, "connected": True, "native_editor_active": True, "stage_map": "dl_midtown"},
        _native_bridge=lambda: bridge,
        set_native_weather=lambda *_a, **_kw: None,
    )
    app = SimpleNamespace(
        project=proj,
        shot_history=history,
        status_text=status_text,
        controller=controller,
        busy=False,
        dirty=False,
        closed=False,
        playing=False,
        camera_tree=None,
        _scene_selected=-1,
        _anim_playhead=0.0,
        _anim_playhead_epoch=0,
        _history_edit_group=None,
        _selection_index=lambda _tree: 0,
        _refresh_objects=lambda: None,
        _refresh_project=lambda: None,
    )

    def _mark_dirty():
        app.dirty = True
        app.shot_history.record(app.project, merge_key=getattr(app, "_history_edit_group", None))

    app._mark_dirty = _mark_dirty
    return app


class WaveD1ProjectSchemaTests(unittest.TestCase):
    def test_default_project_omits_v34_fields_and_preserves_legacy_version(self):
        proj = path.Project(
            name="LegacyShot",
            keyframes=[
                path.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
                path.Keyframe(2.0, 100.0, 0.0, 64.0, 0.0, 15.0, 0.0),
            ],
        )
        data = proj.to_dict()
        self.assertLess(data["version"], path.WAVE_D1_FORMAT_VERSION)
        for key in ("pov_smoothing", "physical_shake", "proj_follow_v2", "map_edits"):
            self.assertNotIn(key, data)

        reloaded = path.Project.from_dict(data)
        self.assertEqual(reloaded.pov_smoothing, pov_smooth_wire.POV_SMOOTH_DEFAULT)
        self.assertEqual(reloaded.physical_shake, phys_shake_wire.PHYSICAL_SHAKE_DEFAULT)
        self.assertEqual(reloaded.proj_follow_v2, proj_follow_wire.PROJ_FOLLOW_V2_DEFAULT)
        self.assertEqual(reloaded.map_edits, map_edits.MAP_EDITS_DEFAULT)

    def test_v34_save_reload_round_trip_all_fields(self):
        pov_cfg = pov_smooth_wire.PovSmoothConfig(
            enabled=True,
            shot_lock=True,
            target_slot=3,
            amount=0.72,
            lookahead_ms=165.0,
            small_jitter=0.65,
            flick_guard=0.75,
            shot_strength=0.9,
            steps=0.35,
            landing=0.45,
            lean=0.25,
            limit_deg=20.0,
        )
        shake_cfg = phys_shake_wire.PhysicalShakeConfig(
            enabled=True,
            match_fov=False,
            physical_mode=True,
            apply_mask=phys_shake_wire.APPLY_PATHS | phys_shake_wire.APPLY_FREECAM,
            amount=1.25,
            sway=0.8,
            hands=0.6,
            breathing=0.45,
            steps=0.3,
            roll=0.5,
            weight_kg=3.4,
            momentum=0.6,
            seed=42,
            knocks=(
                phys_shake_wire.Knock(time=1.25, strength=1.5, duration=0.5, kind="jolt", seed=9),
                phys_shake_wire.Knock(time=2.5, strength=0.8, duration=0.35, kind="push", seed=17),
            ),
        )
        proj_v2 = proj_follow_wire.ProjFollowV2Settings(
            slot_mask=proj_follow_wire.SLOT_1 | proj_follow_wire.SLOT_4,
            blend_in_s=0.35,
            blend_out_s=0.45,
            hold_s=0.8,
            particle_fallback=False,
            attach_aiming=True,
            aiming_zoom_game=False,
            aiming_fov=52.0,
            aiming_offset=(12.0, -4.5, 3.0),
            aiming_rotate=(-1.5, 2.0, 0.5),
            aiming_blend_s=0.22,
            aiming_hold_s=0.15,
            invert_map=True,
        )
        me_state = map_edits.MapEditsState(map_name="dl_midtown", invert_map=True)
        me_state = me_state.select_or_touch((100.0, 200.0, 32.0), (64.0, 64.0, 128.0), label="Pillar")
        uid1 = me_state.selected_uid
        me_state = me_state.set_hidden(uid1, True)
        me_state = me_state.select_or_touch((-150.0, 50.0, 16.0), (32.0, 32.0, 48.0), label="Crate")
        uid2 = me_state.selected_uid
        me_state = me_state.transform_piece(uid2, (-120.0, 75.0, 40.0), (0.0, 35.0, 0.0), 1.4)
        me_state = me_state.toggle_lamp_mute((40.0, -80.0, 256.0), 320.0, label="LampA")
        # Add an untouched temporary row that must be excluded on save.
        me_state = me_state.select_or_touch((500.0, 500.0, 0.0), (32.0, 32.0, 32.0), label="Temp")

        proj = path.Project(
            name="WaveD1Full",
            keyframes=[
                path.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
                path.Keyframe(3.0, 300.0, 100.0, 80.0, -5.0, 60.0, 0.0),
            ],
            pov_smoothing=pov_cfg,
            physical_shake=shake_cfg,
            proj_follow_v2=proj_v2,
            map_edits=me_state,
        )
        with tempfile.TemporaryDirectory() as tmp:
            shot_file = Path(tmp) / "wave_d1.dolly.json"
            proj.save(shot_file)
            loaded, version = path.Project.load_versioned(shot_file)

        self.assertEqual(version, path.WAVE_D1_FORMAT_VERSION)
        self.assertEqual(version, 34)
        self.assertEqual(loaded.pov_smoothing, pov_cfg)
        self.assertEqual(loaded.physical_shake, shake_cfg)
        self.assertEqual(loaded.proj_follow_v2, proj_v2)
        self.assertEqual(loaded.map_edits.map_name, "dl_midtown")
        self.assertTrue(loaded.map_edits.invert_map)
        self.assertEqual(len(loaded.map_edits.rows), 3)
        self.assertTrue(loaded.map_edits.find_by_uid(uid1).hidden)
        self.assertTrue(loaded.map_edits.find_by_uid(uid2).transformed)
        self.assertEqual(len([r for r in loaded.map_edits.rows if r.is_lamp and r.hidden]), 1)

    def test_v34_fields_rejected_in_older_schema_version(self):
        proj = path.Project(
            name="BadVersion",
            keyframes=[path.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0)],
            pov_smoothing=pov_smooth_wire.PovSmoothConfig(enabled=True, amount=0.5),
        )
        data = proj.to_dict()
        self.assertEqual(data["version"], 34)
        older = dict(data, version=33)
        with self.assertRaises(ValueError):
            path.Project.from_dict(older)


class WaveD1WirePublicationTests(unittest.TestCase):
    def test_publish_all_four_wire_blocks_and_unpack_from_shm(self):
        bridge, buf = _make_bridge()
        self.addCleanup(bridge.close)

        me_state = map_edits.MapEditsState(map_name="dl_midtown", invert_map=True)
        me_state = me_state.select_or_touch((10.0, 20.0, 30.0), (40.0, 40.0, 40.0), label="Box")
        me_state = me_state.set_hidden(me_state.selected_uid, True)
        proj = path.Project(
            name="WirePub",
            pov_smoothing=pov_smooth_wire.PovSmoothConfig(enabled=True, amount=0.6, lookahead_ms=140.0),
            physical_shake=phys_shake_wire.physical_recipe("handheld"),
            proj_follow_v2=proj_follow_wire.ProjFollowV2Settings(
                slot_mask=proj_follow_wire.SLOT_2 | proj_follow_wire.SLOT_3,
                attach_aiming=True,
                aiming_fov=55.0,
                invert_map=True,
            ),
            map_edits=me_state,
        )
        app = _make_app(proj, bridge=bridge)

        seqs = editor_publication.publish_all(app, bridge=bridge, force=True)
        for key in ("phys_shake", "pov_smooth", "proj_follow_v2", "map_edits"):
            self.assertGreater(seqs[key], 0)
            self.assertEqual(seqs[key] % 2, 0)

        # Verify each wire block directly from shared memory offsets.
        raw_pshk = bytes(buf[phys_shake_wire.OFFSET:phys_shake_wire.OFFSET + phys_shake_wire.WIRE_BYTES])
        dec_pshk = phys_shake_wire.unpack(raw_pshk)
        self.assertTrue(dec_pshk.enabled and dec_pshk.physical_mode)
        self.assertAlmostEqual(dec_pshk.amount, 1.0, places=5)

        raw_pov = bytes(buf[pov_smooth_wire.OFFSET:pov_smooth_wire.OFFSET + pov_smooth_wire.WIRE_BYTES])
        dec_pov = pov_smooth_wire.unpack(raw_pov)
        self.assertTrue(dec_pov.enabled)
        self.assertAlmostEqual(dec_pov.amount, 0.6, places=5)
        self.assertAlmostEqual(dec_pov.lookahead_ms, 140.0, places=4)

        raw_prj = bytes(buf[proj_follow_wire.OFFSET:proj_follow_wire.OFFSET + proj_follow_wire.WIRE_SIZE])
        dec_prj = proj_follow_wire.unpack_proj_follow_v2(raw_prj)["settings"]
        self.assertEqual(dec_prj.slot_mask, proj_follow_wire.SLOT_2 | proj_follow_wire.SLOT_3)
        self.assertTrue(dec_prj.attach_aiming and dec_prj.invert_map)
        self.assertAlmostEqual(dec_prj.aiming_fov, 55.0, places=4)

        raw_map = bytes(buf[map_edits.OFFSET:map_edits.OFFSET + map_edits.WIRE_SIZE])
        dec_map = map_edits.unpack_map_edit_wire(raw_map)
        self.assertTrue(dec_map["state"].invert_map)
        self.assertEqual(len(dec_map["state"].rows), 1)
        self.assertTrue(dec_map["state"].rows[0].hidden)
        self.assertEqual(dec_map["map_hash"], map_edits.hash_map_name("dl_midtown"))

        # Deduplication skips unchanged publishes unless forced.
        self.assertEqual(editor_publication.publish_phys_shake(app, bridge=bridge), 0)
        self.assertEqual(editor_publication.publish_pov_smooth(app, bridge=bridge), 0)
        self.assertEqual(editor_publication.publish_proj_follow_v2(app, bridge=bridge), 0)
        self.assertEqual(editor_publication.publish_map_edits(app, bridge=bridge), 0)

        # Generic publish_wire_block rejects out-of-bounds slices.
        with self.assertRaises(ValueError):
            bridge.publish_wire_block(native_bridge.MAPPING_BYTES - 4, b"\x00" * 16, "_test_seq")

    def test_pov_smooth_sidecar_extraction_and_republish(self):
        bridge, buf = _make_bridge()
        self.addCleanup(bridge.close)

        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "match.dem"
            demo.write_bytes(b"PBDEMS2\x00" + b"\x00" * 64)
            app = _make_app(
                path.Project(
                    name="PovReplay",
                    pov_smoothing=pov_smooth_wire.PovSmoothConfig(enabled=True, amount=0.75, lookahead_ms=140.0),
                ),
                bridge=bridge,
            )
            app.controller._stage_map = None
            app.controller._demo = str(demo)

            samples = tuple(
                pov_smoothing.RawViewSample(tick=100 + i, pitch=float(i % 4), yaw=float(i * 1.5), roll=0.0)
                for i in range(24)
            )
            fake_bundle = pov_smoothing.ViewBundle(
                tick_rate=64.0,
                first_tick=100,
                last_tick=123,
                tracks={
                    2: pov_smoothing.PlayerViewTrack(
                        slot=2, pawn_index=2, tick_rate=64.0, first_tick=100, last_tick=123, samples=samples,
                    )
                },
            )
            with mock.patch("dolly.pov_smoothing.extract_views", return_value=fake_bundle) as m_extract:
                ok = editor_publication.trigger_pov_smooth_sidecar(app, bridge=bridge, synchronous=True)
                self.assertTrue(ok)
                self.assertEqual(m_extract.call_count, 1)

            raw_pov = bytes(buf[pov_smooth_wire.OFFSET:pov_smooth_wire.OFFSET + pov_smooth_wire.WIRE_BYTES])
            dec_pov = pov_smooth_wire.unpack(raw_pov)
            self.assertTrue(dec_pov.enabled)
            self.assertTrue(dec_pov.lookahead_ready)
            self.assertTrue(dec_pov.use_sidecar)
            self.assertEqual(dec_pov.sample_count, 24)
            self.assertEqual(dec_pov.sidecar_token, bridge.token[:31])
            self.assertGreaterEqual(dec_pov.curve_generation, 1)

            # Turning off POV smoothing closes the sidecar and clears lookahead flags.
            app.project.pov_smoothing = replace(app.project.pov_smoothing, enabled=False)
            editor_publication.publish_pov_smooth(app, bridge=bridge, force=True)
            raw_off = bytes(buf[pov_smooth_wire.OFFSET:pov_smooth_wire.OFFSET + pov_smooth_wire.WIRE_BYTES])
            dec_off = pov_smooth_wire.unpack(raw_off)
            self.assertFalse(dec_off.enabled)
            self.assertFalse(dec_off.lookahead_ready)
            self.assertFalse(dec_off.use_sidecar)


class WaveD1ActionDispatchTests(unittest.TestCase):
    def test_action_279_set_pov_smoothing(self):
        bridge, buf = _make_bridge()
        self.addCleanup(bridge.close)
        app = _make_app(bridge=bridge)
        published = []

        editor_dispatch.dispatch(
            app,
            {"action": "set_pov_smoothing", "value": float(pov_smooth_wire.OP_SET_CORE),
             "pose": [1.0, 0.8, 160.0, 1.0, 0.85, 22.0, 0.0]},
            bridge,
            publish=lambda: published.append(True),
        )
        self.assertTrue(app.project.pov_smoothing.enabled)
        self.assertAlmostEqual(app.project.pov_smoothing.amount, 0.8, places=5)
        self.assertAlmostEqual(app.project.pov_smoothing.lookahead_ms, 160.0, places=4)

        editor_dispatch.dispatch(
            app,
            {"action": "set_pov_smoothing", "value": float(pov_smooth_wire.OP_SET_FINE),
             "pose": [0.7, 0.65, 0.3, 0.4, 0.25, 0.0, 0.0]},
            bridge,
            publish=lambda: published.append(True),
        )
        self.assertAlmostEqual(app.project.pov_smoothing.lean, 0.25, places=5)

        raw = bytes(buf[pov_smooth_wire.OFFSET:pov_smooth_wire.OFFSET + pov_smooth_wire.WIRE_BYTES])
        dec = pov_smooth_wire.unpack(raw)
        self.assertTrue(dec.enabled)
        self.assertAlmostEqual(dec.lean, 0.25, places=5)

        editor_dispatch.dispatch(
            app,
            {"action": "set_pov_smoothing", "value": float(pov_smooth_wire.OP_RESET),
             "pose": [0.0] * 7},
            bridge,
            publish=lambda: published.append(True),
        )
        self.assertEqual(app.project.pov_smoothing, pov_smooth_wire.POV_SMOOTH_DEFAULT)

    def test_action_280_set_physical_shake_and_legacy_sync(self):
        bridge, buf = _make_bridge()
        self.addCleanup(bridge.close)
        app = _make_app(bridge=bridge)

        # Apply recipe 1 (handheld) via Action 280 -> syncs legacy cinema.shake_preset.
        editor_dispatch.dispatch(
            app,
            {"action": "set_physical_shake", "value": float(phys_shake_wire.OP_APPLY_RECIPE),
             "pose": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge,
            publish=lambda: None,
        )
        self.assertTrue(app.project.physical_shake.enabled)
        self.assertEqual(app.project.cinema.shake_preset, "handheld")

        # Add a knock via Action 280.
        editor_dispatch.dispatch(
            app,
            {"action": "set_physical_shake", "value": float(phys_shake_wire.OP_ADD_KNOCK),
             "pose": [1.5, 2.0, 1.8, 0.4, 7.0, 0.0, 0.0]},
            bridge,
            publish=lambda: None,
        )
        self.assertEqual(len(app.project.physical_shake.knocks), 1)
        self.assertEqual(app.project.physical_shake.knocks[0].kind, "jolt")

        raw = bytes(buf[phys_shake_wire.OFFSET:phys_shake_wire.OFFSET + phys_shake_wire.WIRE_BYTES])
        dec = phys_shake_wire.unpack(raw)
        self.assertEqual(len(dec.knocks), 1)
        self.assertAlmostEqual(dec.knocks[0].time, 1.5, places=4)

        # Legacy Action 191 (set_camera_shake) remains compatible and syncs physical_shake.
        editor_dispatch.dispatch(
            app,
            {"action": "set_camera_shake", "value": 4.0, "pose": [1.75, 1.2, 55.0, 0.0, 0.0, 0.0, 0.0]},
            bridge,
            publish=lambda: None,
        )
        self.assertEqual(app.project.cinema.shake_preset, "impact")
        self.assertTrue(app.project.physical_shake.enabled)
        self.assertAlmostEqual(app.project.physical_shake.amount, 1.75, places=4)
        self.assertEqual(app.project.physical_shake.seed, 55)
        self.assertEqual(len(app.project.physical_shake.knocks), 1)

    def test_action_281_set_projectile_follow_v2_and_invert_map_sync(self):
        bridge, buf = _make_bridge()
        self.addCleanup(bridge.close)
        app = _make_app(bridge=bridge)

        editor_dispatch.dispatch(
            app,
            {"action": "set_projectile_follow_v2",
             "value": float(proj_follow_wire.OP_SET_SLOTS_AND_TIMING),
             "pose": [float(proj_follow_wire.SLOT_1 | proj_follow_wire.SLOT_3), 0.3, 0.4, 0.75, 0.0, 0.0, 0.0]},
            bridge,
            publish=lambda: None,
        )
        self.assertEqual(app.project.proj_follow_v2.slot_mask, proj_follow_wire.SLOT_1 | proj_follow_wire.SLOT_3)
        self.assertFalse(app.project.proj_follow_v2.particle_fallback)

        editor_dispatch.dispatch(
            app,
            {"action": "set_projectile_follow_v2",
             "value": float(proj_follow_wire.OP_SET_AIMING),
             "pose": [1.0, 10.0, -5.0, 2.0, 48.0, 0.0, 0.25]},
            bridge,
            publish=lambda: None,
        )
        self.assertTrue(app.project.proj_follow_v2.attach_aiming)
        self.assertEqual(app.project.proj_follow_v2.aiming_offset, (10.0, -5.0, 2.0))

        editor_dispatch.dispatch(
            app,
            {"action": "set_projectile_follow_v2",
             "value": float(proj_follow_wire.OP_SET_AIMING_ROT),
             "pose": [1.0, -2.5, 0.5, 0.3, 0.0, 0.0, 0.0]},
            bridge,
            publish=lambda: None,
        )
        self.assertEqual(app.project.proj_follow_v2.aiming_rotate, (1.0, -2.5, 0.5))

        editor_dispatch.dispatch(
            app,
            {"action": "set_projectile_follow_v2",
             "value": float(proj_follow_wire.OP_SET_INVERT_MAP),
             "pose": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge,
            publish=lambda: None,
        )
        self.assertTrue(app.project.proj_follow_v2.invert_map)
        self.assertTrue(app.project.map_edits.invert_map)

        dec_prj = proj_follow_wire.unpack_proj_follow_v2(
            buf[proj_follow_wire.OFFSET:proj_follow_wire.OFFSET + proj_follow_wire.WIRE_SIZE]
        )["settings"]
        dec_map = map_edits.unpack_map_edit_wire(
            buf[map_edits.OFFSET:map_edits.OFFSET + map_edits.WIRE_SIZE]
        )["state"]
        self.assertTrue(dec_prj.invert_map)
        self.assertTrue(dec_map.invert_map)

    def test_action_282_map_edit_all_ten_ops(self):
        bridge, buf = _make_bridge()
        self.addCleanup(bridge.close)
        app = _make_app(bridge=bridge)

        # Op 0 & 1: pick mode toggles (mutually exclusive).
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_TOGGLE_PIECE_PICK),
             "pose": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertTrue(app.project.map_edits.piece_pick_mode)
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_TOGGLE_LAMP_PICK),
             "pose": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertTrue(app.project.map_edits.lamp_pick_mode)
        self.assertFalse(app.project.map_edits.piece_pick_mode)

        # Op 2: select_or_touch piece 1.
        key1 = map_edits.make_piece_key("piece", (100.0, 200.0, 32.0), (64.0, 64.0, 64.0))
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_SELECT_OR_TOUCH),
             "pose": [float(key1 & 0xFFFFFFFF), float((key1 >> 32) & 0xFFFFFFFF), 0.0,
                      100.0, 200.0, 32.0, 64.0]},
            bridge, publish=lambda: None,
        )
        uid1 = app.project.map_edits.selected_uid
        self.assertGreater(uid1, 0)

        # Op 3: set_hidden.
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_SET_HIDDEN),
             "pose": [float(uid1), 1.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertTrue(app.project.map_edits.find_by_uid(uid1).hidden)

        # Op 4: transform.
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float((uid1 << 16) | map_edits.OP_TRANSFORM),
             "pose": [150.0, 220.0, 64.0, 0.0, 45.0, 0.0, 1.5]},
            bridge, publish=lambda: None,
        )
        row1 = app.project.map_edits.find_by_uid(uid1)
        self.assertTrue(row1.transformed)
        self.assertEqual(row1.pos, (150.0, 220.0, 64.0))
        self.assertAlmostEqual(row1.scale, 1.5)

        # Op 7: toggle_lamp_mute.
        lkey = map_edits.make_piece_key("lamp", (-50.0, 80.0, 240.0), (256.0, 256.0, 256.0))
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_TOGGLE_LAMP_MUTE),
             "pose": [float(lkey & 0xFFFFFFFF), float((lkey >> 32) & 0xFFFFFFFF),
                      -50.0, 80.0, 240.0, 256.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(len([r for r in app.project.map_edits.rows if r.is_lamp and r.hidden]), 1)

        # Op 9: select_uid.
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_SELECT_UID),
             "pose": [float(uid1), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(app.project.map_edits.selected_uid, uid1)

        # Verify wire block reflects both piece and lamp.
        dec = map_edits.unpack_map_edit_wire(buf[map_edits.OFFSET:map_edits.OFFSET + map_edits.WIRE_SIZE])
        self.assertEqual(len(dec["state"].rows), 2)

        # Op 5: reset_one removes piece 1 while keeping lamp.
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_RESET_ONE),
             "pose": [float(uid1), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertIsNone(app.project.map_edits.find_by_uid(uid1))
        self.assertEqual(len(app.project.map_edits.rows), 1)

        # Add another piece then test Op 6 (restore_all_pieces) & Op 8 (restore_all_lamps).
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_SELECT_OR_TOUCH),
             "pose": [0.0, 0.0, 0.0, 10.0, 20.0, 30.0, 32.0]},
            bridge, publish=lambda: None,
        )
        uid2 = app.project.map_edits.selected_uid
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_SET_HIDDEN),
             "pose": [float(uid2), 1.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_RESTORE_ALL_PIECES),
             "pose": [0.0] * 7},
            bridge, publish=lambda: None,
        )
        self.assertEqual([r.kind for r in app.project.map_edits.rows], ["lamp"])
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_RESTORE_ALL_LAMPS),
             "pose": [0.0] * 7},
            bridge, publish=lambda: None,
        )
        self.assertEqual(app.project.map_edits.rows, ())

    def test_action_283_export_vnmclip_mod_runs_off_ui_thread(self):
        bridge, _buf = _make_bridge()
        self.addCleanup(bridge.close)
        hero = object_model.PlacedObject(
            uid=7,
            library_id="hero_haze",
            model="models/heroes_staging/haze/haze.vmdl_c",
            name="Haze",
            position=[0.0, 0.0, 0.0],
        )
        proj = path.Project(
            name="HazeAnim",
            objects=[hero],
            anim_timeline={
                "duration_s": 5.0,
                "loop": True,
                "clips": [{
                    "uid": 7,
                    "clip_id": 12345,
                    "path": "models/heroes_staging/haze/haze_idle.vnmclip_c",
                    "start_s": 0.0,
                    "duration_s": 2.0,
                    "trim_in_s": 0.0,
                    "speed": 1.0,
                    "loop": True,
                    "in_place": False,
                }],
            },
        )
        app = _make_app(proj, bridge=bridge)
        app.game_path = SimpleNamespace(get=lambda: "C:/Deadlock")
        fake_report = vnmclip_repack.RepackReport(
            donor_clip_path="models/heroes_staging/haze/haze_idle.vnmclip_c",
            output_vpk_path="C:/tmp/haze_idle_dir.vpk",
            frame_count=61,
            duration_s=2.0,
            effective_fps=30.0,
            track_count=48,
            event_count=2,
            max_rotation_error_deg=0.0142,
            max_translation_error=0.0005,
            vpk_entries=("models/heroes_staging/haze/haze_idle.vnmclip_c",),
            passed=True,
        )
        with mock.patch("dolly.vnmclip_repack.export_stage_animation_mod", return_value=fake_report) as m_export:
            editor_dispatch.dispatch(
                app,
                {
                    "action": "export_vnmclip_mod",
                    "value": 7.0,
                    "pose": [0.0] * 7,
                    "output_vpk_path": "C:/tmp/haze_idle_dir.vpk",
                },
                bridge,
                publish=lambda: None,
            )
            worker = getattr(app, "_vnmclip_export_thread", None)
            self.assertIsNotNone(worker)
            worker.join(timeout=5.0)
            self.assertFalse(worker.is_alive())
            m_export.assert_called_once()
            args, kwargs = m_export.call_args
            self.assertEqual(args[1], 7)
            self.assertEqual(args[2], "models/heroes_staging/haze/haze_idle.vnmclip_c")
            self.assertEqual(kwargs["game_root"], "C:/Deadlock")

        self.assertIs(app._last_vnmclip_report, fake_report)
        self.assertIn("0.0142 deg", app.status_text.get())
        self.assertIn(".vnmskel_c excluded", app.status_text.get())

    def test_action_284_unified_timeline_history_across_five_domains(self):
        bridge, buf = _make_bridge()
        self.addCleanup(bridge.close)
        from dolly import object_picker as picks
        proj = picks.place_stock_prop(
            path.Project(
                name="UnifiedShot",
                keyframes=[
                    path.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
                    path.Keyframe(4.0, 200.0, 0.0, 64.0, 0.0, 45.0, 0.0),
                ],
            ),
            "models/heroes_staging/haze/haze.vmdl_c",
            [0.0, 0.0, 0.0],
            name="Haze",
        )
        proj.anim_timeline = {
            "duration_s": 10.0,
            "loop": True,
            "moves": [{"uid": proj.objects[0].uid, "time_s": 0.0, "position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0}],
        }
        app = _make_app(proj, bridge=bridge)
        app.active_film = film_mod.Film(name="TestFilm")
        with tempfile.TemporaryDirectory() as tmp:
            shot_file = Path(tmp) / "shot_a.dolly.json"
            proj.save(shot_file)
            app.file_path = shot_file

            # Step 1 (camera): physical shake recipe.
            editor_dispatch.dispatch(
                app,
                {"action": "set_physical_shake", "value": float(phys_shake_wire.OP_APPLY_RECIPE),
                 "pose": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
                bridge, publish=lambda: None,
            )

            # Step 2 (grouped: anim + stage + map + film).
            editor_dispatch.dispatch(
                app, {"action": "unified_timeline_history", "value": 2.0, "pose": [0.0] * 7},
                bridge, publish=lambda: None,
            )
            # Anim edit: timeline duration.
            editor_dispatch.dispatch(
                app, {"action": "scene_anim_timeline", "value": 0.0, "pose": [0.0, 22.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
                bridge, publish=lambda: None,
            )
            # Stage edit: transform hero.
            editor_dispatch.dispatch(
                app, {"action": "scene_sandbox_transform", "value": 0.0, "pose": [50.0, 60.0, 70.0, 0.0, 90.0, 0.0, 1.0]},
                bridge, publish=lambda: None,
            )
            # Map edit: mute a lamp.
            editor_dispatch.dispatch(
                app,
                {"action": "map_edit_action", "value": float(map_edits.OP_TOGGLE_LAMP_MUTE),
                 "pose": [0.0, 0.0, 12.0, 34.0, 200.0, 256.0, 0.0]},
                bridge, publish=lambda: None,
            )
            # Film edit: add current shot.
            editor_dispatch.dispatch(
                app,
                {"action": "film_strip_action", "value": float(editor_wire.FILM_OP_ADD_CURRENT),
                 "pose": [0.0] * 7},
                bridge, publish=lambda: None,
            )
            editor_dispatch.dispatch(
                app, {"action": "unified_timeline_history", "value": 3.0, "pose": [0.0] * 7},
                bridge, publish=lambda: None,
            )

            self.assertTrue(app.project.physical_shake.enabled)
            self.assertAlmostEqual(app.project.anim_timeline["duration_s"], 22.0, places=3)
            self.assertEqual(app.project.objects[0].position, [50.0, 60.0, 70.0])
            self.assertEqual(len(app.project.map_edits.rows), 1)
            self.assertEqual(len(app.active_film.shots), 1)

            # One unified undo unwinds the entire grouped transaction (anim + stage + map + film) atomically!
            editor_dispatch.dispatch(
                app, {"action": "unified_timeline_history", "value": 0.0, "pose": [0.0] * 7},
                bridge, publish=lambda: None,
            )
            self.assertAlmostEqual(app.project.anim_timeline["duration_s"], 10.0, places=3)
            self.assertEqual(app.project.objects[0].position, [0.0, 0.0, 0.0])
            self.assertEqual(app.project.map_edits.rows, ())
            self.assertEqual(len(app.active_film.shots), 0)
            # Camera step 1 is still intact!
            self.assertTrue(app.project.physical_shake.enabled)

            # Second unified undo unwinds step 1 (camera)!
            editor_dispatch.dispatch(
                app, {"action": "unified_timeline_history", "value": 0.0, "pose": [0.0] * 7},
                bridge, publish=lambda: None,
            )
            self.assertFalse(app.project.physical_shake.enabled)

            # Redo 1 -> restores camera step.
            editor_dispatch.dispatch(
                app, {"action": "unified_timeline_history", "value": 1.0, "pose": [0.0] * 7},
                bridge, publish=lambda: None,
            )
            self.assertTrue(app.project.physical_shake.enabled)

            # Redo 2 -> replays entire grouped transaction atomically!
            editor_dispatch.dispatch(
                app, {"action": "unified_timeline_history", "value": 1.0, "pose": [0.0] * 7},
                bridge, publish=lambda: None,
            )
            self.assertAlmostEqual(app.project.anim_timeline["duration_s"], 22.0, places=3)
            self.assertEqual(app.project.objects[0].position, [50.0, 60.0, 70.0])
            self.assertEqual(len(app.project.map_edits.rows), 1)
            self.assertEqual(len(app.active_film.shots), 1)
            # DLYMAP01 was republished on redo.
            dec_map = map_edits.unpack_map_edit_wire(
                buf[map_edits.OFFSET:map_edits.OFFSET + map_edits.WIRE_SIZE]
            )
            self.assertEqual(len(dec_map["state"].rows), 1)


class StageClipEventsAndToolingTests(unittest.TestCase):
    def test_evaluate_stage_clip_events_bodygroup_and_cloth(self):
        hero = object_model.PlacedObject(
            uid=5,
            library_id="hero_haze",
            model="models/heroes_staging/haze/haze.vmdl_c",
            name="Haze",
        )
        proj = path.Project(
            name="ClipEvShot",
            objects=[hero],
            anim_timeline={
                "duration_s": 4.0,
                "loop": True,
                "clips": [{
                    "uid": 5,
                    "clip_id": 77,
                    "path": "models/heroes_staging/haze/haze_cast.vnmclip_c",
                    "start_s": 1.0,
                    "duration_s": 2.0,
                    "trim_in_s": 0.0,
                    "speed": 1.0,
                    "loop": False,
                    "in_place": False,
                }],
            },
        )
        app = _make_app(proj)
        fake_events = vpk_clip_events.ClipEvents(
            duration_s=2.0,
            body_groups=(vpk_clip_events.BodyGroupEvent(0.5, 1.0, "weapon", 2, "knives"),),
            cloth=(vpk_clip_events.ClothEvent(0.25, 1.0, enabled=False, stiffness=2.0, damping=1.5),),
        )
        fake_archive = object()
        with mock.patch("dolly.vpk_clip_events.read_clip_events", return_value=fake_events):
            # Timeline t=1.75 -> clip_t=0.75 (inside both bodygroup & cloth spans).
            st = editor_dispatch.evaluate_stage_clip_events(app, 5, 1.75, archive=fake_archive)
            self.assertEqual(st.body_groups, {"weapon": 2})
            self.assertEqual(st.body_group_choices, {"weapon": "knives"})
            self.assertFalse(st.cloth_enabled)
            self.assertAlmostEqual(st.cloth_stiffness_scale, 2.0, places=4)
            # Timeline t=0.25 -> before clip starts -> empty state.
            st_before = editor_dispatch.evaluate_stage_clip_events(app, 5, 0.25, archive=fake_archive)
            self.assertEqual(st_before.body_groups, {})
            self.assertIsNone(st_before.cloth_enabled)

    def test_check_tla_registers_three_new_models_and_mutants(self):
        tools_dir = str(ROOT / "tools")
        if tools_dir not in sys.path:
            sys.path.insert(0, tools_dir)
        import check_tla

        new_cfgs = ("MapPieceEdit.cfg", "UnifiedEditUndo.cfg", "VnmClipRepack.cfg")
        targets = {p.name for p in check_tla._default_targets(ROOT)}
        for cfg in new_cfgs:
            self.assertIn(cfg, check_tla.REQUIRED)
            self.assertIn(cfg, targets)
        configs, mutants = check_tla.discovered_models(ROOT)
        for stem in ("MapPieceEdit", "UnifiedEditUndo", "VnmClipRepack"):
            self.assertIn(f"tools/tla/{stem}.cfg", configs)
            self.assertGreaterEqual(mutants.get(f"tools/tla/{stem}.tla", 0), 4)

    def test_action_and_format_version_constants(self):
        from dolly import editor_actions
        self.assertEqual(editor_wire.LAST_ACTION, 284)
        self.assertEqual(path.WAVE_D1_FORMAT_VERSION, 34)
        self.assertGreaterEqual(path.LATEST_FORMAT_VERSION, 34)
        names = editor_actions.ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(len(names), 285)
        self.assertEqual(names[279], "set_pov_smoothing")
        self.assertEqual(names[280], "set_physical_shake")
        self.assertEqual(names[281], "set_projectile_follow_v2")
        self.assertEqual(names[282], "map_edit_action")
        self.assertEqual(names[283], "export_vnmclip_mod")
        self.assertEqual(names[284], "unified_timeline_history")

    def test_desktop_export_animation_mod_reports_error_and_skeleton_exclusion(self):
        from dolly import gui
        fake_status = _FakeStatusText()
        fake_anim_status = _FakeStatusText()
        logs = []
        hero = object_model.PlacedObject(
            uid=3,
            library_id="hero_haze",
            model="models/heroes_staging/haze/haze.vmdl_c",
            name="Haze",
        )
        proj = path.Project(name="DesktopMod", objects=[hero])

        fake_app = SimpleNamespace(
            busy=False,
            project=proj,
            game_path=SimpleNamespace(get=lambda: "C:/Deadlock"),
            app_settings=SimpleNamespace(game_path="C:/Deadlock"),
            status_text=fake_status,
            anim_mod_status_text=fake_anim_status,
            _snapshot=lambda: copy.deepcopy(proj),
            _log=lambda m: logs.append(m),
            _anim_mod_status=lambda m: (fake_status.set(m), fake_anim_status.set(m)),
            _submit=lambda _lbl, work, done: done(work()),
        )
        fake_report = vnmclip_repack.RepackReport(
            donor_clip_path="models/heroes_staging/haze/haze_run.vnmclip_c",
            output_vpk_path="C:/out/haze_run_dir.vpk",
            frame_count=31,
            duration_s=1.0,
            effective_fps=30.0,
            track_count=42,
            event_count=1,
            max_rotation_error_deg=0.0115,
            max_translation_error=0.0002,
            vpk_entries=("models/heroes_staging/haze/haze_run.vnmclip_c",),
            passed=True,
        )
        with mock.patch("dolly.vnmclip_repack.export_stage_animation_mod", return_value=fake_report):
            ok = gui.DollyApp.export_animation_mod(
                fake_app,
                hero_uid=3,
                donor_clip_path="models/heroes_staging/haze/haze_run.vnmclip_c",
                destination="C:/out/haze_run_dir.vpk",
            )
        self.assertTrue(ok)
        self.assertIn("0.0115 deg", fake_status.get())
        self.assertIn(".vnmskel_c excluded (verified)", fake_status.get())
        self.assertEqual(len(logs), 1)

    def test_red_team_pack_size3_pov_slot_isolation_and_invert_map_sync(self):
        bridge, _buf = _make_bridge()
        self.addCleanup(bridge.close)
        app = _make_app(bridge=bridge)

        # 1) Action 282 OP_SELECT_OR_TOUCH unpacks 48-bit packed (sx, sy, sz) from pose[6].
        packed_sz = float(120 + 240 * 65536 + 360 * 4294967296)
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": float(map_edits.OP_SELECT_OR_TOUCH),
             "pose": [11.0, 22.0, float(map_edits.KIND_PIECE), 10.0, 20.0, 30.0, packed_sz]},
            bridge,
            publish=lambda: None,
        )
        sel = app.project.map_edits.selected_row()
        self.assertIsNotNone(sel)
        self.assertEqual(sel.orig_size, (120.0, 240.0, 360.0))

        # 2) _pick_pov_track never silently falls back to a different player's track.
        samples = (pov_smoothing.RawViewSample(tick=10, pitch=0.0, yaw=45.0, roll=0.0),)
        bundle = pov_smoothing.ViewBundle(
            tick_rate=64.0, first_tick=10, last_tick=10,
            tracks={2: pov_smoothing.PlayerViewTrack(slot=2, pawn_index=2, tick_rate=64.0,
                                                     first_tick=10, last_tick=10, samples=samples)},
        )
        app._followed_replay_userid = 5
        self.assertIsNone(editor_publication._pick_pov_track(app, bundle, pov_smooth_wire.PovSmoothConfig(enabled=True)))
        app._followed_replay_userid = 2
        self.assertIsNotNone(editor_publication._pick_pov_track(app, bundle, pov_smooth_wire.PovSmoothConfig(enabled=True)))

        # 3) Project.from_dict synchronizes invert_map across proj_follow_v2 and map_edits.
        raw_proj = path.Project(
            name="InvertSync",
            proj_follow_v2=proj_follow_wire.ProjFollowV2Settings(invert_map=True),
        ).to_dict()
        raw_proj.pop("map_edits", None)
        loaded = path.Project.from_dict(raw_proj)
        self.assertTrue(loaded.proj_follow_v2.invert_map)
        self.assertTrue(loaded.map_edits.invert_map)


if __name__ == "__main__":
    unittest.main()
