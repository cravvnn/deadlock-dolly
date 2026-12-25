"""Live FX filter (dolly.fx_filter): resource ids and names shared with the
replay server, the saved shot filter, the DLYFXF01 block the editor reads,
the bridge page, editor actions 229..232, Stage cues and Stage Collab."""
from __future__ import annotations

from dataclasses import replace
import json
from pathlib import Path
import re
import struct
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest import mock

from dolly import collab_protocol, editor_wire, fx_filter, native_bridge, object_wire
from dolly.editor_actions import ACTION_ORDER
from dolly.fx_filter import FX_FILTER_DEFAULT, FxFilter
from dolly.path import FX_FILTER_FORMAT_VERSION, LATEST_FORMAT_VERSION, Project
import test_scene_sandbox_wire as sandbox_cases

ROOT = Path(__file__).resolve().parents[1]
WIRE_HEADER = ROOT / "native" / "include" / "dolly_fx_filter_wire.hpp"
EDITOR_HEADER = ROOT / "native" / "include" / "dolly_editor.hpp"
PROTOCOL_HEADER = ROOT / "native" / "include" / "dolly_protocol.hpp"
GO_FILTER_TEST = ROOT / "native" / "replay_server" / "internal" / "particles" / "filter_test.go"

KELVIN = "particles/abilities/kelvin/ice_beam_dmg.vpcf"
MUZZLE = "particles/weapon_fx/trooper/trooper_muzzle_flash.vpcf"
HEADSHOT = "particles/generic/headshot.vpcf"
SPRINT = "particles/generic/sprint.vpcf"


class ResourceIdTests(unittest.TestCase):
    def test_ids_match_the_replay_server_vectors(self):
        # The engine's CreateParticle resource id: MurmurHash64B (seed 0xEDABCDEF)
        # over the lower-case path; the Go test holds the same real vectors.
        go = GO_FILTER_TEST.read_text(encoding="utf-8")
        vectors = dict(re.findall(r'"(particles/[^"]+\.vpcf)":\s+0x([0-9a-f]{16}),', go))
        self.assertGreaterEqual(len(vectors), 5)
        for path, digest in vectors.items():
            with self.subTest(path=path):
                self.assertEqual(fx_filter.resource_hash(path), int(digest, 16))
        self.assertEqual(fx_filter.resource_hash(SPRINT), 0x82C84E544B1AB301)
        self.assertEqual(fx_filter.resource_hash("Particles\\Generic\\Sprint.VPCF"),
                         0x82C84E544B1AB301)

    def test_fallback_names_round_trip(self):
        path = fx_filter.fallback_path(0xABC)
        self.assertEqual(path, "fx_0000000000000abc.vpcf")
        self.assertEqual(fx_filter.resource_hash(path), 0xABC)
        self.assertTrue(fx_filter.valid_path(path))

    def test_paths_are_validated(self):
        for bad in ("", "particles/../x.vpcf", "sounds/x.vsnd", "particles/x.vpcf_c",
                    "particles/" + "a" * 130 + ".vpcf", 7, None):
            with self.subTest(path=bad):
                self.assertFalse(fx_filter.valid_path(bad))
        self.assertTrue(fx_filter.valid_path(KELVIN))

    def test_classification_matches_the_server(self):
        go = GO_FILTER_TEST.read_text(encoding="utf-8")
        rows = re.findall(r'\{"([^"]+)", "([^"]+)", "([^"]+)", particles\.Category(\w+)\}', go)
        self.assertGreaterEqual(len(rows), 10)
        for path, name, owner, category in rows:
            with self.subTest(path=path):
                self.assertEqual(fx_filter.classify(path),
                                 (name, owner, fx_filter.CATEGORIES.index(category)))

    def test_hash_halves(self):
        lo, hi = fx_filter.split_hash(0x8DB03FA97C3B43DD)
        self.assertEqual((lo, hi), (float(0x7C3B43DD), float(0x8DB03FA9)))
        self.assertEqual(fx_filter.join_hash(lo, hi), 0x8DB03FA97C3B43DD)
        for lo, hi in ((-1, 0), (0.5, 0), (2 ** 32, 0), (True, 0), ("1", 0)):
            with self.subTest(lo=lo), self.assertRaises(ValueError):
                fx_filter.join_hash(lo, hi)


class FilterTests(unittest.TestCase):
    def test_hidden_set_is_sorted_unique_and_capped(self):
        fx = FX_FILTER_DEFAULT.with_hidden(MUZZLE, True).with_hidden(KELVIN, True)
        self.assertEqual(fx.hidden, tuple(sorted((MUZZLE, KELVIN))))
        self.assertEqual(fx.with_hidden(KELVIN, True), fx)
        self.assertEqual(fx.with_hidden(KELVIN, False).hidden, (MUZZLE,))
        full = FX_FILTER_DEFAULT
        for index in range(fx_filter.MAX_HIDDEN):
            full = full.with_hidden(f"particles/test/fx_{index:02d}.vpcf", True)
        with self.assertRaisesRegex(ValueError, "at most"):
            full.with_hidden(KELVIN, True)
        with self.assertRaises(ValueError):
            FX_FILTER_DEFAULT.with_hidden("not/an/effect", True)

    def test_suppression(self):
        fx = FX_FILTER_DEFAULT.with_hidden(HEADSHOT, True)
        self.assertTrue(fx.suppressed(HEADSHOT))
        self.assertTrue(fx.suppressed(HEADSHOT.upper()))
        self.assertFalse(fx.suppressed(KELVIN))
        solo = fx.with_solo(KELVIN)
        self.assertFalse(solo.suppressed(KELVIN))
        self.assertTrue(solo.suppressed(MUZZLE))
        self.assertTrue(fx.with_hide_all(True).suppressed(KELVIN))
        self.assertFalse(FX_FILTER_DEFAULT.active)
        self.assertTrue(fx.active and solo.active and FX_FILTER_DEFAULT.with_hide_all(True).active)

    def test_solo_is_never_saved(self):
        fx = FX_FILTER_DEFAULT.with_hidden(HEADSHOT, True).with_solo(KELVIN)
        self.assertEqual(fx.saved, FxFilter(False, (HEADSHOT,)))
        self.assertEqual(fx.to_dict(), {"hide_all": False, "hidden": [HEADSHOT]})
        self.assertEqual(FxFilter.from_dict(fx.to_dict()), fx.saved)

    def test_from_dict_rejects_bad_objects(self):
        for bad in ([], {"solo": KELVIN}, {"hide_all": 1}, {"hidden": KELVIN},
                    {"hidden": [3]}, {"hidden": ["sounds/x.vsnd"]}, {"extra": True}):
            with self.subTest(value=bad), self.assertRaises(ValueError):
                FxFilter.from_dict(bad)
        self.assertEqual(FxFilter.from_dict({"hidden": [MUZZLE.upper(), MUZZLE]}).hidden, (MUZZLE,))

    def test_server_request_names_systems_by_id(self):
        fx = FX_FILTER_DEFAULT.with_hidden(HEADSHOT, True).with_solo(KELVIN).with_hide_all(True)
        self.assertEqual(fx.server_request(), {
            "hide_all": True, "hidden": [0x6FB00B4FFB416D04], "solo": 0x8DB03FA97C3B43DD})
        self.assertEqual(FX_FILTER_DEFAULT.server_request(),
                         {"hide_all": False, "hidden": [], "solo": 0})


class CatalogTests(unittest.TestCase):
    def reply(self):
        return {"ok": True, "fx": {"tick": 41260, "items": [
            {"hash": 0x8DB03FA97C3B43DD, "path": KELVIN, "instances": 3, "emitting": True,
             "last_tick": 41260},
            {"hash": 0x1234, "path": "fx_0000000000001234.vpcf", "instances": 1,
             "emitting": False, "last_tick": 41100},
            {"hash": 0x6FB00B4FFB416D04, "path": "fx_6fb00b4ffb416d04.vpcf", "instances": 2,
             "emitting": True, "last_tick": 41250},
            {"bad": "row"}]}}

    def test_server_rows_are_named_and_classified(self):
        items = fx_filter.items_from_server(self.reply(),
                                            {0x6FB00B4FFB416D04: HEADSHOT})
        self.assertEqual([it.path for it in items],
                         [KELVIN, "fx_0000000000001234.vpcf", HEADSHOT])
        kelvin = items[0]
        self.assertEqual((kelvin.name, kelvin.owner, kelvin.category, kelvin.instances),
                         ("Ice Beam Dmg", "Kelvin", 0, 3))
        self.assertEqual(items[1].name, "Effect 00000000")

    def test_rows_pin_every_hidden_and_the_solo(self):
        items = [fx_filter.item_for(f"particles/test/fx_{index:03d}.vpcf", emitting=True,
                                    last_tick=index) for index in range(80)]
        fx = FX_FILTER_DEFAULT.with_hidden(HEADSHOT, True).with_solo(KELVIN)
        listed = fx_filter.rows(items, fx)
        self.assertEqual(len(listed), fx_filter.MAX_ITEMS)
        flags = {it.path: f for it, f in listed}
        self.assertEqual(flags[HEADSHOT], fx_filter.ITEM_HIDDEN)
        self.assertEqual(flags[KELVIN], fx_filter.ITEM_SOLO)
        # Emitting first, newest first.
        self.assertEqual(listed[0][0].path, "particles/test/fx_079.vpcf")

    def test_stage_items_group_cues_by_effect(self):
        cues = [{"path": KELVIN, "start_s": 0.0, "duration_s": 4.0, "uid": 7},
                {"path": KELVIN, "start_s": 1.0, "duration_s": 1.0, "uid": 7},
                {"path": MUZZLE, "start_s": 5.0, "duration_s": 1.0, "uid": 0},
                {"path": "bad", "start_s": 0.0, "duration_s": 1.0}]
        items = fx_filter.stage_items(cues, 1.5, {7: "Kelvin double"})
        self.assertEqual([(it.path, it.instances, it.emitting, it.owner) for it in items],
                         [(KELVIN, 2, True, "Kelvin double"), (MUZZLE, 0, False, "Stage")])


class WireTests(unittest.TestCase):
    def test_layout_matches_the_native_header(self):
        header = WIRE_HEADER.read_text(encoding="utf-8")
        self.assertEqual(fx_filter.HEADER.size, 48)
        self.assertEqual(fx_filter.ITEM.size, 204)
        self.assertEqual(fx_filter.BLOCK_BYTES, 13104)
        self.assertIn("13,104 bytes", header)
        self.assertIn("'D', 'L', 'Y', 'F', 'X', 'F', '0', '1'", header)
        self.assertIn("kMaxItems = 64", header)
        self.assertIn(f"kMaxHidden = {fx_filter.MAX_HIDDEN}", header)
        self.assertIn("sizeof(WireItem) == 204", header)
        protocol = PROTOCOL_HEADER.read_text(encoding="utf-8")
        self.assertIn(f"kEditorFxFilterOffset == {fx_filter.WIRE_OFFSET}", protocol)
        self.assertIn("kEditorStageFxCpOffset == 2297856", protocol)
        self.assertIn("kEditorStageConstraintsOffset == 2314240", protocol)
        self.assertIn("kMappingBytes == 2342912", protocol)
        self.assertEqual(fx_filter.WIRE_OFFSET, object_wire.SCENE_FX_FILTER_OFFSET)
        self.assertEqual(object_wire.SCENE_FX_FILTER_OFFSET, object_wire.SCENE_COLLAB_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_FX_FILTER_MAPPING_BYTES,
                         fx_filter.WIRE_OFFSET + fx_filter.PAGE_BYTES)
        self.assertEqual(native_bridge.MAPPING_BYTES, object_wire.SCENE_RENDER_QUEUE_MAPPING_BYTES)

    def test_pack_round_trips(self):
        items = [fx_filter.item_for(KELVIN, instances=3, emitting=True, last_tick=9),
                 fx_filter.item_for(MUZZLE, instances=70000, emitting=True, last_tick=8)]
        fx = FX_FILTER_DEFAULT.with_hidden(HEADSHOT, True).with_solo(MUZZLE)
        data = fx_filter.pack(4, items, fx, stage=True, revision=3, tick=4200, key=ord("V"))
        block = fx_filter.unpack(data)
        self.assertEqual(block["flags"], fx_filter.FLAG_AVAILABLE | fx_filter.FLAG_STAGE
                         | fx_filter.FLAG_SOLO)
        self.assertEqual((block["live"], block["hidden"], block["tick"], block["key"]),
                         (2, 1, 4200, ord("V")))
        rows = {row["path"]: row for row in block["items"]}
        self.assertEqual(rows[MUZZLE]["instances"], 0xFFFF)
        self.assertEqual(rows[MUZZLE]["flags"], fx_filter.ITEM_EMITTING | fx_filter.ITEM_SOLO)
        self.assertEqual(rows[HEADSHOT]["flags"], fx_filter.ITEM_HIDDEN)
        self.assertEqual(rows[KELVIN]["hash"], 0x8DB03FA97C3B43DD)
        self.assertEqual(rows[KELVIN]["owner"], "Kelvin")
        # Hide all with nothing available carries no rows.
        empty = fx_filter.unpack(fx_filter.pack(2, items, fx.with_hide_all(True), available=False))
        self.assertEqual((empty["flags"], empty["items"]), (fx_filter.FLAG_HIDE_ALL, []))
        self.assertIsNone(fx_filter.unpack(bytes(fx_filter.BLOCK_BYTES)))
        with self.assertRaises(ValueError):
            fx_filter.pack(-1, items, fx)
        with self.assertRaises(ValueError):
            fx_filter.unpack(data[:-1])

    def test_long_text_is_cut_on_a_character(self):
        item = replace(fx_filter.item_for(KELVIN), name="é" * 40, owner="é" * 30)
        row = fx_filter.unpack(fx_filter.pack(2, [item], FX_FILTER_DEFAULT))["items"][0]
        self.assertEqual(row["name"], "é" * 19)
        self.assertEqual(row["owner"], "é" * 11)

    def make_bridge(self, size=native_bridge.MAPPING_BYTES):
        bridge = native_bridge.NativeBridge.__new__(native_bridge.NativeBridge)
        bridge._mapping = bytearray(size)
        bridge._atomic32 = bridge._atomic64 = None
        bridge._lock = threading.RLock()
        bridge._closed = False
        bridge._fx_filter_sequence = 0
        return bridge

    def test_bridge_publishes_a_seqlocked_block(self):
        bridge = self.make_bridge()
        items = [fx_filter.item_for(KELVIN, emitting=True)]
        self.assertEqual(bridge.configure_fx_filter(items, FX_FILTER_DEFAULT, key=ord("V")), 2)
        start, end = fx_filter.WIRE_OFFSET, fx_filter.WIRE_OFFSET + fx_filter.BLOCK_BYTES
        block = fx_filter.unpack(bytes(bridge._mapping[start:end]))
        self.assertEqual((block["sequence"], block["key"], len(block["items"])), (2, ord("V"), 1))
        self.assertEqual(bridge.configure_fx_filter([], FX_FILTER_DEFAULT), 4)
        # Everything before the page is untouched.
        self.assertEqual(bytes(bridge._mapping[:start]), bytes(start))
        self.assertEqual(self.make_bridge(start).configure_fx_filter(items, FX_FILTER_DEFAULT), 0)
        with self.assertRaises(ValueError):
            bridge.configure_fx_filter(items, {"hidden": []})


class NamesFileTests(unittest.TestCase):
    def test_names_file_is_sorted_lf_and_lower_case(self):
        with tempfile.TemporaryDirectory() as folder:
            path = fx_filter.write_names_file(folder, [MUZZLE.upper(), KELVIN, "not_an_effect",
                                                       KELVIN])
            self.assertEqual(path.name, fx_filter.NAMES_FILE)
            self.assertEqual(path.read_bytes(), (KELVIN + "\n" + MUZZLE + "\n").encode())
        self.assertEqual(fx_filter.names_map([KELVIN])[0x8DB03FA97C3B43DD], KELVIN)

    def test_names_come_only_from_the_stock_vpk(self):
        with self.assertRaises(ValueError):
            fx_filter.vpk_effect_paths(Path("other.vpk"))

    def test_ensure_rebuilds_only_when_the_vpk_changes(self):
        with tempfile.TemporaryDirectory() as folder:
            calls = []
            with mock.patch("dolly.vpk_models.vpk_fingerprint", return_value=(10, 20)), \
                    mock.patch("dolly.fx_filter.vpk_effect_paths",
                               side_effect=lambda _vpk: calls.append(1) or [KELVIN]):
                first = fx_filter.ensure_names_file("pak01_dir.vpk", folder)
                second = fx_filter.ensure_names_file("pak01_dir.vpk", folder)
            self.assertEqual(first, second)
            self.assertEqual(len(calls), 1)
            self.assertEqual(first.read_text(encoding="utf-8"), KELVIN + "\n")
            with mock.patch("dolly.vpk_models.vpk_fingerprint", side_effect=OSError("gone")):
                self.assertIsNone(fx_filter.ensure_names_file("pak01_dir.vpk", folder + "/x"))


class SavedShotTests(unittest.TestCase):
    def test_version_25_only_when_used(self):
        # Cut blends / speed curve (26) and physical camera rigs (27) followed the FX filter.
        self.assertGreaterEqual(LATEST_FORMAT_VERSION, FX_FILTER_FORMAT_VERSION + 1)
        self.assertEqual(FX_FILTER_FORMAT_VERSION, 25)
        plain = Project(name="Plain").to_dict()
        self.assertNotIn("fx_filter", plain)
        self.assertLess(plain["version"], FX_FILTER_FORMAT_VERSION)
        fx = FX_FILTER_DEFAULT.with_hidden(HEADSHOT, True).with_hide_all(True)
        saved = Project(name="Filtered", fx_filter=fx).to_dict()
        self.assertEqual(saved["version"], FX_FILTER_FORMAT_VERSION)
        self.assertEqual(saved["fx_filter"], {"hide_all": True, "hidden": [HEADSHOT]})
        self.assertEqual(Project.from_dict(json.loads(json.dumps(saved))).fx_filter, fx)
        self.assertEqual(Project.from_dict(plain).fx_filter, FX_FILTER_DEFAULT)

    def test_older_versions_refuse_the_key_and_a_solo_never_saves(self):
        saved = Project(name="Filtered",
                        fx_filter=FX_FILTER_DEFAULT.with_hidden(KELVIN, True)).to_dict()
        saved["version"] = FX_FILTER_FORMAT_VERSION - 1
        with self.assertRaises(ValueError):
            Project.from_dict(saved)
        with self.assertRaises(ValueError):
            Project(name="x", fx_filter=FX_FILTER_DEFAULT.with_solo(KELVIN)).validate()
        with self.assertRaises(ValueError):
            Project(name="x", fx_filter={"hidden": []}).validate()

    def test_collab_shares_the_saved_filter(self):
        self.assertEqual(collab_protocol.FX_FILTER_FIELDS, ("hide_all", "hidden"))


class ActionTests(unittest.TestCase):
    make_app = sandbox_cases.DispatchTests.make_app
    event = staticmethod(sandbox_cases.DispatchTests.event)

    def dispatch(self, app, action, value, pose=None):
        from dolly import editor_dispatch
        editor_dispatch.dispatch(app, self.event(action, value, pose), bridge=None,
                                 publish=lambda: None)

    def app(self, history=False):
        app = self.make_app(history=history)
        app._fx_filter_rows = [fx_filter.item_for(KELVIN, emitting=True),
                               fx_filter.item_for(HEADSHOT, emitting=True)]
        return app

    @staticmethod
    def pose(*values):
        return list(values) + [0.0] * (7 - len(values))

    def test_action_ids_are_appended_after_post_fx(self):
        names = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        # B-12's loop actions follow at 233..241, the speed curve at 242 and
        # motion blur at 243..244.
        self.assertEqual(editor_wire.LAST_ACTION, 271)
        self.assertEqual(len(names), 272)
        self.assertEqual(tuple(names[229:233]), tuple(editor_wire.FX_FILTER_ACTIONS))
        self.assertEqual(tuple(editor_wire.FX_FILTER_ACTIONS),
                         ("set_fx_hidden", "set_fx_solo", "set_fx_hide_all", "reset_fx_filter"))
        header = EDITOR_HEADER.read_text(encoding="utf-8")
        self.assertIn("EditorAction::SetFxHidden) == 229", header)
        self.assertIn("EditorAction::ResetFxFilter) == 232", header)
        # Mute and Solo carry a pose: the native admission list must name them.
        admitted = header.split("constexpr bool editor_action_accepts_pose", 1)[1].split("}\n}", 1)[0]
        for name in ("SetFxHidden", "SetFxSolo"):
            self.assertIn(f"case A::{name}:", admitted)

    def test_mute_solo_hide_all_and_reset(self):
        app = self.app(history=True)
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(HEADSHOT))
        self.dispatch(app, "set_fx_hidden", 1, self.pose(1, lo, hi))
        self.assertEqual(app.project.fx_filter.hidden, (HEADSHOT,))
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(KELVIN))
        self.dispatch(app, "set_fx_solo", 1, self.pose(lo, hi))
        self.assertEqual(app._fx_solo, KELVIN)
        self.assertEqual(app.project.fx_filter.solo, "")
        self.dispatch(app, "set_fx_hide_all", 1)
        self.assertTrue(app.project.fx_filter.hide_all)
        self.dispatch(app, "set_fx_solo", 0)
        self.assertEqual(app._fx_solo, "")
        state = app.shot_history.move()
        self.assertFalse(state.project.fx_filter.hide_all)
        self.dispatch(app, "reset_fx_filter", 0)
        self.assertEqual(app.project.fx_filter, FX_FILTER_DEFAULT)

    def test_a_commit_mirrors_the_saved_filter_into_the_replay_workspace(self):
        app = self.app()
        remembered = []
        app.controller.remember_demo_fx_filter = remembered.append
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(HEADSHOT))
        self.dispatch(app, "set_fx_hidden", 1, self.pose(1, lo, hi))
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(KELVIN))
        self.dispatch(app, "set_fx_solo", 1, self.pose(lo, hi))
        self.assertEqual(remembered[0].hidden, (HEADSHOT,))
        # A solo is a session preview: never stored in the workspace.
        self.assertTrue(all(fx.solo == "" for fx in remembered))

    def test_a_moved_row_is_found_by_its_id(self):
        app = self.app()
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(KELVIN))
        # Row index 1 is Headshot now; the id still names Kelvin.
        self.dispatch(app, "set_fx_hidden", 1, self.pose(1, lo, hi))
        self.assertEqual(app.project.fx_filter.hidden, (KELVIN,))
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(MUZZLE))
        with self.assertRaisesRegex(ValueError, "no longer listed"):
            self.dispatch(app, "set_fx_hidden", 0, self.pose(1, lo, hi))

    def test_muting_the_soloed_effect_ends_the_solo(self):
        app = self.app()
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(KELVIN))
        self.dispatch(app, "set_fx_solo", 1, self.pose(lo, hi))
        self.dispatch(app, "set_fx_hidden", 0, self.pose(1, lo, hi))
        self.assertEqual(app._fx_solo, "")

    def test_invalid_payloads_are_refused(self):
        app = self.app()
        lo, hi = fx_filter.split_hash(fx_filter.resource_hash(KELVIN))
        for action, value, pose in (
                ("set_fx_hidden", 0, self.pose(2, lo, hi)),
                ("set_fx_hidden", 0, self.pose(1, lo + 0.5, hi)),
                ("set_fx_solo", 2, self.pose(lo, hi)),
                ("set_fx_hide_all", 2, None),
                ("reset_fx_filter", 1, None)):
            with self.subTest(action=action, value=value), self.assertRaises(ValueError):
                self.dispatch(app, action, value, pose)
        self.assertEqual(app.project.fx_filter, FX_FILTER_DEFAULT)

    def test_playback_holds_changes(self):
        app = self.app()
        app.playing = True
        self.dispatch(app, "set_fx_hide_all", 1)
        self.assertFalse(app.project.fx_filter.hide_all)
        self.assertIn("Stop playback", app.status)

    def test_viewer_is_refused(self):
        from dolly import editor_dispatch
        app = self.app()
        app._fx_solo = KELVIN
        app.collab_session = SimpleNamespace(connected=True, is_read_only_viewer=lambda: True)
        self.assertEqual(editor_dispatch.fx_filter_effective(app).solo, "")
        for action in editor_wire.FX_FILTER_ACTIONS:
            with self.subTest(action=action), self.assertRaisesRegex(ValueError, "Read-only"):
                self.dispatch(app, action, 0)
        self.assertTrue(editor_dispatch.collab_stage_edit("set_fx_hidden"))
        self.assertFalse(editor_dispatch.collab_stage_edit("set_fx_solo"))

    def test_solo_clears_on_new_and_open_shot(self):
        from dolly.gui import DollyApp
        app = SimpleNamespace(
            project=Project(name="Old"),
            interpolation=SimpleNamespace(get=lambda: "catmull_rom"),
            shot_history=SimpleNamespace(reset=lambda _p: None),
            _fx_solo=KELVIN,
            _refresh_project=lambda: None,
            _set_time=lambda _t: None,
            full_editor=SimpleNamespace(get=lambda: False),
            status_text=SimpleNamespace(set=lambda _s: None),
            _offer_replay_tick_rate=lambda: None,
            _guard=lambda _label, fn: fn(),
        )
        DollyApp._reset_project_fresh(app)
        self.assertEqual(app._fx_solo, "")
        app._fx_solo = HEADSHOT
        with tempfile.TemporaryDirectory() as folder:
            shot_file = Path(folder) / "shot.json"
            shot_file.write_text(json.dumps(Project(name="Loaded").to_dict()), encoding="utf-8")
            DollyApp.open_path(app, shot_file)
        self.assertEqual(app._fx_solo, "")


class PublicationTests(unittest.TestCase):
    def test_apply_fx_filter_retries_when_console_connects(self):
        from dolly.editor_publication import apply_fx_filter
        calls = []
        console = SimpleNamespace(is_connected=False)
        controller = SimpleNamespace(
            _session=object(), _fast=None, _console=console, _alive=lambda: True,
            _fx_filter=None, _particles_hidden_restore=None,
            apply_fx_filter=lambda fx: calls.append((fx, console.is_connected)),
        )
        app = SimpleNamespace(
            project=Project(name="Filtered", fx_filter=FX_FILTER_DEFAULT.with_hide_all(True)),
            controller=controller, busy=False,
            _submit=lambda _label, fn: (fn(), True)[1],
        )
        self.assertTrue(apply_fx_filter(app))
        self.assertEqual(len(calls), 1)
        self.assertFalse(calls[0][1])
        # Same state does not resubmit.
        self.assertFalse(apply_fx_filter(app))
        # Once the console connects, apply_fx_filter runs again so r_drawparticles lands.
        console.is_connected = True
        self.assertTrue(apply_fx_filter(app))
        self.assertEqual(len(calls), 2)
        self.assertTrue(calls[1][1])

    def test_apply_fx_filter_handles_rejected_submit_and_worker_error(self):
        from dolly.editor_publication import apply_fx_filter
        calls = []
        fail = [True]
        console = SimpleNamespace(is_connected=True)
        def do_apply(fx):
            calls.append(fx)
            if fail[0]:
                raise RuntimeError("transient console error")
            return fx
        controller = SimpleNamespace(
            _session=object(), _fast=None, _console=console, _alive=lambda: True,
            _fx_filter=None, _particles_hidden_restore=None,
            apply_fx_filter=do_apply,
        )
        allow_submit = [False]
        def fake_submit(_label, fn):
            if not allow_submit[0]:
                return False
            try:
                fn()
            except RuntimeError:
                pass
            return True
        app = SimpleNamespace(
            project=Project(name="Filtered", fx_filter=FX_FILTER_DEFAULT.with_hide_all(True)),
            controller=controller, busy=False, _submit=fake_submit,
        )
        # Rejected submit (e.g. Bone Picker active) must not stamp _fx_filter_applied.
        self.assertFalse(apply_fx_filter(app))
        self.assertIsNone(getattr(app, "_fx_filter_applied", None))
        # Once unblocked, worker error does not stamp _fx_filter_applied either.
        allow_submit[0] = True
        self.assertTrue(apply_fx_filter(app))
        self.assertEqual(len(calls), 1)
        self.assertIsNone(getattr(app, "_fx_filter_applied", None))
        # Same unchanged failing state does not spam on poll, but force=True or reconnect retries.
        self.assertFalse(apply_fx_filter(app))
        fail[0] = False
        self.assertTrue(apply_fx_filter(app, force=True))
        self.assertEqual(len(calls), 2)
        self.assertIsNotNone(getattr(app, "_fx_filter_applied", None))


class ControllerTests(unittest.TestCase):
    def controller(self):
        from dolly.controller import Controller
        controller = Controller.__new__(Controller)
        controller._op_lock = threading.RLock()
        controller._particles_hidden_restore = None
        controller._fx_filter = None
        controller._fast = None
        controller._console = object()
        writes = []
        controller._console_cvar = lambda name: "1"
        controller._write_look_values = lambda values: writes.append(dict(values))
        controller._alive = lambda: True
        return controller, writes

    def test_hide_all_journals_and_restores_r_drawparticles(self):
        controller, writes = self.controller()
        restored = []
        controller._restore_cvar_journal = lambda journal, _message: (
            restored.append(dict(journal)), setattr(controller, "_particles_hidden_restore", None))
        with mock.patch("dolly.controller.console_connected", return_value=True):
            controller.apply_fx_filter(FX_FILTER_DEFAULT.with_hide_all(True))
            self.assertEqual(writes, [{"r_drawparticles": 0}])
            self.assertEqual(controller._particles_hidden_restore, {"r_drawparticles": "1"})
            # Hiding again writes nothing new; showing restores the original.
            controller.set_particles_hidden(True)
            self.assertEqual(len(writes), 1)
            controller.apply_fx_filter(FX_FILTER_DEFAULT)
        self.assertEqual(restored, [{"r_drawparticles": "1"}])
        self.assertIsNone(controller._particles_hidden_restore)
        with self.assertRaises(ValueError):
            controller.set_particles_hidden(1)
        with self.assertRaises(ValueError):
            controller.apply_fx_filter({"hide_all": True})

    def test_without_a_game_the_filter_waits(self):
        controller, writes = self.controller()
        with mock.patch("dolly.controller.console_connected", return_value=False):
            fx = FX_FILTER_DEFAULT.with_hidden(KELVIN, True)
            self.assertEqual(controller.apply_fx_filter(fx), fx)
        self.assertEqual(controller._fx_filter, fx)
        self.assertEqual(writes, [])


class ReplayStreamTests(unittest.TestCase):
    def client(self, reply):
        from dolly.replay_stream import ReplayStreamClient
        client = ReplayStreamClient.__new__(ReplayStreamClient)
        sent = []
        client.request = lambda op, **fields: sent.append((op, fields)) or reply
        return client, sent

    def test_set_fx_filter_sends_ids(self):
        client, sent = self.client({"ok": True})
        client.set_fx_filter(True, [3, 1, 3], 9)
        client.set_fx_filter()
        self.assertEqual(sent, [("set_fx_filter", {"hide_all": True, "hidden": [1, 3], "solo": 9}),
                                ("set_fx_filter", {"hide_all": False})])
        for hidden, solo in (([0], 0), ([1 << 64], 0), (range(1, 1026), 0), ([], -1)):
            with self.subTest(solo=solo), self.assertRaises(ValueError):
                client.set_fx_filter(False, hidden, solo)

    def test_fx_list_returns_the_catalog(self):
        client, sent = self.client({"ok": True, "fx": {"tick": 5, "items": []}})
        self.assertEqual(client.fx_list(), {"tick": 5, "items": []})
        client.fx_list(77)
        self.assertEqual(sent, [("fx_list", {"ordered": False}),
                                ("fx_list", {"ordered": False, "replay_tick": 77})])


class Drop1FxAbilityAndHoverBlinkTests(unittest.TestCase):
    def test_ability_slot_classification_and_wire_pack_roundtrip(self):
        # Heuristic fallback & explicit VPK slot map both round-trip in WireItem.flags bits 3..5.
        self.assertEqual(fx_filter.ability_slot_for("particles/abilities/haze/haze_ultimate_flurry.vpcf"), 4)
        self.assertEqual(fx_filter.ability_slot_for("particles/abilities/kelvin/kelvin_ability2_path.vpcf"), 2)
        self.assertEqual(fx_filter.ability_slot_for("particles/abilities/inferno/inferno_napalm_debuff.vpcf",
                                                    slot_map={"particles/abilities/inferno/inferno_napalm_debuff.vpcf": 1}),
                         1)
        self.assertEqual(fx_filter.ability_slot_for("particles/weapon_fx/muzzle.vpcf"), 0)
        it = fx_filter.item_for("particles/abilities/kelvin/kelvin_ability3_beam.vpcf", emitting=True)
        self.assertEqual(it.ability_slot, 3)
        block = fx_filter.pack(2, [it], FX_FILTER_DEFAULT, available=True)
        parsed = fx_filter.unpack(block)
        self.assertEqual(parsed["items"][0]["ability_slot"], 3)

    def test_hover_blink_is_ephemeral_and_never_mutates_saved_filter(self):
        from dolly import editor_dispatch, editor_publication
        sent = []
        status_msgs = []

        def set_fast(**kw):
            fast.fx_request = dict(kw)
            sent.append(dict(kw))

        fast = SimpleNamespace(attached=True, fx_request=None, set_fx_filter=set_fast)
        ctrl = SimpleNamespace(_fast=fast, _console=None, _session=object(), _fx_filter=None,
                               _particles_hidden_restore=None,
                               apply_fx_filter=lambda fx: sent.append(fx.server_request()))
        app = SimpleNamespace(
            project=Project(name="HoverTest"),
            controller=ctrl,
            playing=False,
            busy=False,
            _fx_solo="",
            _fx_filter_rows=[fx_filter.item_for(KELVIN, emitting=True)],
            status_text=SimpleNamespace(set=status_msgs.append),
            _mark_dirty=lambda: (_ for _ in ()).throw(AssertionError("hover blink must not dirty project")),
        )
        h = fx_filter.resource_hash(KELVIN)
        lo, hi = fx_filter.split_hash(h)
        # Enter hover blink (pose[2] == 1) -> hides target on initial phase without touching project/solo.
        editor_dispatch._fx_filter_action(
            app, {"action": "set_fx_solo", "value": 1, "pose": [lo, hi, 1.0, 0, 0, 0, 0]}, lambda: None)
        self.assertEqual(app.project.fx_filter, FX_FILTER_DEFAULT)
        self.assertEqual(app._fx_solo, "")
        self.assertEqual(app._fx_hover_blink_hash, h)
        self.assertTrue(sent and h in sent[-1]["hidden"])
        # Exit hover blink (value 0, pose[2] == 1) -> restores fast replay server to empty filter.
        editor_dispatch._fx_filter_action(
            app, {"action": "set_fx_solo", "value": 0, "pose": [0, 0, 1.0, 0, 0, 0, 0]}, lambda: None)
        self.assertEqual(app._fx_hover_blink_hash, 0)
        self.assertEqual(sent[-1], {"hide_all": False, "hidden": [], "solo": 0})
        self.assertEqual(editor_publication.apply_fx_filter(app), False)
        # Clearing hover blink while playback starts must restore fast server without status error spam.
        editor_dispatch._fx_filter_action(
            app, {"action": "set_fx_solo", "value": 1, "pose": [lo, hi, 1.0, 0, 0, 0, 0]}, lambda: None)
        self.assertIn(h, sent[-1]["hidden"])
        app.playing = True
        editor_dispatch._fx_filter_action(
            app, {"action": "set_fx_solo", "value": 0, "pose": [0, 0, 1.0, 0, 0, 0, 0]}, lambda: None)
        self.assertEqual(app._fx_hover_blink_hash, 0)
        self.assertEqual(sent[-1], {"hide_all": False, "hidden": [], "solo": 0})
        self.assertEqual(status_msgs, [])


if __name__ == "__main__":
    unittest.main()
