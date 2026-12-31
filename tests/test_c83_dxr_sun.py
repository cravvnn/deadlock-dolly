"""Unit tests for C8-3 DXR 1.1 Differential Sun Shadows (DLYDXR01 / Action 287)."""
from __future__ import annotations

from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from dolly import (
    controller as ctrl_mod,
    dxr_sun_wire,
    editor_actions,
    editor_dispatch,
    editor_publication,
    editor_wire,
    native_bridge,
    object_wire,
    path,
)
from dolly.shot_history import ShotHistory


class TestC83DxrSunWire(unittest.TestCase):
    def test_wire_128_bytes_and_presets(self) -> None:
        self.assertEqual(dxr_sun_wire.WIRE_BYTES, 128)
        self.assertEqual(dxr_sun_wire.OFFSET, 2329088)

        for preset in (
            dxr_sun_wire.PRESET_CUSTOM,
            dxr_sun_wire.PRESET_GOLDEN,
            dxr_sun_wire.PRESET_NOON,
            dxr_sun_wire.PRESET_DUSK,
            dxr_sun_wire.PRESET_LOW_DRAMA,
        ):
            cfg = dxr_sun_wire.preset_config(preset, enabled=True)
            raw = dxr_sun_wire.pack(24, cfg)
            self.assertEqual(len(raw), 128)
            dec = dxr_sun_wire.unpack(raw)
            self.assertEqual(dec.sequence, 24)
            self.assertEqual(dec.preset, preset)
            self.assertTrue(dec.enabled)
            self.assertAlmostEqual(dec.azimuth_deg, cfg.azimuth_deg, places=4)
            self.assertAlmostEqual(dec.elevation_deg, cfg.elevation_deg, places=4)

            # JSON round-trip.
            d = cfg.to_dict()
            restored = dxr_sun_wire.DxrSunConfig.from_dict(d)
            self.assertEqual(restored.preset, preset)
            self.assertTrue(restored.enabled)

    def test_action_287_ops(self) -> None:
        cfg = dxr_sun_wire.DXR_SUN_DEFAULT
        self.assertFalse(cfg.enabled)

        cfg = dxr_sun_wire.apply_action(cfg, dxr_sun_wire.OP_SET_ENABLED, [1.0])
        self.assertTrue(cfg.enabled)

        cfg = dxr_sun_wire.apply_action(cfg, dxr_sun_wire.OP_SET_PRESET, [float(dxr_sun_wire.PRESET_NOON), 1.0])
        self.assertEqual(cfg.preset, dxr_sun_wire.PRESET_NOON)
        self.assertAlmostEqual(cfg.elevation_deg, 74.0)

        cfg = dxr_sun_wire.apply_action(cfg, dxr_sun_wire.OP_SET_ANGLES, [185.0, 28.0, 3.5])
        self.assertEqual(cfg.preset, dxr_sun_wire.PRESET_CUSTOM)
        self.assertAlmostEqual(cfg.azimuth_deg, 185.0)
        self.assertAlmostEqual(cfg.softness_deg, 3.5)

        cfg = dxr_sun_wire.apply_action(cfg, dxr_sun_wire.OP_SET_LOOK, [0.82, 1.9, 0.15, 6000.0, 40.0, 3.0])
        self.assertAlmostEqual(cfg.shadow_darkness, 0.82)
        self.assertAlmostEqual(cfg.ray_distance, 6000.0)

        cfg = dxr_sun_wire.apply_action(cfg, dxr_sun_wire.OP_SET_SUN_COLOR, [1.0, 0.7, 0.3])
        self.assertAlmostEqual(cfg.sun_color_rgb[1], 0.7)

        cfg = dxr_sun_wire.apply_action(cfg, dxr_sun_wire.OP_SET_SHADOW_TINT, [0.15, 0.25, 0.5])
        self.assertAlmostEqual(cfg.shadow_tint_rgb[2], 0.5)

        cfg = dxr_sun_wire.apply_action(
            cfg,
            dxr_sun_wire.OP_SET_FLAGS,
            [float(dxr_sun_wire.FLAG_ENABLED | dxr_sun_wire.FLAG_DEBUG_MASK)],
        )
        self.assertTrue(cfg.debug_mask)
        self.assertFalse(cfg.prefer_dxr11)

        cfg = dxr_sun_wire.apply_action(cfg, dxr_sun_wire.OP_RESET, [])
        self.assertEqual(cfg, dxr_sun_wire.DXR_SUN_DEFAULT)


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
        token="fedcba9876543210fedcba9876543210",
    )
    return bridge, buf


def _make_app(project: path.Project | None = None, bridge=None):
    proj = project if project is not None else path.Project(name="FrontierD2Shot")
    history = ShotHistory(proj)
    status_text = _FakeStatusText()
    controller = SimpleNamespace(
        _stage_map="dl_midtown",
        _demo=None,
        status=lambda: {"game_running": True, "connected": True, "native_editor_active": True},
        _native_bridge=lambda: bridge,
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
        _selection_index=lambda _tree: 0,
        _scene_selected=-1,
    )
    app._mark_dirty = lambda: setattr(app, "dirty", True)
    return app


class TestFrontierD2DxrIntegration(unittest.TestCase):
    def test_mapping_size_and_action_287_registration(self) -> None:
        self.assertEqual(native_bridge.MAPPING_BYTES, 2531328)
        self.assertEqual(object_wire.SCENE_ANIM_LAYERS_MAPPING_BYTES, 2531328)

        names = editor_actions.ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.LAST_ACTION, 287)
        self.assertEqual(len(names), 288)
        self.assertEqual(names[285], "set_actor_look")
        self.assertEqual(names[286], "reserved_vdb_volume")
        self.assertEqual(names[287], "set_dxr_sun")

    def test_action_287_dxr_sun_dispatch_shm_and_undo(self) -> None:
        bridge, buf = _make_bridge()
        try:
            app = _make_app(bridge=bridge)
            pub = lambda: None

            editor_dispatch.dispatch(
                app,
                {
                    "action": "set_dxr_sun",
                    "value": dxr_sun_wire.OP_SET_PRESET,
                    "pose": [float(dxr_sun_wire.PRESET_DUSK), 1.0, 0.0, 0.0, 0.0, 0.0, 0.0],
                },
                bridge,
                publish=pub,
            )
            decoded = dxr_sun_wire.unpack(bytes(buf[dxr_sun_wire.OFFSET : dxr_sun_wire.OFFSET + dxr_sun_wire.WIRE_BYTES]))
            self.assertTrue(decoded.enabled)
            self.assertEqual(decoded.preset, dxr_sun_wire.PRESET_DUSK)
            self.assertAlmostEqual(decoded.azimuth_deg, 250.0, places=3)
            seq1 = decoded.sequence
            self.assertEqual(bridge.configure_dxr_sun(app.project.dxr_sun), seq1)

            editor_dispatch.dispatch(
                app,
                {
                    "action": "set_dxr_sun",
                    "value": dxr_sun_wire.OP_SET_ANGLES,
                    "pose": [135.0, 40.0, 2.5, 0.0, 0.0, 0.0, 0.0],
                },
                bridge,
                publish=pub,
            )
            decoded2 = dxr_sun_wire.unpack(bytes(buf[dxr_sun_wire.OFFSET : dxr_sun_wire.OFFSET + dxr_sun_wire.WIRE_BYTES]))
            self.assertEqual(decoded2.preset, dxr_sun_wire.PRESET_CUSTOM)
            self.assertAlmostEqual(decoded2.azimuth_deg, 135.0, places=3)
            self.assertAlmostEqual(decoded2.elevation_deg, 40.0, places=3)

            # Unified undo reverts angle override back to Dusk preset in SHM.
            editor_dispatch.dispatch(
                app,
                {"action": "unified_timeline_history", "value": 0, "pose": [0] * 7},
                bridge,
                publish=pub,
            )
            reverted = dxr_sun_wire.unpack(bytes(buf[dxr_sun_wire.OFFSET : dxr_sun_wire.OFFSET + dxr_sun_wire.WIRE_BYTES]))
            self.assertEqual(reverted.preset, dxr_sun_wire.PRESET_DUSK)
        finally:
            bridge.close()

    def test_project_roundtrip_default_omission_and_controller_lifecycle(self) -> None:
        plain = path.Project(name="PlainDxr")
        raw_plain = plain.to_dict()
        self.assertNotIn("dxr_sun", raw_plain)
        self.assertLess(raw_plain["version"], path.FRONTIER_D2_FORMAT_VERSION)

        sun_cfg = dxr_sun_wire.preset_config(dxr_sun_wire.PRESET_LOW_DRAMA, enabled=True)
        proj = path.Project(name="DxrShot", dxr_sun=sun_cfg)

        with tempfile.TemporaryDirectory() as tmp:
            shot_file = Path(tmp) / "dxr.dolly.json"
            proj.save(shot_file)
            loaded, ver = path.Project.load_versioned(shot_file)
            self.assertEqual(ver, path.FRONTIER_D2_FORMAT_VERSION)
            self.assertEqual(loaded.dxr_sun, sun_cfg)

        bridge, buf = _make_bridge()
        try:
            ctrl = ctrl_mod.Controller()
            with (
                mock.patch.object(ctrl, "_alive", return_value=True),
                mock.patch.object(ctrl, "_native_bridge", return_value=bridge),
            ):
                ctrl.apply_project_environment(proj)

            sun_blk = dxr_sun_wire.unpack(bytes(buf[dxr_sun_wire.OFFSET : dxr_sun_wire.OFFSET + dxr_sun_wire.WIRE_BYTES]))
            self.assertTrue(sun_blk.enabled)
            self.assertEqual(sun_blk.preset, dxr_sun_wire.PRESET_LOW_DRAMA)

            ctrl._reset_world_wire_overlays(bridge)
            sun_rst = dxr_sun_wire.unpack(bytes(buf[dxr_sun_wire.OFFSET : dxr_sun_wire.OFFSET + dxr_sun_wire.WIRE_BYTES]))
            self.assertFalse(sun_rst.enabled)

            app = _make_app(project=proj, bridge=bridge)
            res = editor_publication.publish_all(app, bridge=bridge, force=True)
            self.assertGreater(res["dxr_sun"], 0)
        finally:
            bridge.close()

    def test_post_review_hardening_regressions(self) -> None:
        # 1. Non-finite pose values in Actions 285/287 never crash or partially mutate project.
        bridge, _buf = _make_bridge()
        try:
            app = _make_app(bridge=bridge)
            pub = lambda: None
            dirty_calls = []
            app._mark_dirty = lambda: dirty_calls.append(1)
            editor_dispatch.dispatch(
                app,
                {"action": "set_actor_look", "value": 1, "pose": [float("nan"), float("inf"), 0, 0, 0, 0, 0]},
                bridge,
                publish=pub,
            )
            self.assertEqual(len(dirty_calls), 1)
            editor_dispatch.dispatch(
                app,
                {"action": "set_actor_look", "value": 1, "pose": [float("nan"), 1.0, float("inf"), 0, 0, 0, 0]},
                bridge,
                publish=pub,
            )
            self.assertTrue(app.project.actor_look.active)
            self.assertEqual(len(dirty_calls), 2)

            s_unchanged = dxr_sun_wire.apply_action(
                dxr_sun_wire.DXR_SUN_DEFAULT, dxr_sun_wire.OP_SET_FLAGS, [float("nan")] * 7
            )
            self.assertEqual(s_unchanged, dxr_sun_wire.DXR_SUN_DEFAULT)
        finally:
            bridge.close()

        # 2. Strict from_dict validation rejects unknown keys and type coercion traps.
        with self.assertRaises(ValueError):
            dxr_sun_wire.DxrSunConfig.from_dict({"unknown_field": 1})
        with self.assertRaises(ValueError):
            dxr_sun_wire.DxrSunConfig.from_dict({"enabled": "false"})
        with self.assertRaises(ValueError):
            dxr_sun_wire.DxrSunConfig.from_dict({"preset": True})


if __name__ == "__main__":
    unittest.main()
