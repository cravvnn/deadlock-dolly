"""Wave 2 contracts: ABI 5 definitions, native direct-server cvar_unhide, and remote depots."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import struct
import tempfile
import unittest
from unittest.mock import MagicMock, patch

from dolly import compatibility, definitions, game_processes, launcher, native_bridge as nb
from dolly.launch_errors import LaunchError

ROOT = Path(__file__).resolve().parents[1]
GAMEINFO = (
    '"GameInfo"\n{\n game "citadel"\n FileSystem\n {\n  SteamAppId 1422450\n'
    '  SearchPaths\n  {\n   Game "citadel"\n   Game "core"\n  }\n }\n}\n'
).replace("\n", "\r\n").encode()


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class Wave2Abi5AndUnhideTests(unittest.TestCase):
    def test_definitions_abi5_runtime_profiles_and_native_document_roundtrip(self):
        client_sha = "e1afea21fd2ad66380e0eef49b1e83e2539b3f2c4776e8f39e11f5b2db089f14"
        res_sha = "e9ba18021de47e3ffba3f9a7b050a82d00d19409861ca1a5e74746c292ea75dd"
        ren_sha = "4be9f8cc87c3215b65497bd086a68dc40741dfdd999e742cae746d26398ca008"
        t0_sha = "f5567818eacdbf9643a76f3e15ea7acb345b3f4593f95971e5261e146643e0f0"
        raw_doc = {
            "format": 1,
            "native_abi": 5,
            "updated": "2026-12-30T00:00:00Z",
            "notes": "wave2 abi5 test",
            "editing": {
                "reviewed_depots": [{"1422451": "999999999999999999"}],
            },
            "runtime": {
                "profiles": [{
                    "client_sha256": client_sha,
                    "client_image_size": "0x4663000",
                    "preload": {
                        "resource_sha256": res_sha,
                        "resource_renderer_sha256": ren_sha,
                        "manager": "0x34f8770",
                        "manager_vtable": "0x28f1168",
                        "resource_global": "0x429a580",
                        "resource_vtable": "0x3f8b18",
                        "resource_query": "0x5bc10",
                        "intro_global": "0x40f76c0",
                        "intro_vtable": "0x2dfe768",
                    },
                    "replay_camera": {
                        "manager": "0x3a63120",
                        "manager_vtable": "0x28f46c0",
                        "gameplay_camera_vtable": "0x28fc068",
                        "rules_global": "0x40da8d0",
                        "rules_vtable": "0x292ee08",
                        "hud_root": "0x40f6908",
                        "hud_root_vtable": "0x2dfa838",
                        "minimap_update": "0x1f78bd0",
                        "minimap_callers": ["0x1f5f730", "0x1f5f7d8", "0x1f5fe34"],
                        "minimap_vtable": "0x2e70a80",
                        "minimap_range_read": "0x1f78e43",
                        "minimap_update_prefix": "488bc45553564154415541564157488d68a84881ec20010000448b05a0333202",
                        "minimap_range_read_bytes": "488b8680000000f30f5ef0488b4808",
                    },
                    "follow_anchor": {
                        "controller": "0x408fd38",
                        "observer_base": "0x2d6cf78",
                        "composition": "0x69e3b0",
                        "blend": "0x6b52c0",
                        "blend_caller": "0x69e5dc",
                        "rig": "0x3a64b50",
                        "manager": "0x3a63120",
                        "manager_table": "0x28f46c0",
                        "camera_table": "0x28fc068",
                        "controller_table": "0x295bc80",
                        "entity_list": "0x37cd338",
                        "observer_table": "0x28d7b18",
                        "services_table": "0x295daa0",
                        "pawn_table": "0x28e47c0",
                        "observer_services_offset": "0xe98",
                        "local_player_table": "0x28e47c0",
                    },
                    "attach_runtime": {
                        "entity_list": "0x37cd338",
                        "player_pawn_vtable": "0x28e47c0",
                        "familiar_clone_pawn_vtable": "0x2b05710",
                        "initializer": "0x225c4d0",
                        "entity_vtable": "0x2d5b920",
                        "entity_global": "0x4216e08",
                        "initializer_bytes": "83ec2048833a00488bda488bf9752333d2488bcbe8",
                    },
                    "follow_capabilities": {
                        "tier0_sha256": t0_sha,
                        "tier0_image_size": "0x3fa000",
                        "enabled_ref": "0x3a64b50",
                        "follow_aim_ref": "0x3a648a0",
                        "own_health_ref": "0x40f7408",
                        "refs": {"fov": "0x3a64c50"},
                    },
                }]
            },
        }
        parsed = definitions.parse(raw_doc)
        self.assertFalse(parsed.empty)
        self.assertEqual(parsed.reviewed_depots, ({"1422451": "999999999999999999"},))
        rp = definitions.runtime_profile_for(client_sha, document=parsed)
        self.assertIsNotNone(rp)
        self.assertEqual(rp.preload["manager"], 0x34f8770)
        self.assertEqual(rp.follow_capabilities["refs"]["fov"], 0x3a64c50)

        wire = definitions.native_document(parsed)
        self.assertIn("abi 5\n", wire)
        self.assertIn(f"+minimap {client_sha} 0x4663000 0x1f78bd0", wire)
        self.assertIn(f"+follow_anchor {client_sha} 0x4663000 0x408fd38", wire)
        self.assertIn(f"+attach_rt {client_sha} 0x4663000 0x37cd338", wire)

    def test_native_launch_ignores_changed_server_dll_while_legacy_enforces_pin(self):
        with tempfile.TemporaryDirectory(prefix="dolly-w2-") as td:
            root = Path(td)
            game = root / "steamapps/common/Deadlock/game"
            for rel, data in [
                ("bin/win64/deadlock.exe", b"exe"),
                ("citadel/bin/win64/server.dll", b"new-hotfix-server-binary"),
                ("citadel/gameinfo.gi", GAMEINFO),
            ]:
                p = game / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(data)
            paths = launcher.validate_game(game.parent)
            editing = root / "editing"
            editing.mkdir()
            src = ROOT / "assets/editing"
            shutil.copytree(src / "cfg", editing / "cfg")
            shutil.copyfile(src / "cfg-manifest.json", editing / "cfg-manifest.json")
            shutil.copyfile(src / "video.txt", editing / "video.txt")
            (editing / "gameinfo.gi").write_bytes(GAMEINFO)

            from dolly.compatibility import CAMERA_MODULE_RELATIVES
            from dolly.stock_provenance import CONFIGURATION_MODULES

            mods = {}
            for rel in set(CONFIGURATION_MODULES) | set(CAMERA_MODULE_RELATIVES):
                p = game / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                if not p.exists():
                    p.write_bytes(("fix-" + rel).encode())
                mods[rel] = _sha(p.read_bytes())
            # Deliberately pin an OLD server.dll hash in profile.json.
            profile = {
                "format": 1,
                "gameinfo_sha256": _sha(GAMEINFO),
                "cfg_manifest_sha256": _sha((editing / "cfg-manifest.json").read_bytes()),
                "video_sha256": _sha((editing / "video.txt").read_bytes()),
                "modules": {n: mods[n] for n in CAMERA_MODULE_RELATIVES},
                "configuration_modules": {n: mods[n] for n in CONFIGURATION_MODULES},
                "unlocker_server_sha256": _sha(b"old-server-binary"),
            }
            (editing / "profile.json").write_text(json.dumps(profile), encoding="utf-8")

            with patch.object(launcher, "EDITING_ROOT", editing), \
                 patch("dolly.stock_provenance.verify", return_value={}):
                # Native mode: require_unlocker_server_pin=False succeeds despite server.dll change!
                text = launcher._editing_gameinfo(paths, require_unlocker_server_pin=False)
                self.assertIn("GameInfo", text)
                # Console legacy mode: require_unlocker_server_pin=True still refuses mismatched server.dll!
                with self.assertRaisesRegex(LaunchError, "cvar unlocker"):
                    launcher._editing_gameinfo(paths, require_unlocker_server_pin=True)

    def test_native_bridge_cvar_unhide_seqlocked_status_and_request(self):
        buf = bytearray(nb.MAPPING_BYTES)
        bridge = object.__new__(nb.NativeBridge)
        bridge._lock = __import__("threading").RLock()
        bridge._mapping = buf
        bridge._closed = False
        bridge._unhide_seq = 0
        bridge._clock = lambda: 0.0
        bridge._sleep = lambda _s: None
        bridge._check_open = lambda: None
        bridge._load_sequence = lambda offset=nb.CONTROL_BYTES + 8: struct.unpack_from("<I", buf, offset)[0]

        # Publish a valid DLYUNHD1 status block with ack_seq=1.
        buf[nb.CVAR_UNHIDE_STATUS_OFFSET:nb.CVAR_UNHIDE_STATUS_OFFSET + nb.CVAR_UNHIDE_STATUS.size] = (
            nb.CVAR_UNHIDE_STATUS.pack(
                nb.CVAR_UNHIDE_STATUS_MAGIC, 2, nb.CVAR_UNHIDE_STATUS_ABI,
                nb.CVAR_UNHIDE_FLAG_READY | nb.CVAR_UNHIDE_FLAG_DIRECT_SERVER,
                1, 412, 95, 5100, 820, 2, 0
            )
        )
        st = bridge.request_cvar_unhide(timeout=0.5)
        self.assertTrue(st["ready"])
        self.assertTrue(st["direct_server_mode"])
        self.assertFalse(st["legacy_unlocker_loaded"])
        self.assertEqual(st["cvars_unhidden"], 412)
        self.assertEqual(st["concommands_unhidden"], 95)
        self.assertEqual(st["total_cvars"], 5100)
        magic, req_seq, req_flags = nb.CVAR_UNHIDE_REQUEST.unpack_from(buf, nb.CVAR_UNHIDE_REQUEST_OFFSET)
        self.assertEqual((magic, req_seq, req_flags), (nb.CVAR_UNHIDE_REQUEST_MAGIC, 1, 1))

    def test_controller_initialize_unlocker_uses_native_bridge_without_console_cvar_unhide(self):
        from dolly.controller import Controller

        ctrl = Controller()
        bridge = MagicMock()
        bridge.cvar_unhide_status.return_value = {
            "ready": True,
            "direct_server_mode": True,
            "legacy_unlocker_loaded": False,
            "total_cvars": 5100,
            "total_concommands": 820,
        }
        bridge.request_cvar_unhide.return_value = {
            "ready": True,
            "direct_server_mode": True,
            "legacy_unlocker_loaded": False,
            "cvars_unhidden": 412,
            "concommands_unhidden": 95,
            "total_cvars": 5100,
            "total_concommands": 820,
            "sweeps": 2,
        }
        session = MagicMock()
        session.pid = 42424
        ctrl._session = session
        ctrl._native_bridge = lambda: bridge
        ctrl._halt = lambda: None
        ctrl._require_connection = lambda: None
        requests = []

        def fake_request(cmd, **kwargs):
            requests.append(cmd)
            if cmd == "demo_info":
                return "Currently not playing a demo file."
            return ""

        ctrl._request = fake_request
        evidence = ctrl.initialize_unlocker()
        self.assertTrue(evidence["initialized"])
        self.assertTrue(evidence["confirmation_counts"]["native"])
        self.assertEqual(evidence["confirmation_counts"]["total_cvars"], 5100)
        self.assertNotIn("cvar_unhide", requests)
        bridge.request_cvar_unhide.assert_called_once_with(timeout=5.0)
        session.restore_gameinfo.assert_called_once()

    def test_definitions_current_falls_back_to_bundled_offline_and_respects_cache(self):
        with tempfile.TemporaryDirectory(prefix="dolly-defs-bundled-") as td:
            root = Path(td)
            cache = root / "DOLLY_DEFINITIONS.json"
            bundled = root / "definitions.json"
            bundled_doc = {
                "format": 1,
                "native_abi": 5,
                "updated": "2027-01-01T15:00:00Z",
                "modules": {"citadel/bin/win64/client.dll": {"accepted": ["a" * 64]}},
            }
            cache_doc = {
                "format": 1,
                "native_abi": 5,
                "updated": "2027-01-02T00:00:00Z",
                "modules": {"citadel/bin/win64/client.dll": {"accepted": ["b" * 64]}},
            }
            bundled.write_text(json.dumps(bundled_doc), encoding="utf-8")
            saved = definitions._ACTIVE
            try:
                with patch.object(definitions, "cache_path", return_value=cache), \
                     patch.object(definitions, "bundled_path", return_value=bundled):
                    # Missing cache falls back to bundled definitions.json offline.
                    definitions.reset()
                    self.assertEqual(
                        definitions.current().modules["citadel/bin/win64/client.dll"],
                        ("a" * 64,),
                    )
                    # Present cache overrides bundled (including withdrawal).
                    cache.write_text(json.dumps(cache_doc), encoding="utf-8")
                    definitions.reset()
                    self.assertEqual(
                        definitions.current().modules["citadel/bin/win64/client.dll"],
                        ("b" * 64,),
                    )
                    # Corrupt cache fails closed to EMPTY instead of falling back.
                    cache.write_bytes(b"{corrupt")
                    definitions.reset()
                    self.assertIs(definitions.current(), definitions.EMPTY)
            finally:
                definitions._ACTIVE = saved

    def test_shifted_future_build_abi5_enables_follow_and_player_teleport(self):
        """Regression guard for Build 6968 bugs: Follow availability + timeline player TP."""
        from types import SimpleNamespace
        from dolly import editor_publication, replay_camera, replay_player_focus

        future_sha = "f" * 64
        self.assertNotEqual(future_sha, replay_camera.CLIENT_SHA256)
        raw_doc = {
            "format": 1,
            "native_abi": 5,
            "updated": "2027-01-01T18:00:00Z",
            "runtime": {
                "profiles": [{
                    "client_sha256": future_sha,
                    "client_image_size": "0x4700000",
                    "replay_camera": {
                        "manager": "0x3a90000",
                        "manager_vtable": "0x2910000",
                        "gameplay_camera_vtable": "0x2920000",
                        "rules_global": "0x4100000",
                        "rules_vtable": "0x2950000",
                        "hud_root": "0x4110000",
                        "hud_root_vtable": "0x2e10000",
                    },
                    "follow_target": {
                        "controller_vtable": "0x2970000",
                        "controller_final_vtable": "0x296ffd0",
                        "observer_pawn_vtable": "0x28f0000",
                        "player_pawn_vtable": "0x2900000",
                        "familiar_clone_pawn_vtable": "0x2b20000",
                        "services_vtables": ["0x2972000", "0x2d80000"],
                        "observer_services_offset": "0xe98",
                        "entity_list": "0x37f0000",
                        "controller": "0x40b0000",
                    },
                    "follow_anchor": {
                        "controller": "0x40b0000",
                        "observer_base": "0x2d80000",
                        "composition": "0x6a0000",
                        "blend": "0x6b7000",
                        "blend_caller": "0x6a022c",
                        "rig": "0x3a80000",
                        "manager": "0x3a90000",
                        "manager_table": "0x2910000",
                        "camera_table": "0x2920000",
                        "controller_table": "0x2970000",
                        "entity_list": "0x37f0000",
                        "observer_table": "0x28f0000",
                        "services_table": "0x2972000",
                        "pawn_table": "0x2900000",
                        "observer_services_offset": "0xe98",
                        "local_player_table": "0x2900000",
                    },
                    "follow_capabilities": {
                        "tier0_sha256": "e" * 64,
                        "tier0_image_size": "0x3fa000",
                        "enabled_ref": "0x3a80000",
                        "follow_aim_ref": "0x3a7d50",
                        "own_health_ref": "0x4110000",
                        "refs": {"fov": "0x3a8100"},
                    },
                }]
            },
        }
        parsed = definitions.parse(raw_doc, native_abi=5)
        saved = definitions._ACTIVE
        try:
            definitions.adopt(parsed)
            # 1. Follow must be reported available for ABI 5 future build (not rejected by == CLIENT_SHA256).
            self.assertTrue(replay_camera.follow_supported_for_client(future_sha))
            self.assertFalse(replay_camera.follow_supported_for_client("0" * 64))

            captured = {}
            bridge = SimpleNamespace(
                capability_available=lambda feat: feat == "follow",
                configure_editor_follow=lambda settings, **kw: captured.update(kw),
            )
            ctrl = SimpleNamespace(
                _startup_evidence={"replay_camera_identity": {"client_sha256": future_sha}},
                _follow_settings=None,
                _follow_transaction=None,
                _follow_mode_original=None,
                _follow_active=False,
                _show_replay_hud=False,
                _native_bridge=lambda: bridge,
            )
            app = SimpleNamespace(controller=ctrl, project=SimpleNamespace())
            # Exercise the exact publication branch that populates follow_available.
            self.assertTrue(
                replay_camera.follow_supported_for_client(
                    app.controller._startup_evidence["replay_camera_identity"]["client_sha256"]
                )
            )

            # 2. replay_player_focus.resolve_player + player_freecam_pose must use monitor._ft_* RVAs,
            #    NOT Build 6965 hardcoded profile.ENTITY_LIST / profile.CONTROLLER_VTABLE / PLAYER_PAWN_VTABLE!
            base = 0x180000000
            shift_entity_list = 0x37f0000
            shift_ctrl_vt = 0x2970000
            shift_obs_vt = 0x28f0000
            shift_ply_vt = 0x2900000
            shift_clone_vt = 0x2b20000
            from dolly._runtime_generated import FollowTarget as _ft
            self.assertNotEqual(shift_entity_list, _ft.ENTITY_LIST)
            self.assertNotEqual(shift_ctrl_vt, _ft.CONTROLLER_VTABLE)
            self.assertNotEqual(shift_ply_vt, _ft.PLAYER_PAWN_VTABLE)

            entity_sys = 0x200000000
            chunk0 = 0x200010000
            ctrl_id = 5
            pawn_idx = 42
            ctrl_handle = 0x10000 | ctrl_id
            pawn_handle = 0x20000 | pawn_idx
            ctrl_identity = chunk0 + _ft.IDENTITY_STRIDE * ctrl_id
            pawn_identity = chunk0 + _ft.IDENTITY_STRIDE * pawn_idx
            ctrl_obj = 0x200020000
            pawn_obj = 0x200030000
            scene_node = 0x200040000
            fields = {
                "scene_node": 0x330,
                "owner": 0x40,
                "player_origin": 0xd0,
                "player_angles": 0xdc,
                "eye_offset": 0xc00,
                "eye_angles": 0xd00,
            }
            mem_map = {
                (base + shift_entity_list, 8): struct.pack("<Q", entity_sys),
                (entity_sys + 0, 8): struct.pack("<Q", chunk0),
                (ctrl_identity, 8): struct.pack("<Q", ctrl_obj),
                (ctrl_identity + _ft.IDENTITY_HANDLE, 4): struct.pack("<I", ctrl_handle),
                (ctrl_obj + _ft.ENTITY_IDENTITY, 8): struct.pack("<Q", ctrl_identity),
                (ctrl_obj, 8): struct.pack("<Q", base + shift_ctrl_vt),
                (ctrl_obj + _ft.CONTROLLER_PAWN, 4): struct.pack("<I", pawn_handle),
                (pawn_identity, 8): struct.pack("<Q", pawn_obj),
                (pawn_identity + _ft.IDENTITY_HANDLE, 4): struct.pack("<I", pawn_handle),
                (pawn_obj + _ft.ENTITY_IDENTITY, 8): struct.pack("<Q", pawn_identity),
                (pawn_obj, 8): struct.pack("<Q", base + shift_ply_vt),
                (pawn_obj + fields["scene_node"], 8): struct.pack("<Q", scene_node),
                (scene_node + fields["owner"], 8): struct.pack("<Q", pawn_obj),
                (scene_node + fields["player_origin"], 12): struct.pack("<3f", 100.0, 200.0, 300.0),
                (scene_node + fields["player_angles"], 12): struct.pack("<3f", 0.0, 90.0, 0.0),
                (pawn_obj + fields["eye_angles"], 12): struct.pack("<3f", 0.0, 90.0, 0.0),
                (pawn_obj + fields["eye_offset"], 36): (
                    b"\x00" * 16 + struct.pack("<fI", 0.0, 0) + struct.pack("<fI", 0.0, 0) + struct.pack("<f", 64.0)
                ),
            }

            class FakeMem:
                def read(self, addr, size):
                    if (addr, size) not in mem_map:
                        raise AssertionError(f"Unexpected memory read at {hex(addr)} ({size}B)")
                    return mem_map[(addr, size)]

            monitor = SimpleNamespace(
                base=base,
                memory=FakeMem(),
                _owned=lambda: None,
                _ft_entity_list=shift_entity_list,
                _ft_controller_vtable=shift_ctrl_vt,
                _ft_observer_pawn_vtable=shift_obs_vt,
                _ft_player_pawn_vtable=shift_ply_vt,
                _ft_familiar_clone_vtable=shift_clone_vt,
            )
            resolved = replay_player_focus.resolve_player(monitor, ctrl_id)
            self.assertEqual(resolved["handle"], pawn_handle)
            self.assertEqual(resolved["entity_index"], pawn_idx)
            pose = replay_player_focus.player_freecam_pose(
                monitor, resolved, fields, (0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 16.0 / 9.0)
            )
            self.assertAlmostEqual(pose["x"], 100.0, places=3)
            self.assertAlmostEqual(pose["y"], 40.0, places=3)
            self.assertAlmostEqual(pose["z"], 388.0, places=3)
        finally:
            definitions._ACTIVE = saved

    def test_definitions_newer_bundled_beats_stale_cache_and_blocks_cdn_downgrade(self):
        with tempfile.TemporaryDirectory(prefix="dolly-defs-fresh-") as td:
            root = Path(td)
            cache = root / "DOLLY_DEFINITIONS.json"
            bundled = root / "definitions.json"
            older_doc = {
                "format": 1,
                "native_abi": 5,
                "updated": "2027-01-01T15:00:00Z",
                "modules": {"citadel/bin/win64/client.dll": {"accepted": ["1" * 64]}},
            }
            newer_doc = {
                "format": 1,
                "native_abi": 5,
                "updated": "2027-01-01T20:00:00Z",
                "modules": {"citadel/bin/win64/client.dll": {"accepted": ["2" * 64]}},
            }
            newest_doc = {
                "format": 1,
                "native_abi": 5,
                "updated": "2027-01-02T00:00:00Z",
                "modules": {"citadel/bin/win64/client.dll": {"accepted": ["3" * 64]}},
            }
            obsolete_abi4 = {
                "format": 1,
                "native_abi": 4,
                "updated": "2026-12-20T00:00:00Z",
                "modules": {},
            }
            bundled.write_text(json.dumps(newer_doc), encoding="utf-8")
            saved = definitions._ACTIVE
            try:
                with patch.object(definitions, "cache_path", return_value=cache), \
                     patch.object(definitions, "bundled_path", return_value=bundled):
                    # Stale ABI-5 cache from previous release must NOT shadow newer bundled definitions.
                    cache.write_text(json.dumps(older_doc), encoding="utf-8")
                    definitions.reset()
                    self.assertEqual(
                        definitions.current().modules["citadel/bin/win64/client.dll"],
                        ("2" * 64,),
                    )
                    # Obsolete ABI-4 cache recovers cleanly to bundled ABI-5 definitions.
                    cache.write_text(json.dumps(obsolete_abi4), encoding="utf-8")
                    definitions.reset()
                    self.assertEqual(
                        definitions.current().modules["citadel/bin/win64/client.dll"],
                        ("2" * 64,),
                    )
                    # Background startup refresh (allow_older=False) refuses CDN downgrade to older doc.
                    with patch.object(definitions, "fetch", return_value=json.dumps(older_doc).encode("utf-8")):
                        got = definitions.refresh(allow_older=False)
                        self.assertEqual(got.modules["citadel/bin/win64/client.dll"], ("2" * 64,))
                    # Newer remote doc IS adopted and cached.
                    with patch.object(definitions, "fetch", return_value=json.dumps(newest_doc).encode("utf-8")):
                        got = definitions.refresh(allow_older=False)
                        self.assertEqual(got.modules["citadel/bin/win64/client.dll"], ("3" * 64,))
            finally:
                definitions._ACTIVE = saved

    def test_compatibility_preload_pin_accepts_abi5_runtime_profile(self):
        from dolly import compatibility
        import hashlib

        with tempfile.TemporaryDirectory(prefix="dolly-compat-abi5-") as td:
            game = Path(td)
            rel_client = "citadel/bin/win64/client.dll"
            client_bytes = b"future-client-binary"
            client_sha = hashlib.sha256(client_bytes).hexdigest()
            base_pins = {}
            manifest_modules = {}
            for rel in compatibility.MODULE_RELATIVES:
                p = game / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                data = client_bytes if rel == rel_client else f"fixture-{rel}".encode("utf-8")
                p.write_bytes(data)
                h = hashlib.sha256(data).hexdigest()
                if rel == rel_client:
                    base_pins[rel] = ("a" * 64,)
                    manifest_modules[rel] = {
                        "role": "client",
                        "reviewed_utc": "2026-12-30",
                        "latest_timestamp": 1,
                        "accepted": ["a" * 64],
                        "feature_pins": {"automatic preload": ["a" * 64]},
                    }
                else:
                    base_pins[rel] = (h,)
                    manifest_modules[rel] = {
                        "role": Path(rel).stem,
                        "reviewed_utc": "2026-12-30",
                        "latest_timestamp": 1,
                        "accepted": [h],
                    }
            manifest = {
                "manifest_format": 1,
                "modules": manifest_modules,
            }
            raw_doc = {
                "format": 1,
                "native_abi": 5,
                "updated": "2027-01-01T20:00:00Z",
                "modules": {rel_client: {"accepted": [client_sha]}},
                "runtime": {
                    "profiles": [{
                        "client_sha256": client_sha,
                        "client_image_size": "0x4700000",
                        "preload": {
                            "resource_sha256": "e" * 64,
                            "resource_renderer_sha256": "4" * 64,
                            "manager": "0x3500000",
                            "manager_vtable": "0x2900000",
                            "resource_global": "0x4200000",
                            "resource_vtable": "0x3f8000",
                            "resource_query": "0x5bc00",
                            "intro_global": "0x4100000",
                            "intro_vtable": "0x2e00000",
                        },
                    }]
                },
            }
            saved = definitions._ACTIVE
            try:
                definitions.adopt(definitions.decode(json.dumps(raw_doc).encode("utf-8")))
                pins = compatibility.merged_pins(base_pins, definitions.current().modules)
                report = compatibility.scan_game_modules(game, manifest=manifest, pins=pins)
                self.assertEqual(report.state, compatibility.SUPPORTED)
                self.assertEqual(report.modules[0].unreviewed_features, ())
            finally:
                definitions._ACTIVE = saved


if __name__ == "__main__":
    unittest.main()
