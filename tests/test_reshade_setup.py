"""Tests for Dolly's private ReShade.ini setup, custom effects, and runtime validation."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import struct
import tempfile
import unittest
from unittest import mock

from dolly import reshade_setup


def _build_synthetic_pe(machine: int, exports: tuple[str, ...] = ()) -> bytes:
    """Build a minimal valid PE DLL image (headers + optional export section)."""
    pe_off = 0x80
    dos = bytearray(pe_off)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, pe_off)

    is_64 = machine == 0x8664
    opt_size = 240 if is_64 else 224
    num_sections = 1 if exports else 0
    coff = struct.pack("<4sHHIIIHH", b"PE\x00\x00", machine, num_sections, 0, 0, 0, opt_size, 0x2002)

    opt = bytearray(opt_size)
    struct.pack_into("<H", opt, 0, 0x20B if is_64 else 0x10B)
    dd_off = 112 if is_64 else 96

    if not exports:
        return bytes(dos + coff + opt)

    sec_rva = 0x1000
    raw_ptr = 0x400
    # Build export directory inside section at RVA 0x1000:
    # [0..40): IMAGE_EXPORT_DIRECTORY
    # [40..40+4*n): AddressOfNames
    # [40+4*n..): null-terminated ASCII export names
    n = len(exports)
    names_rva = sec_rva + 40
    str_cursor = 40 + 4 * n
    name_rvas = []
    str_blob = bytearray()
    for name in exports:
        name_rvas.append(sec_rva + str_cursor + len(str_blob))
        str_blob.extend(name.encode("ascii") + b"\x00")
    exp_dir = bytearray(40)
    struct.pack_into("<III", exp_dir, 24, n, 0, names_rva)
    sec_data = bytearray(exp_dir)
    for rva in name_rvas:
        sec_data.extend(struct.pack("<I", rva))
    sec_data.extend(str_blob)
    raw_size = ((len(sec_data) + 0x1FF) // 0x200) * 0x200
    sec_data.extend(b"\x00" * (raw_size - len(sec_data)))

    struct.pack_into("<II", opt, dd_off, sec_rva, len(sec_data))
    sec_hdr = struct.pack("<8sIIIIIIHHI", b".edata\x00\x00", len(sec_data), sec_rva, raw_size,
                          raw_ptr, 0, 0, 0, 0, 0x40000040)

    head = bytearray(dos + coff + opt + sec_hdr)
    head.extend(b"\x00" * (raw_ptr - len(head)))
    return bytes(head + sec_data)


class OverlayKeyTests(unittest.TestCase):
    def prepare(self, text):
        folder = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, folder, ignore_errors=True)
        config = folder / "ReShade.ini"
        if text is not None:
            config.write_bytes(text.encode("utf-8"))
        with mock.patch.object(reshade_setup, "bundled_shader_paths", return_value=(None, None)), \
                mock.patch.object(reshade_setup, "bundled_preset", return_value=None), \
                mock.patch.object(reshade_setup, "custom_effect_paths", return_value=(None, None)):
            summary = reshade_setup.prepare_config(config)
        return summary, config.read_bytes().decode("utf-8")

    def test_default_home_key_is_turned_off_and_other_keys_kept(self):
        original = ("[GENERAL]\r\nPresetPath=x.ini\r\n\r\n[INPUT]\r\nKeyEffects=145,0,0,0\r\n"
                    "KeyOverlay=36,0,0,0\r\nKeyScreenshot=44,0,0,0\r\n\r\n[OVERLAY]\r\nTheme=dark\r\n")
        summary, text = self.prepare(original)
        self.assertTrue(summary["changed"])
        self.assertEqual(text, original.replace("KeyOverlay=36,0,0,0", "KeyOverlay=0,0,0,0"))

    def test_missing_key_and_missing_section_are_added(self):
        _summary, text = self.prepare("[INPUT]\nKeyEffects=145,0,0,0\n")
        self.assertEqual(text, "[INPUT]\nKeyEffects=145,0,0,0\nKeyOverlay=0,0,0,0\n")
        _summary, text = self.prepare("[GENERAL]\nPresetPath=x.ini\n")
        self.assertEqual(text, "[GENERAL]\nPresetPath=x.ini\n\n[INPUT]\nKeyOverlay=0,0,0,0\n")
        _summary, text = self.prepare(None)
        self.assertEqual(text, "[INPUT]\r\nKeyOverlay=0,0,0,0\r\n")

    def test_an_already_cleared_key_is_left_untouched(self):
        summary, text = self.prepare("[INPUT]\nKeyOverlay=0,0,0,0\n")
        self.assertFalse(summary["changed"])
        self.assertEqual(text, "[INPUT]\nKeyOverlay=0,0,0,0\n")


class CustomEffectsAndSearchPathsTests(unittest.TestCase):
    def test_nested_shader_packs_are_accepted_recursively(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        nested = root / "MyPack" / "Shaders" / "iMMERSE"
        nested.mkdir(parents=True)
        (nested / "Launchpad.fx").write_text("// shader\n", encoding="utf-8")
        (root / "MyPack" / "Textures").mkdir(parents=True)

        self.assertIsNone(reshade_setup.library_issue(root / "MyPack"))
        shaders, textures = reshade_setup.library_paths(root / "MyPack")
        self.assertEqual(shaders, root / "MyPack" / "Shaders")
        self.assertEqual(textures, root / "MyPack" / "Textures")

    def test_prepare_config_creates_custom_folder_and_merges_recursive_paths(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        config = root / "ReShade" / "ReShade.ini"
        bundled_s = root / "app" / "third_party" / "reshade_shaders" / "Shaders"
        bundled_t = root / "app" / "third_party" / "reshade_shaders" / "Textures"
        bundled_s.mkdir(parents=True)
        bundled_t.mkdir(parents=True)
        extra = root / "ExtraFX" / "Sub"
        extra.mkdir(parents=True)
        (extra / "CustomBloom.fx").write_text("// fx\n", encoding="utf-8")

        config.parent.mkdir(parents=True)
        config.write_text(
            "[GENERAL]\r\n"
            "EffectSearchPaths=.\\,C:\\old\\third_party\\reshade_shaders\\Shaders,D:\\UserFX\\**\r\n"
            "TextureSearchPaths=.\\,C:\\old\\third_party\\reshade_shaders\\Textures\r\n",
            encoding="utf-8",
        )
        with mock.patch.object(reshade_setup, "bundled_shader_paths", return_value=(bundled_s, bundled_t)), \
                mock.patch.object(reshade_setup, "bundled_preset", return_value=None):
            summary = reshade_setup.prepare_config(config, library_root=root / "ExtraFX")

        self.assertTrue(summary["changed"])
        custom_root = config.parent / "Custom"
        self.assertTrue((custom_root / "Shaders").is_dir())
        self.assertTrue((custom_root / "Textures").is_dir())
        self.assertTrue((custom_root / "README.txt").is_file())

        text = config.read_text(encoding="utf-8")
        self.assertNotIn("C:\\old\\third_party\\reshade_shaders", text)
        self.assertIn("D:\\UserFX\\**", text)
        self.assertIn(f"{bundled_s}\\**", text)
        self.assertIn(f"{custom_root}\\**", text)
        self.assertIn(f"{root / 'ExtraFX'}\\**", text)
        self.assertIn(f"{bundled_t}\\**", text)
        # User, Custom, and added FX library folders must precede bundled shaders
        # so newer ReShade 6.9.1 headers are never shadowed by older bundled headers.
        eff_line = next(line for line in text.splitlines() if line.startswith("EffectSearchPaths="))
        self.assertLess(eff_line.index(f"{custom_root}\\**"), eff_line.index(f"{bundled_s}\\**"))
        self.assertLess(eff_line.index(f"{root / 'ExtraFX'}\\**"), eff_line.index(f"{bundled_s}\\**"))
        self.assertLess(eff_line.index("D:\\UserFX\\**"), eff_line.index(f"{bundled_s}\\**"))

        # Second pass is idempotent and preserves user-edited Custom README.
        (custom_root / "README.txt").write_text("user notes", encoding="utf-8")
        with mock.patch.object(reshade_setup, "bundled_shader_paths", return_value=(bundled_s, bundled_t)), \
                mock.patch.object(reshade_setup, "bundled_preset", return_value=None):
            second = reshade_setup.prepare_config(config, library_root=root / "ExtraFX")
        self.assertFalse(second["changed"])
        self.assertEqual((custom_root / "README.txt").read_text(encoding="utf-8"), "user notes")

    def test_existing_bundled_first_ini_migrates_custom_ahead_of_bundled(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        config = root / "ReShade" / "ReShade.ini"
        bundled_s = root / "app" / "third_party" / "reshade_shaders" / "Shaders"
        bundled_t = root / "app" / "third_party" / "reshade_shaders" / "Textures"
        bundled_s.mkdir(parents=True)
        bundled_t.mkdir(parents=True)
        custom_root = config.parent / "Custom"
        config.parent.mkdir(parents=True)
        config.write_text(
            f"[GENERAL]\r\nEffectSearchPaths={bundled_s}\\**,{custom_root}\\**\r\n"
            f"TextureSearchPaths={bundled_t}\\**,{custom_root}\\**\r\n",
            encoding="utf-8",
        )
        with mock.patch.object(reshade_setup, "bundled_shader_paths", return_value=(bundled_s, bundled_t)), \
                mock.patch.object(reshade_setup, "bundled_preset", return_value=None):
            summary = reshade_setup.prepare_config(config)
        self.assertTrue(summary["changed"])
        text = config.read_text(encoding="utf-8")
        eff_line = next(line for line in text.splitlines() if line.startswith("EffectSearchPaths="))
        self.assertLess(eff_line.index(f"{custom_root}\\**"), eff_line.index(f"{bundled_s}\\**"))

    def test_merge_path_list_upgrades_existing_non_recursive_entry_without_duplicating(self):
        merged = reshade_setup.merge_path_list(
            r".\,C:\Shaders,D:\Other",
            [Path(r"C:\Shaders")],
            recursive=True,
        )
        self.assertEqual(merged, r".\,C:\Shaders\**,D:\Other")

    def test_discover_library_does_not_grab_general_dll_folder_for_unrelated_nested_fx(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        desktop = root / "Desktop"
        unrelated = desktop / "OldBackup" / "RandomPack"
        unrelated.mkdir(parents=True)
        (unrelated / "Old.fx").write_text("// fx\n", encoding="utf-8")
        dll = desktop / "ReShade64.dll"
        dll.write_bytes(b"")
        self.assertIsNone(reshade_setup.discover_library(dll))

        # Dedicated reshade-shaders folder beside the DLL IS discovered (even with nested packs).
        pack = desktop / "reshade-shaders" / "Shaders" / "iMMERSE"
        pack.mkdir(parents=True)
        (pack / "Launchpad.fx").write_text("// fx\n", encoding="utf-8")
        self.assertEqual(reshade_setup.discover_library(dll), desktop / "reshade-shaders")


class RuntimeInspectionTests(unittest.TestCase):
    def test_runtime_issue_rejects_non_pe_32bit_missing_exports_and_v5(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)

        junk = root / "not_a_dll.dll"
        junk.write_bytes(b"hello world")
        self.assertIn("not a valid Windows DLL", reshade_setup.runtime_issue(junk) or "")

        x86 = root / "ReShade32.dll"
        x86.write_bytes(_build_synthetic_pe(0x014C, ("ReShadeCreateEffectRuntime", "ReShadeRegisterAddon")))
        self.assertIn("32-bit", reshade_setup.runtime_issue(x86) or "")

        no_exp = root / "Plain64.dll"
        no_exp.write_bytes(_build_synthetic_pe(0x8664, ("SomeOtherExport",)))
        self.assertIn("add-on exports", reshade_setup.runtime_issue(no_exp) or "")

        good = root / "ReShade64.dll"
        good.write_bytes(_build_synthetic_pe(0x8664, ("ReShadeCreateEffectRuntime", "ReShadeRegisterAddon")))
        with mock.patch.object(reshade_setup, "_read_win_file_version", return_value=("6.9.1", 6)):
            reshade_setup._DLL_INSPECT_CACHE.clear()
            self.assertIsNone(reshade_setup.runtime_issue(good))
            self.assertEqual(reshade_setup.runtime_version_label(good), "ReShade 6.9.1")
        with mock.patch.object(reshade_setup, "_read_win_file_version", return_value=("5.9.2", 5)):
            reshade_setup._DLL_INSPECT_CACHE.clear()
            self.assertIn("too old", reshade_setup.runtime_issue(good) or "")

    def test_native_negotiation_and_vendored_v691_headers_match(self):
        repo = Path(__file__).resolve().parents[1]
        src = (repo / "native" / "src" / "dolly_reshade_win.cpp").read_text(encoding="utf-8")
        self.assertIn("kReShadeApiMax = 21", src)
        self.assertIn("kReShadeApiMin = 10", src)
        self.assertIn("negotiate_reshade_api", src)
        self.assertIn("preferred_api_for_version", src)
        self.assertIn("reshade::api::input_source::mouse", src)
        self.assertNotIn("reshade::api::input_source::keyboard", src)
        self.assertIn("GetWindowThreadProcessId", src)
        self.assertIn('SetEnvironmentVariableW(L"RESHADE_DISABLE_INPUT_HOOK", nullptr)', src)
        self.assertGreaterEqual(src.count("publish_existing_raw_registrations()"), 3)

        vendor = repo / "native" / "vendor" / "reshade"
        upstream = json.loads((vendor / "UPSTREAM.json").read_text(encoding="utf-8"))
        self.assertEqual(upstream["tag"], "v6.9.1")
        self.assertEqual(upstream["api_version"], 21)
        for name, expected_hash in upstream["files"].items():
            raw = (vendor / name).read_bytes().replace(b"\r\n", b"\n")
            actual = hashlib.sha256(raw).hexdigest()
            self.assertEqual(actual, expected_hash, f"Hash mismatch for {name}")


class ReShadeLogAndDiagnosticsTests(unittest.TestCase):
    def test_summarize_reshade_log_reads_only_latest_session_and_ignores_api_probe(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        log = root / "ReShade.log"
        log.write_text(
            "10:00:00:000 [1] | INFO  | Initializing crosire's ReShade version '6.8.0'\n"
            "10:00:01:000 [1] | ERROR | Failed to compile 'C:\\Old\\BrokenOld.fx':\n"
            "11:00:00:000 [2] | INFO  | Initializing crosire's ReShade version '6.9.1'\n"
            "11:00:00:100 [2] | ERROR | Failed to register add-on, because the requested API version (21) is not supported (20)!\n"
            "11:00:01:000 [2] | INFO  | Successfully compiled 'C:\\Shaders\\Vignette.fx' in 0.01s.\n",
            encoding="utf-8",
        )
        reshade_setup._LOG_ERROR_CACHE.clear()
        clean = reshade_setup.summarize_reshade_log_errors(log)
        self.assertTrue(clean["log_exists"])
        self.assertEqual(clean["count"], 0)
        self.assertEqual(clean["summary"], "")

        log.write_text(
            "11:00:00:000 [2] | INFO  | Initializing crosire's ReShade version '6.9.1'\n"
            "11:00:01:000 [2] | ERROR | Failed to compile 'C:\\Custom\\Shaders\\OldDOF.fx':\n"
            "C:\\Custom\\Shaders\\OldDOF.fx(42, 1): error X3004: undeclared identifier 'foo'\n"
            "11:00:01:050 [2] | ERROR | Failed to compile 'C:\\Custom\\Shaders\\LegacyLUT.fx':\n",
            encoding="utf-8",
        )
        info = reshade_setup.summarize_reshade_log_errors(log)
        self.assertEqual(info["count"], 2)
        self.assertEqual(info["failed_effects"], ["OldDOF.fx", "LegacyLUT.fx"])
        self.assertIn("2 effects failed to compile", str(info["summary"]))
        self.assertIn("OldDOF.fx", str(info["summary"]))
        self.assertIn("LegacyLUT.fx", str(info["summary"]))

    def test_summarize_reshade_log_reports_input_capture_warning(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        log = root / "ReShade.log"
        log.write_text(
            "12:00:00:000 [3] | INFO  | Initializing crosire's ReShade version '6.9.1'\n"
            "12:00:01:000 [3] | WARN  | Cannot capture input for window 0x00123456 created by a different process.\n",
            encoding="utf-8",
        )
        reshade_setup._LOG_ERROR_CACHE.clear()
        info = reshade_setup.summarize_reshade_log_errors(log)
        self.assertEqual(info["count"], 1)
        self.assertIn("input", str(info["summary"]).lower())

    def test_launcher_strips_inherited_reshade_disable_input_hook_case_insensitively(self):
        from dolly import launcher

        env = {
            "RESHADE_DISABLE_INPUT_HOOK": "1",
            "Reshade_Disable_Input_Hook": "0",
            "reshade_disable_input_hook": "",
            "KEEP_ME": "yes",
        }
        launcher.sanitize_reshade_environment(env)
        self.assertEqual(env, {"KEEP_ME": "yes"})
        repo = Path(__file__).resolve().parents[1]
        src = (repo / "dolly" / "launcher.py").read_text(encoding="utf-8")
        self.assertIn("sanitize_reshade_environment(environment)", src)
        self.assertIn('environment["RESHADE_DISABLE_GRAPHICS_HOOK"] = "1"', src)

    def test_diagnostics_archive_includes_reshade_log_and_ini(self):
        import zipfile
        from dolly import controller, settings as dolly_settings

        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        rs_dir = root / "ReShade"
        rs_dir.mkdir(parents=True)
        rs_ini = rs_dir / "ReShade.ini"
        rs_log = rs_dir / "ReShade.log"
        rs_ini.write_text("[GENERAL]\nEffectSearchPaths=.\\\n", encoding="utf-8")
        rs_log.write_text("12:00:00 [1] | INFO  | Initializing crosire's ReShade version '6.9.1'\n",
                          encoding="utf-8")
        out_zip = root / "diag.zip"
        with mock.patch.object(dolly_settings, "reshade_config_path", return_value=rs_ini):
            controller._write_diagnostics_archive(out_zip, {"ok": True}, "", (), None, ())
        with zipfile.ZipFile(out_zip, "r") as zf:
            names = set(zf.namelist())
            self.assertIn("reshade/ReShade.log", names)
            self.assertIn("reshade/ReShade.ini", names)

    def test_settings_actions_exposes_open_reshade_log(self):
        from dolly.ui.settings_page import SettingsActions
        import dataclasses
        field_names = {f.name for f in dataclasses.fields(SettingsActions)}
        self.assertIn("open_reshade_log", field_names)
        self.assertIn("open_reshade_custom_folder", field_names)
        self.assertIn("configure_reshade_depth", field_names)

    def test_configure_depth_preprocessor_merges_reversed_z_flags_and_preserves_custom(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        ini = root / "ReShade.ini"
        ini.write_text(
            "[GENERAL]\r\n"
            "PreprocessorDefinitions=MY_CUSTOM=42,RESHADE_DEPTH_INPUT_IS_REVERSED=0\r\n",
            encoding="utf-8",
        )
        res = reshade_setup.configure_depth_preprocessor(ini)
        self.assertTrue(res["changed"])
        text = ini.read_text(encoding="utf-8")
        self.assertIn("MY_CUSTOM=42", text)
        self.assertIn("RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN=0", text)
        self.assertIn("RESHADE_DEPTH_INPUT_IS_REVERSED=1", text)
        self.assertIn("RESHADE_DEPTH_INPUT_IS_LOGARITHMIC=0", text)
        # Idempotent second run.
        self.assertFalse(reshade_setup.configure_depth_preprocessor(ini)["changed"])

    def test_prepare_config_seeds_depth_defs_only_when_missing(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        ini = root / "ReShade.ini"
        reshade_setup.prepare_config(ini)
        text = ini.read_text(encoding="utf-8")
        self.assertIn("RESHADE_DEPTH_INPUT_IS_REVERSED=1", text)

        # User custom value is preserved by passive prepare_config.
        ini.write_text("[GENERAL]\nPreprocessorDefinitions=RESHADE_DEPTH_INPUT_IS_REVERSED=0\n",
                       encoding="utf-8")
        reshade_setup.prepare_config(ini)
        self.assertIn("RESHADE_DEPTH_INPUT_IS_REVERSED=0", ini.read_text(encoding="utf-8"))

    def test_list_installed_shaders_groups_custom_packs(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        ini = root / "ReShade.ini"
        pack_a = root / "Custom" / "Shaders" / "iMMERSE"
        pack_a.mkdir(parents=True)
        (pack_a / "MXAO.fx").write_text("// mxao", encoding="utf-8")
        (pack_a / "RTGI.fx").write_text("// rtgi", encoding="utf-8")
        info = reshade_setup.list_installed_shaders(ini)
        self.assertGreaterEqual(info["total_fx"], 2)
        pack_dict = dict(info["packs"])
        self.assertEqual(pack_dict.get("iMMERSE"), 2)
        self.assertIn("iMMERSE (2)", str(info["summary"]))


if __name__ == "__main__":
    unittest.main()
