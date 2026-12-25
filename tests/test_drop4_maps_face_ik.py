"""Offline unit tests for Tier 1 Drop 4 (C6-1 custom maps, C5-5 face pins, C5-6 IK poles & spaces)."""
from __future__ import annotations

import copy
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest

from dolly import (
    collab_session,
    custom_maps,
    editor_dispatch,
    editor_wire,
    object_model,
    object_wire,
    path as path_mod,
    rig_pose,
    seasonal_map,
    session_cleanup,
    settings,
    stage_constraints,
    stage_mode,
    vpk_models,
)


def _write_vpk(dest: Path, entries: dict[str, bytes]) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_bytes(seasonal_map._pack_inline_vpk(entries))


def _write_sharded_vpk(dir_vpk: Path, shard_vpk: Path, entries: dict[str, bytes]) -> None:
    """Build a minimal Format B VPK v2 (*_dir.vpk + *_000.vpk) referencing archive 0."""
    dir_vpk.parent.mkdir(parents=True, exist_ok=True)
    shard_buf = bytearray()
    grouped: dict[str, dict[str, list[tuple[str, int, int, int]]]] = {}
    for rel, payload in entries.items():
        norm = rel.replace("\\", "/").lstrip("/")
        if "/" in norm:
            folder, filename = norm.rsplit("/", 1)
        else:
            folder, filename = " ", norm
        stem, _, ext = filename.rpartition(".")
        if not stem:
            stem, ext = filename, " "
        offset = len(shard_buf)
        shard_buf.extend(payload)
        grouped.setdefault(ext, {}).setdefault(folder, []).append((stem, offset, len(payload), 0))
    shard_vpk.write_bytes(bytes(shard_buf))

    tree = bytearray()
    for ext, folders in sorted(grouped.items()):
        tree.extend(ext.encode("ascii") + b"\x00")
        for folder, items in sorted(folders.items()):
            tree.extend(folder.encode("ascii") + b"\x00")
            for stem, offset, length, archive_idx in sorted(items):
                tree.extend(stem.encode("ascii") + b"\x00")
                tree.extend(struct.pack("<IHHIIH", 0, 0, archive_idx, offset, length, 0xFFFF))
            tree.append(0)
        tree.append(0)
    tree.append(0)

    header = struct.pack("<IIIIIII", 0x55AA1234, 2, len(tree), 0, 0, 0, 0)
    dir_vpk.write_bytes(header + bytes(tree))


class _FakePaths:
    def __init__(self, game_dir: Path):
        self.game_dir = game_dir
        self.gameinfo = game_dir / "citadel" / "gameinfo.gi"


class CustomMapsTests(unittest.TestCase):
    def test_format_a_stage_and_cleanup_zero_source_mutation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "user_maps" / "neon_arena.vpk"
            _write_vpk(src, {"maps/neon_arena/world.vwrld_c": b"WORLD_A"})
            before_sha = hashlib.sha256(src.read_bytes()).hexdigest()

            spec = custom_maps.inspect_custom_map_vpk(src)
            self.assertEqual(spec.map_name, "neon_arena")
            self.assertEqual(spec.format_kind, "map_vpk")
            self.assertTrue(spec.weather_supported)
            self.assertEqual(spec.weather_note, "")

            game_dir = root / "game"
            citadel = game_dir / "citadel"
            citadel.mkdir(parents=True)
            gi = citadel / "gameinfo.gi"
            gi.write_text(
                '"GameInfo"\n{\n  FileSystem\n  {\n    SearchPaths\n    {\n      Game citadel\n    }\n  }\n}\n',
                encoding="utf-8",
            )
            gi_sha = hashlib.sha256(gi.read_bytes()).hexdigest()

            overlay = game_dir / "citadel_dolly_20261224_test0001"
            unlocker = overlay / "cvar_unlocker"
            unlocker.mkdir(parents=True)
            staged = custom_maps.stage_custom_map(unlocker, spec, native_dll_present=True)
            self.assertEqual(staged["staged_files"], ["cvar_unlocker/maps/neon_arena.vpk"])
            self.assertTrue((unlocker / "maps" / "neon_arena.vpk").is_file())
            self.assertEqual(hashlib.sha256(src.read_bytes()).hexdigest(), before_sha)

            session_dir = root / "logs" / "20261224_test0001"
            session_dir.mkdir(parents=True)
            marker = {
                "owner": session_cleanup.OWNER,
                "session_dir": str(session_dir),
                "original_gameinfo": str(gi),
                "original_sha256": gi_sha,
                "custom_map_files": staged["staged_files"],
            }
            (overlay / ".dolly-session.json").write_text(json.dumps(marker), encoding="utf-8")

            removed = session_cleanup.remove_overlay(overlay, _FakePaths(game_dir), session_dir)
            self.assertTrue(removed)
            self.assertFalse(overlay.exists())
            self.assertEqual(hashlib.sha256(src.read_bytes()).hexdigest(), before_sha)

    def test_format_b_contiguous_pak_chain_and_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dir_vpk = root / "packs" / "rooftop_dir.vpk"
            shard_vpk = root / "packs" / "rooftop_000.vpk"
            _write_sharded_vpk(
                dir_vpk,
                shard_vpk,
                {
                    "maps/rooftop_stage/world.vwrld_c": b"WORLD_B",
                    "models/props/custom_crate.vmdl_c": b"MDL",
                },
            )
            spec = custom_maps.inspect_custom_map_vpk(dir_vpk)
            self.assertEqual(spec.map_name, "rooftop_stage")
            self.assertEqual(spec.format_kind, "asset_pack")
            self.assertEqual(spec.shard_paths, (shard_vpk.resolve(),))

            game_dir = root / "game"
            (game_dir / "citadel").mkdir(parents=True)
            gi = game_dir / "citadel" / "gameinfo.gi"
            gi.write_text(
                '"GameInfo"\n{\n  FileSystem\n  {\n    SearchPaths\n    {\n      Game citadel\n    }\n  }\n}\n',
                encoding="utf-8",
            )
            overlay = game_dir / "citadel_dolly_20261224_test0002"
            unlocker = overlay / "cvar_unlocker"
            unlocker.mkdir(parents=True)
            # Only pak01 & pak02 exist: stage_custom_map must fill pak03 & pak04 placeholders.
            (unlocker / "pak01_dir.vpk").write_bytes(vpk_models._pack_vpk_v2({}))
            (unlocker / "pak02_dir.vpk").write_bytes(vpk_models._pack_vpk_v2({}))

            staged = custom_maps.stage_custom_map(unlocker, spec, native_dll_present=True)
            for req in ("pak01_dir.vpk", "pak02_dir.vpk", "pak03_dir.vpk", "pak04_dir.vpk",
                        "pak05_dir.vpk", "pak05_000.vpk"):
                self.assertTrue((unlocker / req).is_file(), req)
            self.assertEqual(
                staged["staged_files"],
                ["cvar_unlocker/pak05_000.vpk", "cvar_unlocker/pak05_dir.vpk"],
            )

            session_dir = root / "logs" / "20261224_test0002"
            session_dir.mkdir(parents=True)
            marker = {
                "owner": session_cleanup.OWNER,
                "session_dir": str(session_dir),
                "original_gameinfo": str(gi),
                "original_sha256": hashlib.sha256(gi.read_bytes()).hexdigest(),
                "custom_map_files": staged["staged_files"],
            }
            (overlay / ".dolly-session.json").write_text(json.dumps(marker), encoding="utf-8")
            self.assertTrue(session_cleanup.remove_overlay(overlay, _FakePaths(game_dir), session_dir))
            self.assertFalse(overlay.exists())

    def test_mod_policy_gate_and_long_weather_map_name_note(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Denied panorama override rejected by default, allowed with override flag.
            bad = root / "ui_override.vpk"
            _write_vpk(
                bad,
                {
                    "maps/custom_arena/world.vwrld_c": b"W",
                    "panorama/layout/hud.vxml_c": b"HUD",
                },
            )
            with self.assertRaises(custom_maps.CustomMapPolicyError):
                custom_maps.inspect_custom_map_vpk(bad, allow_mod_overrides=False)
            allowed = custom_maps.inspect_custom_map_vpk(bad, allow_mod_overrides=True)
            self.assertEqual(allowed.map_name, "custom_arena")

            # Map slug > 31 chars loads normally with a clear weather collision note.
            long_slug = "custom_arena_with_a_very_long_name_past_31"
            self.assertGreater(len(long_slug), custom_maps.WEATHER_MAP_NAME_MAX)
            long_vpk = root / f"{long_slug}.vpk"
            _write_vpk(long_vpk, {f"maps/{long_slug}/world.vwrld_c": b"W"})
            spec = custom_maps.inspect_custom_map_vpk(long_vpk)
            self.assertEqual(spec.map_name, long_slug)
            self.assertFalse(spec.weather_supported)
            self.assertIn("31", spec.weather_note)
            self.assertEqual(stage_mode.validate_stage_map(long_slug, allow_custom=True), long_slug)

            # Cleanup relpath whitelist rejects traversal & non-custom paths.
            self.assertFalse(custom_maps.validate_staged_custom_map_relpath("../gameinfo.gi"))
            self.assertFalse(custom_maps.validate_staged_custom_map_relpath("cvar_unlocker/pak01_dir.vpk"))
            self.assertTrue(custom_maps.validate_staged_custom_map_relpath("cvar_unlocker/maps/foo_1.vpk"))

            # library.json persistence leaves settings.json untouched.
            lib_json = root / "library.json"
            settings.save_custom_map_vpk(str(long_vpk), lib_json)
            self.assertEqual(settings.load_custom_map_vpk(lib_json), str(long_vpk))
            settings.save_custom_map_vpk("", lib_json)
            self.assertEqual(settings.load_custom_map_vpk(lib_json), "")


class FacePinsAndIkPoleSpaceTests(unittest.TestCase):
    def test_action_ids_and_atomic_face_pin_deltas(self):
        from dolly.editor_actions import ACTION_ORDER
        actions = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.LAST_ACTION, 271)
        self.assertEqual(actions[270], "scene_sandbox_rig_face_pins")
        self.assertEqual(actions[271], "scene_sandbox_rig_ik_space")

        pose = {"preset": "idle"}
        # Detail 14 = brows, 29 = brow_tilt, 34 = brows_delta
        updated = rig_pose.with_face_pin_deltas(pose, {14: 32, 29: -18, 34: 24})
        self.assertEqual(updated["face"]["brows"], 32)
        self.assertEqual(updated["face_expr"]["brow_tilt"], -18)
        self.assertEqual(updated["face_lr"]["brows_delta"], 24)

        # Reject non-face (hands) channel and out-of-range value.
        with self.assertRaises(ValueError):
            rig_pose.with_face_pin_deltas(pose, {1: 50})
        with self.assertRaises(ValueError):
            rig_pose.with_face_pin_deltas(pose, {15: -10})  # jaw min is 0

    def test_nan_proof_ik_pole_and_space_wire_roundtrip(self):
        hero_model = "models/heroes_staging/atlas/atlas.vmdl_c"
        pose = {
            "preset": "idle",
            "ik": {
                "arm_l": {
                    "target": [-1241.5, -6769.25, 1853.0],
                    "roll": 15.0,
                    "target_space": "world",
                    "pole_mode": "position",
                    "pole": [12.0, -34.0, 56.0],
                    "pole_space": "object",
                    "pole_space_uid": 42,
                    "pole_space_bone": "ff801234",
                }
            },
        }
        obj = object_model.PlacedObject(
            uid=7,
            model=hero_model,
            name="Abrams",
            position=[0.0, 0.0, 0.0],
            angles=[0.0, 0.0, 0.0],
            scale=1.0,
            rig_pose=pose,
        )
        raw = object_wire.pack_rig(4, [obj])
        unpacked = object_wire.unpack_rig(raw)
        poses = unpacked["poses"]
        self.assertIn(7, poses)
        arm = poses[7]["ik"]["arm_l"]
        self.assertEqual(arm["target_space"], "world")
        self.assertEqual(arm["target"], [-1241.5, -6769.25, 1853.0])
        self.assertEqual(arm["pole_mode"], "position")
        self.assertEqual(arm["pole"], [12.0, -34.0, 56.0])
        self.assertEqual(arm["pole_space"], "object")
        self.assertEqual(arm["pole_space_uid"], 42)
        self.assertEqual(arm["pole_space_bone"], "ff801234")

    def test_unified_cycle_guard_collab_sanitize_and_clip_leg_override(self):
        hero_model = "models/heroes_staging/atlas/atlas.vmdl_c"
        a = object_model.PlacedObject(
            uid=1,
            model=hero_model,
            name="HeroA",
            position=[0.0, 0.0, 0.0],
            angles=[0.0, 0.0, 0.0],
            scale=1.0,
            rig_pose={
                "preset": "idle",
                "ik": {
                    "arm_l": {
                        "target": [0.0, 0.0, 0.0],
                        "roll": 0.0,
                        "target_space": "object",
                        "target_space_uid": 2,
                    },
                    "leg_l": {"target": [0.0, 0.0, 0.0], "roll": 0.0},
                    "leg_r": {"target": [100.0, -5000.0, 0.0], "roll": 0.0, "target_space": "world"},
                },
            },
        )
        b = object_model.PlacedObject(
            uid=2,
            model=hero_model,
            name="HeroB",
            position=[50.0, 0.0, 0.0],
            angles=[0.0, 0.0, 0.0],
            scale=1.0,
            rig_pose={"preset": "idle"},
        )
        # 2-hero cycle: A -> B already exists via IK, so B -> A must be rejected!
        self.assertTrue(stage_constraints.would_create_cycle([], [a, b], 2, 1))
        self.assertFalse(stage_constraints.would_create_cycle([], [a, b], 1, 2))
        # IK <-> Constraint cycle: if B is constrained to C (3), then C -> A creates A -> B -> C -> A!
        constraints = [{"id": 1, "slave_uid": 2, "target_uid": 3, "muted": False}]
        self.assertTrue(stage_constraints.would_create_cycle(constraints, [a, b], 3, 1))

        # Collab sanitize clears dangling IK Object space when target HeroB (uid=2) is deleted.
        sanitized = collab_session._sanitize_links([a])
        self.assertNotIn("target_space", sanitized[0].rig_pose["ik"]["arm_l"])
        self.assertNotIn("target_space_uid", sanitized[0].rig_pose["ik"]["arm_l"])

        # without_leg_pins strips Model leg_l but preserves World leg_r!
        stripped = rig_pose.without_leg_pins(a.rig_pose)
        self.assertNotIn("leg_l", stripped["ik"])
        self.assertIn("leg_r", stripped["ik"])
        self.assertEqual(stripped["ik"]["leg_r"]["target_space"], "world")

    def test_editor_dispatch_face_pins_and_ik_space_handlers(self):
        hero_model = "models/heroes_staging/atlas/atlas.vmdl_c"
        a = object_model.PlacedObject(
            uid=1,
            model=hero_model,
            name="HeroA",
            position=[0.0, 0.0, 0.0],
            angles=[0.0, 0.0, 0.0],
            scale=1.0,
            rig_pose={
                "preset": "idle",
                "ik": {"arm_l": {"target": [10.0, 20.0, 30.0], "roll": 0.0}},
            },
        )
        b = object_model.PlacedObject(
            uid=2,
            model=hero_model,
            name="HeroB",
            position=[50.0, 0.0, 0.0],
            angles=[0.0, 0.0, 0.0],
            scale=1.0,
            rig_pose={"preset": "idle"},
        )

        class _DummyVar:
            def __init__(self):
                self.value = ""
            def set(self, v):
                self.value = v

        class _DummyApp:
            def __init__(self, project):
                self.project = project
                self.status_text = _DummyVar()
                self._undo_steps = []

            def _mark_dirty(self):
                pass
            def _push_undo(self, *args, **kwargs):
                self._undo_steps.append((args, kwargs))

        app = _DummyApp(path_mod.Project(name="Drop4Test", objects=[a, b]))
        published = []

        # Action 270: atomic face pin commit (detail 14 brows = +40, detail 34 brows_delta = +20)
        pair0 = (14 + 1) | ((40 + rig_pose.DETAIL_BIAS) << 8)
        pair1 = (34 + 1) | ((20 + rig_pose.DETAIL_BIAS) << 8)
        word0 = pair0 | (pair1 << 16)
        editor_dispatch._scene_rig_face_pins(
            app,
            {"action": "scene_sandbox_rig_face_pins", "value": 0.0,
             "pose": [float(word0), 0.0, 0.0, 0.0, 2.0, 0.0, 0.0]},
            lambda: published.append("face"),
        )
        self.assertEqual(app.project.objects[0].rig_pose["face"]["brows"], 40)
        self.assertEqual(app.project.objects[0].rig_pose["face_lr"]["brows_delta"], 20)

        # Action 271 op 0: set pole position on arm_l
        editor_dispatch._scene_rig_ik_space(
            app,
            {"action": "scene_sandbox_rig_ik_space", "value": 0.0,
             "pose": [0.0, 5.0, -15.0, 42.0, 0.0, 0.0, 0.0]},
            lambda: published.append("pole"),
        )
        self.assertEqual(app.project.objects[0].rig_pose["ik"]["arm_l"]["pole_mode"], "position")
        self.assertEqual(app.project.objects[0].rig_pose["ik"]["arm_l"]["pole"], [5.0, -15.0, 42.0])

        # Action 271 op 2: zero-pop switch arm_l target to Object (HeroB uid=2, bone 0xff801234)
        hdr = 2 | (0 << 4) | (3 << 8)
        editor_dispatch._scene_rig_ik_space(
            app,
            {"action": "scene_sandbox_rig_ik_space", "value": 0.0,
             "pose": [float(hdr), 1.5, 2.5, 3.5, 2.0, float(0xFF801234), 0.0]},
            lambda: published.append("space"),
        )
        arm = app.project.objects[0].rig_pose["ik"]["arm_l"]
        self.assertEqual(arm["target_space"], "object")
        self.assertEqual(arm["target_space_uid"], 2)
        self.assertEqual(arm["target_space_bone"], "ff801234")
        self.assertEqual(arm["target"], [1.5, 2.5, 3.5])

        # Action 271 op 1: clear pole back to Roll mode
        hdr_clear = 1 | (0 << 4)
        editor_dispatch._scene_rig_ik_space(
            app,
            {"action": "scene_sandbox_rig_ik_space", "value": 0.0,
             "pose": [float(hdr_clear), 25.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            lambda: published.append("roll"),
        )
        self.assertNotIn("pole_mode", app.project.objects[0].rig_pose["ik"]["arm_l"])
        self.assertEqual(app.project.objects[0].rig_pose["ik"]["arm_l"]["roll"], 25.0)

        # Red-team C1: Constraint <-> IK Object space cycle rejected in BOTH directions!
        with self.assertRaises(ValueError):
            editor_dispatch.add_stage_constraint(app, 2, 1, maintain_offset=False)
        # Switch arm_l back to World space and verify World coords > 4096 accepted in _scene_rig_ik.
        hdr_world = 2 | (0 << 4) | (1 << 8)
        editor_dispatch._scene_rig_ik_space(
            app,
            {"action": "scene_sandbox_rig_ik_space", "value": 0.0,
             "pose": [float(hdr_world), -1200.0, -6500.0, 1800.0, 0.0, 0.0, 0.0]},
            lambda: published.append("world"),
        )
        editor_dispatch._scene_rig_ik(
            app,
            {"action": "scene_sandbox_rig_ik", "value": 0.0,
             "pose": [0.0, -1250.0, -6800.0, 1850.0, 10.0, 1.0, 0.0]},
            lambda: published.append("ik_world_move"),
        )
        self.assertEqual(app.project.objects[0].rig_pose["ik"]["arm_l"]["target"], [-1250.0, -6800.0, 1850.0])

        # Red-team H5 + Drop 2 H3: object_picker.remove() prunes dangling IK & light mount UIDs!
        from dolly import object_picker as picks
        p_rm = copy.deepcopy(app.project)
        p_rm.objects[0].rig_pose = rig_pose.with_ik_space(
            p_rm.objects[0].rig_pose, "arm_l", for_pole=False, space="object", uid=2, point=[1.0, 2.0, 3.0]
        )
        p_rm = picks.place_light(p_rm, "spot", [0.0, 0.0, 0.0])
        p_rm = picks.set_properties(
            p_rm, 2, mount_mode="orbit", mount_target_uid=2,
            lock_on_mode="target", lock_target_uid=2,
            isolation_mode="specific_hero", isolation_target_uid=2,
        )
        after_rm = picks.remove(p_rm, 1)  # delete HeroB (uid=2)
        self.assertNotIn("target_space", after_rm.objects[0].rig_pose["ik"]["arm_l"])
        self.assertEqual(after_rm.objects[1].mount_mode, "world")
        self.assertEqual(after_rm.objects[1].mount_target_uid, 0)
        self.assertEqual(after_rm.objects[1].lock_on_mode, "off")
        self.assertEqual(after_rm.objects[1].isolation_mode, "off")

    def test_custom_map_policy_traversal_and_non_native_placeholders(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            # Crafted VPK containing traversal path & root-level override must be flagged by policy.
            evil_vpk = root / "evil.vpk"
            _write_vpk(
                evil_vpk,
                {
                    "maps/arena/world.vwrld_c": b"w",
                    "maps/../panorama/layout/hud.vxml_c": b"x",
                    "gameinfo.gi": b"y",
                },
            )
            with self.assertRaises(custom_maps.CustomMapPolicyError):
                custom_maps.inspect_custom_map_vpk(evil_vpk, allow_mod_overrides=False)

            # Format B asset pack with native_dll_present=False must still fill pak01..pak04!
            dir_vpk = root / "pack_dir.vpk"
            _write_vpk(dir_vpk, {"maps/packmap/world.vwrld_c": b"w"})
            spec = custom_maps.inspect_custom_map_vpk(dir_vpk)
            self.assertFalse(spec.weather_supported)
            unlocker = root / "unlocker"
            info = custom_maps.stage_custom_map(unlocker, spec, native_dll_present=False)
            for p in ("pak01_dir.vpk", "pak02_dir.vpk", "pak03_dir.vpk", "pak04_dir.vpk", "pak05_dir.vpk"):
                self.assertTrue((unlocker / p).is_file(), f"Missing {p}")
            self.assertEqual(info["staged_files"], custom_maps.planned_staged_files(spec))


if __name__ == "__main__":
    unittest.main()
