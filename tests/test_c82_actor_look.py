"""Unit tests for C8-2 Per-Instance Native Actor Look wire codec (DLYMAT01) & Action 285."""
from __future__ import annotations

from dataclasses import replace
import math
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from dolly import (
    actor_look_wire as aw,
    controller as ctrl_mod,
    custom_mesh_wire as cmw,
    editor_actions,
    editor_dispatch,
    editor_publication,
    editor_wire,
    native_bridge,
    path,
)
from dolly.shot_history import ShotHistory

ROOT = Path(__file__).resolve().parents[1]


class ActorLookWireTests(unittest.TestCase):
    def test_wire_constants_match_native_header_and_zero_shm_growth(self):
        header = (ROOT / "native" / "include" / "dolly_actor_look_wire.hpp").read_text(
            encoding="utf-8"
        )
        self.assertIn("kOffset == 2367488", header)
        self.assertIn("sizeof(Header) == 32", header)
        self.assertIn("sizeof(Row) == 112", header)
        self.assertIn("sizeof(WireBlock) == 7200", header)

        self.assertEqual(aw.OFFSET, cmw.OFFSET + 24576)
        self.assertEqual(aw.OFFSET, 2367488)
        self.assertEqual(aw.HEADER_BYTES, 32)
        self.assertEqual(aw.ROW_BYTES, 112)
        self.assertEqual(aw.BLOCK_BYTES, 7200)
        self.assertLessEqual(aw.BLOCK_BYTES, aw.PAGE_TAIL_BYTES)
        # Strictly after DLYMSH01 payload and strictly inside its 32 KiB page (0 B SHM growth).
        self.assertGreaterEqual(aw.OFFSET, cmw.OFFSET + cmw.BLOCK_BYTES)
        self.assertLessEqual(aw.OFFSET + aw.BLOCK_BYTES, cmw.OFFSET + cmw.PAGE_BYTES)

    def test_pack_unpack_exact_size_and_all_8_presets(self):
        overrides = tuple(
            aw.preset_override(pid, uid=0 if pid == 0 else (aw.UID_REPLAY_BIT | pid if pid == 7 else 100 + pid))
            for pid in range(aw.PRESET_COUNT)
        )
        self.assertEqual(len(overrides), 8)
        self.assertEqual(len(aw.PRESETS), 8)
        self.assertEqual(len(aw.PRESET_NAMES), 8)
        self.assertEqual(len(aw.PRESET_LABELS), 8)

        # Lookup by name matches lookup by numeric preset id.
        for pid, name in enumerate(aw.PRESET_NAMES):
            self.assertEqual(aw.preset_override(name, uid=42), aw.preset_override(pid, uid=42))

        cfg = aw.ActorLookConfig(overrides=overrides, enabled=True)
        raw = aw.pack(18, cfg)
        self.assertEqual(len(raw), 7200)
        self.assertEqual(raw[:8], b"DLYMAT01")
        self.assertEqual(struct.unpack_from("<I", raw, 8)[0], 18)
        self.assertEqual(struct.unpack_from("<I", raw, 12)[0], 1)
        self.assertEqual(struct.unpack_from("<I", raw, 16)[0], 8)
        self.assertEqual(struct.unpack_from("<I", raw, 20)[0], 0)

        back = aw.unpack(raw)
        self.assertEqual(back.sequence, 18)
        self.assertTrue(back.enabled)
        self.assertTrue(back.active)
        self.assertEqual(len(back.overrides), 8)
        for orig, decoded in zip(overrides, back.overrides):
            self.assertEqual(decoded.uid, orig.uid)
            self.assertEqual(decoded.flags, orig.flags)
            self.assertEqual(decoded.preset, orig.preset)
            self.assertEqual(decoded.toon_bands, orig.toon_bands)
            self.assertAlmostEqual(decoded.tint_strength, orig.tint_strength, places=5)
            self.assertAlmostEqual(decoded.emissive_strength, orig.emissive_strength, places=5)
            self.assertAlmostEqual(decoded.rim_strength, orig.rim_strength, places=5)
            self.assertAlmostEqual(decoded.rim_power, orig.rim_power, places=5)
            self.assertAlmostEqual(decoded.roughness_bias, orig.roughness_bias, places=5)
            self.assertAlmostEqual(decoded.metallic, orig.metallic, places=5)
            self.assertAlmostEqual(decoded.outline_width, orig.outline_width, places=5)
            self.assertAlmostEqual(decoded.exposure, orig.exposure, places=5)
            self.assertAlmostEqual(decoded.saturation, orig.saturation, places=5)
            self.assertAlmostEqual(decoded.contrast, orig.contrast, places=5)
            for a, b in zip(decoded.tint_rgb, orig.tint_rgb):
                self.assertAlmostEqual(a, b, places=5)
            for a, b in zip(decoded.shadow_tint_rgb, orig.shadow_tint_rgb):
                self.assertAlmostEqual(a, b, places=5)

        # Master mute flag sets bit 0 in header flags and deactivates config.
        muted_raw = aw.pack(20, replace(cfg, enabled=False))
        self.assertEqual(struct.unpack_from("<I", muted_raw, 20)[0], aw.HEADER_FLAG_MUTED)
        muted_back = aw.unpack(muted_raw)
        self.assertFalse(muted_back.enabled)
        self.assertFalse(muted_back.active)

    def test_unpack_rejects_corrupt_wire_blocks(self):
        cfg = aw.ActorLookConfig(overrides=(aw.preset_override(aw.PRESET_CEL_NPR, uid=7),))
        good = aw.pack(4, cfg)

        with self.assertRaises(ValueError):
            aw.unpack(good[:100])

        cases = (
            ("bad_magic", 0, b"NOTMAT01"),
            ("odd_seq", 8, struct.pack("<I", 5)),
            ("bad_abi", 12, struct.pack("<I", 2)),
            ("count_overflow", 16, struct.pack("<I", aw.MAX_SLOTS + 1)),
            ("bad_hdr_flags", 20, struct.pack("<I", 0x10)),
            ("hdr_reserved", 24, struct.pack("<I", 1)),
            ("bad_row_flags", 32 + 4, struct.pack("<I", 0x80)),
            ("bad_preset", 32 + 8, struct.pack("<I", 99)),
            ("bad_toon_bands", 32 + 12, struct.pack("<I", 1)),
            ("nan_float", 32 + 16, struct.pack("<f", float("nan"))),
            ("inf_float", 32 + 72, struct.pack("<f", float("inf"))),
            ("range_metallic", 32 + 72, struct.pack("<f", 1.5)),
            ("range_contrast", 32 + 88, struct.pack("<f", 0.2)),
            ("row_reserved", 32 + 104, struct.pack("<I", 1)),
        )
        for label, offset, patch in cases:
            bad = bytearray(good)
            bad[offset : offset + len(patch)] = patch
            with self.subTest(case=label), self.assertRaises(ValueError):
                aw.unpack(bytes(bad))

    def test_all_action_285_ops_and_clamping(self):
        cfg = aw.ACTOR_LOOK_DEFAULT

        # OP_SET_PRESET (1) on All Heroes (uid=0)
        cfg = aw.apply_action(cfg, aw.OP_SET_PRESET, [0, aw.PRESET_CEL_NPR])
        self.assertTrue(cfg.active)
        r0 = cfg.find(0)
        self.assertIsNotNone(r0)
        self.assertEqual(r0.preset, aw.PRESET_CEL_NPR)
        self.assertTrue(r0.cel and r0.outline)

        # OP_SET_TINT (2) on Stage hero uid=42 (with out-of-range values clamped safely)
        cfg = aw.apply_action(cfg, aw.OP_SET_TINT, [42, 1.8, -0.5, 0.5, 2.0])
        r42 = cfg.find(42)
        self.assertIsNotNone(r42)
        self.assertTrue(r42.enabled)
        self.assertEqual(r42.tint_rgb, (1.0, 0.0, 0.5))
        self.assertEqual(r42.tint_strength, 1.0)

        # OP_SET_EMISSIVE (3) with NaN falls back cleanly without raising
        cfg = aw.apply_action(cfg, aw.OP_SET_EMISSIVE, [42, 0.2, float("nan"), 0.9, 9.5])
        r42 = cfg.find(42)
        self.assertEqual(r42.emissive_rgb, (0.2, 1.0, 0.9))
        self.assertEqual(r42.emissive_strength, 4.0)

        # OP_SET_RIM (4)
        cfg = aw.apply_action(cfg, aw.OP_SET_RIM, [42, 0.1, 0.9, 1.0, 2.5, 12.0])
        r42 = cfg.find(42)
        self.assertTrue(r42.fresnel_rim)
        self.assertEqual(r42.rim_strength, 2.5)
        self.assertEqual(r42.rim_power, 8.0)

        # OP_SET_SURFACE (5): roughness, metallic, outline, toon_bands
        cfg = aw.apply_action(cfg, aw.OP_SET_SURFACE, [42, -2.0, 1.5, 5.0, 9.0])
        r42 = cfg.find(42)
        self.assertEqual(r42.roughness_bias, -1.0)
        self.assertEqual(r42.metallic, 1.0)
        self.assertEqual(r42.outline_width, 3.0)
        self.assertEqual(r42.toon_bands, 6)
        self.assertTrue(r42.outline and r42.cel)

        # OP_SET_GRADE (6): exposure, saturation, contrast
        cfg = aw.apply_action(cfg, aw.OP_SET_GRADE, [42, -5.0, 4.0, 0.1])
        r42 = cfg.find(42)
        self.assertEqual(r42.exposure, -2.0)
        self.assertEqual(r42.saturation, 2.0)
        self.assertEqual(r42.contrast, 0.5)

        # OP_SET_FLAGS (7) masks unknown bits safely
        cfg = aw.apply_action(cfg, aw.OP_SET_FLAGS, [42, 0xFFFF])
        self.assertEqual(cfg.find(42).flags, aw.FLAG_MASK)

        # OP_SET_SHADOW_TINT (8) on Replay hero UID (0x80000000 | 11)
        replay_uid = aw.UID_REPLAY_BIT | 11
        cfg = aw.apply_action(cfg, aw.OP_SET_SHADOW_TINT, [replay_uid, 0.15, 0.25, 0.45])
        rr = cfg.find(replay_uid)
        self.assertIsNotNone(rr)
        self.assertEqual(rr.shadow_tint_rgb, (0.15, 0.25, 0.45))

        # OP_SET_ENABLED (0): disable single hero, then toggle master switch via sentinel
        cfg = aw.apply_action(cfg, aw.OP_SET_ENABLED, [42, 0])
        self.assertFalse(cfg.find(42).enabled)
        cfg = aw.apply_action(cfg, aw.OP_SET_ENABLED, [aw.UID_MASTER_SENTINEL, 0])
        self.assertFalse(cfg.enabled)
        self.assertFalse(cfg.active)
        cfg = aw.apply_action(cfg, aw.OP_SET_ENABLED, [aw.UID_MASTER_SENTINEL, 1])
        self.assertTrue(cfg.enabled)

        # OP_RESET (9): remove one uid first, then reset all
        cfg = aw.apply_action(cfg, aw.OP_RESET, [42, 0])
        self.assertIsNone(cfg.find(42))
        self.assertIsNotNone(cfg.find(replay_uid))
        cfg = aw.apply_action(cfg, aw.OP_RESET, [0, 1])
        self.assertTrue(cfg.is_default)
        self.assertEqual(len(cfg.overrides), 0)

        with self.assertRaises(ValueError):
            aw.apply_action(cfg, 99, [0])

    def test_json_round_trip_and_default_omission(self):
        self.assertEqual(aw.ACTOR_LOOK_DEFAULT.to_dict(), {})
        self.assertEqual(aw.ActorLookConfig.from_dict({}), aw.ACTOR_LOOK_DEFAULT)
        self.assertEqual(aw.ActorLookConfig.from_dict(None), aw.ACTOR_LOOK_DEFAULT)

        cfg = aw.ActorLookConfig(
            overrides=(
                aw.preset_override(aw.PRESET_HOLOGRAM, uid=0),
                aw.preset_override(aw.PRESET_GOLD_STATUE, uid=aw.UID_REPLAY_BIT | 3),
            ),
            enabled=True,
        )
        as_dict = cfg.to_dict()
        self.assertNotIn("enabled", as_dict)
        self.assertEqual(len(as_dict["overrides"]), 2)
        self.assertEqual(as_dict["overrides"][0]["preset"], "hologram")
        self.assertEqual(as_dict["overrides"][1]["preset"], "gold_statue")

        back = aw.ActorLookConfig.from_dict(as_dict)
        self.assertEqual(back, cfg)

        # Pack/unpack after JSON round-trip preserves exact bytes.
        self.assertEqual(aw.pack(10, back), aw.pack(10, cfg))

        with self.assertRaises(ValueError):
            aw.ActorLookConfig.from_dict({"unknown_field": 1})
        with self.assertRaises(ValueError):
            aw.ActorLookOverride.from_dict({"uid": 1, "preset": "nonexistent"})

    def test_cpp_and_python_preset_values_stay_in_sync(self):
        header = (ROOT / "native" / "include" / "dolly_actor_look_wire.hpp").read_text(
            encoding="utf-8"
        )
        # Spot-check signature preset constants in C++ header match Python PRESETS.
        for token in (
            "kPresetCelNpr",
            "kPresetChrome",
            "kPresetHologram",
            "kPresetMatteClay",
            "kPresetGoldStatue",
            "kPresetSilhouette",
            "kPresetRimLit",
            "r.toon_bands = 3;",
            "r.metallic = 0.98f;",
            "r.rim_strength = 2.10f;",
            "r.roughness_bias = 0.95f;",
            "r.metallic = 0.95f;",
            "r.exposure = -1.60f;",
            "r.rim_strength = 1.85f;",
        ):
            self.assertIn(token, header)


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
        token="11223344556677889900aabbccddeeff",
    )
    return bridge, buf


def _make_app(project: path.Project | None = None, bridge=None):
    proj = project if project is not None else path.Project(name="ActorLookShot")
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


class ActorLookIntegrationTests(unittest.TestCase):
    def test_editor_wire_action_285_and_dispatch_to_shm_roundtrip(self):
        names = editor_actions.ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.LAST_ACTION, 287)
        self.assertEqual(len(names), 288)
        self.assertEqual(names[285], "set_actor_look")

        bridge, buf = _make_bridge()
        try:
            app = _make_app(bridge=bridge)
            published = []
            pub = lambda: published.append(True)

            # Preset Cel NPR on All Heroes (uid=0).
            editor_dispatch.dispatch(
                app,
                {"action": "set_actor_look", "value": aw.OP_SET_PRESET, "pose": [0, aw.PRESET_CEL_NPR, 0, 0, 0, 0, 0]},
                bridge,
                publish=pub,
            )
            decoded = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertTrue(decoded.active)
            self.assertEqual(len(decoded.overrides), 1)
            self.assertEqual(decoded.overrides[0].preset, aw.PRESET_CEL_NPR)
            seq_after_preset = decoded.sequence
            self.assertEqual(seq_after_preset, 2)

            # Identical config publish hits bridge digest cache without bumping sequence.
            self.assertEqual(bridge.configure_actor_look(app.project.actor_look), seq_after_preset)

            # Tint Stage hero uid=42.
            editor_dispatch.dispatch(
                app,
                {"action": "set_actor_look", "value": aw.OP_SET_TINT, "pose": [42, 0.9, 0.3, 0.2, 0.75, 0, 0]},
                bridge,
                publish=pub,
            )
            decoded2 = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertGreater(decoded2.sequence, seq_after_preset)
            r42 = decoded2.find(42)
            self.assertIsNotNone(r42)
            self.assertAlmostEqual(r42.tint_strength, 0.75, places=4)

            # Unified undo reverts uid=42 tint and updates SHM.
            editor_dispatch.dispatch(
                app,
                {"action": "unified_timeline_history", "value": 0, "pose": [0] * 7},
                bridge,
                publish=pub,
            )
            after_undo = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertIsNone(after_undo.find(42))
            self.assertIsNotNone(after_undo.find(0))

            # Unified redo restores uid=42 tint and updates SHM.
            editor_dispatch.dispatch(
                app,
                {"action": "unified_timeline_history", "value": 1, "pose": [0] * 7},
                bridge,
                publish=pub,
            )
            after_redo = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertIsNotNone(after_redo.find(42))

            # Clear all via OP_RESET.
            editor_dispatch.dispatch(
                app,
                {"action": "set_actor_look", "value": aw.OP_RESET, "pose": [aw.UID_MASTER_SENTINEL, 1, 0, 0, 0, 0, 0]},
                bridge,
                publish=pub,
            )
            cleared = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertFalse(cleared.active)
            self.assertEqual(len(cleared.overrides), 0)
        finally:
            bridge.close()

    def test_project_save_load_roundtrip_and_default_omission(self):
        plain = path.Project(name="DefaultLook")
        raw_plain = plain.to_dict()
        self.assertNotIn("actor_look", raw_plain)
        self.assertLess(raw_plain["version"], path.FRONTIER_D2_FORMAT_VERSION)

        cfg = aw.ActorLookConfig(
            overrides=(
                aw.preset_override(aw.PRESET_HOLOGRAM, uid=0),
                aw.preset_override(aw.PRESET_GOLD_STATUE, uid=17),
            ),
            enabled=True,
        )
        with tempfile.TemporaryDirectory() as tmp:
            shot_file = Path(tmp) / "actor_look.dolly.json"
            proj = path.Project(name="LookShot", actor_look=cfg)
            proj.save(shot_file)
            loaded, ver = path.Project.load_versioned(shot_file)
            self.assertEqual(ver, path.FRONTIER_D2_FORMAT_VERSION)
            self.assertEqual(loaded.actor_look, cfg)

    def test_controller_apply_project_environment_and_reset_overlays(self):
        bridge, buf = _make_bridge()
        try:
            ctrl = ctrl_mod.Controller()
            cfg = aw.ActorLookConfig(overrides=(aw.preset_override(aw.PRESET_CHROME, uid=7),))
            proj = path.Project(name="EnvLook", actor_look=cfg)

            with (
                mock.patch.object(ctrl, "_alive", return_value=True),
                mock.patch.object(ctrl, "_native_bridge", return_value=bridge),
            ):
                ctrl.apply_project_environment(proj)

            applied = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertTrue(applied.active)
            self.assertEqual(applied.find(7).preset, aw.PRESET_CHROME)

            ctrl._reset_world_wire_overlays(bridge)
            reset = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertFalse(reset.active)
            self.assertEqual(len(reset.overrides), 0)

            # publish_all also pushes project.actor_look cleanly.
            app = _make_app(project=proj, bridge=bridge)
            res = editor_publication.publish_all(app, bridge=bridge, force=True)
            self.assertGreater(res["actor_look"], 0)
            reapplied = aw.unpack(bytes(buf[aw.OFFSET : aw.OFFSET + aw.BLOCK_BYTES]))
            self.assertTrue(reapplied.active)
            self.assertEqual(reapplied.find(7).preset, aw.PRESET_CHROME)
        finally:
            bridge.close()


if __name__ == "__main__":
    unittest.main()
