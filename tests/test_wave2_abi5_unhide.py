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


if __name__ == "__main__":
    unittest.main()
