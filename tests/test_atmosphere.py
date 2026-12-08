"""Sky and fog: the shot model, the DLYATMO1 block, the drawer actions and the sky cache."""
import json
import re
import struct
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace

from dolly import editor_dispatch, editor_wire, skybox, weather
from dolly.path import Keyframe, Project
from dolly.shot_history import ShotHistory
from dolly.weather import WEATHER_OFF, WeatherSettings, preset_settings

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "native" / "include" / "dolly_atmosphere.hpp"
SOURCE = ROOT / "native" / "src" / "dolly_atmosphere.cpp"


def _shot(**changes):
    return Project(name="Sky", keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0),
                                          Keyframe(2, 10, 0, 0, 0, 0, 0)], **changes)


def _foggy(**changes):
    return replace(WEATHER_OFF, fog_color=(0.2, 0.4, 0.6), fog_alpha=0.5, fog_start=300.0,
                   fog_end=5000.0, sky="sunset_dusk", sky_yaw=90.0, sky_exposure=1.5, **changes)


class AtmosphereModel(unittest.TestCase):
    def test_defaults_are_a_no_op_and_stay_out_of_the_shot(self):
        self.assertFalse(WEATHER_OFF.fog_on)
        self.assertFalse(WEATHER_OFF.sky_on)
        self.assertFalse(WEATHER_OFF.atmosphere_used)
        data = WEATHER_OFF.to_dict()
        for key in weather.ATMOSPHERE_DEFAULTS:
            self.assertNotIn(key, data)
        data = preset_settings("rain_storm").to_dict()
        self.assertNotIn("fog_alpha", data)
        self.assertNotIn("sky", data)

    def test_round_trip_through_dict_and_json(self):
        for base in (WEATHER_OFF, preset_settings("ground_fog")):
            with self.subTest(preset=base.preset):
                settings = replace(_foggy(), preset=base.preset)
                settings = replace(base, **{k: getattr(settings, k)
                                            for k in weather.ATMOSPHERE_DEFAULTS})
                data = json.loads(json.dumps(settings.to_dict()))
                self.assertEqual(WeatherSettings.from_dict(data), settings)

    def test_custom_sky_keeps_its_path(self):
        settings = replace(WEATHER_OFF, sky=skybox.SKY_CUSTOM, sky_path=r"C:\Skies\pano.hdr")
        self.assertTrue(settings.sky_on)
        self.assertEqual(WeatherSettings.from_dict(settings.to_dict()), settings)
        # Custom without an image publishes nothing.
        self.assertFalse(replace(WEATHER_OFF, sky=skybox.SKY_CUSTOM).sky_on)

    def test_older_shots_load_with_the_defaults(self):
        data = preset_settings("light_snow").to_dict()
        loaded = WeatherSettings.from_dict(data)
        for key, value in weather.ATMOSPHERE_DEFAULTS.items():
            self.assertEqual(getattr(loaded, key), value)

    def test_validation_rejects_bad_values(self):
        for changes in ({"fog_alpha": 1.5}, {"fog_alpha": float("nan")},
                        {"fog_color": (0.1, 2.0, 0.3)}, {"fog_color": (0.1, 0.2)},
                        {"fog_start": 4000.0, "fog_end": 4000.0}, {"fog_end": 50.0},
                        {"sky": "nowhere"}, {"sky_yaw": 400.0}, {"sky_exposure": 0.0},
                        {"sky": skybox.SKY_CUSTOM, "sky_path": "relative.png"},
                        {"sky": skybox.SKY_CUSTOM, "sky_path": r"C:\sky.bmp"}):
            with self.subTest(changes=changes):
                with self.assertRaises(ValueError):
                    replace(WEATHER_OFF, **changes).validate()

    def test_resets_touch_only_their_own_layer(self):
        settings = _foggy()
        fog = settings.with_fog_reset()
        self.assertFalse(fog.fog_on)
        self.assertEqual(fog.fog_color, weather.FOG_COLOR_DEFAULT)
        self.assertEqual((fog.sky, fog.sky_yaw), (settings.sky, settings.sky_yaw))
        sky = settings.with_sky_reset()
        self.assertFalse(sky.sky_on)
        self.assertEqual((sky.sky_yaw, sky.sky_exposure), (0.0, 1.0))
        self.assertEqual(sky.fog_alpha, settings.fog_alpha)

    def test_a_shot_with_only_sky_and_fog_writes_its_weather(self):
        project = _shot(weather=_foggy())
        data = project.to_dict()
        self.assertIn("weather", data)
        self.assertEqual(Project.from_dict(json.loads(json.dumps(data))).weather, project.weather)
        self.assertNotIn("weather", _shot().to_dict())


class AtmosphereWire(unittest.TestCase):
    def test_layout_and_offset(self):
        self.assertEqual(weather.ATMO_WIRE_BYTES, 580)
        self.assertEqual(weather.ATMO_WIRE_OFFSET, 2 * 1024 * 1024 + 60416)
        from dolly.cinema import CINEMA_OFFSET
        # After the cinematography block (76 bytes), before the scene sandbox page.
        self.assertGreaterEqual(weather.ATMO_WIRE_OFFSET, CINEMA_OFFSET + 76)
        self.assertLessEqual(weather.ATMO_WIRE_OFFSET + weather.ATMO_WIRE_BYTES,
                             2 * 1024 * 1024 + 61440)
        header = HEADER.read_text(encoding="utf-8")
        self.assertIn("kWireOffset = 2 * 1024 * 1024 + 60416", header)
        self.assertIn("sizeof(Wire) == 580", header)
        self.assertIn("kPathBytes = 520", header)

    def test_pack_fields(self):
        settings = _foggy()
        packed = settings.pack_atmosphere_wire(7)
        fields = struct.unpack(weather.ATMO_WIRE_FORMAT, packed)
        magic, sequence, abi, flags, kind, index = fields[:6]
        self.assertEqual((magic, sequence, abi), (b"DLYATMO1", 7, 1))
        self.assertEqual(flags, weather.ATMO_FLAG_FOG | weather.ATMO_FLAG_SKY)
        self.assertEqual((kind, index), (weather.ATMO_SKY_PROCEDURAL, 1))
        self.assertAlmostEqual(fields[6], 0.2, places=6)
        self.assertAlmostEqual(fields[9], 0.5, places=6)
        self.assertEqual(fields[10:14], (300.0, 5000.0, 90.0, 1.5))
        self.assertEqual(fields[14].rstrip(b"\0"), b"")

    def test_defaults_publish_an_inactive_block(self):
        fields = struct.unpack(weather.ATMO_WIRE_FORMAT, WEATHER_OFF.pack_atmosphere_wire(1))
        self.assertEqual(fields[3:5], (0, weather.ATMO_SKY_OFF))

    def test_stock_and_custom_skies_carry_their_file(self):
        stock = replace(WEATHER_OFF, sky="stock_midtown_dusk")
        fields = struct.unpack(weather.ATMO_WIRE_FORMAT,
                               stock.pack_atmosphere_wire(2, r"C:\cache\stock_midtown_dusk.dlysky"))
        self.assertEqual(fields[3:6], (weather.ATMO_FLAG_SKY, weather.ATMO_SKY_STOCK, 2))
        self.assertTrue(fields[14].startswith(b"C:\\cache\\stock_midtown_dusk.dlysky\0"))
        # A stock sky whose cache is not built yet keeps the map's sky.
        fields = struct.unpack(weather.ATMO_WIRE_FORMAT, stock.pack_atmosphere_wire(3, ""))
        self.assertEqual(fields[3:5], (0, weather.ATMO_SKY_OFF))
        custom = replace(WEATHER_OFF, sky=skybox.SKY_CUSTOM, sky_path="C:\\Skies\\\u00e9t\u00e9.png")
        fields = struct.unpack(weather.ATMO_WIRE_FORMAT,
                               custom.pack_atmosphere_wire(4, skybox.sky_file(custom)))
        self.assertEqual(fields[4], weather.ATMO_SKY_CUSTOM)
        self.assertEqual(fields[14].split(b"\0")[0].decode("utf-8"), custom.sky_path)

    def test_weather_block_is_unchanged(self):
        header = (ROOT / "native" / "include" / "dolly_weather_state.hpp").read_text(encoding="utf-8")
        self.assertIn("kWireAbi = 1", header)
        self.assertEqual(len(WEATHER_OFF.pack_wire(1, 0)), 96)


class NativeSync(unittest.TestCase):
    def test_sky_lists_and_limits_match_native(self):
        source = SOURCE.read_text(encoding="utf-8")
        procedural = re.search(r"kProceduralSkies\[kProceduralSkyCount\] = \{(.*?)\};", source, re.S)
        stock = re.search(r"kStockSkies\[kStockSkyCount\] = \{(.*?)\};", source, re.S)
        self.assertEqual(tuple(re.findall(r'"([^"]*)"', procedural.group(1))),
                         tuple(label for _id, label in skybox.PROCEDURAL_SKIES))
        self.assertEqual(tuple(re.findall(r'"([^"]*)"', stock.group(1))),
                         tuple(item[1] for item in skybox.STOCK_SKIES))
        header = HEADER.read_text(encoding="utf-8")
        self.assertIn(f"kProceduralSkyCount = {len(skybox.PROCEDURAL_SKIES)}", header)
        self.assertIn(f"kStockSkyCount = {len(skybox.STOCK_SKIES)}", header)
        self.assertEqual(len(skybox.SKY_IDS), 20)
        for text in ("kFogStartMin = 0.0f, kFogStartMax = 20000.0f",
                     "kFogEndMin = 100.0f, kFogEndMax = 40000.0f",
                     "kFogStartDefault = 200.0f, kFogEndDefault = 4000.0f",
                     "kSkyYawMin = 0.0f, kSkyYawMax = 360.0f",
                     "kSkyExposureMin = 0.1f, kSkyExposureMax = 4.0f",
                     "kFogColorDefault[3] = {0.72f, 0.78f, 0.86f}"):
            self.assertIn(text, header)
        self.assertEqual(weather.FOG_COLOR_DEFAULT, (0.72, 0.78, 0.86))

    def test_action_ids_follow_native(self):
        names = editor_wire.EXTRA_ACTIONS
        start = names.index(editor_wire.ATMOSPHERE_ACTIONS[0])
        self.assertEqual(names[start:start + len(editor_wire.ATMOSPHERE_ACTIONS)],
                         editor_wire.ATMOSPHERE_ACTIONS)
        self.assertEqual(editor_wire.ATMOSPHERE_ACTIONS + editor_wire.ATMOSPHERE_EXTRA_ACTIONS,
                         editor_dispatch.ATMOSPHERE_ACTIONS)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("EditorAction::SetFogColor) == 199", header)
        self.assertIn("EditorAction::ResetAtmosphere) == 206", header)
        self.assertIn("EditorAction::SetFogClearIndoors) == 216", header)
        self.assertIn("EditorAction::SetSkyTint) == 217", header)
        self.assertIn("kEditorActionLast) == 218", header)
        drawer = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        for action in ("SetFogColor", "SetFogOpacity", "SetFogStart", "SetFogEnd", "SetSky",
                       "SetSkyYaw", "SetSkyExposure", "ResetAtmosphere", "SetFogClearIndoors",
                       "SetSkyTint"):
            self.assertIn(f"EditorAction::{action}", drawer)
        # A custom sky shows its file name and a Browse... that reopens the picker.
        self.assertIn("##sky-browse", drawer)
        self.assertIn("atmosphere::choice_of(atmosphere::SkyKind::Custom, 0)", drawer)


class DrawerActions(unittest.TestCase):
    def _app(self, settings=WEATHER_OFF):
        sent, statuses, published = [], [], []
        app = SimpleNamespace(
            busy=False,
            project=_shot(weather=settings),
            camera_tree=None,
            game_path=None,
            status_text=SimpleNamespace(set=statuses.append),
            controller=SimpleNamespace(set_native_weather=lambda s, tick: sent.append(s)),
            _selection_index=lambda _tree: None,
        )
        app.history = ShotHistory(app.project)
        app._mark_dirty = lambda: app.history.record(
            app.project, merge_key=getattr(app, "_history_edit_group", None))
        app.sent, app.statuses, app.published = sent, statuses, published
        return app

    def _send(self, app, action, value, pose=None):
        event = {"action": action, "value": value}
        if pose is not None:
            event["pose"] = pose
        return editor_dispatch.dispatch(app, event, None, publish=lambda: app.published.append(1))

    def test_opacity_drag_is_one_undo_step(self):
        app = self._app()
        for value in (10, 25, 40, 55):
            self.assertTrue(self._send(app, "set_fog_opacity", float(value)))
        self.assertAlmostEqual(app.project.weather.fog_alpha, 0.55)
        self.assertEqual(len(app.sent), 4)
        self.assertEqual(app.history.move().project.weather.fog_alpha, 0.0)
        self.assertFalse(app.history.can_undo)

    def test_fog_colour_picker_drag_is_one_undo_step(self):
        app = self._app()
        self._send(app, "set_fog_color", 0, [0.1, 0.2, 0.3, 1, 0, 0, 0])
        self._send(app, "set_fog_color", 0, [0.2, 0.2, 0.3, 1, 0, 0, 0])
        self.assertEqual(app.project.weather.fog_color, (0.2, 0.2, 0.3))
        self.assertEqual(app.history.move().project.weather.fog_color, weather.FOG_COLOR_DEFAULT)
        self.assertFalse(app.history.can_undo)
        for bad in ([0.1, 1.2, 0.3, 1], [0.1, 0.2, 0.3, 2], [0.1, 0.2]):
            with self.subTest(pose=bad):
                with self.assertRaises(ValueError):
                    self._send(app, "set_fog_color", 0, bad)

    def test_start_and_end_push_each_other(self):
        app = self._app()
        self._send(app, "set_fog_start", 4500.0)
        self.assertEqual((app.project.weather.fog_start, app.project.weather.fog_end), (4500.0, 4600.0))
        self._send(app, "set_fog_end", 1000.0)
        self.assertEqual((app.project.weather.fog_start, app.project.weather.fog_end), (900.0, 1000.0))

    def test_sky_choice_yaw_exposure_and_resets(self):
        app = self._app(_foggy())
        self._send(app, "set_sky", float(skybox.SKY_IDS.index("neon_night")))
        self.assertEqual(app.project.weather.sky, "neon_night")
        self.assertEqual(app.statuses[-1], "Sky: Neon Night.")
        self._send(app, "set_sky_yaw", 270.0)
        self._send(app, "set_sky_exposure", 2.0)
        self.assertEqual((app.project.weather.sky_yaw, app.project.weather.sky_exposure), (270.0, 2.0))
        self._send(app, "reset_atmosphere", 1.0)
        self.assertFalse(app.project.weather.sky_on)
        self.assertTrue(app.project.weather.fog_on)
        self._send(app, "reset_atmosphere", 0.0)
        self.assertFalse(app.project.weather.atmosphere_used)
        for action, bad in (("set_sky", 20.0), ("set_sky", 1.5), ("set_sky_yaw", 361.0),
                            ("set_sky_exposure", 0.05), ("set_fog_opacity", 101.0),
                            ("reset_atmosphere", 2.0), ("set_fog_end", float("nan")),
                            ("set_sky", True)):
            with self.subTest(action=action, value=bad):
                with self.assertRaises(ValueError):
                    self._send(app, action, bad)

    def test_custom_sky_opens_the_picker_and_keeps_the_previous_sky(self):
        app = self._app(_foggy())
        self._send(app, "set_sky", float(skybox.SKY_IDS.index("neon_night")))
        scheduled = []
        app._browse_custom_sky = lambda: None
        app.root = SimpleNamespace(after=lambda delay, fn: scheduled.append((delay, fn)))
        before = app.project.weather
        published = len(app.published)
        self._send(app, "set_sky", float(skybox.SKY_IDS.index(skybox.SKY_CUSTOM)))
        self.assertEqual(scheduled, [(0, app._browse_custom_sky)])
        self.assertEqual(app.project.weather, before)
        self.assertEqual(app.project.weather.sky, "neon_night")
        self.assertEqual(len(app.published), published + 1)
        self.assertIn("custom sky image", app.statuses[-1])

    def test_custom_sky_without_a_desktop_picker_only_reports(self):
        app = self._app(_foggy())
        before = app.project.weather
        self._send(app, "set_sky", float(skybox.SKY_IDS.index(skybox.SKY_CUSTOM)))
        self.assertEqual(app.project.weather, before)
        self.assertEqual(app.statuses[-1], "Choose a custom sky image on the desktop Scene page.")

    def test_fog_works_with_the_weather_off(self):
        app = self._app()
        self._send(app, "set_fog_opacity", 60.0)
        self.assertEqual(app.sent[-1].preset, WEATHER_OFF.preset)
        self.assertTrue(app.sent[-1].fog_on)
        self.assertFalse(app.sent[-1].enabled)

    def test_b09_clear_indoors_and_sky_tint_roundtrip_and_reset(self):
        app = self._app(_foggy())
        self._send(app, "set_fog_clear_indoors", 1.0)
        self.assertTrue(app.project.weather.fog_clear_indoors)
        atmo_wire = app.project.weather.pack_atmosphere_wire(1)
        flags = struct.unpack_from("<I", atmo_wire, 16)[0]
        self.assertTrue(flags & weather.ATMO_FLAG_CLEAR_INDOORS)
        self._send(app, "set_sky_tint", 0.0, pose=(0.8, 0.6, 0.4, 1.0, 0.0, 0.0, 0.0))
        self.assertEqual(app.project.weather.sky_tint, (0.8, 0.6, 0.4))
        ext_wire = app.project.weather.pack_atmosphere_ext_wire(2)
        self.assertEqual(len(ext_wire), 28)
        magic, seq, abi, r, g, b = struct.unpack("<8sII3f", ext_wire)
        self.assertEqual((magic, seq, abi), (weather.ATMO_EXT_WIRE_MAGIC, 2, weather.ATMO_EXT_WIRE_ABI))
        self.assertAlmostEqual(r, 0.8, places=5)
        self.assertAlmostEqual(g, 0.6, places=5)
        self.assertAlmostEqual(b, 0.4, places=5)
        # Resetting fog clears fog_clear_indoors; resetting sky clears sky_tint.
        self._send(app, "reset_atmosphere", 0.0)
        self.assertFalse(app.project.weather.fog_clear_indoors)
        self._send(app, "reset_atmosphere", 1.0)
        self.assertEqual(app.project.weather.sky_tint, weather.SKY_TINT_DEFAULT)


def _vtex(face, mips):
    """A minimal compiled BC6H cube texture: header, block table, DATA block, mips smallest first."""
    data_block = bytearray(40)
    struct.pack_into("<HH", data_block, 0, 1, 0x10)
    struct.pack_into("<HHH", data_block, 20, face, face, 1)
    data_block[26], data_block[27] = 19, mips
    head = struct.pack("<IHHII", 68, 12, 1, 8, 1) + struct.pack("<4sII", b"DATA", 8, 40)
    body = b""
    for level in range(mips - 1, -1, -1):
        size = max(1, face >> level)
        blocks = max(1, (size + 3) // 4)
        body += bytes([level]) * (blocks * blocks * 16 * 6)
    return head + bytes(data_block) + body


class SkyCache(unittest.TestCase):
    def test_cube_from_vtex_keeps_mips_largest_first(self):
        face, mips = skybox.cube_from_vtex(_vtex(8, 2))
        self.assertEqual(face, 8)
        self.assertEqual([len(m) for m in mips], [4 * 16 * 6, 16 * 6])
        self.assertEqual((mips[0][0], mips[1][0]), (0, 1))
        # Faces above CACHE_MAX_FACE are dropped.
        face, mips = skybox.cube_from_vtex(_vtex(1024, 3))
        self.assertEqual((face, len(mips)), (512, 2))

    def test_cube_from_vtex_rejects_other_textures(self):
        data = bytearray(_vtex(8, 2))
        data[28 + 26] = 4
        with self.assertRaises(ValueError):
            skybox.cube_from_vtex(bytes(data))
        with self.assertRaises(ValueError):
            skybox.cube_from_vtex(_vtex(8, 2)[:-1])
        with self.assertRaises(ValueError):
            skybox.cube_from_vtex(b"\0" * 8)

    def test_cache_round_trip(self):
        face, mips = skybox.cube_from_vtex(_vtex(8, 2))
        packed = skybox.pack_cache(face, mips, 1234)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "sky.dlysky"
            path.write_bytes(packed)
            self.assertEqual(skybox.read_cache_header(path),
                             (skybox.CACHE_FORMAT_BC6H_CUBE, 8, 2, 1234))
            path.write_bytes(b"DLYSKY02" + packed[8:])
            self.assertIsNone(skybox.read_cache_header(path))
        with self.assertRaises(ValueError):
            skybox.pack_cache(8, [mips[0]] * 2)

    def test_custom_paths(self):
        self.assertEqual(skybox.validate_custom_path(r"D:\Skies\a.JPG"), r"D:\Skies\a.JPG")
        for bad in ("a.png", r"C:\a.exr", r"C:\\" + "x" * 600 + ".png", ""):
            with self.subTest(path=bad):
                with self.assertRaises(ValueError):
                    skybox.validate_custom_path(bad)

    def test_stock_cache_lives_under_local_app_data(self):
        path = skybox.stock_cache_path("stock_dl_dusk", Path("C:/cache"))
        self.assertEqual(path.name, "stock_dl_dusk.dlysky")
        self.assertIn("skybox", str(skybox.cache_directory()).lower())
        self.assertEqual(skybox.sky_file(WEATHER_OFF), "")


if __name__ == "__main__":
    unittest.main()
