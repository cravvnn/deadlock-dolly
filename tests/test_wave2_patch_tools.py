"""Offline unit tests for Wave 2 patch-speedup tools (analyze_update.py & check_game_update.py)."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import analyze_update  # noqa: E402
import check_game_update  # noqa: E402
from dolly import definitions, stock_provenance  # noqa: E402


# ---------------------------------------------------------------------------
# Minimal valid PE64 builder with real MSVC x64 RTTI support
# ---------------------------------------------------------------------------

def _align(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def build_synthetic_pe64(
    *,
    image_base: int = 0x180000000,
    timestamp: int = 0x6B1ACC31,
    text_bytes: bytes = b"\xc3" * 0x40,
    rdata_extra: bytes = b"",
    data_extra: bytes = b"",
    rtti_classes: list[str | tuple[str, int]] | None = None,
    duplicate_rtti: list[str] | None = None,
) -> tuple[bytes, dict[str, int]]:
    """Build a valid PE64 image with .text, .rdata, .data and MSVC x64 RTTI structures.

    Returns ``(pe_bytes, vtable_rvas)`` where ``vtable_rvas[cls]`` is the RVA of the
    first vtable slot for each class in ``rtti_classes``.
    """
    text_rva = 0x1000
    rdata_rva = 0x2000
    data_rva = 0x4000

    rdata = bytearray(b"\x00" * 0x20)
    if rdata_extra:
        rdata.extend(rdata_extra)
        while len(rdata) % 8:
            rdata.append(0)

    data = bytearray(b"\x00" * 0x20)
    if data_extra:
        data.extend(data_extra)
        while len(data) % 8:
            data.append(0)

    vtable_rvas: dict[str, int] = {}

    def emit_rtti(cls_name: str, offset: int = 0, copies: int = 1) -> int:
        # TypeDescriptor in .data: [pVFTable:8][spare:8][name:NUL-term]
        while len(data) % 8:
            data.append(0)
        td_rva = data_rva + len(data)
        data.extend(b"\x00" * 16)
        data.extend(b".?AV" + cls_name.encode("ascii") + b"@@\x00")
        while len(data) % 8:
            data.append(0)

        first_vt = 0
        for _ in range(copies):
            while len(rdata) % 8:
                rdata.append(0)
            col_rva = rdata_rva + len(rdata)
            # sig=1 (x64 RVA-based), offset, cdOffset=0, pTypeDescriptor, pClassDescriptor=0, pSelf=col_rva
            rdata.extend(struct.pack("<IIIIII", 1, offset, 0, td_rva, 0, col_rva))
            while len(rdata) % 8:
                rdata.append(0)
            # Meta-pointer immediately preceding vtable[0]
            rdata.extend(struct.pack("<Q", image_base + col_rva))
            vt_rva = rdata_rva + len(rdata)
            # 4 dummy slots pointing into .text
            for slot in range(4):
                rdata.extend(struct.pack("<Q", image_base + text_rva + slot * 4))
            if first_vt == 0:
                first_vt = vt_rva
        return first_vt

    for spec in rtti_classes or []:
        if isinstance(spec, tuple):
            cls_name, off = spec
        else:
            cls_name, off = spec, 0
        vtable_rvas[cls_name] = emit_rtti(cls_name, offset=off, copies=1)

    for cls_name in duplicate_rtti or []:
        vtable_rvas[cls_name] = emit_rtti(cls_name, offset=0, copies=2)

    file_align = 0x200
    sec_align = 0x1000
    text_raw = text_bytes.ljust(_align(max(len(text_bytes), 0x40), file_align), b"\x00")
    rdata_raw = bytes(rdata).ljust(_align(max(len(rdata), 0x40), file_align), b"\x00")
    data_raw = bytes(data).ljust(_align(max(len(data), 0x40), file_align), b"\x00")

    # Adjust section virtual addresses if .rdata grew past 0x2000 bytes
    assert len(text_raw) <= sec_align
    assert len(rdata_raw) <= (data_rva - rdata_rva)

    size_of_headers = 0x200
    text_off = size_of_headers
    rdata_off = text_off + len(text_raw)
    data_off = rdata_off + len(rdata_raw)
    size_of_image = _align(data_rva + len(data_raw), sec_align)

    dos = bytearray(0x80)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 0x80)

    pe_sig = b"PE\x00\x00"
    coff = struct.pack(
        "<HHIIIHH",
        0x8664,      # Machine: AMD64
        3,           # NumberOfSections
        timestamp,   # TimeDateStamp
        0,           # PointerToSymbolTable
        0,           # NumberOfSymbols
        0xF0,        # SizeOfOptionalHeader (PE32+)
        0x2022,      # Characteristics (EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL)
    )

    opt = bytearray(0xF0)
    struct.pack_into("<H", opt, 0, 0x20B)             # Magic: PE32+
    struct.pack_into("<I", opt, 4, len(text_raw))     # SizeOfCode
    struct.pack_into("<I", opt, 16, text_rva)         # AddressOfEntryPoint
    struct.pack_into("<I", opt, 20, text_rva)         # BaseOfCode
    struct.pack_into("<Q", opt, 24, image_base)       # ImageBase
    struct.pack_into("<I", opt, 32, sec_align)        # SectionAlignment
    struct.pack_into("<I", opt, 36, file_align)       # FileAlignment
    struct.pack_into("<H", opt, 40, 6)                # MajorOperatingSystemVersion
    struct.pack_into("<H", opt, 48, 6)                # MajorSubsystemVersion
    struct.pack_into("<I", opt, 56, size_of_image)    # SizeOfImage
    struct.pack_into("<I", opt, 60, size_of_headers)  # SizeOfHeaders
    struct.pack_into("<H", opt, 68, 3)                # Subsystem (CUI)
    struct.pack_into("<I", opt, 108, 16)              # NumberOfRvaAndSizes

    def sec_hdr(name: bytes, vsize: int, rva: int, rsize: int, roff: int, chars: int) -> bytes:
        return struct.pack("<8sIIIIIIHHI", name.ljust(8, b"\x00"), vsize, rva, rsize, roff, 0, 0, 0, 0, chars)

    sec_table = (
        sec_hdr(b".text", len(text_bytes), text_rva, len(text_raw), text_off, 0x60000020)
        + sec_hdr(b".rdata", len(rdata), rdata_rva, len(rdata_raw), rdata_off, 0x40000040)
        + sec_hdr(b".data", len(data), data_rva, len(data_raw), data_off, 0xC0000040)
    )

    headers = bytes(dos) + pe_sig + coff + bytes(opt) + sec_table
    assert len(headers) <= size_of_headers
    headers = headers.ljust(size_of_headers, b"\x00")
    return headers + text_raw + rdata_raw + data_raw, vtable_rvas


def _sample_abi5_patch(*, tag: str = "1", build_label: str = "build_7001") -> dict:
    """Create a complete, schema-valid ABI 5 definitions patch for merge/parse tests."""
    h = lambda seed: hashlib.sha256(f"{tag}:{seed}".encode()).hexdigest()
    prologue = "48895c24104889742418574883ec50488bf2488bd9488b01ff50284885c0740a"
    mask = "01" * 32
    return {
        "format": 1,
        "native_abi": 5,
        "updated": "2027-01-15T12:00:00Z",
        "modules": {
            rel: {"accepted": [h(rel)]}
            for rel in definitions.MODULE_RELATIVES
        },
        "engine": {
            "layouts": {
                build_label: {
                    "demo_global": "0x5ba440",
                    "demo_table": "0x4d9ed8",
                    "engine_table": "0x4e4820",
                    "playing": "0x2d450",
                    "active": "0x73190",
                    "paused": "0x34c30",
                    "seeking": "0x28b30",
                    "tick": "0x34c70",
                    "filename": "0x731e0",
                }
            },
            "profiles": [
                {"sha256": h("bin/win64/engine2.dll"), "image_size": "0x907000", "layout": build_label}
            ],
        },
        "tier0": {
            "layouts": {
                build_label: {
                    "table": "0x313208",
                    "setter": "0x210020",
                    "find": "0x6c730",
                    "data": "0x6c670",
                    "data_slot": 41,
                    "extended": True,
                    "season2_types": True,
                }
            },
            "profiles": [
                {"sha256": h("bin/win64/tier0.dll"), "image_size": "0x3fa000", "layout": build_label}
            ],
        },
        "client": {
            "profiles": [
                {
                    "sha256": h("citadel/bin/win64/client.dll"),
                    "image_size": 0x4663000,
                    "main_view_setup": "0x1ae67f0",
                    "main_view_caller": "0x1ae0214",
                    "primary_vtable": "0x28fa450",
                    "globals": "0x35fef10",
                    "engine_client": "0x40d6890",
                    "render_fraction": "0x38",
                    "camera_layout_revision": 1,
                    "view_setup_delegate": "0x68ddb0",
                    "setup_prologue": prologue,
                    "signature": prologue,
                    "signature_mask": mask,
                }
            ]
        },
        "editing": {
            "configuration_modules": {
                rel: [h(rel)] for rel in definitions.EDITING_MODULE_RELATIVES
            },
            "reviewed_depots": [
                {"1422451": f"900000000000000000{tag}", "1422452": f"800000000000000000{tag}"}
            ],
        },
        "runtime": {
            "profiles": [
                {
                    "client_sha256": h("citadel/bin/win64/client.dll"),
                    "client_image_size": 0x4663000,
                    "preload": {
                        "resource_sha256": h("bin/win64/resourcesystem.dll"),
                        "resource_renderer_sha256": h("bin/win64/rendersystemdx11.dll"),
                        "manager": "0x3a64da0",
                        "manager_vtable": "0x2d69238",
                        "resource_global": "0x40d6888",
                        "resource_vtable": "0x31df28",
                        "resource_query": "0x109a30",
                        "intro_global": "0x40f73a8",
                        "intro_vtable": "0x2e2e070",
                    },
                    "replay_camera": {
                        "manager": "0x3a63120",
                        "manager_vtable": "0x26bb400",
                        "gameplay_camera_vtable": "0x26bb320",
                        "rules_global": "0x40da8d0",
                        "rules_vtable": "0x28eb6f0",
                        "hud_root": "0x40f6908",
                        "hud_root_vtable": "0x2e2f8f8",
                        "minimap_vtable": "0x2e70a80",
                        "minimap_update": "0x1f78bd0",
                        "minimap_callers": ["0x1f5f730", "0x1f5f7d8", "0x1f5fe34"],
                        "minimap_range_read": "0x1f78e43",
                        "minimap_update_prefix": "48" * 32,
                        "minimap_range_read_bytes": "90" * 15,
                    },
                    "follow_target": {
                        "controller_vtable": "0x295bc80",
                        "controller_final_vtable": "0x295ce80",
                        "observer_pawn_vtable": "0x28d7b18",
                        "player_pawn_vtable": "0x28e47c0",
                        "familiar_clone_pawn_vtable": "0x2b05710",
                        "services_vtables": ["0x2a69fd0", "0x2ab88a0"],
                        "observer_services_offset": "0xe98",
                        "entity_list": "0x37cd338",
                        "controller": "0x408fd38",
                    },
                    "follow_anchor": {
                        "controller": "0x408fd38",
                        "observer_base": "0x2ab88a0",
                        "composition": "0x69e3b0",
                        "blend": "0x6b52c0",
                        "blend_caller": "0x69e5dc",
                        "rig": "0x3a64b50",
                        "manager": "0x3a63120",
                        "manager_table": "0x26bb400",
                        "camera_table": "0x26bb320",
                        "controller_table": "0x295bc80",
                        "entity_list": "0x37cd338",
                        "observer_table": "0x28d7b18",
                        "services_table": "0x2a69fd0",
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
                        "initializer_bytes": "ab" * 21,
                    },
                    "follow_capabilities": {
                        "tier0_sha256": h("bin/win64/tier0.dll"),
                        "tier0_image_size": 0x3fa000,
                        "enabled_ref": "0x3a64b50",
                        "follow_aim_ref": "0x3a648a0",
                        "own_health_ref": "0x40f7408",
                        "refs": {"dist": "0x3a64900"},
                    },
                }
            ]
        },
    }


# ---------------------------------------------------------------------------
# Part 1: analyze_update.py tests
# ---------------------------------------------------------------------------

class AnalyzeUpdateConVarDiffTests(unittest.TestCase):
    def test_load_documented_cvars_supports_command_and_name_schemas(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "SUPPORTED_CAMERA_CVARS.json"
            p.write_text(json.dumps({
                "framing": {"command": "r_aspectratio"},
                "controls": [
                    {"command": "r_depth_of_field_enabled"},
                    {"name": "citadel_camera_dist"},
                ],
                "cvars": ["fog_enable", {"name": "demo_timescale"}, "r_aspectratio"],
            }), encoding="utf-8")
            names = analyze_update.load_documented_cvars(p)
            self.assertEqual(
                names,
                [
                    "r_aspectratio",
                    "r_depth_of_field_enabled",
                    "citadel_camera_dist",
                    "fog_enable",
                    "demo_timescale",
                ],
            )

    def test_offline_rdata_diff_detects_missing_and_newly_discovered_cvars(self):
        rdata_blob = b"\x00" + b"\x00".join([
            b"r_aspectratio",
            b"r_depth_of_field_enabled",
            b"citadel_camera_new_cinematic_mode",
            b"r_citadel_new_bloom_scale",
            b"demo_new_scrub_fast",
            b"lb_enable_new_gi",
            b"sc_disable_new_pass",
            b"fog_new_volumetric_bias",
            b"citadel_hud_new_cinema_bar",
            b"cl_camera_new_rig",
            b"spec_new_free_orbit",
            b"unrelated_random_string",
        ]) + b"\x00"

        pe_bytes, _ = build_synthetic_pe64(rdata_extra=rdata_blob)
        with tempfile.TemporaryDirectory() as tmp:
            dll_path = Path(tmp) / "client.dll"
            dll_path.write_bytes(pe_bytes)
            img = analyze_update.PEImage(dll_path)
            try:
                documented = [
                    "r_aspectratio",
                    "r_depth_of_field_enabled",
                    "r_depth_of_field_removed_cvar",
                ]
                presence, discovered = analyze_update.extract_convars_from_images(
                    {"client.dll": img}, documented
                )
            finally:
                img.close()

        diff = analyze_update.diff_convars(
            documented, doc_presence=presence, discovered=discovered
        )
        self.assertEqual(diff["source"], "offline_rdata")
        self.assertEqual(diff["documented_total"], 3)
        self.assertEqual(diff["removed_or_missing"], ["r_depth_of_field_removed_cvar"])
        self.assertIn("r_aspectratio", diff["documented_present"])
        self.assertIn("r_depth_of_field_enabled", diff["documented_present"])
        self.assertNotIn("r_depth_of_field_enabled",
                         diff["discovered_new_by_prefix"].get("r_depth_of_field", []))
        self.assertEqual(
            diff["discovered_new_by_prefix"]["citadel_camera_"],
            ["citadel_camera_new_cinematic_mode"],
        )
        self.assertEqual(
            diff["discovered_new_by_prefix"]["r_citadel_"],
            ["r_citadel_new_bloom_scale"],
        )
        self.assertEqual(diff["discovered_new_by_prefix"]["demo_"], ["demo_new_scrub_fast"])
        self.assertEqual(diff["discovered_new_by_prefix"]["lb_enable_"], ["lb_enable_new_gi"])
        self.assertEqual(diff["discovered_new_by_prefix"]["sc_disable_"], ["sc_disable_new_pass"])
        self.assertEqual(diff["discovered_new_by_prefix"]["fog_"], ["fog_new_volumetric_bias"])
        self.assertEqual(diff["discovered_new_by_prefix"]["citadel_hud_"], ["citadel_hud_new_cinema_bar"])
        self.assertEqual(diff["discovered_new_by_prefix"]["cl_camera_"], ["cl_camera_new_rig"])
        self.assertEqual(diff["discovered_new_by_prefix"]["spec_"], ["spec_new_free_orbit"])
        self.assertEqual(diff["discovered_new_total"], 9)

    def test_cvar_dump_diff_and_cli_nonzero_on_removed_cvar(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump_path = Path(tmp) / "cvarlist.txt"
            dump_path.write_text(
                "cvar list\n"
                "--------------\n"
                "r_aspectratio : 0 : , cl : Aspect ratio\n"
                "citadel_camera_brand_new : 1 : : test\n"
                "demo_scrub_helper\n",
                encoding="utf-8",
            )
            parsed = analyze_update.parse_cvar_dump(dump_path)
            self.assertEqual(parsed, {"r_aspectratio", "citadel_camera_brand_new", "demo_scrub_helper"})

            diff = analyze_update.diff_convars(
                ["r_aspectratio", "r_depth_of_field_far_blur_radius"],
                dump_names=parsed,
            )
            self.assertEqual(diff["source"], "cvar_dump")
            self.assertEqual(diff["removed_or_missing"], ["r_depth_of_field_far_blur_radius"])
            self.assertEqual(diff["discovered_new_by_prefix"]["citadel_camera_"], ["citadel_camera_brand_new"])

            # CLI must exit 1 when documented ConVars vanish
            fake_report = {
                "install_root": tmp,
                "game_dir": tmp,
                "elapsed_seconds": 0.1,
                "build": {"ClientVersion": "7001", "ServerVersion": "7001", "VersionDate": "Jan 1 2027", "VersionTime": ""},
                "modules": {},
                "cvar_diff": diff,
                "definitions_patch": _sample_abi5_patch(),
            }
            stdout, stderr = io.StringIO(), io.StringIO()
            with patch.object(analyze_update, "analyze_install", return_value=fake_report), \
                    contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                code = analyze_update.main(["--game-dir", tmp, "--json"])
            self.assertEqual(code, 1)
            self.assertIn("r_depth_of_field_far_blur_radius", stderr.getvalue())


class AnalyzeUpdateAdditiveMergeTests(unittest.TestCase):
    def test_merge_definitions_is_strictly_additive_idempotent_and_abi5_valid(self):
        existing_patch = _sample_abi5_patch(tag="1", build_label="build_6965")
        existing = json.loads(json.dumps(existing_patch))
        existing["native_abi"] = 4
        existing["fog_volume"] = {
            "profiles": [
                {
                    "build": 6965,
                    "client_sha256": existing["client"]["profiles"][0]["sha256"],
                    "scenesystem_sha256": existing["modules"]["bin/win64/scenesystem.dll"]["accepted"][0],
                    "live_verified": True,
                }
            ]
        }

        new_patch = _sample_abi5_patch(tag="2", build_label="build_7001")
        # Change engine demo_global so a new layout is created instead of deduplicated
        new_patch["engine"]["layouts"]["build_7001"]["demo_global"] = "0x5bc000"

        merged_once = analyze_update.merge_definitions(existing, new_patch)
        merged_twice = analyze_update.merge_definitions(merged_once, new_patch)

        # Idempotent
        self.assertEqual(merged_once, merged_twice)
        self.assertEqual(merged_once["native_abi"], 5)

        # Never drops existing entries
        self.assertEqual(len(merged_once["client"]["profiles"]), 2)
        self.assertEqual(len(merged_once["engine"]["profiles"]), 2)
        self.assertEqual(len(merged_once["engine"]["layouts"]), 2)
        # tier0 layout had identical values -> deduplicated cleanly to 1 layout
        self.assertEqual(len(merged_once["tier0"]["layouts"]), 1)
        self.assertEqual(len(merged_once["tier0"]["profiles"]), 2)
        self.assertEqual(merged_once["tier0"]["profiles"][1]["layout"], "build_6965")
        self.assertEqual(len(merged_once["runtime"]["profiles"]), 2)
        self.assertEqual(len(merged_once["editing"]["reviewed_depots"]), 2)
        self.assertEqual(len(merged_once["fog_volume"]["profiles"]), 1)
        for rel in definitions.MODULE_RELATIVES:
            self.assertEqual(len(merged_once["modules"][rel]["accepted"]), 2)

        # Passes strict dolly.definitions ABI 5 parser & native serializer
        parsed = definitions.parse(merged_once, native_abi=5)
        self.assertEqual(len(parsed.client_profiles), 2)
        self.assertEqual(len(parsed.runtime_profiles), 2)
        self.assertEqual(len(parsed.reviewed_depots), 2)
        native_txt = definitions.native_document(parsed)
        self.assertIn("abi 5", native_txt)
        self.assertIn("+attach_rt ", native_txt)
        self.assertIn("+follow_anchor ", native_txt)
        self.assertIn("+minimap ", native_txt)

    def test_write_definitions_atomic_replaces_without_leftover_temps(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "definitions.json"
            target.write_text('{"old": true}\n', encoding="utf-8")
            doc = _sample_abi5_patch(tag="9", build_label="build_7009")
            analyze_update.write_definitions_atomic(target, doc)
            loaded = json.loads(target.read_text(encoding="utf-8"))
            self.assertEqual(loaded, doc)
            self.assertEqual([p.name for p in Path(tmp).iterdir()], ["definitions.json"])

    def test_read_installed_depots_parses_all_nested_depots(self):
        with tempfile.TemporaryDirectory() as tmp:
            steamapps = Path(tmp) / "steamapps"
            install_root = steamapps / "common" / "Deadlock"
            install_root.mkdir(parents=True)
            (steamapps / "appmanifest_1422450.acf").write_text(
                '"AppState"\n{\n'
                '  "appid" "1422450"\n'
                '  "InstalledDepots"\n  {\n'
                '    "1422451"\n    {\n      "manifest" "8004249513334903122"\n      "size" "123"\n    }\n'
                '    "1422452"\n    {\n      "manifest" "6143024604142022584"\n    }\n'
                '    "1422456"\n    {\n      "manifest" "2076790546099613716"\n    }\n'
                '  }\n'
                '}\n',
                encoding="utf-8",
            )
            depots = analyze_update.read_installed_depots(install_root)
            self.assertEqual(
                depots,
                {
                    "1422451": "8004249513334903122",
                    "1422452": "6143024604142022584",
                    "1422456": "2076790546099613716",
                },
            )


class AnalyzeUpdateStrictFailureTests(unittest.TestCase):
    def test_require_unique_fails_loudly_on_missing_or_ambiguous(self):
        with self.assertRaisesRegex(analyze_update.AnalysisError, r"client\.globals:.*found 0"):
            analyze_update._require_unique([], "client.globals")
        with self.assertRaisesRegex(analyze_update.AnalysisError, r"client\.globals:.*found 2"):
            analyze_update._require_unique([0x1000, 0x2000], "client.globals")

    def test_rtti_locator_fails_loudly_on_missing_or_ambiguous_vtable(self):
        pe_bytes, vtables = build_synthetic_pe64(
            rtti_classes=["UniqueClass"],
            duplicate_rtti=["AmbiguousClass"],
        )
        with tempfile.TemporaryDirectory() as tmp:
            dll = Path(tmp) / "test.dll"
            dll.write_bytes(pe_bytes)
            img = analyze_update.PEImage(dll)
            try:
                self.assertEqual(img.locate_rtti_vtable("UniqueClass"), vtables["UniqueClass"])
                with self.assertRaisesRegex(analyze_update.AnalysisError, "MissingClass"):
                    img.locate_rtti_vtable("MissingClass")
                with self.assertRaisesRegex(analyze_update.AnalysisError, "ambiguous.*AmbiguousClass"):
                    img.locate_rtti_vtable("AmbiguousClass")
            finally:
                img.close()

    def test_analyze_scenesystem_fails_loudly_when_vtable_or_cvar_missing(self):
        all_10 = [cls for cls, _ in analyze_update.MAP_EDIT_VTABLE_CLASSES] + ["CSceneSystem", "CSceneWorld"]
        # Missing lighting ConVars
        pe_no_cvars, _ = build_synthetic_pe64(rtti_classes=all_10)
        # Missing one Map Edit RTTI class
        cvar_blob = b"\x00" + b"\x00".join(
            s.encode("ascii") for s in analyze_update.MAP_EDIT_LIGHTING_CVARS
        ) + b"\x00"
        pe_missing_cls, _ = build_synthetic_pe64(
            rtti_classes=all_10[1:],
            rdata_extra=cvar_blob,
        )
        with tempfile.TemporaryDirectory() as tmp:
            p1 = Path(tmp) / "scene1.dll"
            p1.write_bytes(pe_no_cvars)
            img1 = analyze_update.PEImage(p1)
            try:
                with self.assertRaisesRegex(analyze_update.AnalysisError, "lighting ConVar"):
                    analyze_update.analyze_scenesystem(img1)
            finally:
                img1.close()

            p2 = Path(tmp) / "scene2.dll"
            p2.write_bytes(pe_missing_cls)
            img2 = analyze_update.PEImage(p2)
            try:
                with self.assertRaisesRegex(analyze_update.AnalysisError, all_10[0]):
                    analyze_update.analyze_scenesystem(img2)
            finally:
                img2.close()

    def test_cli_write_never_touches_definitions_when_analysis_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            defs_path = Path(tmp) / "definitions.json"
            original = '{"preserved": true}\n'
            defs_path.write_text(original, encoding="utf-8")
            stderr = io.StringIO()
            with patch.object(
                analyze_update,
                "analyze_install",
                side_effect=analyze_update.AnalysisError("client.main_view_caller: ambiguous"),
            ), contextlib.redirect_stderr(stderr):
                code = analyze_update.main([
                    "--game-dir", tmp,
                    "--write",
                    "--definitions", str(defs_path),
                ])
            self.assertEqual(code, 1)
            self.assertIn("ANALYSIS FAILED: client.main_view_caller: ambiguous", stderr.getvalue())
            self.assertEqual(defs_path.read_text(encoding="utf-8"), original)


# ---------------------------------------------------------------------------
# Part 2: check_game_update.py Wave 2 blind-spot tests
# ---------------------------------------------------------------------------

class CheckGameUpdateBlindSpotTests(unittest.TestCase):
    def test_blind_spot_1_map_edit_runtime_rtti_and_lighting_cvars(self):
        all_10 = [cls for cls, _ in check_game_update.MAP_EDIT_VTABLE_SPECS]
        cvar_blob = b"\x00" + b"\x00".join(
            s.encode("ascii") for s in check_game_update.MAP_EDIT_LIGHTING_CVARS
        ) + b"\x00"

        pe_ok, vts = build_synthetic_pe64(rtti_classes=all_10, rdata_extra=cvar_blob)
        pe_missing_rtti, _ = build_synthetic_pe64(rtti_classes=all_10[:-1], rdata_extra=cvar_blob)
        pe_missing_cvar, _ = build_synthetic_pe64(rtti_classes=all_10, rdata_extra=b"\x00sc_disable_baked_lighting\x00")

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            hpp = root / "native" / "include" / "dolly_map_edit_runtime.hpp"
            hpp.parent.mkdir(parents=True)

            # Matching static constants -> ok
            exact_lines = [
                f"inline constexpr std::uintptr_t {const} = 0x{vts[cls]:x};"
                for cls, const in check_game_update.MAP_EDIT_VTABLE_SPECS
            ]
            hpp.write_text("\n".join(exact_lines) + "\nvoid set_cvar_resolver(void*);\n", encoding="utf-8")

            scene_path = Path(tmp) / "scenesystem.dll"
            scene_path.write_bytes(pe_ok)
            state, detail = check_game_update.check_map_edit_runtime(scene_path, root=root)
            self.assertEqual(state, "ok", detail)

            # Shifted constants with Wave 2 dynamic RTTI + set_cvar_resolver -> ok (runtime locator)
            shifted_lines = [
                f"inline constexpr std::uintptr_t {const} = 0x{vts[cls] + 0x100:x};"
                for cls, const in check_game_update.MAP_EDIT_VTABLE_SPECS
            ]
            hpp.write_text("\n".join(shifted_lines) + "\nvoid set_cvar_resolver(void*);\n", encoding="utf-8")
            state, detail = check_game_update.check_map_edit_runtime(scene_path, root=root)
            self.assertEqual(state, "ok (runtime locator)", detail)

            # Shifted constants WITHOUT dynamic RTTI -> STALE
            hpp.write_text("\n".join(shifted_lines) + "\n", encoding="utf-8")
            state, detail = check_game_update.check_map_edit_runtime(scene_path, root=root)
            self.assertEqual(state, "STALE", detail)

            # Missing RTTI class -> ERROR
            scene_path.write_bytes(pe_missing_rtti)
            state, detail = check_game_update.check_map_edit_runtime(scene_path, root=root)
            self.assertEqual(state, "ERROR", detail)
            self.assertIn("CSceneLightObject", detail)

            # Missing lighting ConVar -> ERROR
            scene_path.write_bytes(pe_missing_cvar)
            state, detail = check_game_update.check_map_edit_runtime(scene_path, root=root)
            self.assertEqual(state, "ERROR", detail)
            self.assertIn("lb_enable_sunlight", detail)

    def test_blind_spot_4_and_5_runtime_and_follow_anchor_with_nested_braces_and_abi5_fallback(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            game = base / "game"
            repo = base / "repo"
            client = game / check_game_update.CLIENT
            res = game / check_game_update.RESOURCESYSTEM
            ren = game / check_game_update.RENDERSYSTEM
            t0 = game / check_game_update.TIER0
            for p, content in (
                (client, b"client-bin"),
                (res, b"res-bin"),
                (ren, b"ren-bin"),
                (t0, b"tier0-bin"),
            ):
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(content)

            c_h = check_game_update.compatibility.hash_file(client)
            r_h = check_game_update.compatibility.hash_file(res)
            rn_h = check_game_update.compatibility.hash_file(ren)
            t_h = check_game_update.compatibility.hash_file(t0)

            # Write dolly_runtime_generated.hpp with nested brace spans BEFORE RESOURCE_RENDERER_SHA256
            rt_hpp = repo / "native" / "include" / "dolly_runtime_generated.hpp"
            rt_hpp.parent.mkdir(parents=True)
            rt_hpp.write_text(
                f'namespace Preload {{\n'
                f'constexpr char CLIENT_SHA256[] = "{c_h}";\n'
                f'constexpr Span CLIENT_CODE_SPANS[] = {{{{0x100, 8}}, {{0x200, 4}}}};\n'
                f'constexpr char RESOURCE_SHA256[] = "{r_h}";\n'
                f'constexpr char RESOURCE_RENDERER_SHA256[] = "{rn_h}";\n'
                f'}}\n'
                f'namespace ReplayCamera {{\nconstexpr char CLIENT_SHA256[] = "{c_h}";\n}}\n'
                f'namespace FollowCapabilities {{\nconstexpr char TIER0_SHA256[] = "{t_h}";\n}}\n'
                f'namespace AttachRuntime {{\nconstexpr char CLIENT_SHA256[] = "{c_h}";\n}}\n',
                encoding="utf-8",
            )
            ft_py = repo / "dolly" / "follow_target.py"
            ft_py.parent.mkdir(parents=True)
            ft_py.write_text(f'REVIEWED_CLIENT_SHA256 = "{c_h}"\n', encoding="utf-8")

            state, detail = check_game_update.check_runtime_generated(game, root=repo)
            self.assertEqual(state, "ok", detail)

            # Now test ABI 5 definitions.json runtime.profiles fallback when static headers are stale
            client.write_bytes(b"client-new-build")
            new_c_h = check_game_update.compatibility.hash_file(client)
            state_stale, _ = check_game_update.check_runtime_generated(game, root=repo)
            self.assertEqual(state_stale, "STALE")

            raw_defs = {
                "runtime": {
                    "profiles": [
                        {
                            "client_sha256": new_c_h,
                            "client_image_size": 0x4000000,
                            "preload": {"resource_sha256": r_h, "resource_renderer_sha256": rn_h},
                            "replay_camera": {},
                            "follow_target": {},
                            "follow_anchor": {"composition": "0x100"},
                            "attach_runtime": {},
                            "follow_capabilities": {"tier0_sha256": t_h},
                        }
                    ]
                }
            }
            state_rt, detail_rt = check_game_update.check_runtime_generated(game, root=repo, raw_defs=raw_defs)
            self.assertEqual(state_rt, "ok", detail_rt)
            self.assertIn("definitions.json", detail_rt)

            fa_stale, _ = check_game_update.check_follow_anchor_generated(client, root=repo)
            self.assertEqual(fa_stale, "STALE")
            fa_ok, fa_detail = check_game_update.check_follow_anchor_generated(
                client, root=repo, raw_defs=raw_defs
            )
            self.assertEqual(fa_ok, "ok", fa_detail)
            self.assertIn("definitions.json", fa_detail)

            # Real PE byte-proof failure (e.g. off-by-0x30 attach_runtime.initializer) must return ERROR!
            pe_bytes, _ = build_synthetic_pe64(text_bytes=b"\x90" * 64 + bytes.fromhex("83ec2048833a00488bda488bf9752333d2488bcbe8"))
            client.write_bytes(pe_bytes)
            pe_hash = check_game_update.compatibility.hash_file(client)
            pe_view = check_game_update._PEView(pe_bytes)
            bad_defs = {
                "runtime": {
                    "profiles": [
                        {
                            "client_sha256": pe_hash,
                            "client_image_size": pe_view.image_size,
                            "preload": {"resource_sha256": r_h, "resource_renderer_sha256": rn_h},
                            "replay_camera": {},
                            "follow_target": {},
                            "follow_anchor": {},
                            "attach_runtime": {
                                "initializer": "0x1010",  # 0x30 bytes before actual 0x1040!
                                "initializer_bytes": "83ec2048833a00488bda488bf9752333d2488bcbe8",
                            },
                            "follow_capabilities": {"tier0_sha256": t_h},
                        }
                    ]
                }
            }
            st_bad, det_bad = check_game_update.check_runtime_generated(
                game, root=repo, raw_defs=bad_defs, client_pe=pe_view
            )
            self.assertEqual(st_bad, "ERROR", det_bad)
            self.assertIn("attach_runtime.initializer bytes mismatch", det_bad)

            bad_defs["runtime"]["profiles"][0]["attach_runtime"]["initializer"] = "0x1040"
            st_good, det_good = check_game_update.check_runtime_generated(
                game, root=repo, raw_defs=bad_defs, client_pe=pe_view
            )
            self.assertEqual(st_good, "ok", det_good)

    def test_blind_spot_7_renderer_diagnostics(self):
        pe_with_rtti, _ = build_synthetic_pe64(
            timestamp=0x6B1ACC31,
            rtti_classes=["CRenderDeviceDx11"],
        )
        pe_without_rtti, _ = build_synthetic_pe64(
            timestamp=0x6B1ACC31,
            rtti_classes=["SomeOtherClass"],
        )
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            repo = base / "repo"
            hpp = repo / "native" / "include" / "dolly_renderer_diagnostics.hpp"
            hpp.parent.mkdir(parents=True)

            dll = base / "rendersystemdx11.dll"
            dll.write_bytes(pe_with_rtti)
            digest = check_game_update.compatibility.hash_file(dll)
            view = check_game_update._PEView(pe_with_rtti)

            # Exact pin -> ok
            hpp.write_text(
                f'constexpr char kRenSha[] = "{digest}";\n'
                f'constexpr std::uint32_t kRenSize = 0x{view.image_size:x};\n'
                f'constexpr Row kRendererDiagnosticLayouts[] = {{\n'
                f'  {{kRenSha, kRenSize, 0x{view.timestamp:x}u}},\n'
                f'}};\n',
                encoding="utf-8",
            )
            state, detail = check_game_update.check_renderer_diagnostics(dll, root=repo)
            self.assertEqual(state, "ok", detail)
            self.assertIn("exact pin", detail)

            # Unpinned hash, but CRenderDeviceDx11 RTTI present -> ok (optional probe gated)
            hpp.write_text("constexpr Row kRendererDiagnosticLayouts[] = {\n};\n", encoding="utf-8")
            state, detail = check_game_update.check_renderer_diagnostics(dll, root=repo)
            self.assertEqual(state, "ok", detail)
            self.assertIn("CRenderDeviceDx11 RTTI ready", detail)

            # Missing CRenderDeviceDx11 RTTI -> ERROR
            dll.write_bytes(pe_without_rtti)
            state, detail = check_game_update.check_renderer_diagnostics(dll, root=repo)
            self.assertEqual(state, "ERROR", detail)

    def test_blind_spot_10_fog_volume(self):
        with tempfile.TemporaryDirectory() as tmp:
            client = Path(tmp) / "client.dll"
            scene = Path(tmp) / "scenesystem.dll"
            client.write_bytes(b"client-fog")
            scene.write_bytes(b"scene-fog")
            c_h = check_game_update.compatibility.hash_file(client)
            s_h = check_game_update.compatibility.hash_file(scene)

            # Unpinned -> STALE
            state, detail = check_game_update.check_fog_volume(client, scene, definitions.EMPTY)
            self.assertEqual(state, "STALE", detail)

            # Covered in published definitions -> ok
            pub = definitions.parse({
                "format": 1,
                "native_abi": 5,
                "fog_volume": {
                    "profiles": [
                        {
                            "build": 7001,
                            "client_sha256": c_h,
                            "scenesystem_sha256": s_h,
                            "live_verified": True,
                        }
                    ]
                },
            }, native_abi=5)
            state_ok, detail_ok = check_game_update.check_fog_volume(client, scene, pub)
            self.assertEqual(state_ok, "ok", detail_ok)
            self.assertIn("build 7001", detail_ok)

    def test_blind_spot_11_filesystem_stdio(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            repo = base / "repo"
            prof_path = repo / "assets" / "editing" / "profile.json"
            prof_path.parent.mkdir(parents=True)
            fs = base / "filesystem_stdio.dll"
            fs.write_bytes(b"fs-stdio-bytes")
            fs_h = check_game_update.compatibility.hash_file(fs)

            # Covered via assets/editing/profile.json -> ok
            prof_path.write_text(
                json.dumps({"configuration_modules": {check_game_update.FILESYSTEM_STDIO: fs_h}}),
                encoding="utf-8",
            )
            state, detail = check_game_update.check_filesystem_stdio(fs, root=repo)
            self.assertEqual(state, "ok", detail)
            self.assertIn("assets/editing/profile.json", detail)

            # Missing from profile.json, covered via definitions.json -> ok
            prof_path.write_text(json.dumps({"configuration_modules": {}}), encoding="utf-8")
            raw_defs = {
                "editing": {
                    "configuration_modules": {check_game_update.FILESYSTEM_STDIO: [fs_h]}
                }
            }
            state2, detail2 = check_game_update.check_filesystem_stdio(fs, root=repo, raw_defs=raw_defs)
            self.assertEqual(state2, "ok", detail2)
            self.assertIn("definitions.json", detail2)

            # Missing from both -> STALE
            state3, _ = check_game_update.check_filesystem_stdio(fs, root=repo, raw_defs={})
            self.assertEqual(state3, "STALE")

    def test_blind_spot_12_stock_provenance_depot_headroom_and_coverage(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            repo = base / "repo"
            prov = repo / "assets" / "editing" / "stock-provenance.json"
            prov.parent.mkdir(parents=True)

            steamapps = base / "steamapps"
            install_root = steamapps / "common" / "Deadlock"
            install_root.mkdir(parents=True)
            installed_map = {"1422451": "1111111111", "1422452": "2222222222"}
            (steamapps / "appmanifest_1422450.acf").write_text(
                '"AppState"\n{\n  "InstalledDepots"\n  {\n'
                '    "1422451" { "manifest" "1111111111" }\n'
                '    "1422452" { "manifest" "2222222222" }\n'
                '  }\n}\n',
                encoding="utf-8",
            )

            cap = stock_provenance._MAX_REVIEWED_DEPOTS

            # 1. Healthy headroom + covered -> ok
            prov.write_text(json.dumps({"reviewed_depots": [installed_map]}), encoding="utf-8")
            state, detail = check_game_update.check_stock_provenance_depots(install_root, root=repo)
            self.assertEqual(state, "ok", detail)
            self.assertIn(f"1/{cap} depots", detail)

            # 2. Uncovered in stock-provenance.json -> STALE
            prov.write_text(json.dumps({"reviewed_depots": [{"1422451": "999999"}]}), encoding="utf-8")
            state, detail = check_game_update.check_stock_provenance_depots(install_root, root=repo)
            self.assertEqual(state, "STALE", detail)

            # 3. Covered via definitions.json editing.reviewed_depots -> ok
            raw_defs = {"editing": {"reviewed_depots": [installed_map]}}
            state, detail = check_game_update.check_stock_provenance_depots(
                install_root, root=repo, raw_defs=raw_defs
            )
            self.assertEqual(state, "ok", detail)
            self.assertIn("definitions.json", detail)

            # 4. >= 90% of cap -> WARN
            near_cap = [installed_map] + [{"1422451": str(i)} for i in range(1, int(cap * 0.9) + 1)]
            prov.write_text(json.dumps({"reviewed_depots": near_cap}), encoding="utf-8")
            state, detail = check_game_update.check_stock_provenance_depots(install_root, root=repo)
            self.assertEqual(state, "WARN", detail)
            self.assertIn(">=90%", detail)

            # 5. Exceeds cap -> ERROR
            over_cap = [installed_map] + [{"1422451": str(i)} for i in range(1, cap + 2)]
            prov.write_text(json.dumps({"reviewed_depots": over_cap}), encoding="utf-8")
            state, detail = check_game_update.check_stock_provenance_depots(install_root, root=repo)
            self.assertEqual(state, "ERROR", detail)
            self.assertIn("EXCEEDS", detail)

    def test_blind_spot_13_server_dll_change_is_non_blocking_for_native_mode(self):
        report = type("Report", (), {"modules": []})()
        with tempfile.TemporaryDirectory() as tmp, \
                patch.object(check_game_update.compatibility, "scan_game_modules", return_value=report), \
                patch.object(check_game_update, "published_definitions",
                             return_value=check_game_update.published_definitions()), \
                patch.object(check_game_update, "check_native_pin_surfaces", return_value=[]), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            game = Path(tmp) / "game"
            server = game / check_game_update.SERVER
            server.parent.mkdir(parents=True)
            server.write_bytes(b"brand-new-unreviewed-server-dll")
            code = check_game_update.main(["--game-dir", str(game)])
        text = out.getvalue()
        self.assertEqual(code, 0, text)
        self.assertIn("NATIVE_BUILT_IN", text)
        self.assertIn("CHANGED", text)
        self.assertIn("legacy Console mode unlocker pin", text)
        self.assertNotIn("SUMMARY: Dolly release required", text)

    def test_blind_spot_14_runtime_locators_self_heal_confetti_gameplay_and_normalizers(self):
        import confetti_offsets

        report = type("Report", (), {"modules": []})()
        fake_confetti_row = type("Row", (), {"create": 0x123450})()

        with tempfile.TemporaryDirectory() as tmp:
            game = Path(tmp) / "game"
            client = game / check_game_update.CLIENT
            client.parent.mkdir(parents=True)
            pe_bytes, _ = build_synthetic_pe64()
            client.write_bytes(pe_bytes)

            # Case A: client.dll hash is NOT in static tables, but runtime locators succeed -> ok (runtime locator), exit 0
            out_a = io.StringIO()
            with patch.object(check_game_update.compatibility, "scan_game_modules", return_value=report), \
                    patch.object(check_game_update, "published_definitions",
                                 return_value=check_game_update.published_definitions()), \
                    patch.object(confetti_offsets, "scan", return_value=fake_confetti_row), \
                    patch.object(confetti_offsets, "newest_row_matches", return_value=False), \
                    patch.object(
                        check_game_update, "_locate_gameplay_effects_offline",
                        return_value={"controller": 1, "weight": 0x959710, "weight_caller": 2, "option": 3, "screen_caller": 4},
                    ), \
                    patch.object(
                        check_game_update, "_locate_client_normalizers_offline",
                        return_value={"light_normalize": 0x23a7d10, "drop_update": 5, "drop_destroy": 6},
                    ), \
                    patch.object(check_game_update, "check_game_clock_seconds", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_runtime_generated", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_follow_anchor_generated", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_team_colors", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_fog_volume", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_stock_provenance_depots", return_value=("ok", "")), \
                    contextlib.redirect_stdout(out_a):
                code_a = check_game_update.main(["--game-dir", str(game)])
            text_a = out_a.getvalue()
            self.assertEqual(code_a, 0, text_a)
            self.assertGreaterEqual(text_a.count("ok (runtime locator)"), 3, text_a)

            # Case B: runtime locators ALSO fail on unpinned client.dll -> blocks with exit 1
            out_b = io.StringIO()
            with patch.object(check_game_update.compatibility, "scan_game_modules", return_value=report), \
                    patch.object(check_game_update, "published_definitions",
                                 return_value=check_game_update.published_definitions()), \
                    patch.object(confetti_offsets, "scan", side_effect=ValueError("pattern broken")), \
                    patch.object(check_game_update, "_locate_gameplay_effects_offline", return_value=None), \
                    patch.object(check_game_update, "_locate_client_normalizers_offline", return_value=None), \
                    patch.object(check_game_update, "check_game_clock_seconds", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_runtime_generated", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_follow_anchor_generated", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_team_colors", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_fog_volume", return_value=("ok", "")), \
                    patch.object(check_game_update, "check_stock_provenance_depots", return_value=("ok", "")), \
                    contextlib.redirect_stdout(out_b):
                code_b = check_game_update.main(["--game-dir", str(game)])
            text_b = out_b.getvalue()
            self.assertEqual(code_b, 1, text_b)
            self.assertIn("SUMMARY: Dolly release required", text_b)


if __name__ == "__main__":
    unittest.main()
