"""Scene sandbox v2: wire layout, placed-object model, actions and dispatch."""
from __future__ import annotations

from pathlib import Path
from types import MethodType, SimpleNamespace
import math
import unittest
from unittest.mock import patch

from dolly import editor_wire, object_library, object_picker, object_wire, vpk_models
from dolly.editor_actions import ACTION_ORDER
from dolly.object_model import PlacedObject
from dolly.path import Project, SANDBOX_FORMAT_VERSION

ROOT = Path(__file__).resolve().parents[1]


def catalog():
    rows = (
        vpk_models.ModelRow(0, "Street", True, "Citi Crate 01",
                            "models/props_street/citi_crate_01.vmdl_c",
                            vpk_models.thumb_relpath("models/props_street/citi_crate_01.vmdl_c")),
        vpk_models.ModelRow(1, "Foliage", False, "Fir Tree 01",
                            "models/foliage/fir_tree_01.vmdl_c",
                            vpk_models.thumb_relpath("models/foliage/fir_tree_01.vmdl_c")),
    )
    return vpk_models.Catalog("pak01_dir.vpk", 10, 20, rows)


def light(library_id="spot_light", **values):
    obj = PlacedObject(library_id=library_id, kind="light", light_type=library_id[:-6],
                       uid=values.pop("uid", 5), position=[1.0, 2.0, 3.0], **values)
    obj.validate()
    return obj


class WireLayoutTests(unittest.TestCase):
    def test_struct_sizes_and_offsets_are_pinned(self):
        self.assertEqual(object_wire.SCENE_SANDBOX_HEADER.size, 296)
        self.assertEqual(object_wire.SCENE_SANDBOX_ROW.size, 396)
        self.assertEqual(object_wire.SCENE_SANDBOX.size, 25640)
        self.assertEqual(object_wire.SCENE_SANDBOX_ABI, 2)
        self.assertEqual(object_wire.SCENE_SANDBOX_OFFSET, 2 * 1024 * 1024 + 61440)
        self.assertEqual(object_wire.SCENE_SANDBOX_MAPPING_BYTES,
                         2 * 1024 * 1024 + 61440 + 32768)
        self.assertLessEqual(object_wire.SCENE_SANDBOX.size,
                             object_wire.SCENE_SANDBOX_PAGE_BYTES)
        self.assertEqual(object_wire.SCENE_SANDBOX_HEADER.format, "<8s7I260s")
        self.assertEqual(object_wire.SCENE_SANDBOX_ROW.format, "<4I14f256s64sf")

    def test_no_offset_overlaps_weather_lens_trails_cinematic_or_replay_events(self):
        from dolly import replay_event_wire, weather
        from dolly import editor_wire as wire
        self.assertEqual(object_wire.SCENE_SANDBOX_OFFSET, replay_event_wire.MAPPING_BYTES)
        self.assertLessEqual(wire.DEBUG_VIEW_OFFSET + wire.DEBUG_VIEW_CONFIG.size,
                             object_wire.SCENE_SANDBOX_OFFSET)
        self.assertLessEqual(wire.CINEMATIC_OFFSET + wire.CINEMATIC_STATUS.size,
                             object_wire.SCENE_SANDBOX_OFFSET)
        self.assertLessEqual(weather.TRAILS_WIRE_OFFSET + weather.TRAILS_WIRE_BYTES,
                             object_wire.SCENE_SANDBOX_OFFSET)
        self.assertLessEqual(weather.LENS_WIRE_OFFSET + weather.LENS_WIRE_BYTES,
                             object_wire.SCENE_SANDBOX_OFFSET)
        self.assertLessEqual(weather.WIRE_OFFSET + weather.WIRE_BYTES,
                             object_wire.SCENE_SANDBOX_OFFSET)
        from dolly import native_bridge
        # The rig page (DLYRIG01) follows the sandbox page; the Anim page
        # (DLYANM01) and Anim wave page (DLYWAV01) follow it and end the mapping.
        self.assertEqual(object_wire.SCENE_RIG_OFFSET, object_wire.SCENE_SANDBOX_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_ANIM_OFFSET, object_wire.SCENE_RIG_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_ANIM_WAVE_OFFSET,
                         object_wire.SCENE_ANIM_OFFSET + object_wire.SCENE_ANIM_PAGE_BYTES)
        # The Stage Collab page (DLYPER01) follows the wave page; the live FX filter
        # page (DLYFXF01), multi-CP FX page (DLYFX002), and stage constraints page
        # (DLYCON01) follow in order and end the mapping.
        self.assertEqual(object_wire.SCENE_COLLAB_OFFSET, object_wire.SCENE_ANIM_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_FX_FILTER_OFFSET, object_wire.SCENE_COLLAB_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_FX_CP_OFFSET, object_wire.SCENE_FX_FILTER_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_CONSTRAINTS_OFFSET, object_wire.SCENE_FX_CP_MAPPING_BYTES)
        self.assertEqual(native_bridge.MAPPING_BYTES, object_wire.SCENE_ANIM_LAYERS_MAPPING_BYTES)
        self.assertEqual(native_bridge.MAPPING_BYTES,
                         2 * 1024 * 1024 + 61440 + 32768 + 12288 + 65536 + 8192 + 4096 + 16384 + 16384 + 16384 + 8192 + 4096 + 32768 + 8192 + 16384 + 131072)

    def test_anim_audio_block_sits_in_the_sandbox_page_tail_without_overlap(self):
        from dolly import editor_wire as wire
        start, end = wire.ANIM_AUDIO_OFFSET, wire.ANIM_AUDIO_OFFSET + wire.ANIM_AUDIO.size
        self.assertEqual(wire.ANIM_AUDIO.size, 3312)
        self.assertEqual(start, object_wire.SCENE_SANDBOX_OFFSET + 29184)
        self.assertGreaterEqual(start, object_wire.SCENE_SANDBOX_STATUS_OFFSET
                                + object_wire.SCENE_SANDBOX_STATUS.size)
        self.assertLessEqual(end, object_wire.SCENE_SANDBOX_MAPPING_BYTES)
        self.assertLessEqual(end, object_wire.SCENE_RIG_OFFSET)
        blocks = [
            (object_wire.SCENE_SANDBOX_OFFSET,
             object_wire.SCENE_SANDBOX_OFFSET + object_wire.SCENE_SANDBOX.size),
            (object_wire.SCENE_LIGHT_EXT_OFFSET,
             object_wire.SCENE_LIGHT_EXT_OFFSET + object_wire.SCENE_LIGHT_EXT.size),
            (object_wire.SCENE_SANDBOX_STATUS_OFFSET,
             object_wire.SCENE_SANDBOX_STATUS_OFFSET + object_wire.SCENE_SANDBOX_STATUS.size),
            (object_wire.SCENE_RIG_OFFSET, object_wire.SCENE_RIG_OFFSET + object_wire.SCENE_RIG.size),
        ]
        for low, high in blocks:
            self.assertTrue(end <= low or start >= high, (low, high))
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorAnimAudioOffset = kEditorSceneSandboxOffset + 29184", header)
        self.assertIn('sizeof(EditorAnimAudioConfig) == 3312', header)

    def test_anim_audio_block_round_trips(self):
        from dolly import editor_wire as wire
        track = {"path": "C:/music/take.wav", "name": "take.wav", "duration_s": 12.5,
                 "offset_s": 0.5, "gain_db": -3.0, "muted": True, "snap_beats": True,
                 "include_in_export": True, "bpm": 120.0, "beats": [0.0, 0.5, 1.0],
                 "markers": [{"time_s": 2.0, "label": "Drop"},
                             {"time_s": 4.0, "label": "A very long marker label indeed"}],
                 "waveform_peaks": [0.0, 0.5, 1.0]}
        data = wire.pack_anim_audio(7, {"track": track, "face_peaks": [0.0, 0.25, 1.0],
                                        "face_cap_active": True, "face_cap_recording": True,
                                        "remote_play_seq": 9, "remote_play_want": True})
        self.assertEqual(len(data), wire.ANIM_AUDIO.size)
        block = wire.unpack_anim_audio(data)
        self.assertEqual(block["magic"], wire.ANIM_AUDIO_MAGIC)
        self.assertEqual(block["sequence"], 7)
        self.assertEqual(block["abi"], wire.ANIM_AUDIO_ABI)
        self.assertEqual(block["flags"], 255)
        self.assertEqual(block["remote_play_seq"], 9)
        self.assertEqual((block["duration_s"], block["offset_s"], block["gain_db"], block["bpm"]),
                         (12.5, 0.5, -3.0, 120.0))
        self.assertEqual(block["name"], "take.wav")
        self.assertEqual(block["peaks"], [0, 128, 255])
        self.assertEqual(block["beats"], [0.5, 1.0, 1.5])  # offset applied
        self.assertEqual(block["markers"][0], {"time_s": 2.0, "label": "Drop"})
        self.assertEqual(len(block["markers"][1]["label"].encode()), 23)
        self.assertEqual(block["face_peaks"], [0, 64, 255])
        empty = wire.unpack_anim_audio(wire.pack_anim_audio(2, {}))
        self.assertEqual((empty["flags"], empty["peaks"], empty["beats"], empty["markers"]),
                         (0, [], [], []))

    def test_legacy_object_block_is_unchanged(self):
        self.assertEqual(object_wire.OBJECT_CONFIG_MAGIC, b"DLYOBJ01")
        self.assertEqual(object_wire.OBJECT_STATUS_MAGIC, b"DLYOBS01")
        self.assertEqual(object_wire.OBJECT_CONFIG_ABI, 1)
        self.assertEqual(object_wire.OBJECT_CONFIG_OFFSET, 2 * 1024 * 1024 + 24576)
        self.assertEqual(object_wire.OBJECT_CONFIG.size, 2600)
        packed = object_wire.pack_config(2, [PlacedObject(library_id="crate")])
        self.assertEqual(packed[:8], b"DLYOBJ01")
        self.assertEqual(len(packed), object_wire.OBJECT_CONFIG.size)


class SandboxPackTests(unittest.TestCase):
    def test_round_trip_carries_every_field_and_stable_uids(self):
        prop = PlacedObject(library_id="stock_prop", model="models/props_street/citi_crate_01.vmdl_c",
                            name="Crate", position=[10, 20, 30], angles=[0, 90, 0], scale=1.5,
                            uid=7, color=[0.2, 0.4, 0.6], intensity=8.0, radius=800.0,
                            inner_cone=20.0, outer_cone=50.0, cast_shadows=False,
                            include_in_players=True, visible=False)
        lamp = light(uid=9, name="Street light", color=[1.0, 0.5, 0.25], intensity=12.5,
                     radius=1200.0, inner_cone=15.0, outer_cone=55.0)
        cache = r"C:\Users\Test\AppData\Local\DeadlockDolly\cache\scene_sandbox"
        data = object_wire.pack_sandbox(4, [prop, lamp], active=True, selected=1,
                                        cache_dir=cache, prewarmed=True)
        parsed = object_wire.unpack_sandbox(data)
        self.assertEqual(parsed["sequence"], 4)
        self.assertTrue(parsed["active"])
        self.assertTrue(parsed["prewarmed"])
        self.assertEqual(parsed["selected"], 1)
        self.assertEqual(parsed["capacity"], object_library.MAX_OBJECTS)
        self.assertEqual(parsed["cache_dir"], cache)
        self.assertEqual(parsed["objects"][0]["uid"], 7)
        self.assertEqual(parsed["objects"][0]["flags"],
                         object_wire.SCENE_SANDBOX_ROW_FLAG_PLAYERS)
        self.assertEqual(parsed["objects"][0]["library_index"],
                         object_library.OBJECT_IDS.index(object_library.STOCK_PROP_ID))
        self.assertEqual(parsed["objects"][0]["model"], prop.model)
        self.assertEqual(parsed["objects"][0]["name"], "Crate")
        self.assertEqual(parsed["objects"][1]["uid"], 9)
        self.assertEqual(parsed["objects"][1]["flags"],
                         object_wire.SCENE_SANDBOX_ROW_FLAG_VISIBLE
                         | object_wire.SCENE_SANDBOX_ROW_FLAG_SHADOWS
                         | object_wire.SCENE_SANDBOX_ROW_FLAG_LIGHT)
        self.assertEqual(parsed["objects"][1]["light_type"],
                         object_library.LIGHT_TYPES.index("spot"))
        self.assertEqual(parsed["objects"][1]["library_id"], "spot_light")
        self.assertAlmostEqual(parsed["objects"][1]["color"][1], 0.5, 6)
        self.assertEqual(object_wire.unpack_sandbox(bytes(object_wire.SCENE_SANDBOX.size)), None)

    def test_legacy_uid_zero_gets_a_nonzero_index_and_duplicates_are_refused(self):
        one = PlacedObject(library_id="crate")
        two = PlacedObject(library_id="crate")
        parsed = object_wire.unpack_sandbox(object_wire.pack_sandbox(2, [one, two]))
        self.assertEqual([row["uid"] for row in parsed["objects"]], [1, 2])
        one.uid = two.uid = 3
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [one, two])

    def test_selection_count_and_cache_path_validation(self):
        prop = PlacedObject(library_id="crate", uid=1)
        parsed = object_wire.unpack_sandbox(
            object_wire.pack_sandbox(2, [prop], selected=-1))
        self.assertEqual(parsed["selected"], -1)
        for bad in (1, -2, True, 0.5):
            with self.assertRaises(ValueError):
                object_wire.pack_sandbox(2, [prop], selected=bad)
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [], selected=0)
        self.assertEqual(object_wire.SCENE_SANDBOX_STATUS.size, 272)
        self.assertLessEqual(
            object_wire.SCENE_SANDBOX_STATUS_OFFSET + object_wire.SCENE_SANDBOX_STATUS.size,
            object_wire.SCENE_SANDBOX_MAPPING_BYTES)
        self.assertIsNone(object_wire.unpack_sandbox_status(
            bytes(object_wire.SCENE_SANDBOX_STATUS.size)))
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [prop] * (object_library.MAX_OBJECTS + 1))
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [prop], cache_dir="x" * 300)
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [prop], active=1)

    def test_invalid_light_and_model_rows_are_refused(self):
        bad_model = PlacedObject(library_id="stock_prop", model="models/props_street/ac_tall.vmdl_c",
                                 uid=2)
        bad_model.validate()
        bad_model.model = "custom/evil.vmdl_c"
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [bad_model])
        lamp = light()
        lamp.model = "models/props_street/ac_tall.vmdl_c"
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [lamp])
        mismatched = PlacedObject(library_id="omni_light", kind="prop", uid=3)
        with self.assertRaises(ValueError):
            object_wire.pack_sandbox(2, [mismatched])
        long_name = "x" * 63
        parsed = object_wire.unpack_sandbox(object_wire.pack_sandbox(2, [PlacedObject(
            library_id="crate", name=long_name, uid=3)]))
        self.assertEqual(parsed["objects"][0]["name"], long_name)
        parsed = object_wire.unpack_sandbox(object_wire.pack_sandbox(2, [PlacedObject(
            library_id="crate", name="é" * 64, uid=3)]))
        self.assertLess(len(parsed["objects"][0]["name"].encode("utf-8")), 64)

    def test_library_light_types_match_the_thumbnail_tiles(self):
        from dolly import vpk_thumbnails
        from dolly.object_model import LIGHT_TYPES
        self.assertEqual(object_library.LIGHT_TYPES, vpk_thumbnails.LIGHT_TYPES)
        self.assertEqual(object_library.LIGHT_LABELS, vpk_thumbnails.LIGHT_LABELS)
        self.assertEqual(LIGHT_TYPES, object_library.LIGHT_TYPES)
        self.assertEqual(tuple(object_library.LIGHT_TYPE_IDS),
                         tuple(vpk_thumbnails.LIGHT_TYPES))

    def test_unpack_rejects_a_foreign_or_torn_block(self):
        data = bytearray(object_wire.pack_sandbox(2, [PlacedObject(library_id="crate", uid=1)]))
        data[0:8] = b"DLYXXX01"
        with self.assertRaises(ValueError):
            object_wire.unpack_sandbox(bytes(data))
        with self.assertRaises(ValueError):
            object_wire.unpack_sandbox(b"")
        torn = object_wire.pack_sandbox(3, [PlacedObject(library_id="crate", uid=1)])
        with self.assertRaises(ValueError):
            object_wire.unpack_sandbox(torn)


class PlacedObjectModelTests(unittest.TestCase):
    def test_legacy_five_field_object_loads_with_defaults(self):
        obj = PlacedObject.from_dict({"library_id": "crate", "model": "", "position": [1, 2, 3],
                                      "angles": [0, 45, 0], "scale": 2})
        self.assertEqual(obj.kind, "")
        self.assertEqual(obj.resolved_kind, "prop")
        self.assertEqual(obj.light_type, "spot")
        self.assertEqual(obj.color, [1.0, 0.85, 0.65])
        self.assertEqual(obj.intensity, 3.0)
        self.assertEqual(obj.radius, 640.0)
        self.assertTrue(obj.cast_shadows)
        self.assertFalse(obj.include_in_players)
        self.assertTrue(obj.visible)
        self.assertEqual(obj.uid, 0)
        self.assertNotIn("intensity", {"library_id": obj.library_id})

    def test_light_defaults_and_validation(self):
        lamp = PlacedObject(library_id="point_light")
        self.assertEqual(lamp.resolved_kind, "light")
        self.assertEqual(lamp.light_type, "spot")
        for field, value in (("intensity", 101), ("radius", 15), ("inner_cone", 90),
                             ("outer_cone", 0), ("color", [1, 2, 3]),
                             ("light_type", "lantern"), ("kind", "prop")):
            candidate = PlacedObject(library_id="omni_light")
            setattr(candidate, field, value)
            with self.assertRaises(ValueError, msg=field):
                candidate.validate()
        with self.assertRaises(ValueError):
            PlacedObject(library_id="omni_light", inner_cone=60, outer_cone=40).validate()
        with self.assertRaises(ValueError):
            PlacedObject(library_id="omni_light", model="models/x.vmdl_c").validate()

    def test_bools_must_be_real_booleans_and_names_are_bounded(self):
        for field in ("cast_shadows", "include_in_players", "visible"):
            candidate = PlacedObject(library_id="crate")
            setattr(candidate, field, 1)
            with self.assertRaises(ValueError):
                candidate.validate()
        with self.assertRaises(ValueError):
            PlacedObject(library_id="crate", name="x" * 65).validate()
        with self.assertRaises(ValueError):
            PlacedObject(library_id="crate", name="bad\0name").validate()
        with self.assertRaises(ValueError):
            PlacedObject(library_id="stock_prop", model="custom/x.vmdl_c").validate()

    def test_to_dict_round_trips_and_keeps_optional_fields(self):
        original = PlacedObject(library_id="stock_prop", model="models/props_street/bin.vmdl_c",
                                name="Bin", uid=12, light_type="spot", intensity=1.5,
                                radius=300, inner_cone=10, outer_cone=20,
                                include_in_players=True)
        data = original.to_dict()
        self.assertEqual(PlacedObject.from_dict(data).to_dict(), data)

    def test_version_eleven_shot_with_legacy_object_still_loads(self):
        data = Project(name="Legacy").to_dict()
        data["version"] = 11
        data.update({"confetti_enabled": False, "confetti_spawn_height": 250.0,
                     "confetti_despawn_on_ground": False, "particles_preset": "confetti",
                     "particles_intensity": 1.0,
                     "objects": [{"library_id": "crate", "model": "",
                                  "position": [0, 0, 0], "angles": [0, 0, 0],
                                  "scale": 1}]})
        loaded = Project.from_dict(data)
        self.assertEqual(len(loaded.objects), 1)
        self.assertEqual(loaded.objects[0].resolved_kind, "prop")
        self.assertEqual(loaded.to_dict()["version"], SANDBOX_FORMAT_VERSION)


class PickerTests(unittest.TestCase):
    def setUp(self):
        self.project = Project(name="Test")

    def test_placing_props_and_lights_assigns_increasing_uids(self):
        first = object_picker.place_stock_prop(
            self.project, "models/props_street/citi_crate_01.vmdl_c", [0, 0, 0])
        self.assertEqual(first.objects[0].uid, 1)
        self.assertEqual(first.objects[0].model, "models/props_street/citi_crate_01.vmdl_c")
        self.assertEqual(first.objects[0].name, "Citi Crate 01")
        second = object_picker.place_light(first, "omni", [10, 20, 30])
        self.assertEqual(second.objects[1].uid, 2)
        self.assertEqual(second.objects[1].library_id, "omni_light")
        self.assertEqual(second.objects[1].light_type, "omni")

    def test_legacy_objects_without_uids_do_not_collide_with_new_rows(self):
        project = Project(name="Legacy", objects=[PlacedObject(library_id="crate"),
                                                  PlacedObject(library_id="barrel")])
        placed = object_picker.place_stock_prop(
            project, "models/props_street/bin.vmdl_c", [0, 0, 0])
        self.assertEqual([obj.uid for obj in placed.objects], [1, 2, 3])
        loaded = Project.from_dict(project.to_dict())
        self.assertEqual([obj.uid for obj in loaded.objects], [1, 2])

    def test_light_properties_and_model_swaps_are_validated(self):
        project = object_picker.place_light(self.project, "spot", [0, 0, 0])
        project = object_picker.set_properties(project, 0, light_type="directional",
                                               intensity=7.5, color=[0.1, 0.2, 0.3])
        self.assertEqual(project.objects[0].library_id, "directional_light")
        self.assertEqual(project.objects[0].light_type, "directional")
        self.assertAlmostEqual(project.objects[0].intensity, 7.5)
        with self.assertRaises(ValueError):
            object_picker.set_properties(project, 0, outer_cone=5, inner_cone=40)
        with self.assertRaises(ValueError):
            object_picker.set_properties(project, 0, unknown=1)
        prop = object_picker.place_stock_prop(
            self.project, "models/props_street/citi_crate_01.vmdl_c", [0, 0, 0])
        prop = object_picker.set_model(prop, 0, "models/props_street/barrel_01.vmdl_c")
        self.assertEqual(prop.objects[0].name, "Barrel 01")
        with self.assertRaises(ValueError):
            object_picker.set_model(prop, 0, "custom/evil.vmdl_c")

    def test_project_shot_file_keeps_light_fields(self):
        project = object_picker.place_light(self.project, "barn", [1, 2, 3])
        project = object_picker.set_properties(project, 0, include_in_players=True,
                                               intensity=9.0)
        data = project.to_dict()
        self.assertEqual(data["version"], SANDBOX_FORMAT_VERSION)
        self.assertEqual(data["objects"][0]["light_type"], "barn")
        self.assertTrue(data["objects"][0]["include_in_players"])
        loaded = Project.from_dict(data)
        self.assertEqual(loaded.objects[0], project.objects[0])


class ActionAbiTests(unittest.TestCase):
    def test_actions_are_appended_and_every_earlier_id_is_unchanged(self):
        names = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(len(ACTION_ORDER), 26)
        self.assertEqual(names.index("set_weather_quality"), 148)
        self.assertEqual(names[149:164], editor_wire.SANDBOX_ACTIONS)
        self.assertEqual(names[164:169], editor_wire.SANDBOX_WORKFLOW_ACTIONS)
        self.assertEqual(names[169:173], editor_wire.SANDBOX_RIG_ACTIONS)
        self.assertEqual(names[173:175], editor_wire.SANDBOX_CLIP_ACTIONS)
        self.assertEqual(names[175:176], editor_wire.SANDBOX_CLOTH_ACTIONS)
        self.assertEqual(names[176:177], editor_wire.SANDBOX_DETAIL_ACTIONS)
        self.assertEqual(names[177:178], editor_wire.SANDBOX_IK_ACTIONS)
        self.assertEqual(names[178:180], editor_wire.SANDBOX_APPEARANCE_ACTIONS)
        self.assertEqual(names[180:184], editor_wire.SANDBOX_ANIM_ACTIONS)
        self.assertEqual(names[184:185], editor_wire.SANDBOX_LIGHT_ACTIONS)
        self.assertEqual(names[185:188], editor_wire.SANDBOX_FILMMAKER_ACTIONS)
        self.assertEqual(names[188:192], editor_wire.CINEMA_ACTIONS)
        self.assertEqual(names[192:194], editor_wire.STAGE_FX_ACTIONS)
        self.assertEqual(names[194:195], editor_wire.SANDBOX_ATTACH_ACTIONS)
        self.assertEqual(names[195:197], editor_wire.CAMERA_CUT_ACTIONS)
        self.assertEqual(names[197:198], editor_wire.STAGE_SETTING_ACTIONS)
        self.assertEqual(names[198:199], editor_wire.STAGE_EXPORT_ACTIONS)
        self.assertEqual(names[199:207], editor_wire.ATMOSPHERE_ACTIONS)
        self.assertEqual(names[207:208], editor_wire.CAMERA_EASE_ACTIONS)
        self.assertEqual(names[208:209], editor_wire.ANIM_CLIPBOARD_ACTIONS)
        self.assertEqual(names[209:211], editor_wire.SURFACE_ACTIONS)
        self.assertEqual(names[211:212], editor_wire.STAGE_FX_FAVORITE_ACTIONS)
        self.assertEqual(names[211], "scene_anim_fx_favorite")
        self.assertEqual(names[212:213], editor_wire.SANDBOX_RENAME_ACTIONS)
        self.assertEqual(names[212], "scene_sandbox_rename")
        self.assertEqual(names[213:215], editor_wire.ANIM_AUDIO_ACTIONS)
        self.assertEqual(names[213], "scene_anim_audio")
        self.assertEqual(names[214], "scene_open_face_capture")
        self.assertEqual(names[215], "toggle_no_pop_in")
        self.assertEqual(names[216:218], editor_wire.ATMOSPHERE_EXTRA_ACTIONS)
        self.assertEqual(names[216], "set_fog_clear_indoors")
        self.assertEqual(names[217], "set_sky_tint")
        self.assertEqual(names[209], "set_lens_motion_reaction")
        self.assertEqual(names[210], "set_wet_ground")
        self.assertEqual(names[199], "set_fog_color")
        self.assertEqual(names[206], "reset_atmosphere")
        self.assertEqual(names[198], "set_video_sfx_ref")
        self.assertEqual(names[184], "scene_sandbox_set_softness")
        self.assertEqual(names[187], "scene_sandbox_rig_pose_lib")
        self.assertEqual(names[191], "set_camera_shake")
        self.assertEqual(names[193], "scene_anim_fx_edit")
        self.assertEqual(names[194], "scene_sandbox_attach")
        self.assertEqual(names[-92], "scene_anim_cut")
        self.assertEqual(names[-91], "set_stage_map_events")
        self.assertEqual(names[-90], "set_video_sfx_ref")
        # Stage Collab (218), Exposure / Plate (219..222), Post-FX (223..228), the
        # live FX filter (229..232), the demo loop workspace (233..241) and the
        # speed curve (242), motion blur (243, 244) and the camera-preview PiP
        # edit (245) are appended last.
        self.assertEqual(names[218:219], editor_wire.COLLAB_ACTIONS)
        self.assertEqual(names[218], "collab_command")
        self.assertEqual(names[219:223], editor_wire.EXPOSURE_AND_PLATE_ACTIONS)
        self.assertEqual(names[223:229], editor_wire.POST_FX_ACTIONS)
        self.assertEqual(names[229:233], editor_wire.FX_FILTER_ACTIONS)
        self.assertEqual(names[233:242], editor_wire.DEMO_WORKSPACE_ACTIONS)
        self.assertEqual(names[242], "scene_anim_speed")
        self.assertEqual(names[243:245], editor_wire.SHUTTER_ACTIONS)
        self.assertEqual(names[245:246], editor_wire.PIP_ACTIONS)
        self.assertEqual(names[275:277], editor_wire.CAMERA_REPLACE_TIME_ACTIONS)
        self.assertEqual(names[277:279], editor_wire.DROP7A_ANIM_LAYER_ACTIONS)
        self.assertEqual(names[279:285], editor_wire.WAVE_D1_C81_ACTIONS)
        self.assertEqual(names[285:288], editor_wire.FRONTIER_D2_ACTIONS)
        self.assertEqual(len(names), 288)
        self.assertEqual([names.index(name) for name in editor_wire.CINEMA_ACTIONS],
                         [188, 189, 190, 191])
        self.assertEqual([names.index(name) for name in editor_wire.SANDBOX_WORKFLOW_ACTIONS],
                         [164, 165, 166, 167, 168])
        self.assertEqual([names.index(name) for name in editor_wire.SANDBOX_RIG_ACTIONS],
                         [169, 170, 171, 172])
        self.assertEqual([names.index(name) for name in editor_wire.SANDBOX_CLIP_ACTIONS],
                         [173, 174])
        self.assertEqual(names.index("scene_sandbox_rig_cloth"), 175)
        self.assertEqual(names.index("scene_sandbox_rig_detail"), 176)
        self.assertEqual(names.index("scene_sandbox_rig_ik"), 177)
        self.assertEqual(names.index("scene_sandbox_rig_mesh_groups"), 178)
        self.assertEqual(names.index("scene_sandbox_rig_prop"), 179)
        self.assertEqual([names.index(name) for name in editor_wire.SANDBOX_ANIM_ACTIONS],
                         [180, 181, 182, 183])
        self.assertEqual(names[183], "scene_anim_move_key")
        self.assertEqual(len(set(names)), len(names))
        self.assertEqual(editor_wire.SANDBOX_WORKFLOW_ACTIONS,
                         ("scene_sandbox_duplicate", "scene_sandbox_clear_all",
                          "scene_sandbox_toggle_favorite", "scene_sandbox_focus_camera",
                          "scene_sandbox_aim_from_camera"))

    def test_unpack_status_decodes_the_new_workflow_actions(self):
        for action_id, name in ((164, "scene_sandbox_duplicate"),
                                (165, "scene_sandbox_clear_all"),
                                (166, "scene_sandbox_toggle_favorite"),
                                (167, "scene_sandbox_focus_camera"),
                                (168, "scene_sandbox_aim_from_camera"),
                                (169, "scene_sandbox_rig_control"),
                                (170, "scene_sandbox_rig_bone"),
                                (171, "scene_sandbox_rig_reset"),
                                (172, "scene_sandbox_rig_preset"),
                                (173, "scene_sandbox_rig_clip"),
                                (174, "scene_sandbox_rig_freeze"),
                                (175, "scene_sandbox_rig_cloth"),
                                (176, "scene_sandbox_rig_detail"),
                                (177, "scene_sandbox_rig_ik"),
                                (178, "scene_sandbox_rig_mesh_groups"),
                                (179, "scene_sandbox_rig_prop")):
            with self.subTest(action=name):
                data = bytearray(editor_wire.STATUS_BYTES)
                editor_wire.HEADER.pack_into(
                    data, 0, editor_wire.STATUS_MAGIC, 2, editor_wire.EDITOR_ABI,
                    2, 1 | 2 | 4 | 16 | 32 | 64, 0, 0, 1, 0,
                    320.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, b"", 0.0, 100, 0, 1,
                )
                editor_wire.EVENT.pack_into(
                    data, editor_wire.HEADER.size,
                    1, action_id, 2.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 100, 1,
                )
                status = editor_wire.unpack_status(bytes(data), ack_event=0)
                self.assertEqual(status["events"][0]["action"], name)
                self.assertEqual(status["events"][0]["action_id"], action_id)

    def test_unpack_status_decodes_a_scene_sandbox_event(self):
        data = bytearray(editor_wire.STATUS_BYTES)
        editor_wire.HEADER.pack_into(
            data, 0, editor_wire.STATUS_MAGIC, 2, editor_wire.EDITOR_ABI,
            2, 1 | 2 | 4 | 16 | 32 | 64, 0, 0, 1, 0,
            320.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, b"", 0.0, 100, 0, 1,
        )
        editor_wire.EVENT.pack_into(
            data, editor_wire.HEADER.size,
            1, 150, 4.0, 10.0, 20.0, 30.0, 0.0, 0.0, 0.0, 1.0, 100, 1,
        )
        status = editor_wire.unpack_status(bytes(data), ack_event=0)
        self.assertEqual(status["events"][0]["action"], "scene_sandbox_place_prop")
        self.assertEqual(status["events"][0]["value"], 4.0)
        self.assertEqual(status["events"][0]["pose"][:3], [10.0, 20.0, 30.0])


class DispatchTests(unittest.TestCase):
    def make_app(self, *, history=False):
        from dolly.object_model import PlacedObject
        class Controller:
            _follow_active = False
            playing = False
            paused_camera = True
            applied_pose = [4.0, 5.0, 6.0, -7.0, 8.0, 0.0, 1.0]
            def __init__(self):
                self.focus_calls = []
            def status(self):
                return {"playing": self.playing,
                        "paused_camera": self.paused_camera,
                        "applied_pose": list(self.applied_pose)}
            def focus_paused_camera(self, project, shot_time, pose):
                self.focus_calls.append((project, shot_time, pose))
                return {}
        class App:
            busy = False
            playing = False
            project = Project(name="Test")
            camera_tree = None
            object_picker_open = False
            _scene_selected = -1
            _vpk_catalog = catalog()
            status_text = SimpleNamespace(set=lambda _message: None)
            def __init__(self):
                self.controller = Controller()
                self.status_text = SimpleNamespace(set=lambda message: setattr(self, "status", message))
                if history:
                    from dolly.shot_history import ShotHistory
                    self.shot_history = ShotHistory(self.project)
                    self.history_keys = []
            def _ensure_vpk_catalog(self):
                return self._vpk_catalog
            def _mark_dirty(self):
                self.dirty = True
                journal = getattr(self, "shot_history", None)
                if journal is not None:
                    key = getattr(self, "_history_edit_group", None)
                    self.history_keys.append(key)
                    journal.record(self.project, None, merge_key=key)
            def _refresh_objects(self):
                self.refreshed = True
            def _set_scene_mode(self, mode):
                self.mode = mode
            def _selection_index(self, _tree):
                return None
            def _submit(self, _label, function, complete=None):
                result = function()
                if complete is not None:
                    complete(result)
                return True
        return App()

    @staticmethod
    def event(action, value, pose=None):
        return {"action": action, "value": value,
                "pose": pose or [0.0] * 7, "tick": 0, "paused": 1, "sequence": 1}

    def dispatch(self, app, action, value, pose=None):
        from dolly import editor_dispatch
        editor_dispatch.dispatch(app, self.event(action, value, pose),
                                 bridge=None, publish=lambda: None)

    def test_place_select_edit_and_delete(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        self.assertEqual(len(app.project.objects), 1)
        lamp = app.project.objects[0]
        self.assertEqual(lamp.kind, "light")
        self.assertEqual(lamp.light_type, "spot")
        self.assertEqual(lamp.position, [10.0, 20.0, 30.0])
        self.assertEqual(app._scene_selected, 0)
        self.dispatch(app, "scene_sandbox_set_intensity", 0, [7.5, 0, 0, 0, 0, 0, 0])
        self.assertAlmostEqual(app.project.objects[0].intensity, 7.5)
        self.dispatch(app, "scene_sandbox_set_cone", 0, [12, 34, 0, 0, 0, 0, 0])
        self.assertEqual((app.project.objects[0].inner_cone,
                          app.project.objects[0].outer_cone), (12.0, 34.0))
        self.dispatch(app, "scene_sandbox_set_color", 0, [0.2, 0.4, 0.6, 0, 0, 0, 0])
        self.assertAlmostEqual(app.project.objects[0].color[1], 0.4)
        self.dispatch(app, "scene_sandbox_set_flags", 0, [0, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.objects[0].visible)
        self.assertFalse(app.project.objects[0].cast_shadows)
        self.assertFalse(app.project.objects[0].include_in_players)
        # Non-zero flags in pose[0] on a non-zero object index must read pose[0], not value.
        self.dispatch(app, "scene_sandbox_place_light", 0, [1, 2, 3, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_set_flags", 1, [5, 0, 0, 0, 0, 0, 0])
        self.assertTrue(app.project.objects[1].visible)
        self.assertFalse(app.project.objects[1].cast_shadows)
        self.assertTrue(app.project.objects[1].include_in_players)
        self.dispatch(app, "scene_sandbox_delete", 1)
        self.dispatch(app, "scene_sandbox_set_light_type", 0, [3, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].light_type, "ortho")
        self.dispatch(app, "scene_sandbox_transform", 0,
                      [5, 6, 7, 0, 45, 0, 1.5])
        self.assertEqual(app.project.objects[0].position, [5.0, 6.0, 7.0])
        self.assertEqual(app.project.objects[0].scale, 1.5)
        self.dispatch(app, "scene_sandbox_select", 0)
        self.assertEqual(app._scene_selected, 0)
        self.dispatch(app, "scene_sandbox_delete", 0)
        self.assertEqual(app.project.objects, [])

    def test_tile_drop_carries_held_yaw(self):
        # R / Shift+R during a tile drag send the yaw in pose[4]; a zero yaw
        # and a three-coordinate drop keep the default orientation.
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 0, [1, 2, 3, 0, 45, 0, 1])
        self.assertEqual(app.project.objects[-1].angles, [0.0, 45.0, 0.0])
        self.assertEqual(app.project.objects[-1].position, [1.0, 2.0, 3.0])
        self.dispatch(app, "scene_sandbox_place_prop", 0, [1, 2, 3, 0, 0, 0, 1])
        self.assertEqual(app.project.objects[-1].angles, [0.0, 0.0, 0.0])
        self.dispatch(app, "scene_sandbox_place_prop", 0, [1, 2, 3])
        self.assertEqual(app.project.objects[-1].angles, [0.0, 0.0, 0.0])
        self.dispatch(app, "scene_sandbox_place_prop", 0, [1, 2, 3, 0, 375, 0, 1])
        self.assertAlmostEqual(app.project.objects[-1].angles[1], 15.0)
        self.dispatch(app, "scene_sandbox_place_prop", 0,
                      [1, 2, 3, 0, float("nan"), 0, 1])
        self.assertEqual(app.project.objects[-1].angles, [0.0, 0.0, 0.0])
        self.dispatch(app, "scene_sandbox_place_light", 1, [4, 5, 6, 0, -30, 0, 1])
        self.assertEqual(app.project.objects[-1].angles, [0.0, -30.0, 0.0])

    def test_place_prop_and_swap_model(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 0, [1, 2, 3, 0, 0, 0, 1])
        self.assertEqual(app.project.objects[0].model,
                         "models/props_street/citi_crate_01.vmdl_c")
        self.assertEqual(app.project.objects[0].name, "Citi Crate 01")
        self.dispatch(app, "scene_sandbox_set_model", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].model, "models/foliage/fir_tree_01.vmdl_c")
        self.assertEqual(app.project.objects[0].name, "Fir Tree 01")
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_place_prop", 99)

    def test_active_and_thumbnail_actions(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_active", 1)
        self.assertEqual(app.mode, "objects")
        with patch.object(vpk_thumbnails_queue(), "submit", return_value=True) as submit:
            self.dispatch(app, "scene_sandbox_request_thumbnail", 0)
            submit.assert_called_once()
        with patch("dolly.vpk_thumbnails.request_thumbnails", return_value=1) as request, \
             patch.object(vpk_thumbnails_queue(), "submit_light", return_value=True) as light_sub:
            self.dispatch(app, "scene_sandbox_prewarm", 0)
            request.assert_called_once()
            self.assertEqual(light_sub.call_count, 5)
            self.assertTrue(getattr(app, "_vpk_thumbs_warmed", False))

    def test_duplicate_clones_the_selected_row_with_a_new_uid_and_name(self):
        app = self.make_app(history=True)
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        source = app.project.objects[0]
        self.dispatch(app, "scene_sandbox_duplicate", 0)
        self.assertEqual(len(app.project.objects), 2)
        clone = app.project.objects[1]
        self.assertEqual(clone.library_id, source.library_id)
        self.assertEqual(clone.light_type, source.light_type)
        self.assertNotEqual(clone.uid, source.uid)
        self.assertEqual(clone.position, [34.0, 20.0, 30.0])
        self.assertEqual(clone.name, "Spot light 2")
        self.assertEqual(app._scene_selected, 1)
        self.assertEqual(app.history_keys[-1], None)
        # One undo step returns to the single placed light.
        state = app.shot_history.move()
        self.assertEqual(len(state.project.objects), 1)
        state = app.shot_history.move(redo=True)
        self.assertEqual(len(state.project.objects), 2)

    def test_duplicate_increments_a_trailing_number_and_clamps_the_offset(self):
        from dolly import object_picker as picks
        from dolly.object_model import POSITION_LIMIT
        project = picks.place_light(Project(name="Test"), "spot", [0, 0, 0], name="Key Spot 9")
        project = picks.duplicate(project, 0)
        self.assertEqual(project.objects[1].name, "Key Spot 10")
        edge = picks.place_light(Project(name="Test"), "spot", [POSITION_LIMIT, 0, 0])
        edge = picks.duplicate(edge, 0)
        self.assertEqual(edge.objects[1].position, [POSITION_LIMIT, 0.0, 0.0])

    def test_clear_all_is_one_undoable_step(self):
        app = self.make_app(history=True)
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_place_light", 0, [1, 2, 3, 0, 0, 0, 1])
        self.assertEqual(len(app.project.objects), 2)
        self.dispatch(app, "scene_sandbox_clear_all", 0)
        self.assertEqual(app.project.objects, [])
        self.assertEqual(app._scene_selected, -1)
        state = app.shot_history.move()
        self.assertEqual(len(state.project.objects), 2)
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects, [])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_clear_all", 1)

    def test_aim_from_camera_points_a_light_along_the_view(self):
        app = self.make_app(history=True)
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_aim_from_camera", 0,
                      [100, 200, 300, -12, 45, 30, 0])
        lamp = app.project.objects[0]
        self.assertEqual(lamp.position, [100.0, 200.0, 300.0])
        self.assertEqual(lamp.angles, [-12.0, 45.0, 0.0])
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].position, [10.0, 20.0, 30.0])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_aim_from_camera", 0, [1, 2, 3])

    def test_aim_from_camera_keeps_a_prop_roll(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 0, [1, 2, 3, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_aim_from_camera", 0,
                      [7, 8, 9, -5, 15, 30, 0])
        prop = app.project.objects[0]
        self.assertEqual(prop.position, [7.0, 8.0, 9.0])
        self.assertEqual(prop.angles, [-5.0, 15.0, 30.0])

    def test_focus_camera_moves_only_the_paused_view(self):
        app = self.make_app(history=True)
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        project = app.project
        revision = app.shot_history.revision
        self.dispatch(app, "scene_sandbox_focus_camera", 0)
        self.assertEqual(len(app.controller.focus_calls), 1)
        called_project, shot_time, pose = app.controller.focus_calls[0]
        self.assertIs(called_project, project)
        self.assertEqual(shot_time, 0.0)
        self.assertEqual(pose["roll"], 0.0)
        self.assertAlmostEqual(math.hypot(pose["x"] - 10.0, pose["y"] - 20.0), 210.0, 6)
        self.assertAlmostEqual(pose["z"], 94.0, 6)
        # The camera move is not a shot edit: no new history step.
        self.assertEqual(app.shot_history.revision, revision)
        app.controller.playing = True
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_focus_camera", 0)
        app.controller.playing = False
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_focus_camera", 5)

    def test_toggle_favorite_updates_the_catalog_and_bumps_publication(self):
        app = self.make_app()
        app._native_sandbox_cache = ("stale",)
        app._native_sandbox_bridge = object()
        queue = SimpleNamespace(submit=lambda *args: app.__dict__.setdefault(
            "favorite_submit", args) or True)
        with patch("dolly.vpk_models.toggle_favorite", return_value=True) as toggle, \
             patch("dolly.vpk_models.apply_user_favorites", side_effect=lambda value, _c: value), \
             patch("dolly.vpk_thumbnails.shared_queue", return_value=queue):
            self.dispatch(app, "scene_sandbox_toggle_favorite", 1)
            toggle.assert_called_once_with("models/foliage/fir_tree_01.vmdl_c",
                                           cache_dir=vpk_models.default_cache_dir())
        self.assertEqual(app.favorite_submit[0:2],
                         ("models/foliage/fir_tree_01.vmdl_c", "Foliage"))
        self.assertIsNone(app._native_sandbox_cache)
        self.assertIsNone(app._native_sandbox_bridge)
        self.assertIn("now a favorite", app.status)
        with patch("dolly.vpk_models.toggle_favorite", return_value=False) as toggle, \
             patch("dolly.vpk_models.apply_user_favorites", side_effect=lambda value, _c: value), \
             patch("dolly.vpk_thumbnails.shared_queue") as queue:
            self.dispatch(app, "scene_sandbox_toggle_favorite", 0)
            queue.assert_not_called()
        self.assertIn("no longer a favorite", app.status)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_toggle_favorite", 99)

    def test_transform_slider_events_merge_into_one_undo_step(self):
        app = self.make_app(history=True)
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_transform", 0, [11, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_transform", 0, [12, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_set_intensity", 0, [7.0, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_set_intensity", 0, [8.0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.history_keys[-4:],
                         ["sandbox:transform:1", "sandbox:transform:1",
                          "sandbox:intensity:1", "sandbox:intensity:1"])
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].intensity, 3.0)
        self.assertEqual(state.project.objects[0].position, [12.0, 20.0, 30.0])
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].position, [10.0, 20.0, 30.0])
        self.assertEqual(state.project.objects[0].intensity, 3.0)


class LightModeTests(DispatchTests):
    """The retired directional / ortho light mode (Source 2's dynamic light
    binner ignores the split on live lights) still loads cleanly, and the
    barn-type Soft reflection preset."""

    def test_saved_light_modes_load_and_are_dropped(self):
        for mode in ("both", "reflections_only", "diffuse_only"):
            with self.subTest(mode=mode):
                data = light("directional_light").to_dict()
                data["light_mode"] = mode
                sun = PlacedObject.from_dict(data)
                self.assertFalse(hasattr(sun, "light_mode"))
                self.assertNotIn("light_mode", sun.to_dict())
                self.assertEqual(sun.to_dict(), light("directional_light").to_dict())
        data = light("directional_light").to_dict()
        data["light_mode"] = "specular"
        with self.assertRaises(ValueError):
            PlacedObject.from_dict(data)

    def test_wire_never_writes_and_drops_retired_bits(self):
        rows = [light("directional_light", uid=1), light("ortho_light", uid=2)]
        data = bytearray(object_wire.pack_sandbox(2, rows))
        block = object_wire.unpack_sandbox(bytes(data))
        self.assertEqual([row["flags"] for row in block["objects"]], [0b1011, 0b1011])
        offset = object_wire.SCENE_SANDBOX_HEADER.size + 4
        data[offset] |= 96
        block = object_wire.unpack_sandbox(bytes(data))
        self.assertEqual(block["objects"][0]["flags"], 0b1011)
        self.assertNotIn("light_mode", block["objects"][0])

    def test_set_flags_ignores_retired_bits(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_set_light_type", 0, [2, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_set_flags", 0, [9 | 32, 0, 0, 0, 0, 0, 0])
        sun = app.project.objects[0]
        self.assertTrue(sun.visible)
        self.assertFalse(sun.cast_shadows)
        self.assertNotIn("light_mode", sun.to_dict())
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_flags", 0, [11 | 128, 0, 0, 0, 0, 0, 0])

    def test_outliner_eye_toggles_a_hero_with_the_rig_bit(self):
        """The Outliner echoes a hero row's flags (rig bit 4 set) with Visible toggled."""
        from dolly import object_picker as picks
        app = self.make_app()
        app.project = picks.place_stock_prop(Project(name="Heroes"), "models/heroes/atlas/atlas.vmdl_c",
                                             [0.0, 0.0, 0.0])
        flags = object_wire.scene_row_flags(app.project.objects[0])
        self.assertTrue(flags & object_wire.SCENE_SANDBOX_ROW_FLAG_RIG)
        self.assertTrue(flags & object_wire.SCENE_SANDBOX_ROW_FLAG_VISIBLE)
        self.dispatch(app, "scene_sandbox_set_flags", 0,
                      [flags & ~object_wire.SCENE_SANDBOX_ROW_FLAG_VISIBLE, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.objects[0].visible)
        hidden = object_wire.scene_row_flags(app.project.objects[0])
        self.assertTrue(hidden & object_wire.SCENE_SANDBOX_ROW_FLAG_RIG)
        self.dispatch(app, "scene_sandbox_set_flags", 0,
                      [hidden | object_wire.SCENE_SANDBOX_ROW_FLAG_VISIBLE, 0, 0, 0, 0, 0, 0])
        self.assertTrue(app.project.objects[0].visible)
        # Bits outside every known flag are still refused.
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_flags", 0, [1 | 2048, 0, 0, 0, 0, 0, 0])

    def test_soft_reflection_rides_on_set_softness_in_one_step(self):
        from dolly.object_model import SOFT_REFLECTION_INTENSITY_CAP, SOFT_REFLECTION_SOFTNESS
        app = self.make_app(history=True)
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_set_intensity", 0, [8.0, 0, 0, 0, 0, 0, 0])
        before = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_set_softness", 0,
                      [SOFT_REFLECTION_SOFTNESS, SOFT_REFLECTION_INTENSITY_CAP, 0, 0, 0, 0, 0])
        lamp = app.project.objects[0]
        self.assertAlmostEqual(lamp.softness, SOFT_REFLECTION_SOFTNESS)
        self.assertAlmostEqual(lamp.intensity, SOFT_REFLECTION_INTENSITY_CAP)
        self.assertEqual(len(app.history_keys) - before, 1)
        # pose[1] = 0 keeps the intensity (the plain Softness slider).
        self.dispatch(app, "scene_sandbox_set_softness", 0, [0.2, 0, 0, 0, 0, 0, 0])
        self.assertAlmostEqual(app.project.objects[0].intensity, SOFT_REFLECTION_INTENSITY_CAP)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_softness", 0, [0.2, 101.0, 0, 0, 0, 0, 0])


class DesktopSceneHistoryTests(unittest.TestCase):
    """The desktop Scene page records the same sandbox edits and merge keys."""

    class Var:
        def __init__(self, value):
            self.value = value
        def get(self):
            return self.value

    def make_stub(self):
        from dolly.gui import DollyApp
        from dolly.shot_history import ShotHistory
        project = object_picker.place_light(Project(name="Desktop"), "spot", [0, 0, 0],
                                            name="Key Spot")
        class Stub:
            _history_edit_group = None
            _scene_selected = 0
            project = None
            scene_object_vars = {}
            def __init__(self):
                self.project = project
                self.shot_history = ShotHistory(project)
                self.keys = []
                self.status_text = SimpleNamespace(set=lambda message: setattr(self, "status", message))
                self.scene_object_vars = {
                    "name": DesktopSceneHistoryTests.Var("Key Spot"),
                    "pos_x": DesktopSceneHistoryTests.Var("0"),
                    "pos_y": DesktopSceneHistoryTests.Var("0"),
                    "pos_z": DesktopSceneHistoryTests.Var("0"),
                    "ang_pitch": DesktopSceneHistoryTests.Var("0"),
                    "ang_yaw": DesktopSceneHistoryTests.Var("0"),
                    "ang_roll": DesktopSceneHistoryTests.Var("0"),
                    "scale": DesktopSceneHistoryTests.Var("1"),
                    "color_r": DesktopSceneHistoryTests.Var("1"),
                    "color_g": DesktopSceneHistoryTests.Var("0.5"),
                    "color_b": DesktopSceneHistoryTests.Var("0.25"),
                    "intensity": DesktopSceneHistoryTests.Var("9"),
                    "radius": DesktopSceneHistoryTests.Var("640"),
                    "inner_cone": DesktopSceneHistoryTests.Var("22"),
                    "outer_cone": DesktopSceneHistoryTests.Var("42"),
                    "cast_shadows": DesktopSceneHistoryTests.Var(True),
                    "include_in_players": DesktopSceneHistoryTests.Var(False),
                    "visible": DesktopSceneHistoryTests.Var(True),
                    "light_type": DesktopSceneHistoryTests.Var("Spot"),
                }
            def _mark_dirty(self):
                key = getattr(self, "_history_edit_group", None)
                self.keys.append(key)
                self.shot_history.record(self.project, None, merge_key=key)
            def _guard(self, _title, function):
                return function()
            def _refresh_objects(self):
                self.refreshed = True
            def _push_scene_sandbox(self):
                self.pushed = True
            def _scene_number(self, name, label, low=-1e9, high=1e9):
                value = float(self.scene_object_vars[name].get())
                if not low <= value <= high:
                    raise ValueError(label)
                return value
        stub = Stub()
        stub._scene_after_change = MethodType(DollyApp._scene_after_change, stub)
        return stub

    def test_scene_after_change_records_the_merge_key(self):
        from dolly.gui import DollyApp
        stub = self.make_stub()
        DollyApp._scene_after_change(stub, "Edited", merge_key="sandbox:radius:1")
        self.assertEqual(stub.keys, ["sandbox:radius:1"])
        self.assertEqual(stub.status, "Edited")
        self.assertTrue(stub.pushed)

    def test_desktop_intensity_and_radius_edits_coalesce_per_object(self):
        from dolly.gui import DollyApp
        stub = self.make_stub()
        DollyApp._scene_object_changed(stub, "intensity")
        stub.scene_object_vars["intensity"].value = "10"
        DollyApp._scene_object_changed(stub, "intensity")
        stub.scene_object_vars["radius"].value = "900"
        DollyApp._scene_object_changed(stub, "radius")
        self.assertEqual(stub.project.objects[0].intensity, 10.0)
        self.assertEqual(stub.project.objects[0].radius, 900.0)
        self.assertEqual(stub.keys, ["sandbox:intensity:1", "sandbox:intensity:1",
                                     "sandbox:radius:1"])
        state = stub.shot_history.move()
        self.assertEqual(state.project.objects[0].radius, 640.0)
        self.assertEqual(state.project.objects[0].intensity, 10.0)
        state = stub.shot_history.move()
        self.assertEqual(state.project.objects[0].intensity, 3.0)
        self.assertEqual(state.project.objects[0].radius, 640.0)
        state = stub.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[0].intensity, 10.0)


class CameraListFlagTests(unittest.TestCase):
    def test_zero_cameras_still_publish_undo_and_redo_flags(self):
        project = Project(name="Empty")
        for can_undo, can_redo, flags in ((True, False, 1), (False, True, 2), (True, True, 3)):
            with self.subTest(can_undo=can_undo, can_redo=can_redo):
                data = editor_wire.pack_camera_list(2, project, 7, 0,
                                                   can_undo=can_undo, can_redo=can_redo)
                (magic, sequence, abi, revision, total, first, count, header_flags,
                 reserved) = editor_wire.CAMERA_LIST_HEADER.unpack_from(data)
                self.assertEqual(magic, b"DLYCAMS1")
                self.assertEqual((sequence, abi, revision), (2, 1, 7))
                self.assertEqual((total, first, count), (0, 0, 0))
                self.assertEqual(header_flags, flags)
                self.assertEqual(reserved, 0)
                self.assertEqual(len(data), editor_wire.CAMERA_LIST_BYTES)
        with self.assertRaises(ValueError):
            editor_wire.pack_camera_list(2, project, 0, 0)   # a review needs a revision


class StillProjectSandboxTests(unittest.TestCase):
    def test_still_project_preserves_sandbox_objects_as_deep_copy(self):
        from dolly import screenshot
        from dolly.path import Keyframe
        base = Project(name="SandboxShot")
        base = object_picker.place_stock_prop(
            base, "models/props_street/citi_crate_01.vmdl_c", [10.0, 20.0, 30.0], name="Crate")
        base = object_picker.place_light(base, "spot", [40.0, 50.0, 60.0], name="Key Spot")
        key = Keyframe(0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 0.0, 1.0)
        still = screenshot.still_project(base, key, 18000)
        self.assertEqual(len(still.objects), 2)
        self.assertEqual(still.objects[0].model, "models/props_street/citi_crate_01.vmdl_c")
        self.assertEqual(still.objects[1].light_type, "spot")
        still.objects[0].name = "Mutated"
        self.assertEqual(base.objects[0].name, "Crate")


def vpk_thumbnails_queue():
    from dolly import vpk_thumbnails
    return vpk_thumbnails.shared_queue()


class PlumeAndLightUnlockTests(unittest.TestCase):
    """Volumetric plumes (scene objects drawn by the weather pass), a light's
    Volumetric fog bit, the DLYLGT01 barn extension and the softness /
    preset payloads, end to end through the dispatcher."""

    make_app = DispatchTests.make_app
    dispatch = DispatchTests.dispatch
    event = staticmethod(DispatchTests.event)

    def test_catalog_flags_and_layout(self):
        from dolly.object_model import PLUME_DEFAULT_CONE
        self.assertEqual(object_library.PLUME_ID, "plume")
        self.assertEqual(object_library.OBJECT_IDS.index("plume"), 15)
        self.assertEqual(object_library.OBJECT_IDS[16], "fog_volume")
        self.assertTrue(object_library.is_plume_id("plume"))
        self.assertIn("Atmosphere", object_library.CATEGORY_ORDER)
        self.assertEqual(object_library.MAX_PLUMES, 16)
        self.assertEqual(object_wire.SCENE_SANDBOX_ROW_FLAG_PLUME, 128)
        self.assertEqual(object_wire.SCENE_SANDBOX_ROW_FLAG_VOLUMETRIC_FOG, 256)
        self.assertFalse(object_wire.SCENE_SANDBOX_ROW_FLAGS
                         & object_wire.SCENE_SANDBOX_ROW_FLAG_RETIRED_LIGHT_MODE)
        self.assertEqual(object_wire.SCENE_LIGHT_EXT_OFFSET,
                         object_wire.SCENE_SANDBOX_OFFSET + 25664)
        self.assertEqual(object_wire.SCENE_LIGHT_EXT.size, 1040)
        self.assertEqual(object_wire.SCENE_SANDBOX.size, 25640)
        header = (ROOT / "native" / "include" / "dolly_scene_sandbox.hpp").read_text(
            encoding="utf-8")
        for text in ("kRowPlume = 128", "kRowVolumetricFog = 256", "kPlacePlume = 5",
                     "kLightExtPageOffset = 25664", "kPlumePresetCount = 4"):
            self.assertIn(text, header)
        self.assertEqual(len(object_picker.PLUME_PRESET_IDS), 4)
        self.assertEqual(object_picker.PLUME_PRESET_IDS, ("smoke", "steam", "mist", "ember"))
        self.assertAlmostEqual(PLUME_DEFAULT_CONE, 63.3)

    def test_plume_model_json_and_wire(self):
        project = object_picker.place_plume(Project(name="P"), [1.0, 2.0, 3.0])
        plume = project.objects[0]
        self.assertTrue(plume.is_plume)
        self.assertFalse(plume.is_light or plume.is_character)
        self.assertEqual(plume.angles, [-90.0, 0.0, 0.0])
        self.assertEqual((plume.intensity, plume.radius, plume.outer_cone, plume.softness),
                         (1.0, 320.0, 63.3, 0.325))
        data = project.to_dict()["objects"][0]
        self.assertEqual(data["kind"], "plume")
        for key in ("volumetric_fog", "soft_y", "luminaire_scale"):
            self.assertNotIn(key, data)
        loaded = Project.from_dict(project.to_dict())
        self.assertEqual(loaded.objects[0], plume)
        rows = object_wire.unpack_sandbox(object_wire.pack_sandbox(2, project.objects))
        row = rows["objects"][0]
        self.assertEqual(row["library_id"], "plume")
        self.assertTrue(row["flags"] & object_wire.SCENE_SANDBOX_ROW_FLAG_PLUME)
        self.assertFalse(row["flags"] & object_wire.SCENE_SANDBOX_ROW_FLAG_LIGHT)
        self.assertAlmostEqual(row["softness"], 0.325, places=5)
        for bad in ({"intensity": 5.0}, {"radius": 16.0}, {"outer_cone": 2.0},
                    {"model": "models/props_street/citi_crate_01.vmdl_c"}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                PlacedObject.from_dict({**data, **bad}).validate()
        # Sixteen plumes at most.
        for index in range(15):
            project = object_picker.place_plume(project, [float(index), 0.0, 0.0])
        self.assertEqual(object_picker.plume_count(project), 16)
        with self.assertRaises(ValueError):
            object_picker.place_plume(project, [0.0, 0.0, 0.0])
        with self.assertRaises(ValueError):
            object_picker.duplicate(project, 0)

    def test_dispatch_places_edits_presets_and_undoes_plumes(self):
        app = self.make_app(history=True)
        self.dispatch(app, "scene_sandbox_place_light", 5, [10, 20, 30, 0, 45, 0, 1])
        plume = app.project.objects[0]
        self.assertTrue(plume.is_plume)
        self.assertEqual(plume.position, [10.0, 20.0, 30.0])
        self.dispatch(app, "scene_sandbox_set_intensity", 0, [2.5, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_set_radius", 0, [900, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_set_cone", 0, [0, 89.5, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_set_softness", 0, [0.5, 0, 0, 0, 0, 0, 0])
        plume = app.project.objects[0]
        self.assertEqual((plume.intensity, plume.radius, plume.outer_cone, plume.softness),
                         (2.5, 900.0, 89.5, 0.5))
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_intensity", 0, [4.5, 0, 0, 0, 0, 0, 0])
        # One preset pill: colour, density, jet and cone as one undo step.
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_set_softness", 0, [0.5, 0, 0, 0, 2, 0, 0])
        plume = app.project.objects[0]
        steam = object_picker.PLUME_PRESETS["steam"]
        self.assertEqual(plume.color, steam["color"])
        self.assertEqual((plume.intensity, plume.outer_cone), (steam["intensity"], steam["cone"]))
        self.assertAlmostEqual(plume.softness, steam["jet"] / 2000.0)
        self.assertEqual(len(app.history_keys), steps + 1)
        for bad in ([0.5, 0, 0, 0, 5, 0, 0], [0.5, 0, 0, 0, 1.5, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_set_softness", 0, bad)
        # A preset never applies to a light; bit 7 never reaches a light either.
        self.dispatch(app, "scene_sandbox_place_light", 1, [0, 0, 0, 0, 0, 0, 1])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_softness", 1, [0.5, 0, 0, 0, 1, 0, 0])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_flags", 1, [1 | 128, 0, 0, 0, 0, 0, 0])
        # Hiding a plume keeps it a plume; a plume never takes a model.
        self.dispatch(app, "scene_sandbox_set_flags", 0, [128, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.objects[0].visible)
        self.assertTrue(app.project.objects[0].is_plume)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_model", 0, [0, 0, 0, 0, 0, 0, 0])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_flags", 0, [256, 0, 0, 0, 0, 0, 0])

    def test_volumetric_fog_flag_round_trips(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 1, [0, 0, 0, 0, 0, 0, 1])
        self.assertFalse(app.project.objects[0].volumetric_fog)
        self.dispatch(app, "scene_sandbox_set_flags", 0, [1 | 2 | 8 | 256, 0, 0, 0, 0, 0, 0])
        lamp = app.project.objects[0]
        self.assertTrue(lamp.volumetric_fog)
        self.assertTrue(lamp.to_dict()["volumetric_fog"])
        row = object_wire.unpack_sandbox(object_wire.pack_sandbox(4, app.project.objects))
        self.assertTrue(row["objects"][0]["flags"] & 256)
        self.assertEqual(Project.from_dict(app.project.to_dict()).objects[0].volumetric_fog, True)
        # A flags word without bit 8 turns it back off (the eye toggle carries it).
        self.dispatch(app, "scene_sandbox_set_flags", 0, [1 | 2 | 8, 0, 0, 0, 0, 0, 0])
        self.assertFalse(app.project.objects[0].volumetric_fog)
        self.dispatch(app, "scene_sandbox_place_prop", 0, [0, 0, 0, 0, 0, 0, 1])
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_set_flags", 1, [1 | 256, 0, 0, 0, 0, 0, 0])

    def test_barn_softness_extension_and_light_ext_block(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 4, [0, 0, 0, 0, 0, 0, 1])
        lamp = app.project.objects[0]
        self.assertIsNone(lamp.soft_y)
        self.assertEqual(lamp.luminaire_scale, 1.0)
        # Legacy payloads (pose[2] and pose[3] zero) keep both.
        self.dispatch(app, "scene_sandbox_set_softness", 0, [0.4, 0, 0, 0, 0, 0, 0])
        self.assertEqual((app.project.objects[0].softness, app.project.objects[0].soft_y,
                          app.project.objects[0].luminaire_scale), (0.4, None, 1.0))
        self.dispatch(app, "scene_sandbox_set_softness", 0, [0.4, 0, 0.75, 2.5, 0, 0, 0])
        lamp = app.project.objects[0]
        self.assertEqual((lamp.soft_y, lamp.luminaire_scale), (0.75, 2.5))
        self.assertEqual(lamp.to_dict()["soft_y"], 0.75)
        ext = object_wire.unpack_light_ext(object_wire.pack_light_ext(6, app.project.objects))
        self.assertEqual(ext["rows"], {lamp.uid: {"soft_y": 0.75, "luminaire_scale": 2.5}})
        # -1 links Soft Y back to Softness.
        self.dispatch(app, "scene_sandbox_set_softness", 0, [0.4, 0, -1, 2.5, 0, 0, 0])
        self.assertIsNone(app.project.objects[0].soft_y)
        for bad in ([0.4, 0, 1.5, 1, 0, 0, 0], [0.4, 0, 0.5, 20, 0, 0, 0],
                    [0.4, 0, -0.5, 1, 0, 0, 0], [0.4, 0, 0.5, 0.05, 0, 0, 0]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_set_softness", 0, bad)
        loaded = Project.from_dict(app.project.to_dict())
        self.assertEqual(loaded.objects[0].luminaire_scale, 2.5)
        # Default lights publish no extension rows; a torn or foreign block is refused.
        empty = object_wire.pack_light_ext(2, [light()])
        self.assertEqual(object_wire.unpack_light_ext(empty)["rows"], {})
        torn = bytearray(empty)
        torn[8] = 3
        with self.assertRaises(ValueError):
            object_wire.unpack_light_ext(bytes(torn))
        with self.assertRaises(ValueError):
            PlacedObject.from_dict({**light().to_dict(), "luminaire_scale": 11.0}).validate()
        with self.assertRaises(ValueError):
            PlacedObject.from_dict({"library_id": "stock_prop", "kind": "prop",
                                    "model": "models/props_street/citi_crate_01.vmdl_c",
                                    "position": [0, 0, 0], "angles": [0, 0, 0],
                                    "scale": 1.0, "soft_y": 0.5}).validate()

    def test_native_ui_carries_the_new_controls(self):
        drawers = (ROOT / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        for text in ('"Add Plume"', '"Volumetric fog##sandbox-fog"',
                     '"Outer cone###sandbox-ortho-outer"', '"Luminaire###sandbox-luminaire"',
                     '"Independent X / Y softness##sandbox-soft-xy"', '"Swap Prop Model"',
                     "EditorAction::SceneSandboxSetModel", '"Jet speed###sandbox-plume-jet"',
                     '"Omni##sandbox-plume-omni"', "##sandbox-plume-preset",
                     '"##cam-look-offset-%d"', "cinema::kOffsetLimit"):
            self.assertIn(text, drawers)
        scene_ui = (ROOT / "native" / "src" / "dolly_sandbox_scene_ui.cpp").read_text(
            encoding="utf-8")
        self.assertIn("draw_plume_helper", scene_ui)
        weather = (ROOT / "native" / "src" / "dolly_weather_runtime_win.cpp").read_text(
            encoding="utf-8")
        self.assertIn("void set_emitters(", weather)
        self.assertIn("take_emitters(plumes,", weather)

    def test_rig_look_target_unpack_validation_parity(self):
        from dolly import rig_pose
        header = object_wire.SCENE_RIG_HEADER.pack(object_wire.SCENE_RIG_MAGIC, 2,
                                                   object_wire.SCENE_RIG_ABI, 1, 0)
        pad = b"\x00" * ((object_wire.SCENE_RIG_MAX_ROWS - 1) * object_wire.SCENE_RIG_ROW.size)
        # Self-targeting object row must be rejected.
        self_row = object_wire.SCENE_RIG_ROW.pack(7, rig_pose.LOOK_TARGET_KEY, 1.0, 7.0, 0.0)
        with self.assertRaises(ValueError):
            object_wire.unpack_rig(header + self_row + pad)
        # Point target without coordinates row must be rejected.
        orphan_point = object_wire.SCENE_RIG_ROW.pack(7, rig_pose.LOOK_TARGET_KEY, 2.0, 0.0, 0.0)
        with self.assertRaises(ValueError):
            object_wire.unpack_rig(header + orphan_point + pad)


if __name__ == "__main__":
    unittest.main()
