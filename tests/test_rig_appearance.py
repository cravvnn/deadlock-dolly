"""Appearance: bodygroup masks (row 0x105), hero extra props riding on a
character's bone (row 0x106), their JSON, the drawer actions 178 / 179 with
undo, and the Python hero prop table against the native one."""
from __future__ import annotations

import json
from pathlib import Path
import re
import unittest

from dolly import (anim_timeline, editor_wire, hero_props, object_picker as picks, object_wire,
                   rig_pose, vpk_models)
from dolly.object_model import PlacedObject, validate_objects
from dolly.path import Project
import test_scene_sandbox_wire as sandbox_cases

ROOT = Path(__file__).resolve().parents[1]
BEBOP = "models/heroes_staging/bebop/bebop.vmdl_c"
BILLY = "models/heroes_wip/punkgoat/punkgoat.vmdl_c"
CRATE = "models/props_street/citi_crate_01.vmdl_c"
HOOK = 0   # Bebop Hook Hand
CHAIN = 2  # Billy Chain


def heroes():
    project = picks.place_stock_prop(Project(name="Look"), BEBOP, [10.0, 20.0, 30.0])
    project = picks.place_stock_prop(project, BILLY, [100.0, 0.0, 0.0])
    return picks.place_stock_prop(project, CRATE, [0.0, 0.0, 0.0])


class MeshMaskTests(unittest.TestCase):
    def test_row_round_trips_every_width(self):
        for mask in (0, 1, 0x2B, 0xFF, 0x100, 0xFFFFFF, 1 << 24, 1 << 47, 1 << 48,
                     0x8000_0000_0000_0001, rig_pose.MESH_MASK_MAX):
            with self.subTest(mask=hex(mask)):
                row = rig_pose.encode_mesh_row(mask)
                self.assertTrue(all(value == int(value) and 0 <= value < 1 << 24
                                    for value in row))
                self.assertTrue(int(row[2]) & rig_pose.MESH_VALID)
                self.assertEqual(rig_pose.decode_mesh_row(*row), mask)

    def test_bad_rows_and_values_reject(self):
        for bad in ((0.0, 0.0, 0.0), (0.5, 0.0, float(rig_pose.MESH_VALID)),
                    (float(1 << 24), 0.0, float(rig_pose.MESH_VALID)),
                    (0.0, 0.0, float(rig_pose.MESH_VALID | 1 << 17)),
                    (-1.0, 0.0, float(rig_pose.MESH_VALID))):
            with self.subTest(row=bad), self.assertRaises(ValueError):
                rig_pose.decode_mesh_row(*bad)
        for bad in (-1, 1 << 64, 1.0, True, "3"):
            with self.subTest(mask=bad), self.assertRaises(ValueError):
                rig_pose.validate_mesh_mask(bad)

    def test_pose_json_is_sparse_and_survives_reset_and_freeze(self):
        self.assertEqual(rig_pose.validate({"preset": "idle"}), {"preset": "idle"})
        pose = rig_pose.with_mesh_mask({"preset": "idle", "controls": {"head_yaw": 20}}, 0x2D)
        self.assertEqual(pose["mesh_group_mask"], 0x2D)
        self.assertEqual(rig_pose.row_count(pose), 3)
        self.assertIn((rig_pose.MESH_KEY, *rig_pose.encode_mesh_row(0x2D)),
                      rig_pose.wire_rows(pose))
        # The look stays on a pose reset and a freeze; None goes back to default.
        self.assertEqual(rig_pose.reset_pose(pose), {"preset": "idle", "mesh_group_mask": 0x2D})
        self.assertEqual(rig_pose.frozen(pose, {})["mesh_group_mask"], 0x2D)
        self.assertEqual(rig_pose.with_mesh_mask(pose, None),
                         {"preset": "idle", "controls": {"head_yaw": 20.0}})
        # A zero mask (everything hidden) is a real pick, not "no row".
        self.assertEqual(rig_pose.with_mesh_mask({}, 0), {"mesh_group_mask": 0})
        self.assertEqual(rig_pose.row_count({"mesh_group_mask": 0}), 1)
        # The full 64-bit mask survives JSON exactly.
        full = rig_pose.with_mesh_mask({}, rig_pose.MESH_MASK_MAX)
        self.assertEqual(rig_pose.validate(json.loads(json.dumps(full))), full)

    def test_older_shots_load_identically(self):
        project = heroes()
        saved = json.loads(json.dumps(project.to_dict()))
        for entry in saved["objects"]:
            self.assertNotIn("attach_uid", entry)
            self.assertNotIn("attach_bone", entry)
            self.assertNotIn("mesh_group_mask", entry.get("rig_pose", {}))
        self.assertEqual(Project.from_dict(saved).to_dict(), saved)

    def test_wire_round_trip_through_the_rig_block(self):
        project = heroes()
        project = picks.set_rig_pose(project, 0, rig_pose.with_mesh_mask(
            project.objects[0].rig_pose, 0x8000_0000_0000_002D))
        decoded = object_wire.unpack_rig(object_wire.pack_rig(4, project.objects))
        uid = project.objects[0].uid
        self.assertEqual(decoded["poses"][uid]["mesh_group_mask"], 0x8000_0000_0000_002D)

    def test_native_constants_match(self):
        header = (ROOT / "native" / "include" / "dolly_rig_pose.hpp").read_text(encoding="utf-8")
        self.assertIn("kMeshGroupKey = 0x105", header)
        self.assertIn("kMeshGroupValid = 1u << 16", header)
        self.assertIn("kAttachKey = 0x106", header)
        self.assertIn('{"hand_R","hand_L","head","pelvis","chest"}', re.sub(r"\s+", "", header))
        self.assertEqual(rig_pose.ATTACH_POINTS, ("hand_R", "hand_L", "head", "pelvis", "chest"))


class HeroPropTableTests(unittest.TestCase):
    def test_python_table_mirrors_the_native_one(self):
        source = (ROOT / "native" / "src" / "dolly_rig_appearance.cpp").read_text(
            encoding="utf-8")
        table = source[source.index("kHeroProps[] = {"):]
        table = table[:table.index("\n};")]
        rows = re.findall(
            r'\{"([^"]*)",\s*"([^"]+)",\s*"([^"]+)",\s*AttachPoint::(\w+),\s*'
            r'\{([^}]*)\},\s*\{([^}]*)\},\s*([0-9.]+)f\}', table)
        points = {"HandR": "hand_R", "HandL": "hand_L", "Head": "head", "Pelvis": "pelvis",
                  "Chest": "chest"}

        def floats(text):
            return tuple(float(v.strip().rstrip("f")) for v in text.split(","))

        self.assertEqual(len(rows), len(hero_props.HERO_PROPS))
        for row, prop in zip(rows, hero_props.HERO_PROPS):
            with self.subTest(prop=prop.label):
                self.assertEqual((row[0], row[1], row[2], points[row[3]]),
                                 (prop.hero, prop.label, prop.model, prop.point))
                self.assertEqual(floats(row[4]), prop.position)
                self.assertEqual(floats(row[5]), prop.angles)
                self.assertEqual(float(row[6]), prop.scale)

    def test_labels_are_plain_ascii_and_models_are_stock_paths(self):
        for prop in hero_props.HERO_PROPS:
            self.assertTrue(prop.label.isascii() and 0 < len(prop.label) <= 16)
            self.assertTrue(prop.model.startswith("models/"))
            if prop.hero:
                self.assertTrue(prop.model.startswith(prop.hero.split("/")[0] + "/heroes"))
            self.assertTrue(prop.model.endswith(".vmdl_c"))

    def test_props_offered_per_hero(self):
        self.assertEqual(hero_props.props_for(BEBOP), (0, 1))
        self.assertEqual(hero_props.props_for(BILLY.upper().replace("/", "\\")), (2, 3, 4))
        self.assertEqual(hero_props.props_for("models/heroes_staging/haze/haze.vmdl_c"), ())
        # A prop never offers a copy of itself.
        self.assertNotIn(0, hero_props.props_for(hero_props.HERO_PROPS[0].model))

    def test_universal_props_are_appended_and_nobodys_signature(self):
        # Ids 0..21 never shift; the stock weapons ride at the end.
        self.assertEqual(hero_props.HERO_PROPS[21].label, "Pigeon")
        universal = [prop for prop in hero_props.HERO_PROPS if not prop.hero]
        self.assertEqual([prop.label for prop in universal],
                         ["Haze Dagger", "Riot Shield", "Frag Grenade", "Vindicta Drone",
                          "Abrams Tome"])
        self.assertEqual(hero_props.HERO_PROPS[22:], tuple(universal))
        for model in (BEBOP, BILLY, "models/heroes_staging/haze/haze.vmdl_c", CRATE):
            self.assertFalse(set(hero_props.props_for(model)) & set(range(22, 27)))

    def test_any_character_can_hold_any_entry(self):
        for identity in range(len(hero_props.HERO_PROPS)):
            self.assertTrue(hero_props.can_hold(BEBOP, identity))
        self.assertFalse(hero_props.can_hold(BEBOP, len(hero_props.HERO_PROPS)))
        self.assertFalse(hero_props.can_hold(BEBOP, -1))
        self.assertFalse(hero_props.can_hold(BEBOP, True))
        self.assertFalse(hero_props.can_hold(hero_props.HERO_PROPS[0].model, 0))


class AttachedPropTests(unittest.TestCase):
    def test_toggle_spawns_onto_the_bone_and_removes_again(self):
        project, added = picks.toggle_hero_prop(heroes(), 0, HOOK)
        self.assertTrue(added)
        prop = project.objects[-1]
        self.assertEqual((prop.attach_uid, prop.attach_bone), (project.objects[0].uid, "hand_R"))
        self.assertEqual(prop.position, [2.0, 0.0, 0.0])
        self.assertFalse(prop.is_character)
        self.assertEqual(picks.hero_prop_index(project, 0, HOOK), len(project.objects) - 1)
        self.assertEqual(picks.attached_props(project, 0), [len(project.objects) - 1])
        # The prop never carries the rig flag even though it lives in a hero folder.
        flags = object_wire.scene_row_flags(prop)
        self.assertFalse(flags & object_wire.SCENE_SANDBOX_ROW_FLAG_RIG)
        # Its one attach row rides on its own uid.
        decoded = object_wire.unpack_rig(object_wire.pack_rig(2, project.objects))
        self.assertEqual(decoded["poses"][prop.uid],
                         {"attach": {"uid": project.objects[0].uid, "bone": "hand_R"}})
        again, added = picks.toggle_hero_prop(project, 0, HOOK)
        self.assertFalse(added)
        self.assertEqual(len(again.objects), 3)

    def test_cross_hero_prop_toggles_on_and_off(self):
        # Bebop holds Billy's Chain and the universal Riot Shield.
        shield = next(i for i, p in enumerate(hero_props.HERO_PROPS) if p.label == "Riot Shield")
        project, added = picks.toggle_hero_prop(heroes(), 0, CHAIN)
        self.assertTrue(added)
        project, added = picks.toggle_hero_prop(project, 0, shield)
        self.assertTrue(added)
        held = project.objects[-1]
        self.assertEqual((held.attach_uid, held.attach_bone), (project.objects[0].uid, "hand_L"))
        self.assertEqual(held.model, hero_props.HERO_PROPS[shield].model)
        self.assertGreaterEqual(picks.hero_prop_index(project, 0, CHAIN), 0)
        # Billy holds none of them.
        self.assertEqual(picks.hero_prop_index(project, 1, CHAIN), -1)
        project, added = picks.toggle_hero_prop(project, 0, CHAIN)
        self.assertFalse(added)
        project, added = picks.toggle_hero_prop(project, 0, shield)
        self.assertFalse(added)
        self.assertEqual(len(project.objects), 3)

    def test_non_characters_and_bad_ids_reject(self):
        with self.assertRaises(ValueError):
            picks.toggle_hero_prop(heroes(), 0, True)
        with self.assertRaises(ValueError):
            picks.toggle_hero_prop(heroes(), 2, HOOK)
        with self.assertRaises(ValueError):
            picks.toggle_hero_prop(heroes(), 0, 99)

    def test_json_round_trip_and_validation(self):
        project, _ = picks.toggle_hero_prop(heroes(), 1, CHAIN)
        saved = json.loads(json.dumps(project.to_dict()))
        self.assertEqual(saved["objects"][-1]["attach_bone"], "hand_L")
        self.assertEqual(Project.from_dict(saved).to_dict(), saved)
        bad = json.loads(json.dumps(saved))
        bad["objects"][-1]["attach_bone"] = "tail"
        with self.assertRaises(ValueError):
            Project.from_dict(bad)
        orphan = json.loads(json.dumps(saved))
        orphan["objects"][-1]["attach_uid"] = 999
        with self.assertRaises(ValueError):
            Project.from_dict(orphan)
        loose = PlacedObject(library_id="stock_prop", model=CRATE, attach_bone="hand_R")
        with self.assertRaises(ValueError):
            loose.validate()

    def test_deleting_the_hero_takes_its_props(self):
        project, _ = picks.toggle_hero_prop(heroes(), 0, HOOK)
        project, _ = picks.toggle_hero_prop(project, 0, HOOK + 1)
        project, _ = picks.toggle_hero_prop(project, 1, CHAIN)
        self.assertEqual(len(project.objects), 6)
        after = picks.remove(project, 0)
        self.assertEqual([obj.model for obj in after.objects], [BILLY, CRATE,
                                                                 hero_props.HERO_PROPS[CHAIN].model])
        validate_objects(after.objects)
        # Deleting the prop alone keeps the hero.
        alone = picks.remove(project, 3)
        self.assertEqual(len(alone.objects), 5)

    def test_a_hero_turned_prop_drops_what_it_held(self):
        project, _ = picks.toggle_hero_prop(heroes(), 0, HOOK)
        project = picks.set_model(project, 0, CRATE)
        self.assertEqual(len(project.objects), 3)
        self.assertFalse(any(obj.attach_uid for obj in project.objects))

    def test_attach_rows_count_against_the_block(self):
        project, _ = picks.toggle_hero_prop(heroes(), 0, HOOK)
        rows = object_wire.pack_rig(2, project.objects)
        count = object_wire.SCENE_RIG_HEADER.unpack_from(rows)[3]
        expected = sum(rig_pose.row_count(obj.rig_pose) for obj in project.objects) + 1
        self.assertEqual(count, expected)

    def test_duplicate_of_a_held_prop_stays_on_the_bone(self):
        project, _ = picks.toggle_hero_prop(heroes(), 0, HOOK)
        clone = picks.duplicate(project, 3).objects[-1]
        self.assertEqual((clone.attach_uid, clone.attach_bone), (project.objects[0].uid, "hand_R"))


class AnyBoneAttachTests(unittest.TestCase):
    """Point 5 of the 0x106 row: a prop on any bone of the character."""

    def test_bone_rows_round_trip_and_sockets_keep_their_bytes(self):
        # A legacy socket row is byte-identical to the original encoding.
        self.assertEqual(rig_pose.encode_attach_row(0x12345, "chest"),
                         (rig_pose.ATTACH_KEY | 4 << 16, float(0x2345), 1.0, 0.0))
        for name in ("weapon_r", "spine_2", "head", "hand_R", "ankle_L"):
            text = rig_pose.key_text(rig_pose.bone_key(name))
            for parent in (1, 0x10000, 0xFFFFFFFF):
                with self.subTest(bone=name, parent=parent):
                    self.assertTrue(rig_pose.is_attach_bone(text))
                    row = rig_pose.encode_attach_row(parent, text)
                    self.assertTrue(rig_pose.is_attach_key(row[0]))
                    self.assertEqual(row[0] >> 16 & 0xFF, rig_pose.ATTACH_BONE_POINT)
                    self.assertTrue(all(v == int(v) and 0 <= v < 1 << 24 for v in row[1:]))
                    self.assertEqual(rig_pose.decode_attach_row(*row), (parent, text))

    def test_bad_targets_and_rows_reject(self):
        bare = f"{rig_pose.BONE_KEY_BIT:08x}"
        for bad in ("tail", bare, "1a3c12ef", "9A3C12EF", "9a3c12e", "zzzzzzzz", "", 5):
            with self.subTest(target=bad):
                self.assertFalse(rig_pose.valid_attach_target(bad))
                with self.assertRaises(ValueError):
                    rig_pose.encode_attach_row(3, bad)
        point5 = rig_pose.ATTACH_KEY | rig_pose.ATTACH_BONE_POINT << 16
        for row in ((point5, 3.0, 0.0, 0.0),                       # the bare bit
                    (point5 | 1 << 24, 3.0, 0.0, 12.5),            # a fractional word
                    (point5 | 1 << 24, 3.0, 0.0, float(1 << 24)),  # above 24 bits
                    (rig_pose.ATTACH_KEY | 2 << 16 | 1 << 24, 3.0, 0.0, 0.0),
                    (rig_pose.ATTACH_KEY | 6 << 16, 3.0, 0.0, 0.0)):
            with self.subTest(row=row), self.assertRaises(ValueError):
                rig_pose.decode_attach_row(*row)

    def test_wire_and_json_round_trip(self):
        spine = rig_pose.key_text(rig_pose.bone_key("spine_2"))
        project = picks.attach(heroes(), 2, 0, spine, position=[1, 2, 3], angles=[0, 90, 0],
                               scale=1.5)
        prop = project.objects[2]
        self.assertEqual((prop.attach_uid, prop.attach_bone), (project.objects[0].uid, spine))
        decoded = object_wire.unpack_rig(object_wire.pack_rig(2, project.objects))
        self.assertEqual(decoded["poses"][prop.uid],
                         {"attach": {"uid": project.objects[0].uid, "bone": spine}})
        saved = json.loads(json.dumps(project.to_dict()))
        self.assertEqual(saved["objects"][2]["attach_bone"], spine)
        self.assertEqual(Project.from_dict(saved).to_dict(), saved)
        # A saved shot with a socket still loads exactly as before.
        legacy, _ = picks.toggle_hero_prop(heroes(), 0, HOOK)
        legacy_saved = json.loads(json.dumps(legacy.to_dict()))
        self.assertEqual(legacy_saved["objects"][-1]["attach_bone"], "hand_R")
        self.assertEqual(Project.from_dict(legacy_saved).to_dict(), legacy_saved)

    def test_requests_match_the_native_packing(self):
        spine = rig_pose.bone_key("spine_2")
        for index, op, parent, target in ((0, 1, 1, 0), (63, 1, 0, 4), (7, 1, 8, spine),
                                          (5, 1, 6, 0xFFFFFFFF), (12, 0, 0, 0)):
            with self.subTest(target=target):
                value = rig_pose.encode_attach_request(index, op, parent, target)
                self.assertEqual(value, index + 64 * op + 4096 * parent + 262144 * target)
                self.assertLess(value, 1 << 53)
                self.assertEqual(rig_pose.decode_attach_request(float(value)),
                                 (index, op, parent, target))
        self.assertEqual(rig_pose.attach_target_text(2), "head")
        self.assertEqual(rig_pose.attach_target_text(spine), rig_pose.key_text(spine))
        for bad in ((12, 0, 0, 2), (5, 1, 6, 5), (5, 1, 6, rig_pose.BONE_KEY_BIT),
                    (5, 1, 5, 0), (5, 2, 6, 0), (64, 0, 1, 0), (1, 1, 64, 0),
                    (-1, 1, 0, 0), (True, 1, 0, 0)):
            with self.subTest(request=bad), self.assertRaises(ValueError):
                rig_pose.encode_attach_request(*bad)
        for bad in (1.5, -64, float("nan"), True, "3", 262144 * (1 << 32)):
            with self.subTest(value=bad), self.assertRaises(ValueError):
                rig_pose.decode_attach_request(bad)

    def test_attach_and_detach_reject_what_cannot_ride(self):
        project = heroes()
        pose = dict(position=[0, 0, 0], angles=[0, 0, 0], scale=1)
        for index, parent, target in ((2, 2, "hand_R"), (2, 9, "hand_R"), (2, 0, "tail")):
            with self.subTest(index=index, parent=parent), self.assertRaises(ValueError):
                picks.attach(project, index, parent, target, **pose)
        # Universal parenting: a hero can ride on a prop and still keep rig pose,
        # while parenting cycles are rejected.
        riding = picks.attach(project, 0, 2, "pelvis", **pose)
        self.assertTrue(riding.objects[0].is_character)
        self.assertEqual(riding.objects[0].attach_uid, riding.objects[2].uid)
        with self.assertRaises(ValueError):
            picks.attach(riding, 2, 0, "hand_R", **pose)
        with self.assertRaises(ValueError):
            picks.attach(project, 2, 0, "head", position=[0, float("inf"), 0], angles=[0, 0, 0],
                         scale=1)
        with self.assertRaises(ValueError):
            picks.detach(project, 2, **pose)


def keyed(project, index, times=(0.0, 2.0)):
    """``project`` with move keys on object ``index`` (and one on object 0)."""
    from copy import deepcopy
    project = deepcopy(project)
    picks.assign_uids(project.objects)
    timeline = getattr(project, "anim_timeline", None) or {}
    for time_s in times:
        timeline, _ = anim_timeline.capture_move(timeline, project.objects[index].uid, time_s,
                                                 project.objects[index])
    timeline, _ = anim_timeline.capture_move(timeline, project.objects[0].uid, 1.0,
                                             project.objects[0])
    project.anim_timeline = timeline
    return project


def move_uids(project):
    return [key["uid"] for key in (project.anim_timeline or {}).get("moves", [])]


class AttachSpaceTests(unittest.TestCase):
    """Move keys hold a prop's transform in one space (world for a free
    prop, bone-local for a held one); a change of space clears them."""

    def test_attaching_clears_the_world_move_keys(self):
        project = keyed(heroes(), 2)
        crate, hero = project.objects[2].uid, project.objects[0].uid
        self.assertEqual(move_uids(project).count(crate), 2)
        held = picks.attach(project, 2, 0, "hand_R", position=[0, 0, 5], angles=[0, 0, 0],
                            scale=1)
        self.assertNotIn(crate, move_uids(held))
        # Other objects' keys and the timeline settings are untouched.
        self.assertEqual(move_uids(held), [hero])
        self.assertEqual(anim_timeline.settings(held.anim_timeline),
                         anim_timeline.settings(project.anim_timeline))
        # The input project is never mutated.
        self.assertEqual(move_uids(project).count(crate), 2)

    def test_detaching_clears_the_bone_local_move_keys(self):
        held = picks.attach(heroes(), 2, 0, "hand_R", position=[0, 0, 5], angles=[0, 0, 0],
                            scale=1)
        held = keyed(held, 2)
        crate, hero = held.objects[2].uid, held.objects[0].uid
        self.assertEqual(move_uids(held).count(crate), 2)
        free = picks.detach(held, 2, position=[140, -35, 72], angles=[0, 45, 0], scale=1)
        self.assertEqual(move_uids(free), [hero])
        self.assertEqual(free.objects[2].position, [140.0, -35.0, 72.0])

    def test_retarget_clears_but_same_bone_keeps_the_keys(self):
        held = keyed(picks.attach(heroes(), 2, 0, "hand_R", position=[0, 0, 5],
                                  angles=[0, 0, 0], scale=1), 2)
        crate = held.objects[2].uid
        # Same character and bone: only the offset changes, the frame does not.
        nudged = picks.attach(held, 2, 0, "hand_R", position=[1, 2, 3], angles=[0, 0, 0],
                              scale=1)
        self.assertEqual(move_uids(nudged).count(crate), 2)
        for parent, target in ((0, "hand_L"), (1, "hand_R")):
            with self.subTest(parent=parent, target=target):
                moved = picks.attach(held, 2, parent, target, position=[0, 0, 0],
                                     angles=[0, 0, 0], scale=1)
                self.assertNotIn(crate, move_uids(moved))

    def test_a_prop_without_keys_attaches_and_detaches_cleanly(self):
        project = heroes()
        held = picks.attach(project, 2, 0, "head", position=[0, 0, 0], angles=[0, 0, 0],
                            scale=1)
        self.assertFalse((held.anim_timeline or {}).get("moves"))
        free = picks.detach(held, 2, position=[0, 0, 0], angles=[0, 0, 0], scale=1)
        self.assertFalse((free.anim_timeline or {}).get("moves"))

    def test_clear_moves_keeps_every_other_track(self):
        timeline, _ = anim_timeline.capture_move({}, 7, 0.0, {"position": [1, 2, 3]})
        timeline, _ = anim_timeline.capture_move(timeline, 8, 1.0, {"position": [4, 5, 6]})
        cleared = anim_timeline.clear_moves(timeline, 7)
        self.assertEqual([key["uid"] for key in cleared["moves"]], [8])
        self.assertEqual(anim_timeline.clear_moves(cleared, 7), cleared)
        self.assertEqual(anim_timeline.clear_moves({}, 7), {})


class AppearanceDispatchTests(unittest.TestCase):
    def make_app(self):
        app = sandbox_cases.DispatchTests.make_app(self, history=True)
        rows = app._vpk_catalog.rows + (
            vpk_models.ModelRow(2, "Characters", False, "Bebop", BEBOP,
                                vpk_models.thumb_relpath(BEBOP)),)
        app._vpk_catalog = vpk_models.Catalog("pak01_dir.vpk", 10, 20, rows)
        return app

    def dispatch(self, app, action, value, pose=None):
        sandbox_cases.DispatchTests.dispatch(self, app, action, value, pose)

    event = staticmethod(sandbox_cases.DispatchTests.event)

    def test_actions_are_appended_after_limb_ik(self):
        self.assertEqual(editor_wire.SANDBOX_APPEARANCE_ACTIONS,
                         ("scene_sandbox_rig_mesh_groups", "scene_sandbox_rig_prop"))
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-110:-108], editor_wire.SANDBOX_APPEARANCE_ACTIONS)
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxRigMeshGroups) == 178", header)
        self.assertIn("SceneSandboxRigProp) == 179", header)
        # The Anim timeline (180..183) follows the appearance actions.
        self.assertIn("kEditorActionLast) == 287", header)
        wire_doc = (ROOT / "docs" / "internal" / "SCENE_SANDBOX_WIRE.md").read_text(
            encoding="utf-8")
        self.assertRegex(wire_doc, r"kEditorActionLast\) == (?:278|284)")

    def test_bodygroups_set_and_reset_with_undo(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        high = 0x8000_0000
        self.dispatch(app, "scene_sandbox_rig_mesh_groups", 0, [0, 0x2D, high, 0, 0, 0, 0])
        self.assertEqual(app.project.objects[0].rig_pose["mesh_group_mask"],
                         0x2D | high << 32)
        steps = len(app.history_keys)
        # The same mask again is no step.
        self.dispatch(app, "scene_sandbox_rig_mesh_groups", 0, [0, 0x2D, high, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps)
        self.dispatch(app, "scene_sandbox_rig_mesh_groups", 0, [1, 0, 0, 0, 0, 0, 0])
        self.assertNotIn("mesh_group_mask", app.project.objects[0].rig_pose)
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[0].rig_pose["mesh_group_mask"], 0x2D | high << 32)
        state = app.shot_history.move(redo=True)
        self.assertNotIn("mesh_group_mask", state.project.objects[0].rig_pose)
        for bad in ([2, 0, 0, 0, 0, 0, 0], [1, 1, 0, 0, 0, 0, 0], [0, 1 << 32, 0, 0, 0, 0, 0],
                    [0, 0.5, 0, 0, 0, 0, 0], [0, 1, 0, 1, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_mesh_groups", 0, bad)

    def test_hero_prop_is_one_undo_step_each_way(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_rig_prop", 0, [HOOK, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.objects), 2)
        self.assertEqual(app.project.objects[1].attach_bone, "hand_R")
        self.assertEqual(app._scene_selected, 0)
        self.dispatch(app, "scene_sandbox_rig_prop", 0, [HOOK, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.objects), 1)
        state = app.shot_history.move()
        self.assertEqual(len(state.project.objects), 2)
        state = app.shot_history.move()
        self.assertEqual(len(state.project.objects), 1)
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[1].attach_uid, state.project.objects[0].uid)
        for bad in ([HOOK, 1, 0, 0, 0, 0, 0], [-1, 0, 0, 0, 0, 0, 0],
                    [len(hero_props.HERO_PROPS), 0, 0, 0, 0, 0, 0]):
            with self.subTest(pose=bad), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_rig_prop", 0, bad)

    def test_cross_hero_prop_is_one_undo_step(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        steps = len(app.history_keys)
        self.dispatch(app, "scene_sandbox_rig_prop", 0, [CHAIN, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual(len(app.project.objects), 2)
        self.assertEqual(app.project.objects[1].attach_bone, "hand_L")
        self.assertEqual(app.project.objects[1].model, hero_props.HERO_PROPS[CHAIN].model)
        state = app.shot_history.move()
        self.assertEqual(len(state.project.objects), 1)

    def test_held_prop_moves_in_its_bone_frame(self):
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        self.dispatch(app, "scene_sandbox_rig_prop", 0, [HOOK + 1, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_transform", 1, [1, 2, 3, 10, 20, 30, 0.5])
        prop = app.project.objects[1]
        self.assertEqual((prop.position, prop.angles, prop.scale),
                         ([1.0, 2.0, 3.0], [10.0, 20.0, 30.0], 0.5))
        self.assertEqual(prop.attach_bone, "hand_L")
        # Deleting the hero is one undo step that brings both back.
        self.dispatch(app, "scene_sandbox_delete", 0)
        self.assertEqual(app.project.objects, [])
        state = app.shot_history.move()
        self.assertEqual(len(state.project.objects), 2)

    def test_attachment_action_is_appended_last(self):
        self.assertEqual(editor_wire.SANDBOX_ATTACH_ACTIONS, ("scene_sandbox_attach",))
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-94], "scene_sandbox_attach")
        header = (ROOT / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SceneSandboxAttach) == 194", header)

    def test_attach_retarget_and_detach_are_one_undo_step_each(self):
        app = self.make_app()
        app.project = heroes()
        crate, spine = 2, rig_pose.bone_key("spine_2")
        steps = len(app.history_keys)
        attach = rig_pose.encode_attach_request(crate, rig_pose.ATTACH_OP_ATTACH, 0, 0)
        self.dispatch(app, "scene_sandbox_attach", attach, [0, 0, 5, 0, 0, 0, 1])
        prop = app.project.objects[crate]
        self.assertEqual((prop.attach_uid, prop.attach_bone, prop.position),
                         (app.project.objects[0].uid, "hand_R", [0.0, 0.0, 5.0]))
        self.assertEqual(app._scene_selected, crate)
        self.assertEqual(len(app.history_keys), steps + 1)
        # Retarget onto any bone of the other character, keeping a new offset.
        retarget = rig_pose.encode_attach_request(crate, rig_pose.ATTACH_OP_ATTACH, 1, spine)
        self.dispatch(app, "scene_sandbox_attach", retarget, [1, 2, 3, 10, 20, 30, 0.5])
        prop = app.project.objects[crate]
        self.assertEqual((prop.attach_uid, prop.attach_bone),
                         (app.project.objects[1].uid, rig_pose.key_text(spine)))
        self.assertEqual((prop.angles, prop.scale), ([10.0, 20.0, 30.0], 0.5))
        self.assertEqual(len(app.history_keys), steps + 2)
        # Detach bakes the world pose the drawer sent.
        detach = rig_pose.encode_attach_request(crate, rig_pose.ATTACH_OP_DETACH)
        self.dispatch(app, "scene_sandbox_attach", detach, [140, -35, 72, 0, 45, 0, 2])
        prop = app.project.objects[crate]
        self.assertEqual((prop.attach_uid, prop.attach_bone), (0, ""))
        self.assertEqual((prop.position, prop.scale), ([140.0, -35.0, 72.0], 2.0))
        self.assertEqual(len(app.history_keys), steps + 3)
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[crate].attach_bone, rig_pose.key_text(spine))
        state = app.shot_history.move()
        self.assertEqual(state.project.objects[crate].attach_bone, "hand_R")
        state = app.shot_history.move(redo=True)
        self.assertEqual(state.project.objects[crate].attach_bone, rig_pose.key_text(spine))

    def test_attach_and_detach_report_the_cleared_move_keys(self):
        app = self.make_app()
        app.project = keyed(heroes(), 2)
        crate = app.project.objects[2].uid
        attach = rig_pose.encode_attach_request(2, rig_pose.ATTACH_OP_ATTACH, 0, 0)
        self.dispatch(app, "scene_sandbox_attach", attach, [0, 0, 5, 0, 0, 0, 1])
        self.assertNotIn(crate, move_uids(app.project))
        self.assertIn("cleared its 2 move keys", app.status)
        app.project = keyed(app.project, 2, times=(0.5,))
        detach = rig_pose.encode_attach_request(2, rig_pose.ATTACH_OP_DETACH)
        self.dispatch(app, "scene_sandbox_attach", detach, [140, -35, 72, 0, 45, 0, 1])
        self.assertNotIn(crate, move_uids(app.project))
        self.assertIn("cleared its 1 move key from", app.status)

    def test_bad_attachment_requests_reject(self):
        app = self.make_app()
        app.project = heroes()
        good = rig_pose.encode_attach_request(2, rig_pose.ATTACH_OP_ATTACH, 0, 0)
        for value, pose in ((good + 0.5, [0, 0, 0, 0, 0, 0, 1]),
                            (good, [0, float("nan"), 0, 0, 0, 0, 1]),
                            (good, [0, 0, 0, 0, 0, 0, 0]),
                            (rig_pose.encode_attach_request(9, 1, 0, 0), [0, 0, 0, 0, 0, 0, 1]),
                            (rig_pose.encode_attach_request(2, 1, 9, 0), [0, 0, 0, 0, 0, 0, 1]),
                            (rig_pose.encode_attach_request(2, 0), [0, 0, 0, 0, 0, 0, 1])):
            with self.subTest(value=value, pose=pose), self.assertRaises(ValueError):
                self.dispatch(app, "scene_sandbox_attach", value, pose)
        self.assertFalse(any(obj.attach_uid for obj in app.project.objects))


if __name__ == "__main__":
    unittest.main()
