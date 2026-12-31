"""Cinematography pack: camera Look-At, rack focus, procedural shake and
viewport guides (dolly/cinema.py, its native twin dolly_cinema.hpp, the
DLYCINE1 / DLYSHOT4 wire, the project format and editor actions 188..191)."""
from __future__ import annotations

from dataclasses import replace
from pathlib import Path
import math
import struct
import unittest

from dolly import camera_export, cinema, editor_wire, native_effects, object_picker as picks
from dolly.object_model import PlacedObject
from dolly.path import (ANIM_FORMAT_VERSION, CINEMA_FORMAT_VERSION, LATEST_FORMAT_VERSION,
                        CvarTrack, Keyframe, Project, TrackKey)
import test_anim_timeline as anim_cases

ROOT = Path(__file__).resolve().parents[1]

# The same reference table native/tests/cinema_tests.cpp pins.
SHAKE_REFERENCE = (
    ("handheld", 1.0, 1.0, 1, 0.0, (0.1809958694627795, 0.49312943733052655, -0.0028520793103282973, -0.015156549181804436, 0.009598510586563134, 0.09497054364365744)),
    ("handheld", 1.0, 1.0, 1, 0.5, (0.16890171597811413, 0.038850240582359856, 0.1386996075233186, 0.057864198131883274, 0.1545165915004283, 0.013730712799572742)),
    ("breath", 0.7, 1.5, 42, 3.25, (-0.05429386861329673, -0.05227151547777832, 0.13670917082495848, 0.12149936338104965, 0.004753941678480518, 0.01373222164527947)),
    ("walk", 1.5, 0.75, 7, 2.125, (-0.05443220020898681, 0.4404260226633616, 2.7404044305768442, 0.5087703583122402, 0.10457391105485662, 0.4152822065354742)),
    ("impact", 3.0, 4.0, 9999, 10.0, (1.0852946419245262, -0.4211611544538211, 1.0072771803878762, -0.43453310312634685, 2.834215154282812, -0.6526283919819362)),
    ("walk", 1.0, 1.0, 1234, -1.75, (0.0018307638708397356, 0.3140467803315667, -0.12921530560371958, 0.0500656221057135, 0.2422103261192795, -0.11827053113909138)),
    ("handheld", 2.0, 0.25, 5, 123.456, (0.14768295564869513, 0.11582201953545658, 0.4042357873058381, -0.5723057463066387, 0.20766884144466283, -0.09898671284347849)),
)


def _key(time, x=0.0, y=0.0, z=64.0, pitch=0.0, yaw=0.0, roll=0.0):
    return Keyframe(time=time, x=x, y=y, z=z, pitch=pitch, yaw=yaw, roll=roll, fov=90.0,
                    aspect_ratio=16 / 9)


def _hero(uid=7, position=(400.0, 0.0, 0.0), scale=1.0):
    return PlacedObject(library_id="stock_prop", model="models/heroes_staging/haze/haze.vmdl_c",
                        position=list(position), scale=scale, uid=uid, name="Haze")


def _crate(uid=9, position=(0.0, 300.0, 10.0)):
    return PlacedObject(library_id="stock_prop", model="models/props_street/citi_crate_01.vmdl_c",
                        position=list(position), uid=uid, name="Crate")


class MathParityTests(unittest.TestCase):
    def test_shake_matches_the_native_reference(self):
        for preset, intensity, speed, seed, t, expected in SHAKE_REFERENCE:
            with self.subTest(preset=preset, t=t):
                got = cinema.evaluate_shake(preset, intensity, speed, seed, t)
                for a, b in zip(got, expected):
                    self.assertAlmostEqual(a, b, delta=1e-12)

    def test_hash_and_salt_match_native(self):
        self.assertEqual(cinema.splitmix32(0), 2462723854)
        self.assertEqual(cinema.splitmix32(1), 2527132011)
        self.assertEqual(cinema.splitmix32(0xFFFFFFFF), 920564995)
        self.assertEqual(cinema.channel_salt(5, 2), 3438840106)
        source = (ROOT / "native" / "src" / "dolly_cinema.cpp").read_text(encoding="utf-8")
        for constant in ("0x9E3779B9u", "0x85EBCA6Bu", "0xC2B2AE35u", "0x27D4EB2Du", "1.65",
                         "2.03, 4.17", "0.45, 0.20"):
            self.assertIn(constant, source)

    def test_shake_is_silent_off_and_bounded(self):
        self.assertEqual(cinema.evaluate_shake("off", 3, 1, 1, 2.0), (0.0,) * 6)
        self.assertEqual(cinema.evaluate_shake("handheld", 0, 1, 1, 2.0), (0.0,) * 6)
        with self.assertRaises(ValueError):
            cinema.evaluate_shake("earthquake", 1, 1, 1, 0)
        for step in range(500):
            sample = cinema.evaluate_shake("handheld", 1, 1, 9, step * 0.0137)
            for value, amplitude in zip(sample, (0.6, 0.9, 0.7, 0.45, 0.55, 0.35)):
                self.assertLessEqual(abs(value), amplitude + 1e-12)
        a = cinema.evaluate_shake("handheld", 1, 1, 1, 0.7)
        b = cinema.evaluate_shake("handheld", 1, 1, 2, 0.7)
        self.assertNotEqual(a, b)

    def test_look_at_and_wrap(self):
        pos, tgt = (100.0, -50.0, 64.0), (-300.0, 80.0, 120.0)
        full = cinema.apply_look_at(pos, (10.0, 170.0, 5.0), tgt, 1.0)
        part = cinema.apply_look_at(pos, (10.0, 170.0, 5.0), tgt, 0.35)
        for a, b in zip(full, (-7.584027916167727, 161.99583839408663, 5.0)):
            self.assertAlmostEqual(a, b, delta=1e-9)
        for a, b in zip(part, (3.845590229341296, 167.1985434379303, 5.0)):
            self.assertAlmostEqual(a, b, delta=1e-9)
        # Straight below looks down (+pitch); the shortest way round.
        self.assertAlmostEqual(cinema.apply_look_at(pos, (0, 0, 0), (100, -50, 0), 1)[0], 90.0)
        wrapped = cinema.apply_look_at((0, 0, 0), (0, 170.0, -12.0),
                                       (-100.0, -17.632698070846498, 0.0), 0.5)
        self.assertAlmostEqual(wrapped[1], 180.0, delta=1e-6)
        self.assertEqual(wrapped[2], -12.0)
        self.assertEqual(cinema.apply_look_at(pos, (3, 4, 5), pos, 1), (3, 4, 5))
        self.assertEqual((cinema.wrap180(190), cinema.wrap180(180), cinema.wrap180(-180)),
                         (-170, -180, -180))

    def test_apply_shake_and_rack_focus(self):
        xyz, angles = cinema.apply_shake(
            (100.0, -50.0, 64.0), (12.0, -35.0, 8.0),
            cinema.evaluate_shake("handheld", 1.0, 1.0, 3, 1.3))
        for a, b in zip(xyz + angles, (99.43158544041334, -50.009344978572045,
                                       63.84850682338282, 11.73439807919842,
                                       -34.87683007578459, 8.15735416845982)):
            self.assertAlmostEqual(a, b, delta=1e-9)
        self.assertAlmostEqual(cinema.rack_focus_distance((100.0, -50.0, 64.0),
                                                          (-300.0, 80.0, 120.0), -20.0),
                               404.30649299769146, delta=1e-9)
        self.assertEqual(cinema.rack_focus_distance((0, 0, 0), (0, 0, 0), -5), 1.0)
        self.assertEqual(cinema.rack_focus_distance((0, 0, 0), (1e6, 0, 0), 0), 10000.0)
        pull = cinema.RackFocusFilter()
        got = [pull.sample(r, dt, 0.5) for r, dt in ((100, 0), (200, 1 / 30), (200, 1 / 30),
                                                     (50, 0.25))]
        for a, b in zip(got, (100, 106.44930149683822, 112.48266809570524, 87.89765390069361)):
            self.assertAlmostEqual(a, b, delta=1e-9)
        self.assertEqual(pull.sample(10, 1 / 30, 0.0), 10)
        self.assertEqual(pull.sample(20, -1, 0.5), 20)


class SettingsAndFormatTests(unittest.TestCase):
    def test_validation(self):
        cinema.CINEMA_DEFAULT.validate()
        for bad in (dict(look_at_uid=-1), dict(look_at_uid=True), dict(look_at_anchor="toe"),
                    dict(look_at_weight=1.5), dict(look_at_offset=(0.0, 0.0)),
                    dict(look_at_offset=(0.0, math.nan, 0.0)),
                    dict(look_at_offset=(1001.0, 0.0, 0.0)), dict(focus_offset=501.0),
                    dict(focus_smoothing=2.5), dict(shake_preset="quake"),
                    dict(shake_intensity=3.5), dict(shake_speed=0.2), dict(shake_seed=0),
                    dict(shake_seed=10000), dict(focus_uid=1 << 32)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                replace(cinema.CINEMA_DEFAULT, **bad).validate()

    def test_default_project_stays_byte_identical(self):
        project = Project(name="Plain", keyframes=[_key(0.0), _key(1.0, x=10)])
        data = project.to_dict()
        self.assertNotIn("cinema", data)
        self.assertLess(data["version"], CINEMA_FORMAT_VERSION)
        self.assertEqual(Project.from_dict(data).cinema, cinema.CINEMA_DEFAULT)
        self.assertEqual(native_effects.compile_shot(project)[:8], b"DLYSHOT2")
        self.assertEqual(native_effects.compile_cinema(project), b"")

    def test_cinema_saves_version_18_and_round_trips(self):
        self.assertGreaterEqual(LATEST_FORMAT_VERSION, CINEMA_FORMAT_VERSION)
        self.assertEqual(CINEMA_FORMAT_VERSION, ANIM_FORMAT_VERSION + 1)
        settings = cinema.CinemaSettings(look_at_uid=7, look_at_anchor="chest",
                                         look_at_weight=0.5, look_at_offset=(1.0, 2.0, 3.0),
                                         focus_uid=7, focus_offset=-12.5, focus_smoothing=0.5,
                                         shake_preset="walk", shake_intensity=1.25,
                                         shake_speed=0.5, shake_seed=42)
        project = Project(name="Shot", keyframes=[_key(0.0), _key(1.0)], objects=[_hero()],
                          cinema=settings)
        data = project.to_dict()
        self.assertEqual(data["version"], 18)
        self.assertEqual(Project.from_dict(data).cinema, settings)
        older = dict(data, version=ANIM_FORMAT_VERSION)
        with self.assertRaises(ValueError):
            Project.from_dict(older)
        bad = dict(data, cinema=dict(data["cinema"], shake_preset="quake"))
        with self.assertRaises(ValueError):
            Project.from_dict(bad)

    def test_wire_and_dlyshot4(self):
        settings = cinema.CinemaSettings(look_at_uid=7, look_at_anchor="pelvis",
                                         look_at_weight=0.5, focus_uid=7,
                                         shake_preset="impact", shake_seed=99)
        block = cinema.pack(3, settings)
        self.assertEqual(len(block), 76)
        self.assertEqual(block[:8], b"DLYCINE1")
        self.assertEqual(struct.unpack_from("<3I", block, 8), (3, 1, 0))
        self.assertEqual(cinema.unpack(block), settings)
        for offset, value in ((12, 2), (16, 1), (24, 4), (60, 5)):
            data = bytearray(block)
            data[offset:offset + 4] = struct.pack("<I", value)
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                cinema.unpack(bytes(data))
        project = Project(name="Shot", keyframes=[_key(0.0), _key(1.0)], objects=[_hero()],
                          cinema=settings)
        shot = native_effects.compile_shot(project)
        magic, version, camera, effects, attach, cine, reserved = \
            native_effects.SHOT_HEADER4.unpack_from(shot)
        self.assertEqual((magic, version, attach, cine, reserved), (b"DLYSHOT4", 1, 0, 76, 0))
        self.assertEqual(len(shot), native_effects.SHOT_HEADER4.size + camera + effects + 76)
        self.assertEqual(shot[-76:], cinema.pack(0, settings))
        # The mapping offset sits in the free tail, clear of the weather block.
        header = (ROOT / "native" / "include" / "dolly_cinema.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorCinemaOffset = 2 * 1024 * 1024 + 60128", header)
        self.assertEqual(cinema.CINEMA_OFFSET, 2 * 1024 * 1024 + 60128)
        self.assertGreaterEqual(cinema.CINEMA_OFFSET, editor_wire.SCENE_KEYS_OFFSET + 40)
        self.assertLessEqual(cinema.CINEMA_OFFSET + 76, 2 * 1024 * 1024 + 61440)

    def test_shake_keys_pack_into_native_shot_envelopes(self):
        # Regression: a keyed shake made the cinema block larger than
        # DLYCINE1 alone; the native envelope must accept DLYCINE1 + DLYSHK1.
        from dolly.path import SpeedKey
        lower = cinema.CINEMA_BYTES
        upper = cinema.CINEMA_BYTES + cinema.SHAKE_KEYS_BYTES
        for count in (1, 2, cinema.MAX_SHAKE_KEYS):
            keys = tuple(cinema.ShakeKey(0.25 * i, 0.5 + 0.125 * (i % 5), 1.0 + 0.25 * (i % 3))
                         for i in range(count))
            settings = cinema.CinemaSettings(shake_preset="handheld", shake_seed=5,
                                             shake_keys=keys)
            blob = cinema.pack_shot_cinema(settings)
            self.assertEqual(len(blob), cinema.CINEMA_BYTES + 16 + 12 * count)
            self.assertTrue(lower <= len(blob) <= upper)
            self.assertEqual(blob[lower:lower + 8], b"DLYSHK1\0")
            self.assertEqual(cinema.unpack(blob), settings)
            for speed_keys, magic in (([], b"DLYSHOT4"),
                                      ([SpeedKey(0, 1, "smooth"), SpeedKey(0.5, 0.5, "linear")],
                                       b"DLYSHOT5")):
                project = Project(name="Shot", keyframes=[_key(0.0), _key(1.0)],
                                  cinema=settings, speed_keys=speed_keys)
                shot = native_effects.compile_shot(project)
                with self.subTest(count=count, magic=magic):
                    self.assertEqual(shot[:8], magic)
                    if magic == b"DLYSHOT4":
                        header = native_effects.SHOT_HEADER4.unpack_from(shot)
                        _m, _v, camera, effects, attach, cine, reserved = header
                        speed = 0
                        size = native_effects.SHOT_HEADER4.size
                    else:
                        header = native_effects.SHOT_HEADER5.unpack_from(shot)
                        _m, _v, camera, effects, attach, cine, speed, reserved = header
                        self.assertGreater(speed, 0)
                        size = native_effects.SHOT_HEADER5.size
                    self.assertEqual(reserved, 0)
                    self.assertEqual(cine, len(blob))
                    self.assertTrue(lower <= cine <= upper)
                    self.assertEqual(len(shot), size + camera + effects + attach + cine + speed)
                    start = size + camera + effects + attach
                    self.assertEqual(shot[start:start + cine], blob)
                    self.assertLessEqual(len(shot), native_effects.MAX_SHOT_BYTES)
        # The native envelope check bounds the cinema block the same way.
        source = (ROOT / "native" / "src" / "dolly_effects.cpp").read_text(encoding="utf-8")
        self.assertIn("sizeof(cinema::Wire) + sizeof(cinema::ShakeKeysWire)", source)
        self.assertNotIn("cinema_bytes != sizeof(cinema::Wire)", source)

    def test_framing_flags(self):
        self.assertEqual(cinema.framing_flags(False), 0)
        self.assertEqual(cinema.framing_flags(True), 1)
        guide = cinema.FramingGuide(cinema.GUIDE_SAFE, 1, 60)
        flags = cinema.framing_flags(True, guide)
        self.assertEqual(flags, 0x8000 | 0x4 | 1 << 4 | 60 << 8)
        self.assertEqual(cinema.decode_framing_flags(flags), guide)
        self.assertEqual(cinema.decode_framing_flags(1), cinema.FramingGuide())
        self.assertIsNone(cinema.decode_framing_flags(0))
        self.assertEqual(cinema.framing_flags(True, cinema.FramingGuide(0, 0, 40)), 0)
        self.assertTrue(cinema.valid_framing_flags(flags))
        for bad in (2, 0x8000 | 101 << 8, 0x8000 | 0x8):
            self.assertFalse(cinema.valid_framing_flags(bad))
        packed = editor_wire.pack_framing_grid(2, True, None, guide)
        self.assertEqual(struct.unpack_from("<I", packed, 16)[0], flags)
        self.assertEqual(editor_wire.pack_framing_grid(2, True),
                         editor_wire.FRAMING_GRID.pack(b"DLYGRID1", 2, 1, 1, 0))
        x0, y0, x1, y1 = cinema.matte_rect(1920, 1080, 1)
        self.assertEqual((x0, x1), (0.0, 1920.0))
        self.assertAlmostEqual(y1 - y0, 1920 / 2.39)
        x0, y0, x1, y1 = cinema.matte_rect(1920, 1080, 5)
        self.assertAlmostEqual(x1 - x0, 1080 * 9 / 16)

    def test_four_three_and_square_aspect_slots(self):
        self.assertEqual(len(cinema.ASPECT_PRESETS), cinema.ASPECT_MASK + 1)
        self.assertEqual(cinema.ASPECT_PRESETS[6][0], "4:3")
        self.assertAlmostEqual(cinema.ASPECT_PRESETS[6][1], 4 / 3)
        self.assertEqual(cinema.ASPECT_PRESETS[7], ("1:1 Square", 1.0))
        for slot in (6, 7):
            guide = cinema.FramingGuide(cinema.GUIDE_THIRDS, slot, 50)
            flags = cinema.framing_flags(True, guide)
            self.assertEqual(flags, 0x8000 | cinema.GUIDE_THIRDS | slot << 4 | 50 << 8)
            self.assertTrue(cinema.valid_framing_flags(flags))
            self.assertEqual(cinema.decode_framing_flags(flags), guide)
        # Pillarbox on 16:9 ...
        self.assertEqual(cinema.matte_rect(1920, 1080, 6), (240.0, 0.0, 1680.0, 1080.0))
        self.assertEqual(cinema.matte_rect(1920, 1080, 7), (420.0, 0.0, 1500.0, 1080.0))
        # ... letterbox on a narrower (portrait) viewport.
        self.assertEqual(cinema.matte_rect(1080, 1920, 6), (0.0, 555.0, 1080.0, 1365.0))
        self.assertEqual(cinema.matte_rect(1080, 1920, 7), (0.0, 420.0, 1080.0, 1500.0))
        self.assertEqual(cinema.matte_rect(1920, 1080, 8), (0.0, 0.0, 1920.0, 1080.0))
        # Native mirrors the preset table and the 3-bit bound.
        header = (ROOT / "native" / "include" / "dolly_cinema.hpp").read_text(encoding="utf-8")
        self.assertIn("kAspectPresetCount = 8", header)
        source = (ROOT / "native" / "src" / "dolly_cinema.cpp").read_text(encoding="utf-8")
        self.assertIn("4.0 / 3.0, 1.0}", source)
        drawers = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        self.assertIn('"9:16", "4:3", "1:1 Square"}', drawers)

    def test_removal_clears_targets_in_the_same_edit(self):
        settings = cinema.CinemaSettings(look_at_uid=7, focus_uid=9, shake_preset="breath")
        project = Project(objects=[_hero(), _crate()], cinema=settings)
        removed = picks.remove(project, 0)
        self.assertEqual(removed.cinema.look_at_uid, 0)
        self.assertEqual(removed.cinema.focus_uid, 9)
        self.assertEqual(removed.cinema.shake_preset, "breath")
        cleared = picks.clear_objects(project)
        self.assertEqual((cleared.cinema.look_at_uid, cleared.cinema.focus_uid), (0, 0))
        self.assertEqual(project.cinema, settings)  # the original is untouched


class ExportTests(unittest.TestCase):
    def project(self, **settings):
        return Project(name="Shot", keyframes=[_key(0.0, yaw=90.0), _key(2.0, x=50, yaw=90.0)],
                       objects=[_hero(position=(400.0, 0.0, 0.0), scale=1.5)],
                       cinema=cinema.CinemaSettings(**settings))

    def test_sample_camera_applies_look_at_then_shake(self):
        plain = camera_export.sample_camera(self.project(), 30)
        look = camera_export.sample_camera(self.project(look_at_uid=7, look_at_anchor="head"), 30)
        for frame in look.frames:
            target = (400.0, 0.0, 66.0 * 1.5)
            expected = cinema.apply_look_at(frame.position, (0.0, 90.0, 0.0), target, 1.0)
            for a, b in zip(frame.angles, expected):
                self.assertAlmostEqual(a, b, delta=1e-9)
        self.assertEqual([f.position for f in plain.frames], [f.position for f in look.frames])
        both = camera_export.sample_camera(
            self.project(look_at_uid=7, shake_preset="handheld", shake_seed=3), 30)
        for frame, aimed in zip(both.frames, look.frames):
            xyz, angles = cinema.apply_shake(
                aimed.position, aimed.angles,
                cinema.evaluate_shake("handheld", 1.0, 1.0, 3, frame.phase))
            for a, b in zip(frame.position + frame.angles, xyz + angles):
                self.assertAlmostEqual(a, b, delta=1e-9)

    def test_anchor_follows_the_animated_move(self):
        from dolly import anim_timeline
        hero = _hero()
        timeline, _ = anim_timeline.capture_move({}, 7, 0.0, hero)
        moved = replace(hero, position=[400.0, 200.0, 0.0])
        timeline, _ = anim_timeline.capture_move(timeline, 7, 2.0, moved)
        project = Project(objects=[hero], anim_timeline=timeline)
        self.assertEqual(cinema.anchor_position(project, 7, "origin", 1.0), (400.0, 100.0, 0.0))
        self.assertEqual(cinema.anchor_position(project, 7, "pelvis", 2.0), (400.0, 200.0, 36.0))
        crate = Project(objects=[_crate()])
        self.assertEqual(cinema.anchor_position(crate, 9, "head", 0), (0.0, 300.0, 10.0))
        self.assertIsNone(cinema.anchor_position(crate, 4, "head", 0))

    def test_rack_focus_drives_citadel_focus_without_a_warning(self):
        tracks = [CvarTrack("r_depth_of_field", [TrackKey(0.0, 1)], "step"),
                  CvarTrack("r_citadel_depthoffield_enable", [TrackKey(0.0, 1)], "step"),
                  CvarTrack("r_citadel_depthoffield_aperture_diameter",
                            [TrackKey(0.0, 1.0)], "linear")]
        project = replace(self.project(focus_uid=7, focus_anchor="origin", focus_offset=-10.0,
                                       focus_smoothing=0.25), tracks=tracks)
        take = camera_export.sample_camera(project, 30)
        lenses, notes = camera_export.depth_of_field(project, take.frames)
        self.assertFalse(any("No Citadel focus distance" in note for note in notes))
        pull, previous = cinema.RackFocusFilter(), None
        for frame, lens in zip(take.frames, lenses):
            raw = cinema.rack_focus_distance(frame.position, (400.0, 0.0, 0.0), -10.0)
            dt = frame.time - previous.time if previous else 0.0
            self.assertAlmostEqual(lens[0], pull.sample(raw, dt, 0.25), delta=1e-9)
            previous = frame
        manual = replace(project, cinema=cinema.CINEMA_DEFAULT)
        _lenses, notes = camera_export.depth_of_field(manual, take.frames)
        self.assertTrue(any("No Citadel focus distance" in note for note in notes))


class DispatchTests(unittest.TestCase):
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    event = staticmethod(anim_cases.DispatchTests.event)

    def place(self, app):
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        return app.project.objects[-1].uid

    def test_actions_are_appended_after_the_filmmaker_pack(self):
        names = editor_wire.EXTRA_ACTIONS
        self.assertEqual(names[-100:-96], editor_wire.CINEMA_ACTIONS)
        # Stage FX (192, 193) follows the cinematography pack, then the prop
        # attachment action (194), the camera cut switcher (195, 196), the Stage
        # map events setting (197) and the reference SFX export (198).
        self.assertEqual(names[-96:-94], editor_wire.STAGE_FX_ACTIONS)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorActionLast) == 287", header)
        self.assertIn("EditorAction::SetFramingGuide) == 188", header)
        doc = (ROOT / "docs" / "internal" / "SCENE_SANDBOX_WIRE.md").read_text(encoding="utf-8")
        self.assertRegex(doc, r"kEditorActionLast\) == (?:278|284)")
        for text in ("DLYCINE1", "kFramingExtended", "`set_camera_shake`"):
            self.assertIn(text, doc)

    def test_look_at_focus_and_shake_are_undoable(self):
        app = self.make_app()
        uid = self.place(app)
        self.dispatch(app, "set_camera_look_at", uid, [2, 0.75, 0, 0, 12.0, 0, 0])
        self.assertEqual((app.project.cinema.look_at_uid, app.project.cinema.look_at_anchor,
                          app.project.cinema.look_at_weight, app.project.cinema.look_at_offset),
                         (uid, "chest", 0.75, (0.0, 0.0, 12.0)))
        self.dispatch(app, "set_camera_focus_target", uid, [3, -20.0, 0.5, 0, 0, 0, 0])
        self.assertEqual((app.project.cinema.focus_uid, app.project.cinema.focus_offset,
                          app.project.cinema.focus_smoothing), (uid, -20.0, 0.5))
        self.dispatch(app, "set_camera_shake", 1, [1.5, 2.0, 77, 0, 0, 0, 0])
        self.assertEqual((app.project.cinema.shake_preset, app.project.cinema.shake_intensity,
                          app.project.cinema.shake_speed, app.project.cinema.shake_seed),
                         ("handheld", 1.5, 2.0, 77))
        self.assertEqual(app.shot_history.move().project.cinema.shake_preset, "off")
        app.shot_history.move(redo=True)
        for action, value, pose in (
                ("set_camera_look_at", 424242, [3, 1, 0, 0, 0, 0, 0]),
                ("set_camera_look_at", uid, [4, 1, 0, 0, 0, 0, 0]),
                ("set_camera_look_at", uid, [3, 1.5, 0, 0, 0, 0, 0]),
                ("set_camera_look_at", uid, [3, 1, 0, 0, 0, 0, 1]),
                ("set_camera_focus_target", uid, [3, 600, 0, 0, 0, 0, 0]),
                ("set_camera_focus_target", uid, [3, 0, 3, 0, 0, 0, 0]),
                ("set_camera_shake", 5, [1, 1, 1, 0, 0, 0, 0]),
                ("set_camera_shake", 1, [4, 1, 1, 0, 0, 0, 0]),
                ("set_camera_shake", 1, [1, 0.1, 1, 0, 0, 0, 0]),
                ("set_camera_shake", 1, [1, 1, 0, 0, 0, 0, 0])):
            with self.subTest(action=action, pose=pose), self.assertRaises(ValueError):
                self.dispatch(app, action, value, pose)
        # Deleting the target clears Look-At and focus in the same step.
        self.dispatch(app, "scene_sandbox_delete", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual((app.project.cinema.look_at_uid, app.project.cinema.focus_uid), (0, 0))
        restored = app.shot_history.move().project
        self.assertEqual((restored.cinema.look_at_uid, restored.cinema.focus_uid), (uid, uid))

    def test_framing_guide_is_session_state(self):
        from dolly.settings import AppSettings
        app = self.make_app()
        app.app_settings = AppSettings()

        def commit(**changes):
            app.app_settings = replace(app.app_settings, **changes)
            return app.app_settings
        app._commit_settings = commit
        app._submit = lambda _label, work, done: done(work())
        steps = len(app.history_keys)
        self.dispatch(app, "set_framing_guide", 0, [1, 60, cinema.GUIDE_SAFE, 0, 0, 0, 0])
        self.assertEqual(app.framing_guide, cinema.FramingGuide(cinema.GUIDE_SAFE, 1, 60))
        self.assertTrue(app.app_settings.framing_grid_enabled)
        self.assertEqual(len(app.history_keys), steps)
        for slot, label in ((6, "4:3"), (7, "1:1 Square")):
            self.dispatch(app, "set_framing_guide", 0, [slot, 60, 0, 0, 0, 0, 0])
            self.assertEqual(app.framing_guide, cinema.FramingGuide(0, slot, 60))
            self.assertEqual(cinema.ASPECT_PRESETS[slot][0], label)
        self.assertEqual(len(app.history_keys), steps)
        for value, pose in ((0, [8, 60, 0, 0, 0, 0, 0]), (0, [1.5, 60, 0, 0, 0, 0, 0]),
                            (0, [-1, 60, 0, 0, 0, 0, 0]), (0, [1, 101, 0, 0, 0, 0, 0]),
                            (0, [1, 60, 8, 0, 0, 0, 0]), (1, [1, 60, 1, 0, 0, 0, 0]),
                            (False, [1, 60, 1, 0, 0, 0, 0]),
                            (0, [1, 60, 1, 4, 0, 0, 0]),
                            (0, [1, 60, 1, 1, 1, 0, 0])):
            with self.subTest(value=value, pose=pose), self.assertRaises(ValueError):
                self.dispatch(app, "set_framing_guide", value, pose)
        # Everything off hides the guide; the key brings back thirds + cross
        # with the chosen opacity.
        self.dispatch(app, "set_framing_guide", 0, [0, 60, 0, 0, 0, 0, 0])
        self.assertFalse(app.app_settings.framing_grid_enabled)
        self.dispatch(app, "framing_grid", 0)
        self.assertTrue(app.app_settings.framing_grid_enabled)
        self.assertEqual(app.framing_guide, cinema.FramingGuide(opacity=60))

    def test_audit_edge_cases(self):
        # RackFocusFilter preserves smoothed state on duplicate-phase frames (dt == 0).
        pull = cinema.RackFocusFilter()
        self.assertEqual(pull.sample(100.0, 0.0, 0.5), 100.0)
        step1 = pull.sample(200.0, 1.0 / 30.0, 0.5)
        self.assertAlmostEqual(pull.sample(200.0, 0.0, 0.5), step1, delta=1e-12)
        self.assertEqual(pull.sample(250.0, -0.1, 0.5), 250.0)
        # Straight-down Look-At preserves yaw instead of snapping to 0.
        pitch, yaw, roll = cinema.apply_look_at((100.0, -50.0, 64.0), (0.0, 42.0, 5.0),
                                                (100.0, -50.0, 0.0), 1.0)
        self.assertAlmostEqual(pitch, 90.0, delta=1e-9)
        self.assertAlmostEqual(yaw, 42.0, delta=1e-9)
        self.assertEqual(roll, 5.0)
        # Invalid framing flags decode to None matching native; extreme/non-finite shake is zero.
        self.assertIsNone(cinema.decode_framing_flags(cinema.FRAMING_EXTENDED | (101 << 8)))
        self.assertEqual(cinema.evaluate_shake("handheld", 1.0, math.inf, 1, 1.0), (0.0,) * 6)
        self.assertEqual(cinema.evaluate_shake("handheld", 1.0, 4.0, 1, 1e308), (0.0,) * 6)
        # Swapping a character's model drops its held props and prunes cinema targets.
        hero = _hero(uid=7)
        held = PlacedObject(library_id="stock_prop", model="models/props/pigeon.vmdl_c",
                            kind="prop", name="Pigeon", uid=11, attach_uid=7, attach_bone="hand_r")
        project = Project(objects=[hero, held],
                          cinema=cinema.CinemaSettings(look_at_uid=11, focus_uid=11))
        swapped = picks.set_model(project, 0, "models/heroes_staging/abrams/abrams.vmdl_c")
        self.assertEqual((swapped.cinema.look_at_uid, swapped.cinema.focus_uid), (0, 0))

    def test_keyframeable_shake_interpolation_wire_and_dispatch(self):
        k0 = cinema.ShakeKey(1.0, 0.0, 1.0)
        k1 = cinema.ShakeKey(2.0, 2.0, 2.0)
        k2 = cinema.ShakeKey(3.0, 0.0, 1.0)
        s = cinema.CinemaSettings(shake_preset="impact", shake_intensity=0.0,
                                  shake_speed=1.0, shake_seed=42, shake_keys=(k0, k1, k2))
        self.assertTrue(s.shake_enabled)
        # Smoothstep midpoint at t = 1.5 is exact 0.5 -> intensity 1.0, speed 1.5; clamped outside.
        self.assertEqual(cinema.sample_shake_params(s, 0.2), (0.0, 1.0))
        self.assertEqual(cinema.sample_shake_params(s, 1.5), (1.0, 1.5))
        self.assertEqual(cinema.sample_shake_params(s, 2.0), (2.0, 2.0))
        self.assertEqual(cinema.sample_shake_params(s, 4.0), (0.0, 1.0))
        self.assertEqual(cinema.evaluate_settings_shake(s, 0.5), (0.0,) * 6)
        self.assertEqual(
            cinema.evaluate_settings_shake(s, 2.0),
            cinema.evaluate_shake("impact", 2.0, 2.0, 42, 2.0),
        )
        # JSON + wire round-trip (both fixed 208B mapping block and compact DLYSHOT4 tail).
        self.assertEqual(cinema.CinemaSettings.from_dict(s.to_dict()), s)
        fixed_wire = cinema.pack_shake_keys(4, s, fixed_size=True)
        self.assertEqual(len(fixed_wire), cinema.SHAKE_KEYS_BYTES)
        self.assertEqual(cinema.unpack_shake_keys(fixed_wire), (k0, k1, k2))
        shot_blob = cinema.pack_shot_cinema(s)
        self.assertEqual(len(shot_blob), cinema.CINEMA_BYTES + 16 + 3 * 12)
        self.assertEqual(cinema.unpack(shot_blob), s)
        # Dispatch ops 10 (add/update), 11 (delete), 12 (clear) with Undo/Redo.
        app = self.make_app()
        self.dispatch(app, "set_camera_shake", 4, [1.5, 1.25, 9, 0, 0, 0, 0])
        self.dispatch(app, "set_camera_shake", cinema.SHAKE_KEY_OP_ADD, [1.0, 0.0, 1.0, 0, 0, 0, 0])
        self.dispatch(app, "set_camera_shake", cinema.SHAKE_KEY_OP_ADD, [2.0, 2.0, 1.5, 0, 0, 0, 0])
        self.assertEqual(len(app.project.cinema.shake_keys), 2)
        # Updating within 0.05s replaces in place rather than duplicating.
        self.dispatch(app, "set_camera_shake", cinema.SHAKE_KEY_OP_ADD, [2.02, 1.8, 1.4, 0, 0, 0, 0])
        self.assertEqual(len(app.project.cinema.shake_keys), 2)
        self.assertAlmostEqual(app.project.cinema.shake_keys[1].intensity, 1.8, delta=1e-4)
        self.dispatch(app, "set_camera_shake", cinema.SHAKE_KEY_OP_DELETE, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.cinema.shake_keys), 1)
        self.dispatch(app, "set_camera_shake", cinema.SHAKE_KEY_OP_CLEAR, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.cinema.shake_keys, ())
        # Undo restores the deleted key list cleanly.
        self.assertEqual(len(app.shot_history.move().project.cinema.shake_keys), 1)

    def test_expected_native_effect_count_includes_rack_focus_binding(self):
        from dolly.native_effects import expected_native_effect_count
        from dolly.path import Keyframe, Project

        keys = [Keyframe(0.0, 0, 0, 0, 0, 0, 0, 75), Keyframe(2.0, 100, 0, 0, 0, 0, 0, 75)]
        # Citadel DOF without focus_distance + Rack Focus enabled => native adds +1 binding.
        p_rack = Project(
            name="RackOnly",
            keyframes=keys,
            setup_values={
                "r_citadel_depthoffield_enable": 1,
                "r_citadel_depthoffield_aperture_diameter": 1.2,
            },
            cinema=cinema.CinemaSettings(focus_uid=cinema.replay_hero_uid(5)),
        )
        self.assertEqual(expected_native_effect_count(p_rack, 0.0), 3)
        # If focus_distance is already authored, no extra binding is added.
        p_explicit = replace(
            p_rack,
            setup_values={
                **p_rack.setup_values,
                "r_citadel_depthoffield_focus_distance": 250.0,
            },
        )
        self.assertEqual(expected_native_effect_count(p_explicit, 0.0), 3)
        # With Rack Focus off, count stays exact.
        p_no_rack = replace(p_rack, cinema=cinema.CinemaSettings(focus_uid=0))
        self.assertEqual(expected_native_effect_count(p_no_rack, 0.0), 2)
