"""Shot Post-FX (dolly.post_fx): the DLYPFX01 wire, the saved shot, custom
.cube import, the bridge block, the drawer actions 223..228 and Stage Collab."""
from __future__ import annotations

from dataclasses import replace
import json
import os
from pathlib import Path
import re
import struct
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest import mock

from dolly import collab_protocol, collab_session, editor_wire, post_fx
from dolly.editor_actions import ACTION_ORDER
from dolly.path import LATEST_FORMAT_VERSION, POST_FX_FORMAT_VERSION, Project
import test_scene_sandbox_wire as sandbox_cases

ROOT = Path(__file__).resolve().parents[1]
WIRE_HEADER = ROOT / "native" / "include" / "dolly_post_fx_wire.hpp"
EDITOR_HEADER = ROOT / "native" / "include" / "dolly_editor.hpp"
LUT_SOURCE = ROOT / "native" / "src" / "dolly_cube_lut.cpp"


def cube(size=2, rows=None, header="", trailer=""):
    """A small identity .cube (red fastest)."""
    if rows is None:
        step = 1.0 / (size - 1)
        rows = [f"{r * step:.6f} {g * step:.6f} {b * step:.6f}"
                for b in range(size) for g in range(size) for r in range(size)]
    return (f"{header}LUT_3D_SIZE {size}\n" + "\n".join(rows) + "\n" + trailer).encode("utf-8")


def active():
    return replace(post_fx.POST_FX_DEFAULT, lut_enabled=True, lut_preset="teal_amber",
                   lut_intensity=0.6, halation_enabled=True, halation_amount=0.75,
                   warp_mode="panini", warp_strength=0.3, grain_enabled=True, grain_size=2.0)


class WireTests(unittest.TestCase):
    def test_layout_matches_the_native_header(self):
        header = WIRE_HEADER.read_text(encoding="utf-8")
        self.assertEqual(post_fx.WIRE.size, 152)
        self.assertEqual(post_fx.WIRE.format, "<8s5I15f64s")
        self.assertIn('"<8s5I15f64s"', header)
        self.assertIn(f"kWireOffset == {post_fx.WIRE_OFFSET}", header)
        self.assertEqual(post_fx.WIRE_OFFSET, 2273536)
        self.assertIn("constexpr std::uint32_t kWireAbi = 1;", header)
        self.assertIn("'D', 'L', 'Y', 'P', 'F', 'X', '0', '1'", header)
        self.assertIn("kFlagWarpHold = 1u << 6", header)

    def test_ranges_and_defaults_match_the_native_header(self):
        header = WIRE_HEADER.read_text(encoding="utf-8")
        body = header.split("constexpr Range kRanges[kParamCount] = {", 1)[1].split("};", 1)[0]
        ranges = re.findall(r"\{([-\d.]+)f, ([-\d.]+)f\},\s*// (\w+)", body)
        self.assertEqual([name for *_, name in ranges], list(post_fx.PARAM_NAMES))
        for (low, high, name), (field, plow, phigh, _) in zip(ranges, post_fx.PARAMS):
            self.assertEqual((float(low), float(high)), (plow, phigh), name)
        defaults = header.split("constexpr float kDefaults[kParamCount] = {", 1)[1].split("};", 1)[0]
        values = [float(v) for v in re.findall(r"([-\d.]+)f", defaults)]
        self.assertEqual(values, [d for *_, d in post_fx.PARAMS])
        self.assertIn("kDefaultPreset = 1;", header)
        self.assertEqual(post_fx.PRESETS[1], post_fx.POST_FX_DEFAULT.lut_preset)

    def test_preset_labels_match_native(self):
        source = LUT_SOURCE.read_text(encoding="utf-8")
        for name in post_fx.PRESETS:
            self.assertIn(f'"{post_fx.PRESET_LABELS[name]}"', source)

    def test_round_trip_and_flags(self):
        settings = active()
        data = settings.pack_wire(7, warp_hold=True)
        magic, seq, abi, flags, warp, preset = struct.unpack_from("<8s5I", data)
        self.assertEqual((magic, seq, abi), (b"DLYPFX01", 7, 1))
        self.assertEqual(flags, 0b1101011)  # LUT, halation, grain, auto-zoom, hold
        self.assertEqual((warp, preset), (2, 2))
        decoded, hold = post_fx.unpack_wire(data)
        self.assertTrue(hold)
        self.assertEqual(decoded, settings)
        _, hold = post_fx.unpack_wire(settings.pack_wire(8))
        self.assertFalse(hold)

    def test_custom_file_only_rides_with_the_custom_preset(self):
        named = replace(post_fx.POST_FX_DEFAULT, lut_file="Film Look.cube")
        self.assertEqual(named.pack_wire()[88:], b"\0" * 64)
        custom = replace(named, lut_preset="custom", lut_enabled=True)
        self.assertEqual(custom.pack_wire()[88:102], b"Film Look.cube")
        self.assertEqual(post_fx.unpack_wire(custom.pack_wire())[0].lut_file, "Film Look.cube")

    def test_decode_rejects_what_native_rejects(self):
        good = bytearray(active().pack_wire())
        cases = {
            "magic": (0, b"DLYPFX02"),
            "abi": (12, struct.pack("<I", 2)),
            "flags": (16, struct.pack("<I", 1 << 7)),
            "warp": (20, struct.pack("<I", 4)),
            "preset": (24, struct.pack("<I", 6)),
            "nan": (28, struct.pack("<f", float("nan"))),
            "inf": (32, struct.pack("<f", float("inf"))),
            "unterminated": (88, b"x" * 64),
            "garbage after nul": (88, b"a.cube\0z"),
        }
        for name, (offset, patch) in cases.items():
            with self.subTest(name):
                data = bytearray(good)
                data[offset:offset + len(patch)] = patch
                with self.assertRaises(ValueError):
                    post_fx.unpack_wire(data)
        with self.assertRaises(ValueError):
            post_fx.unpack_wire(bytes(152))

    def test_decode_clamps_finite_values(self):
        data = bytearray(post_fx.POST_FX_DEFAULT.pack_wire())
        struct.pack_into("<f", data, 28, 5.0)             # lut_intensity
        struct.pack_into("<f", data, 28 + 4 * 12, -3.0)   # grain_size
        decoded, _ = post_fx.unpack_wire(data)
        self.assertEqual(decoded.lut_intensity, 1.0)
        self.assertEqual(decoded.grain_size, 0.5)

    def test_pack_refuses_invalid_settings(self):
        for bad in (replace(post_fx.POST_FX_DEFAULT, grain_size=9.0),
                    replace(post_fx.POST_FX_DEFAULT, warp_mode="tilt"),
                    replace(post_fx.POST_FX_DEFAULT, lut_preset="sepia"),
                    replace(post_fx.POST_FX_DEFAULT, lut_file="../x.cube"),
                    replace(post_fx.POST_FX_DEFAULT, flare_enabled=1)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                bad.pack_wire()

    def test_default_draws_nothing(self):
        self.assertFalse(post_fx.POST_FX_DEFAULT.any_active)
        self.assertEqual(post_fx.summary(post_fx.POST_FX_DEFAULT), "Off")
        self.assertTrue(active().any_active)
        self.assertEqual(post_fx.summary(active()), "Teal & Amber · Halation · Grain · Panini")
        self.assertTrue(replace(post_fx.POST_FX_DEFAULT, warp_mode="fisheye").any_active)
        equisolid = replace(post_fx.POST_FX_DEFAULT, warp_mode="equisolid", warp_strength=0.85)
        self.assertTrue(equisolid.any_active)
        self.assertEqual(post_fx.summary(equisolid), "Equisolid")
        packed = equisolid.pack_wire(11)
        self.assertEqual(struct.unpack_from("<I", packed, 20)[0], 3)
        decoded, hold = post_fx.unpack_wire(packed)
        self.assertFalse(hold)
        self.assertEqual(decoded, equisolid)
        self.assertEqual(post_fx.PostFx.from_dict(equisolid.to_dict()), equisolid)
        self.assertEqual(post_fx.POST_FX_DEFAULT.with_warp_mode(3).warp_mode, "equisolid")
        with self.assertRaisesRegex(ValueError, "equisolid"):
            post_fx.POST_FX_DEFAULT.with_warp_mode(4)


class SavedShotTests(unittest.TestCase):
    def test_dict_shape_matches_the_design(self):
        data = post_fx.POST_FX_DEFAULT.to_dict()
        self.assertEqual(list(data), ["lut", "halation", "flare", "warp", "grain", "vignette"])
        self.assertEqual(data["lut"], {"enabled": False, "preset": "print_film_warm", "file": "",
                                       "intensity": 0.85})
        self.assertEqual(data["warp"], {"mode": "off", "strength": 0.7, "auto_zoom": True})
        self.assertEqual(data["flare"]["dirt"], 0.4)
        self.assertEqual(post_fx.PostFx.from_dict(data), post_fx.POST_FX_DEFAULT)
        self.assertEqual(post_fx.PostFx.from_dict(active().to_dict()), active())
        self.assertEqual(post_fx.PostFx.from_dict({}), post_fx.POST_FX_DEFAULT)

    def test_load_alias_clamps_and_ignores_unknown_keys(self):
        loaded = post_fx.PostFx.from_dict({
            "lut": {"enabled": True, "preset": "kodak_2383_warm", "intensity": 3.0, "future": 1},
            "grain": {"size": 0.1},
            "sparkle": {"enabled": True},
        })
        self.assertEqual(loaded.lut_preset, "print_film_warm")
        self.assertEqual(loaded.lut_intensity, 1.0)
        self.assertEqual(loaded.grain_size, 0.5)
        self.assertTrue(loaded.lut_enabled)

    def test_load_rejects_wrong_types(self):
        for bad in ({"lut": []}, {"lut": {"enabled": 1}}, {"grain": {"amount": "lots"}},
                    {"grain": {"amount": float("nan")}}, {"warp": {"mode": "tilt"}},
                    {"lut": {"preset": "sepia"}}, {"lut": {"file": "C:/luts/a.cube"}}, []):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                post_fx.PostFx.from_dict(bad)

    def test_project_version_24_only_when_used(self):
        self.assertLessEqual(POST_FX_FORMAT_VERSION, LATEST_FORMAT_VERSION)
        self.assertEqual(POST_FX_FORMAT_VERSION, 24)
        plain = Project(name="Plain").to_dict()
        self.assertNotIn("post_fx", plain)
        self.assertLess(plain["version"], POST_FX_FORMAT_VERSION)
        graded = Project(name="Graded", post_fx=active()).to_dict()
        self.assertEqual(graded["version"], POST_FX_FORMAT_VERSION)
        self.assertEqual(graded["post_fx"], active().to_dict())
        reloaded = Project.from_dict(json.loads(json.dumps(graded)))
        self.assertEqual(reloaded.post_fx, active())
        self.assertEqual(Project.from_dict(plain).post_fx, post_fx.POST_FX_DEFAULT)

    def test_older_versions_refuse_the_key(self):
        graded = Project(name="Graded", post_fx=active()).to_dict()
        graded["version"] = POST_FX_FORMAT_VERSION - 1
        with self.assertRaises(ValueError):
            Project.from_dict(graded)

    def test_project_validate_checks_post_fx(self):
        with self.assertRaises(ValueError):
            Project(name="x", post_fx={"lut": {}}).validate()
        with self.assertRaises(ValueError):
            Project(name="x", post_fx=replace(post_fx.POST_FX_DEFAULT, vignette_amount=2.0)).validate()


class CubeFileTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.luts = self.root / "luts"
        patcher = mock.patch.dict(os.environ, {"DOLLY_LUT_DIR": str(self.luts)})
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_parser_accepts_resolve_style_files(self):
        self.assertEqual(post_fx.parse_cube(cube(2)), 2)
        self.assertEqual(post_fx.parse_cube(cube(17)), 17)
        styled = cube(2, header='\ufeffTITLE "Warm look v2"\r\n# comment\r\nDOMAIN_MIN 0 0 0\r\n'
                                 'DOMAIN_MAX 1 1 1\r\n', trailer="\r\n# end\r\n")
        self.assertEqual(post_fx.parse_cube(styled), 2)
        ranged = cube(2, header="LUT_3D_INPUT_RANGE 0.0 1.0\n")
        self.assertEqual(post_fx.parse_cube(ranged), 2)
        signed = cube(2, rows=["+0.5 -0.25 1e-3"] * 8)
        self.assertEqual(post_fx.parse_cube(signed), 2)

    def test_parser_rejects_what_native_rejects(self):
        cases = {
            "1D": b"LUT_1D_SIZE 4\n0 0 0\n",
            "too small": cube(2).replace(b"SIZE 2", b"SIZE 1"),
            "too large": b"LUT_3D_SIZE 66\n",
            "no size": b"0 0 0\n",
            "short": cube(2, rows=["0 0 0"] * 7),
            "long": cube(2, rows=["0 0 0"] * 9),
            "nan": cube(2, rows=["nan 0 0"] + ["0 0 0"] * 7),
            "inf": cube(2, rows=["0 inf 0"] + ["0 0 0"] * 7),
            "huge": cube(2, rows=["70000 0 0"] + ["0 0 0"] * 7),
            "two values": cube(2, rows=["0 0"] + ["0 0 0"] * 7),
            "hex": cube(2, rows=["0x1 0 0"] + ["0 0 0"] * 7),
            "unknown": cube(2, header="LUT_4D_SIZE 3\n"),
            "late keyword": cube(2, trailer="DOMAIN_MIN 0 0 0\n"),
            "twice": cube(2, header="LUT_3D_SIZE 2\n"),
            "nul": cube(2) + b"\0",
            "empty domain": cube(2, header="DOMAIN_MIN 1 0 0\nDOMAIN_MAX 1 1 1\n"),
            "bad size": b"LUT_3D_SIZE 2.5\n",
        }
        for name, data in cases.items():
            with self.subTest(name), self.assertRaises(ValueError):
                post_fx.parse_cube(data)

    def test_basenames_follow_the_native_rules(self):
        for good in ("a.cube", "Film Look.CUBE", "kodak-2383_v2.cube", "Grade é.cube"):
            self.assertTrue(post_fx.valid_lut_basename(good), good)
        for bad in ("", ".cube", "a.txt", "../a.cube", "a/b.cube", "a\\b.cube", "C:a.cube",
                    ".hidden.cube", " a.cube", "a.cube ", "a..b.cube", "CON.cube", "lpt1.cube",
                    "a\x01.cube", "x" * 59 + ".cube", "a?.cube", None):
            self.assertFalse(post_fx.valid_lut_basename(bad), bad)
        source = LUT_SOURCE.read_text(encoding="utf-8")
        self.assertIn("name.size() >= kLutFileBytes", source)

    def test_import_copies_into_the_lut_folder(self):
        source = self.root / "My Look.cube"
        source.write_bytes(cube(3))
        name = post_fx.import_cube_file(source)
        self.assertEqual(name, "My Look.cube")
        self.assertEqual((self.luts / name).read_bytes(), cube(3))
        # The same file again reuses the copy; other contents get a new name.
        self.assertEqual(post_fx.import_cube_file(source), name)
        source.write_bytes(cube(2))
        self.assertEqual(post_fx.import_cube_file(source), "My Look-2.cube")
        self.assertEqual(sorted(p.name for p in self.luts.iterdir()),
                         ["My Look-2.cube", "My Look.cube"])

    def test_import_sanitizes_names_and_refuses_bad_files(self):
        # Windows device names are never opened; a stored name never uses one.
        with self.assertRaises(ValueError):
            post_fx.import_cube_file(self.root / "CON.cube")
        self.assertEqual(post_fx._safe_basename("con.cube"), "lut_con.cube")
        self.assertEqual(post_fx._safe_basename("a:b?.CUBE"), "a_b_.cube")
        long = self.root / ("x" * 80 + ".cube")
        long.write_bytes(cube(2))
        name = post_fx.import_cube_file(long)
        self.assertTrue(post_fx.valid_lut_basename(name))
        broken = self.root / "broken.cube"
        broken.write_bytes(b"LUT_1D_SIZE 2\n0 0 0\n1 1 1\n")
        with self.assertRaisesRegex(ValueError, "1D LUTs"):
            post_fx.import_cube_file(broken)
        self.assertFalse((self.luts / "broken.cube").exists())
        with self.assertRaises(ValueError):
            post_fx.import_cube_file(self.root / "missing.cube")

    def test_lut_directory_defaults_to_local_app_data(self):
        with mock.patch.dict(os.environ, {"LOCALAPPDATA": str(self.root)}, clear=False):
            os.environ.pop("DOLLY_LUT_DIR", None)
            self.assertEqual(post_fx.lut_directory(), self.root / "DeadlockDolly" / "luts")


class BridgeTests(unittest.TestCase):
    def make_bridge(self, size=2297856):
        from dolly.native_bridge import NativeBridge
        bridge = NativeBridge.__new__(NativeBridge)
        bridge._mapping = bytearray(size)
        bridge._atomic32 = bridge._atomic64 = None
        bridge._lock = threading.RLock()
        bridge._closed = False
        bridge._post_fx_sequence = 0
        return bridge

    def test_configure_publishes_a_seqlocked_block(self):
        bridge = self.make_bridge()
        sequence = bridge.configure_post_fx(active(), warp_hold=True)
        self.assertEqual(sequence, 2)
        raw = bytes(bridge._mapping[post_fx.WIRE_OFFSET:post_fx.WIRE_OFFSET + post_fx.WIRE.size])
        self.assertEqual(struct.unpack_from("<I", raw, 8)[0], 2)
        self.assertEqual(post_fx.unpack_wire(raw), (active(), True))
        self.assertEqual(bridge.configure_post_fx(post_fx.POST_FX_DEFAULT), 4)
        # The DLYWAV01 block before it and the Collab page after it are untouched.
        self.assertEqual(bytes(bridge._mapping[:post_fx.WIRE_OFFSET]),
                         bytes(post_fx.WIRE_OFFSET))
        self.assertEqual(bytes(bridge._mapping[post_fx.WIRE_OFFSET + 152:]),
                         bytes(len(bridge._mapping) - post_fx.WIRE_OFFSET - 152))

    def test_configure_rejects_bad_input_and_short_mappings(self):
        bridge = self.make_bridge()
        with self.assertRaises(ValueError):
            bridge.configure_post_fx({"lut": {}})
        with self.assertRaises(ValueError):
            bridge.configure_post_fx(replace(post_fx.POST_FX_DEFAULT, grain_size=0.0))
        self.assertEqual(self.make_bridge(post_fx.WIRE_OFFSET).configure_post_fx(active()), 0)


class ActionTests(unittest.TestCase):
    make_app = sandbox_cases.DispatchTests.make_app
    event = staticmethod(sandbox_cases.DispatchTests.event)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        patcher = mock.patch.dict(os.environ, {"DOLLY_LUT_DIR": str(self.root / "luts")})
        patcher.start()
        self.addCleanup(patcher.stop)

    def dispatch(self, app, action, value, pose=None):
        from dolly import editor_dispatch
        editor_dispatch.dispatch(app, self.event(action, value, pose), bridge=None,
                                 publish=lambda: None)

    def test_action_ids_are_appended_after_the_sky_layer(self):
        names = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(names[223:229], editor_wire.POST_FX_ACTIONS)
        self.assertEqual(names[222], "set_video_layer_sky")
        header = EDITOR_HEADER.read_text(encoding="utf-8")
        enum = header.split("enum class EditorAction", 1)[1].split("};", 1)[0]
        names_in_order = re.findall(r"^\s*(SetPostFx\w+|BrowsePostFxLut|ResetPostFx),?\s*$", enum,
                                    re.MULTILINE)
        self.assertEqual(names_in_order, ["SetPostFxToggle", "SetPostFxScalar", "SetPostFxWarpMode",
                                          "SetPostFxLutPreset", "BrowsePostFxLut", "ResetPostFx",
                                          "SetPostFxOptics"])
        self.assertIn("EditorAction::SetPostFxToggle) == 223", header)
        self.assertIn("EditorAction::ResetPostFx) == 228", header)
        # Live FX filter actions (229..232) follow Post-FX.
        self.assertEqual(names[229], "set_fx_hidden")

    def test_each_edit_is_one_undo_step(self):
        app = self.make_app(history=True)
        self.dispatch(app, "set_post_fx_toggle", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertTrue(app.project.post_fx.lut_enabled)
        self.dispatch(app, "set_post_fx_lut_preset", 3)
        self.assertEqual(app.project.post_fx.lut_preset, "bleach_bypass")
        self.dispatch(app, "set_post_fx_scalar", 11, [0.8, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "set_post_fx_scalar", 11, [0.9, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.post_fx.grain_amount, 0.9)
        self.dispatch(app, "set_post_fx_warp_mode", 3)
        self.assertEqual(app.project.post_fx.warp_mode, "equisolid")
        self.dispatch(app, "set_post_fx_warp_mode", 1)
        self.assertEqual(app.project.post_fx.warp_mode, "fisheye")
        self.dispatch(app, "set_post_fx_toggle", 5, [0, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.post_fx.warp_auto_zoom)
        # A slider drag merges per control.
        self.assertEqual(app.history_keys[2], app.history_keys[3])
        self.assertEqual(app.history_keys[2], ("set_post_fx_scalar", 11))
        state = app.shot_history.move()
        self.assertTrue(state.project.post_fx.warp_auto_zoom)
        state = app.shot_history.move()
        self.assertEqual(state.project.post_fx.warp_mode, "equisolid")
        state = app.shot_history.move()
        self.assertEqual(state.project.post_fx.warp_mode, "off")
        state = app.shot_history.move()
        self.assertEqual(state.project.post_fx.grain_amount, 0.4)
        self.dispatch(app, "reset_post_fx", 0)
        self.assertEqual(app.project.post_fx, post_fx.POST_FX_DEFAULT)

    def test_invalid_payloads_are_refused(self):
        app = self.make_app()
        for action, value, pose in (
                ("set_post_fx_toggle", 6, [1, 0, 0, 0, 0, 0, 0]),
                ("set_post_fx_toggle", 0, [2, 0, 0, 0, 0, 0, 0]),
                ("set_post_fx_toggle", 0.5, [1, 0, 0, 0, 0, 0, 0]),
                ("set_post_fx_scalar", 15, [0.5, 0, 0, 0, 0, 0, 0]),
                ("set_post_fx_scalar", 12, [9.0, 0, 0, 0, 0, 0, 0]),
                ("set_post_fx_scalar", 0, [float("nan"), 0, 0, 0, 0, 0, 0]),
                ("set_post_fx_warp_mode", 4, None),
                ("set_post_fx_lut_preset", 6, None),
                ("set_post_fx_lut_preset", -1, None),
                ("browse_post_fx_lut", 1, None),
                ("reset_post_fx", 2, None)):
            with self.subTest(action=action, value=value), self.assertRaises(ValueError):
                self.dispatch(app, action, value, pose)
        self.assertEqual(app.project.post_fx, post_fx.POST_FX_DEFAULT)

    def test_playback_holds_edits(self):
        app = self.make_app()
        app.playing = True
        self.dispatch(app, "set_post_fx_toggle", 1, [1, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.post_fx.halation_enabled)
        self.assertIn("Stop playback", app.status)

    def test_browse_runs_the_dialog_on_the_main_loop_and_imports(self):
        source = self.root / "Night.cube"
        source.write_bytes(cube(2))
        app = self.make_app(history=True)
        queued = []
        app.root = SimpleNamespace(after=lambda _ms, function: queued.append(function))
        with mock.patch("dolly.editor_dispatch._post_fx_choose_file", return_value=str(source)):
            # Custom with nothing imported yet opens the picker instead.
            self.dispatch(app, "set_post_fx_lut_preset", post_fx.CUSTOM_PRESET)
            self.assertEqual(app.project.post_fx, post_fx.POST_FX_DEFAULT)
            self.assertEqual(len(queued), 1)
            queued.pop()()
        settings = app.project.post_fx
        self.assertEqual((settings.lut_preset, settings.lut_file, settings.lut_enabled),
                         ("custom", "Night.cube", True))
        self.assertTrue((self.root / "luts" / "Night.cube").is_file())
        # Switching away and back keeps the imported file.
        self.dispatch(app, "set_post_fx_lut_preset", 0)
        self.dispatch(app, "set_post_fx_lut_preset", post_fx.CUSTOM_PRESET)
        self.assertEqual(app.project.post_fx.lut_file, "Night.cube")

    def test_browse_refuses_a_bad_file_without_touching_the_shot(self):
        broken = self.root / "broken.cube"
        broken.write_bytes(b"LUT_3D_SIZE 2\n0 0 0\n")
        app = self.make_app()
        queued = []
        app.root = SimpleNamespace(after=lambda _ms, function: queued.append(function))
        with mock.patch("dolly.editor_dispatch._post_fx_choose_file", return_value=str(broken)):
            self.dispatch(app, "browse_post_fx_lut", 0)
            queued.pop()()
        self.assertEqual(app.project.post_fx, post_fx.POST_FX_DEFAULT)
        self.assertIn("LUT not loaded", app.status)

    def test_viewer_is_refused(self):
        from dolly import editor_dispatch
        app = self.make_app()
        app.collab_session = SimpleNamespace(connected=True, is_read_only_viewer=lambda: True)
        for action in editor_wire.POST_FX_ACTIONS:
            with self.subTest(action=action), self.assertRaisesRegex(ValueError, "Read-only"):
                self.dispatch(app, action, 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertTrue(editor_dispatch.collab_stage_edit("set_post_fx_scalar"))
        self.assertFalse(editor_dispatch.collab_stage_edit("browse_post_fx_lut"))

    def test_async_browse_rechecks_playback_and_viewer_role_on_return(self):
        good = self.root / "Late.cube"
        good.write_bytes(cube(2))
        for reason in ("playing", "viewer"):
            with self.subTest(reason=reason):
                app = self.make_app()
                queued = []
                app.root = SimpleNamespace(after=lambda _ms, function: queued.append(function))
                with mock.patch("dolly.editor_dispatch._post_fx_choose_file", return_value=str(good)):
                    self.dispatch(app, "browse_post_fx_lut", 0)
                    if reason == "playing":
                        app.playing = True
                    else:
                        app.collab_session = SimpleNamespace(connected=True, is_read_only_viewer=lambda: True)
                    queued.pop()()
                self.assertEqual(app.project.post_fx, post_fx.POST_FX_DEFAULT)
                self.assertIn("Stop playback" if reason == "playing" else "Read-only", app.status)


class PublicationTests(unittest.TestCase):
    def test_publishes_on_change_and_with_the_warp_hold(self):
        from dolly import editor_publication
        calls = []
        bridge = SimpleNamespace(configure_post_fx=lambda s, warp_hold: calls.append((s, warp_hold)))
        app = SimpleNamespace(project=Project(name="x"), _base_capture=None, _layer_queue=[],
                              _active_layer_take=None, _still_run=None)
        self.assertTrue(editor_publication.publish_post_fx(app, bridge))
        self.assertFalse(editor_publication.publish_post_fx(app, bridge))
        app.project = replace(app.project, post_fx=active())
        self.assertTrue(editor_publication.publish_post_fx(app, bridge))
        app._layer_queue = [("players", "capture")]
        self.assertTrue(editor_publication.publish_post_fx(app, bridge))
        self.assertEqual(calls, [(post_fx.POST_FX_DEFAULT, False), (active(), False),
                                 (active(), True)])
        self.assertTrue(editor_publication.publish_post_fx(app, bridge, force=True))


class CollabTests(unittest.TestCase):
    def test_post_fx_groups_are_shared_stage_keys(self):
        project = Project(name="x", post_fx=active())
        flat = collab_session.project_to_flat(project)
        for group in collab_protocol.POST_FX_FIELDS:
            key = f"post_fx:{group}"
            self.assertIn(key, flat)
            self.assertTrue(collab_protocol.is_valid_key(key))
            self.assertTrue(collab_session.is_shared_key(key))
        self.assertFalse(collab_protocol.is_valid_key("post_fx:sparkle"))
        self.assertEqual(flat["post_fx:warp"], {"mode": "panini", "strength": 0.3, "auto_zoom": True})

    def test_remote_changes_apply_and_bad_values_are_ignored(self):
        project = Project(name="x")
        changed = collab_session.apply_flat_changes(
            project, {"post_fx:grain": {"enabled": True, "amount": 0.7, "size": 2.0}})
        self.assertTrue(changed.post_fx.grain_enabled)
        self.assertEqual(changed.post_fx.grain_amount, 0.7)
        reset = collab_session.apply_flat_changes(changed, {"post_fx:grain": collab_session.DELETE})
        self.assertEqual(reset.post_fx, post_fx.POST_FX_DEFAULT)
        ignored = collab_session.apply_flat_changes(project, {"post_fx:warp": {"mode": "tilt"}})
        self.assertIs(ignored, project)

    def test_round_trip_through_the_flat_map(self):
        source = Project(name="x", post_fx=active())
        target = collab_session.apply_flat_changes(
            Project(name="y"), collab_session.project_to_flat(source))
        self.assertEqual(target.post_fx, active())


if __name__ == "__main__":
    unittest.main()
