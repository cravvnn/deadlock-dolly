"""B-12 per-demo workspace: key, strict schema, atomic persistence, index,
legacy import, loop normalisation, the DLYDWS01 wire block and the loop
shortcuts."""
from __future__ import annotations

from dataclasses import replace
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from dolly import demo_sidecar, demo_workspace as dw, demo_workspace_wire as wire
from dolly import editor_actions, editor_wire, object_wire, settings
from dolly.fx_filter import FX_FILTER_DEFAULT

ROOT = Path(__file__).resolve().parents[1]
PROTOCOL_HEADER = ROOT / "native" / "include" / "dolly_protocol.hpp"
EDITOR_HEADER = ROOT / "native" / "include" / "dolly_editor.hpp"
WIRE_HEADER = ROOT / "native" / "include" / "dolly_demo_workspace_wire.hpp"
KEY = "0123456789abcdef01234567"
SHOT = r"C:\Users\me\Documents\Dolly\midboss.json"


def workspace(**changes):
    base = dw.DemoWorkspace(key=KEY, name="1234567890.dem", size=412345678)
    return replace(base, **changes)


class Sandbox(unittest.TestCase):
    """Workspaces in a temporary folder; replays in another."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        root = Path(self._tmp.name)
        self.wsdir = root / "workspaces"
        self.replays = root / "replays"
        self.replays.mkdir()
        patcher = patch.object(dw, "workspace_dir", lambda: self.wsdir)
        patcher.start()
        self.addCleanup(patcher.stop)
        dw._INDEX_CACHE.clear()
        dw._KEY_CACHE.clear()
        dw._UNREAD.clear()

    def demo(self, name="match.dem", data=b"PBDEMS2" + bytes(range(256)) * 600):
        path = self.replays / name
        path.write_bytes(data)
        return path


class KeyTests(Sandbox):
    def test_stable_across_rename_and_move(self):
        demo = self.demo()
        key = dw.demo_key(demo)
        self.assertRegex(key, r"^[0-9a-f]{24}$")
        moved = self.replays / "sub"
        moved.mkdir()
        target = moved / "renamed.dem"
        os.replace(demo, target)
        self.assertEqual(dw.demo_key(target), key)

    def test_changes_with_size_or_a_flipped_head_or_tail_byte(self):
        data = bytearray(b"x" * 300000)
        base = dw.demo_key(self.demo("a.dem", bytes(data)))
        self.assertNotEqual(dw.demo_key(self.demo("b.dem", bytes(data) + b"x")), base)
        head = bytearray(data)
        head[100] ^= 1
        self.assertNotEqual(dw.demo_key(self.demo("c.dem", bytes(head))), base)
        tail = bytearray(data)
        tail[-100] ^= 1
        self.assertNotEqual(dw.demo_key(self.demo("d.dem", bytes(tail))), base)
        middle = bytearray(data)
        middle[150000] ^= 1  # outside both 64 KiB samples: same key by design
        self.assertEqual(dw.demo_key(self.demo("e.dem", bytes(middle))), base)

    def test_small_files_and_cache_on_mtime(self):
        small = self.demo("small.dem", b"PBDEMS2" * 10)
        key = dw.demo_key(small)
        self.assertEqual(dw.demo_key(small), key)
        small.write_bytes(b"PBDEMS3" * 10)
        os.utime(small, ns=(1, 2_000_000_000))
        self.assertNotEqual(dw.demo_key(small), key)

    def test_symlink_refused(self):
        demo = self.demo()
        link = self.replays / "link.dem"
        try:
            link.symlink_to(demo)
        except (OSError, NotImplementedError):
            self.skipTest("Symlinks need privileges here")
        with self.assertRaises(ValueError):
            dw.demo_key(link)


class SchemaTests(unittest.TestCase):
    def good(self):
        ws = workspace(loop_in=51200, loop_out=53120, loop_enabled=True, last_tick=52011,
                       markers=(dw.Marker(51840, "Teamfight ult", 2),), recent_shots=(SHOT,),
                       total_ticks=131072, tick_rate=64.0, updated="2026-12-09T18:04:11Z",
                       hero_renames=(("Abrams", "Tank"),), notes="line\n\tindent")
        return ws.to_dict()

    def test_round_trip(self):
        data = self.good()
        self.assertEqual(set(data), dw._TOP_KEYS)
        parsed = dw.DemoWorkspace.from_dict(json.loads(json.dumps(data)), key=KEY)
        self.assertEqual(parsed.to_dict(), data)
        self.assertEqual(parsed.tick_rate, 64.0)

    def reject(self, mutate):
        data = json.loads(json.dumps(self.good()))
        mutate(data)
        with self.assertRaises(ValueError):
            dw.DemoWorkspace.from_dict(data, key=KEY)

    def test_every_rule_rejects(self):
        cases = [
            lambda d: d.update(extra=1),
            lambda d: d.pop("notes"),
            lambda d: d["demo"].update(extra=1),
            lambda d: d.update(format="other"),
            lambda d: d.update(version=True),
            lambda d: d.update(version=0),
            lambda d: d["demo"].update(key="f" * 24),
            lambda d: d["demo"].update(name="a/b.dem"),
            lambda d: d["demo"].update(name=""),
            lambda d: d["demo"].update(size=-1),
            lambda d: d["demo"].update(sha256="ABC"),
            lambda d: d["demo"].update(total_ticks=0),
            lambda d: d["demo"].update(tick_rate=1.0),
            lambda d: d.update(updated="yesterday"),
            lambda d: d["loop"].update(in_tick=True),
            lambda d: d["loop"].update(in_tick=-1),
            lambda d: d["loop"].update(out_tick=51210),            # out - in < 16
            lambda d: d["loop"].update(out_tick=None),              # enabled without both points
            lambda d: d["markers"].append({"tick": 1, "label": "x", "color": 0}),   # unsorted
            lambda d: d["markers"].append(dict(d["markers"][0])),  # duplicate tick
            lambda d: d["markers"].__setitem__(0, dict(d["markers"][0], label="x" * 33)),
            lambda d: d["markers"].__setitem__(0, dict(d["markers"][0], label="   ")),
            lambda d: d["markers"].__setitem__(0, dict(d["markers"][0], color=8)),
            lambda d: d["markers"].__setitem__(0, dict(d["markers"][0], extra=1)),
            lambda d: d.update(markers=[{"tick": t, "label": "m", "color": 0} for t in range(33)]),
            lambda d: d.update(last_tick=False),
            lambda d: d.update(hide_mask=1 << 20),
            lambda d: d.update(fx_filter={"hide_all": False, "hidden": [], "solo": ""}),
            lambda d: d.update(fx_filter={"hide_all": False, "hidden": ["b.vpcf", "a.vpcf"]}),
            lambda d: d.update(recent_shots=["relative/shot.json"]),
            lambda d: d.update(recent_shots=[r"C:\a\shot.txt"]),
            lambda d: d.update(recent_shots=[rf"C:\s\{i}.json" for i in range(9)]),
            lambda d: d.update(recent_shots=[SHOT, SHOT]),
            lambda d: d.update(notes="bad\x07bell"),
            lambda d: d.update(notes="n" * 4001),
            lambda d: d.update(hero_renames={"a": ""}),
            lambda d: d.update(hero_renames={str(i): "x" for i in range(33)}),
        ]
        for index, case in enumerate(cases):
            with self.subTest(index=index):
                self.reject(case)

    def test_labels_count_utf8_bytes(self):
        ok = "é" * 16                      # 32 bytes
        dw.with_marker(workspace(), 10, ok)
        self.assertEqual(dw.clean_label("é" * 17), ok)   # cut on a code-point boundary


class PersistenceTests(Sandbox):
    def test_atomic_replace_failure_keeps_the_old_file_and_no_temp(self):
        demo = self.demo()
        loaded = dw.load(demo)
        first = dw.save(loaded.key, dw.with_notes(loaded.workspace, "one"))
        target = dw.workspace_path(loaded.key)
        before = target.read_bytes()
        with patch.object(dw, "replace_retrying", side_effect=OSError("locked")):
            with self.assertRaises(OSError):
                dw.save(loaded.key, dw.with_notes(first, "two"))
        self.assertEqual(target.read_bytes(), before)
        self.assertEqual(list(self.wsdir.glob("*.tmp")), [])

    def test_empty_workspace_deletes_the_file(self):
        loaded = dw.load(self.demo())
        stored = dw.save(loaded.key, dw.with_notes(loaded.workspace, "x"))
        self.assertTrue(dw.workspace_path(loaded.key).is_file())
        dw.save(loaded.key, dw.with_notes(stored, ""))
        self.assertFalse(dw.workspace_path(loaded.key).exists())

    def test_unchanged_content_is_not_rewritten(self):
        loaded = dw.load(self.demo())
        stored = dw.save(loaded.key, dw.with_notes(loaded.workspace, "x"))
        with patch.object(dw, "replace_retrying") as replaced:
            dw.save(loaded.key, replace(stored, updated="2000-01-01T00:00:00Z"))
        replaced.assert_not_called()

    def test_invalid_file_loads_empty_then_is_backed_up_once(self):
        demo = self.demo()
        key = dw.demo_key(demo)
        self.wsdir.mkdir()
        target = dw.workspace_path(key)
        target.write_bytes(b"{broken")
        loaded = dw.load(demo)
        self.assertEqual(loaded.state, "invalid")
        self.assertTrue(loaded.workspace.is_empty())
        dw.save(key, dw.with_notes(loaded.workspace, "fresh"))
        backups = list(self.wsdir.glob(target.name + ".*.invalid"))
        self.assertEqual(len(backups), 1)
        self.assertEqual(backups[0].read_bytes(), b"{broken")
        dw.save(key, dw.with_notes(dw.load(demo).workspace, "again"))
        self.assertEqual(len(list(self.wsdir.glob(target.name + ".*.invalid"))), 1)

    def test_backup_failure_aborts_the_save(self):
        demo = self.demo()
        key = dw.demo_key(demo)
        self.wsdir.mkdir()
        target = dw.workspace_path(key)
        target.write_bytes(b"[]")
        loaded = dw.load(demo)
        with patch.object(dw, "publish_new", side_effect=OSError("no space")):
            with self.assertRaises(OSError):
                dw.save(key, dw.with_notes(loaded.workspace, "x"))
        self.assertEqual(target.read_bytes(), b"[]")

    def test_newer_files_are_read_only(self):
        demo = self.demo()
        key = dw.demo_key(demo)
        self.wsdir.mkdir()
        target = dw.workspace_path(key)
        target.write_text(json.dumps({"format": dw.FORMAT, "version": 2}), encoding="utf-8")
        loaded = dw.load(demo)
        self.assertEqual(loaded.state, "newer")
        with self.assertRaises(ValueError):
            dw.save(key, dw.with_notes(loaded.workspace, "x"))
        self.assertEqual(json.loads(target.read_text(encoding="utf-8"))["version"], 2)
        self.assertEqual(list(self.wsdir.glob("*.invalid")), [])

    def test_at_most_four_backups(self):
        demo = self.demo()
        key = dw.demo_key(demo)
        self.wsdir.mkdir()
        target = dw.workspace_path(key)
        for index in range(6):
            target.write_bytes(b"{bad %d" % index)
            os.utime(target, ns=(index, index * 1_000_000_000))
            loaded = dw.load(demo)
            dw.save(key, dw.with_notes(loaded.workspace, f"n{index}"))
            target.unlink()
        self.assertEqual(len(list(self.wsdir.glob(target.name + ".*.invalid"))), 4)

    def test_oversized_file_is_invalid(self):
        demo = self.demo()
        key = dw.demo_key(demo)
        self.wsdir.mkdir()
        dw.workspace_path(key).write_bytes(b" " * (dw.MAX_WORKSPACE_BYTES + 1))
        self.assertEqual(dw.load(demo).state, "invalid")

    def test_duplicate_json_key_is_invalid(self):
        demo = self.demo()
        key = dw.demo_key(demo)
        self.wsdir.mkdir()
        text = json.dumps(workspace(key=key, name=demo.name).to_dict())
        dw.workspace_path(key).write_text(text[:-1] + ', "notes": ""}', encoding="utf-8")
        self.assertEqual(dw.load(demo).state, "invalid")

    def test_nothing_is_written_under_the_replays_folder(self):
        from dolly.demo_loop import DemoWorkspaceMixin

        class Ctrl(DemoWorkspaceMixin):
            _stage_map = None
            _fast = None
            _state = {"tick": 64 * 60, "total_ticks": 64 * 600}

            def replay_tick_rate(self):
                return 64.0

        demo = self.demo()
        before = sorted((p.name, p.stat().st_size) for p in self.replays.iterdir())
        ctrl = Ctrl()
        ctrl.open_demo_workspace(demo)
        ctrl.set_loop_in(1000)
        ctrl.set_loop_out(2000)
        ctrl.set_demo_marker(1500, "Fight", 3)
        ctrl.close_demo_workspace()
        self.assertEqual(sorted((p.name, p.stat().st_size) for p in self.replays.iterdir()), before)
        reopened = dw.load(demo).workspace
        self.assertEqual((reopened.loop_in, reopened.loop_out, reopened.loop_enabled), (1000, 2000, True))
        self.assertEqual(reopened.last_tick, 64 * 60)

    def test_sha256_mismatch_uses_a_separate_workspace(self):
        demo = self.demo()
        loaded = dw.load(demo, sha256="a" * 64)
        dw.save(loaded.key, dw.with_notes(loaded.workspace, "first"))
        other = dw.load(demo, sha256="b" * 64)
        self.assertEqual(other.key, loaded.key + "-" + "b" * 8)
        self.assertEqual(other.workspace.notes, "")
        self.assertEqual(dw.load(demo, sha256="a" * 64).workspace.notes, "first")


class LegacyImportTests(Sandbox):
    def legacy(self, demo, **values):
        data = {"format": "deadlock-dolly-demo-workspace", "version": 1, "loop_enabled": False,
                "loop_in": 0, "loop_out": 0, "hide_mask": 0, "markers": [], "notes": "",
                "hero_renames": {}, "linked_shots": []}
        data.update(values)
        demo_sidecar.sidecar_path(demo).write_text(json.dumps(data), encoding="utf-8")

    def test_clean_import_maps_and_deletes_the_legacy_file(self):
        demo = self.demo()
        self.legacy(demo, loop_in=0, loop_out=2400, markers=[{"tick": 5, "label": "a"}],
                    linked_shots=[SHOT])
        loaded = dw.load(demo)
        self.assertEqual((loaded.workspace.loop_in, loaded.workspace.loop_out), (None, 2400))
        self.assertFalse(loaded.workspace.loop_enabled)
        self.assertEqual(loaded.workspace.recent_shots, (SHOT,))
        self.assertFalse(demo_sidecar.sidecar_path(demo).exists())

    def test_truncation_keeps_the_legacy_file(self):
        demo = self.demo()
        self.legacy(demo, markers=[{"tick": t, "label": f"m{t}"} for t in range(128)])
        loaded = dw.load(demo)
        self.assertEqual(len(loaded.workspace.markers), 32)
        self.assertTrue(demo_sidecar.sidecar_path(demo).exists())
        self.assertTrue(dw.workspace_path(loaded.key).is_file())

    def test_corrupt_or_newer_legacy_sidecar_is_not_deleted(self):
        from dolly import demo_sidecar
        for name, content in (
            ("corrupt.dem", "{not valid json"),
            ("newer.dem", json.dumps({"format": demo_sidecar.SIDECAR_FORMAT, "version": 99})),
        ):
            with self.subTest(name=name):
                demo = self.demo(name, content.encode("utf-8"))
                sidecar = demo_sidecar.sidecar_path(demo)
                sidecar.write_text(content, encoding="utf-8")
                loaded = dw.load(demo)
                self.assertEqual(loaded.state, "missing")
                self.assertTrue(sidecar.exists())

    def test_from_dict_rejects_empty_updated_timestamp(self):
        raw = workspace().to_dict()
        raw["updated"] = ""
        with self.assertRaisesRegex(ValueError, "timestamp"):
            dw.DemoWorkspace.from_dict(raw)


class IndexTests(Sandbox):
    def test_badges(self):
        cases = [
            (workspace(), None),
            (workspace(loop_in=100, loop_out=200, loop_enabled=True), "Loop"),
            (workspace(markers=(dw.Marker(5, "a"),)), "1 marker"),
            (workspace(loop_in=100, loop_out=200, markers=(dw.Marker(5, "a"), dw.Marker(6, "b"),
                                                          dw.Marker(7, "c")),
                       recent_shots=(SHOT, r"C:\x\b.json")), "Loop · 3 markers · 2 shots"),
            (workspace(last_tick=64 * 754, tick_rate=64.0), "Resume 12:34"),
            (workspace(last_tick=64 * 754, markers=(dw.Marker(5, "a"),)), "1 marker"),
        ]
        for index, (ws, badge) in enumerate(cases):
            with self.subTest(index=index):
                key = f"{index:024x}"
                dw.save(key, replace(ws, key=key, name=f"r{index}.dem"))
                self.assertEqual(dw.lookup_badge(f"R{index}.DEM", ws.size), badge)

    def test_stale_entry_is_repaired_and_corrupt_index_is_empty(self):
        demo = self.demo()
        loaded = dw.load(demo)
        dw.save(loaded.key, dw.with_notes(loaded.workspace, "n"))
        index = dw.read_index()
        self.assertIn(loaded.key, index)
        dw.index_path().write_text("{oops", encoding="utf-8")
        dw._INDEX_CACHE.clear()
        self.assertEqual(dw.read_index(), {})
        dw.save(loaded.key, dw.with_marker(dw.load(demo).workspace, 10, "m"))
        self.assertEqual(dw.lookup_badge(demo.name, demo.stat().st_size), "1 marker")
        dw.index_path().unlink()
        dw._INDEX_CACHE.clear()
        self.assertIsNone(dw.lookup_badge(demo.name, demo.stat().st_size))
        dw.repair_index(demo)
        self.assertEqual(dw.lookup_badge(demo.name, demo.stat().st_size), "1 marker")

    def test_entry_cap(self):
        entries = {f"{i:024x}": {"name": f"{i}.dem", "size": i, "loop": False, "markers": 1, "shots": 0,
                                 "resume": None, "updated": f"2026-01-01T00:{i // 60 % 60:02d}:{i % 60:02d}Z"}
                   for i in range(dw.MAX_INDEX_ENTRIES)}
        self.wsdir.mkdir()
        dw.index_path().write_text(json.dumps({"format": dw.INDEX_FORMAT, "version": 1, "entries": entries}),
                                   encoding="utf-8")
        dw.save("f" * 24, workspace(key="f" * 24, notes="new", updated="2026-12-01T00:00:00Z"))
        index = dw.read_index()
        self.assertEqual(len(index), dw.MAX_INDEX_ENTRIES)
        self.assertIn("f" * 24, index)
        self.assertNotIn(f"{0:024x}", index)


class LoopNormalisationTests(unittest.TestCase):
    def test_in_past_out_clears_out_and_out_before_in_clears_in(self):
        ws = dw.with_loop(workspace(), in_tick=100, out_tick=200)
        self.assertTrue(ws.loop_enabled)  # completing the region auto-enables it
        moved = dw.with_loop(ws, in_tick=300)
        self.assertEqual((moved.loop_in, moved.loop_out, moved.loop_enabled), (300, None, False))
        moved = dw.with_loop(ws, out_tick=50)
        self.assertEqual((moved.loop_in, moved.loop_out), (None, 50))

    def test_auto_enable_once_then_toggle(self):
        ws = dw.with_loop(workspace(), in_tick=100)
        self.assertFalse(ws.loop_enabled)
        ws = dw.with_loop(ws, out_tick=200)
        self.assertTrue(ws.loop_enabled)
        ws = dw.with_loop(ws, enabled=False)
        ws = dw.with_loop(ws, out_tick=300)   # already complete: stays off
        self.assertFalse(ws.loop_enabled)

    def test_short_or_incomplete_regions_raise(self):
        with self.assertRaisesRegex(ValueError, "16 ticks"):
            dw.with_loop(workspace(), in_tick=100, out_tick=110)
        with self.assertRaisesRegex(ValueError, r"Set In \(\[\) and Out \(\]\) first"):
            dw.with_loop(dw.with_loop(workspace(), in_tick=100), enabled=True)

    def test_clamped_to_the_replay(self):
        ws = dw.with_loop(workspace(), in_tick=0, out_tick=10_000, total_ticks=5000)
        self.assertEqual((ws.loop_in, ws.loop_out), (1, 4999))

    def test_last_tick_guards(self):
        self.assertIsNone(dw.resume_tick_for(64 * 4, total_ticks=64 * 600, tick_rate=64.0))
        self.assertEqual(dw.resume_tick_for(64 * 60, total_ticks=64 * 600, tick_rate=64.0), 64 * 60)
        self.assertIsNone(dw.resume_tick_for(64 * 597, total_ticks=64 * 600, tick_rate=64.0))

    def test_marker_auto_labels_and_cap(self):
        ws = dw.with_marker(workspace(), 10)
        ws = dw.with_marker(ws, 20)
        self.assertEqual([m.label for m in ws.markers], ["Mark 1", "Mark 2"])
        ws = dw.without_marker(ws, 10)
        self.assertEqual(dw.with_marker(ws, 30).markers[-1].label, "Mark 1")
        full = workspace(markers=tuple(dw.Marker(t, "m") for t in range(32)))
        with self.assertRaisesRegex(ValueError, "32 bookmarks"):
            dw.with_marker(full, 100)

    def test_fx_filter_never_keeps_a_solo(self):
        fx = FX_FILTER_DEFAULT.with_hidden("particles/a/b.vpcf", True).with_solo("particles/a/c.vpcf")
        ws = dw.with_fx_filter(workspace(), fx)
        self.assertEqual(ws.fx_filter.solo, "")
        self.assertEqual(ws.fx_filter.hidden, ("particles/a/b.vpcf",))


class WireTests(unittest.TestCase):
    GOLDEN_HEAD = bytes.fromhex(
        "444c59445753303102000000010000002f0100000700000000c8000080cf0000000000000200000"
        "0db000000dd0000004c0004004c0002004d000000000000000000000000000000800700000000000"
        "080ca0000020000005465616d666967687420756c74000000000000000000000000000000000000"
        "0014cd0000000000006162636465666768696a6b6c6d6e6f707172737475767778797a303132333435")

    def test_golden_layout_matches_the_native_test(self):
        block = wire.golden()
        self.assertEqual(len(block), 1360)
        self.assertEqual(block[:160], self.GOLDEN_HEAD)
        self.assertFalse(any(block[160:]))
        parsed = wire.unpack(block)
        self.assertEqual((parsed["in_tick"], parsed["out_tick"], parsed["resume_tick"]), (51200, 53120, None))
        self.assertEqual(parsed["markers"][1]["label"], "abcdefghijklmnopqrstuvwxyz012345")

    def test_offset_matches_the_protocol_header(self):
        self.assertEqual(wire.WIRE_OFFSET, object_wire.SCENE_DEMO_WORKSPACE_OFFSET)
        self.assertEqual(wire.WIRE_OFFSET, object_wire.SCENE_FX_FILTER_OFFSET + 13312)
        self.assertLessEqual(wire.WIRE_OFFSET + wire.BLOCK_BYTES, object_wire.SCENE_FX_FILTER_MAPPING_BYTES)
        header = PROTOCOL_HEADER.read_text(encoding="utf-8")
        self.assertIn("kEditorDemoWorkspaceOffset = kEditorFxFilterOffset + 13312", header)
        self.assertIn("kEditorDemoWorkspaceOffset == 2294784", header)
        self.assertIn("kEditorStageFxCpOffset == 2297856", header)
        self.assertIn("kEditorStageConstraintsOffset == 2314240", header)
        self.assertIn("kMappingBytes == 2330624", header)
        if WIRE_HEADER.exists():
            text = WIRE_HEADER.read_text(encoding="utf-8")
            self.assertIn("DLYDWS01"[:3], text)
            self.assertIn("1360", text)

    def test_unavailable_publishes_flags_zero(self):
        block = wire.pack(2, flags=0, in_tick=5, out_tick=100, markers=[(3, 0, "x")])
        self.assertEqual(wire.unpack(block)["flags"], 0)
        self.assertEqual(wire.unpack(block)["markers"], [])

    def test_pack_refuses_bad_rows(self):
        for kwargs in ({"markers": [(5, 0, "a"), (5, 0, "b")]}, {"markers": [(5, 8, "a")]},
                       {"in_tick": 100, "out_tick": 100}, {"flags": 1 << 10}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                wire.pack(2, **dict({"flags": wire.FLAG_AVAILABLE}, **kwargs))

    def test_label_pose_round_trips_32_utf8_bytes(self):
        for label in ("", "Mark 1", "abcdefghijklmnopqrstuvwxyz012345", "é" * 16, "团战" * 5):
            pose = wire.pack_label_pose(label)
            self.assertEqual(len(pose), 6)
            self.assertTrue(all(v == int(v) and 0 <= v < 2 ** 48 for v in pose))
            self.assertEqual(wire.unpack_label_pose(pose), wire.label_bytes(label).decode("utf-8"))
        with self.assertRaises(ValueError):
            wire.unpack_label_pose([0.5, 0, 0, 0, 0, 0])

    def test_keys_follow_the_bindings(self):
        keys = wire.keys_from_bindings(editor_actions.default_action_bindings())
        self.assertEqual(keys, (0xDB, 0xDD, 0x4C | (4 << 16), 0x4C | (2 << 16), 0x4D, 0, 0, 0))
        self.assertEqual(wire.keys_from_bindings({})[:5], (0, 0, 0, 0, 0))


class ActionTests(unittest.TestCase):
    def test_nine_actions_are_the_tail_in_table_order(self):
        names = editor_actions.ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.LAST_ACTION, 245)
        self.assertEqual(tuple(names[233:242]), (
            "set_loop_in", "set_loop_out", "toggle_loop_region", "clear_loop_region", "set_loop_range",
            "set_demo_marker", "remove_demo_marker", "set_export_loop_range", "dismiss_demo_resume"))
        self.assertEqual(names[232], "reset_fx_filter")

    def test_native_header_ids_and_pose_admission(self):
        header = EDITOR_HEADER.read_text(encoding="utf-8")
        self.assertIn("DismissDemoResume) == 241", header)
        self.assertIn("kEditorActionLast) == 245", header)
        admitted = header.split("constexpr bool editor_action_accepts_pose", 1)[1].split("}\n}", 1)[0]
        admitted = admitted.split("default:", 1)[0]
        for name in ("SetLoopRange", "SetDemoMarker"):
            self.assertIn(f"case A::{name}:", admitted)
        self.assertIn("EditorAction::SetLoopIn) == 233", header)

    def test_bindable_defaults_and_replay_scope(self):
        defaults = editor_actions.default_action_bindings()
        for name in editor_actions.REPLAY_LOOP_ACTIONS:
            self.assertIn(name, editor_actions.BINDABLE_ORDER)
            self.assertNotIn(name, editor_actions.ACTION_ORDER)
        self.assertEqual(defaults["toggle_loop_region"].label, "Shift+L")
        self.assertEqual(defaults["clear_loop_region"].label, "Alt+L")
        editor_actions.validate_action_bindings(defaults)
        clash = dict(defaults, add_demo_marker=editor_actions.EditorBinding("K"))
        with self.assertRaisesRegex(ValueError, "assigned to both"):
            editor_actions.validate_action_bindings(clash)

    def test_settings_migration_unbinds_a_colliding_default(self):
        saved = editor_actions.bindings_to_dict(dict(editor_actions.default_action_bindings(),
                                                     set_loop_in=None, level_view=None))
        for name in editor_actions.REPLAY_LOOP_ACTIONS:
            saved.pop(name)
        saved["level_view"] = {"key": "LeftBracket", "ctrl": False, "alt": False, "shift": False}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "settings.json"
            settings.save_settings(settings.AppSettings(), path)
            data = json.loads(path.read_text(encoding="utf-8"))
            data["action_bindings"] = saved
            path.write_text(json.dumps(data), encoding="utf-8")
            loaded = settings.load_settings(path)
        self.assertIsNone(loaded.action_bindings["set_loop_in"])
        self.assertEqual(loaded.action_bindings["level_view"].key, "LeftBracket")
        self.assertEqual(loaded.action_bindings["set_loop_out"].key, "RightBracket")
        self.assertTrue(any(w.startswith("Set loop In has no shortcut: LeftBracket is already used by")
                            for w in loaded.migration_warnings))

    def test_controls_page_lists_them_in_replay(self):
        source = (ROOT / "dolly" / "gui.py").read_text(encoding="utf-8")
        self.assertIn('"Replay": ("play_pause", "seek_back", "seek_forward") + REPLAY_LOOP_ACTIONS', source)


if __name__ == "__main__":
    unittest.main()
