"""Tests for Interactive Map Pieces & Click-to-Mute Map Lamps (DLYMAP01)."""
from __future__ import annotations

import math
import struct
import unittest

from dolly import map_edits as me


def _reference_cpp_piece_key(kind_code: int, orig_pos: tuple[float, float, float],
                             orig_size: tuple[float, float, float]) -> int:
    """Direct port of dolly_map_edit_wire.hpp::make_piece_key for parity verification."""
    h = (14695981039346656037 ^ kind_code) & 0xFFFFFFFFFFFFFFFF
    h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF

    def llround_f32(x: float, scale: float = 1.0) -> int:
        f32 = struct.unpack("<f", struct.pack("<f", x))[0]
        d = float(f32) * scale
        if d >= 0.0:
            return int(math.floor(d + 0.5))
        return int(math.ceil(d - 0.5))

    def mix_i32(v: int) -> None:
        nonlocal h
        u = v & 0xFFFFFFFF
        for b in range(4):
            h ^= (u >> (b * 8)) & 0xFF
            h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF

    for i in range(3):
        mix_i32(llround_f32(orig_pos[i], 1.0))
    for i in range(3):
        mix_i32(llround_f32(orig_size[i], 0.5))
    return h if h != 0 else 1


class MapEditsKeyParityTests(unittest.TestCase):
    def test_piece_key_matches_cpp_reference_including_halfway_and_negative(self):
        cases = [
            ("piece", 0, (0.0, 0.0, 0.0), (16.0, 16.0, 16.0)),
            ("piece", 0, (100.5, -20.5, 2.5), (33.0, 65.0, 129.0)),
            ("piece", 0, (-1234.4, 567.6, -0.5), (42.2, 88.8, 12.1)),
            ("lamp", 1, (-400.5, 812.5, 256.5), (256.0, 256.0, 256.0)),
            ("lamp", 1, (12.25, -99.75, 512.0), (512.0, 512.0, 512.0)),
        ]
        for kind_str, kind_code, pos, size in cases:
            k_str = me.make_piece_key(kind_str, pos, size)
            k_int = me.make_piece_key(kind_code, pos, size)
            k_ref = _reference_cpp_piece_key(kind_code, pos, size)
            self.assertEqual(k_str, k_int)
            self.assertEqual(k_str, k_ref)
            self.assertNotEqual(k_str, 0)
        # Golden outputs verified against MSVC C++20 dolly::map_edit_wire::make_piece_key.
        self.assertEqual(
            me.make_piece_key("piece", (100.5, -20.5, 2.5), (33.0, 65.0, 129.0)),
            17516475390202986488,
        )
        self.assertEqual(
            me.make_piece_key("lamp", (-400.5, 812.5, 256.5), (256.0, 256.0, 256.0)),
            4397528308232847645,
        )

    def test_piece_key_quantizes_within_sub_hu_jitter_and_separates_kinds(self):
        k1 = me.make_piece_key("piece", (100.1, -50.2, 32.0), (64.2, 64.1, 128.3))
        k2 = me.make_piece_key("piece", (100.4, -49.8, 32.3), (64.4, 63.8, 128.4))
        k_lamp = me.make_piece_key("lamp", (100.1, -50.2, 32.0), (64.2, 64.1, 128.3))
        self.assertEqual(k1, k2)
        self.assertNotEqual(k1, k_lamp)


class MapEditsCrudAndPersistenceTests(unittest.TestCase):
    def test_default_state_omitted_from_json(self):
        state = me.MapEditsState()
        self.assertTrue(state.is_default())
        self.assertEqual(state.to_dict(), {})
        self.assertEqual(me.MapEditsState.from_dict({}), state)
        self.assertEqual(me.MapEditsState.from_dict(None), state)

    def test_select_hide_transform_reset_and_restore_flows(self):
        state = me.MapEditsState(map_name="dl_midtown")
        # Touch piece 1 and hide it.
        state = state.select_or_touch((100.0, 200.0, 32.0), (48.0, 48.0, 96.0), label="Barrel")
        self.assertEqual(len(state.rows), 1)
        uid1 = state.selected_uid
        self.assertGreater(uid1, 0)
        # Untouched selection is still default for .dolly.json persistence!
        self.assertTrue(state.is_default())
        self.assertEqual(state.to_dict(), {})

        state = state.set_hidden(uid1, True)
        self.assertFalse(state.is_default())
        self.assertTrue(state.find_by_uid(uid1).hidden)

        # Touch piece 2 and transform it.
        state = state.select_or_touch((-320.0, 64.0, 128.0), (80.0, 40.0, 120.0), label="Statue")
        uid2 = state.selected_uid
        self.assertNotEqual(uid1, uid2)
        state = state.transform_piece(uid2, (-200.0, 64.0, 150.0), (0.0, 45.0, 0.0), 1.5)
        r2 = state.find_by_uid(uid2)
        self.assertTrue(r2.transformed)
        self.assertEqual(r2.pos, (-200.0, 64.0, 150.0))
        self.assertEqual(r2.angles, (0.0, 45.0, 0.0))
        self.assertAlmostEqual(r2.scale, 1.5)

        # Touch piece 3 without editing, then select piece 1 -> piece 3 is pruned cleanly!
        state = state.select_or_touch((500.0, 500.0, 0.0), (20.0, 20.0, 20.0), label="Temp")
        self.assertEqual(len(state.rows), 3)
        state = state.select_uid(uid1)
        self.assertEqual(len(state.rows), 2)
        self.assertEqual(state.selected_uid, uid1)

        # Click-to-mute two map lamps.
        state = state.toggle_lamp_mute((40.0, -80.0, 240.0), 320.0, label="StreetLamp")
        state = state.toggle_lamp_mute((90.0, -120.0, 240.0), (256.0, 256.0, 256.0))
        self.assertEqual(len([r for r in state.rows if r.is_lamp]), 2)
        self.assertTrue(all(r.hidden for r in state.rows if r.is_lamp))

        # Toggle first lamp again -> unmuted and removed cleanly!
        state = state.toggle_lamp_mute((40.0, -80.0, 240.0), 320.0)
        self.assertEqual(len([r for r in state.rows if r.is_lamp]), 1)

        # JSON v34 round-trip preserves pieces, lamps, and map_name.
        state = me.MapEditsState(
            piece_pick_mode=True,
            lamp_pick_mode=False,
            gizmo_enabled=True,
            invert_map=True,
            selected_uid=uid2,
            rows=state.rows,
            map_name="dl_midtown",
        )
        raw = state.to_dict()
        self.assertEqual(raw["map_name"], "dl_midtown")
        self.assertTrue(raw["invert_map"])
        self.assertEqual(len(raw["rows"]), 3)
        reloaded = me.MapEditsState.from_dict(raw)
        self.assertEqual(reloaded.map_name, "dl_midtown")
        self.assertTrue(reloaded.invert_map)
        self.assertEqual(len(reloaded.rows), 3)
        self.assertEqual(
            [r.piece_key for r in reloaded.rows],
            [r.piece_key for r in state.rows],
        )
        # Transient pick mode and selection reset on reload.
        self.assertFalse(reloaded.piece_pick_mode)
        self.assertEqual(reloaded.selected_uid, 0)

        # Reset one piece removes only that row.
        state = state.reset_one(uid1)
        self.assertIsNone(state.find_by_uid(uid1))
        self.assertEqual(len(state.rows), 2)

        # Restore all pieces keeps lamps intact.
        state = state.restore_all_pieces()
        self.assertEqual(len(state.rows), 1)
        self.assertTrue(state.rows[0].is_lamp)

        # Restore all lamps leaves empty rows.
        state = state.restore_all_lamps()
        self.assertEqual(len(state.rows), 0)

    def test_capacity_limit_enforced(self):
        state = me.MapEditsState()
        for i in range(me.MAX_EDITS + 10):
            state = state.toggle_lamp_mute((float(i * 32), 0.0, 128.0), 128.0)
        self.assertEqual(len(state.rows), me.MAX_EDITS)


class MapEditsWireTests(unittest.TestCase):
    def test_dlymap01_pack_unpack_exact_size_and_round_trip(self):
        self.assertEqual(me.OFFSET, 2334784)
        self.assertEqual(me.WIRE_SIZE, 3904)
        self.assertEqual(me.HEADER_STRUCT.size, 64)
        self.assertEqual(me.ROW_STRUCT.size, 80)

        state = me.MapEditsState(
            piece_pick_mode=True,
            lamp_pick_mode=True,
            gizmo_enabled=True,
            invert_map=True,
            map_name="dl_midtown",
        )
        state = state.select_or_touch((12.5, -44.0, 96.0), (32.0, 64.0, 128.0), label="SignpostXYZ123")
        uid1 = state.selected_uid
        state = state.transform_piece(uid1, (50.0, -44.0, 110.0), (5.0, 90.0, -2.5), 1.25)
        state = state.toggle_lamp_mute((200.0, 300.0, 400.0), 256.0, label="WarmLamp")

        wire = me.pack_map_edit_wire(state, seq=7)  # odd seq masked to even 6
        self.assertEqual(len(wire), 3904)
        self.assertEqual(wire[:8], b"DLYMAP01")
        # Sequence sits at offset 8 (seqlocked layout).
        seq_at_8 = struct.unpack_from("<I", wire, 8)[0]
        self.assertEqual(seq_at_8, 6)

        decoded = me.unpack_map_edit_wire(wire)
        self.assertEqual(decoded["sequence"], 6)
        self.assertEqual(decoded["abi"], 1)
        self.assertEqual(decoded["map_hash"], me.hash_map_name("dl_midtown"))
        self.assertEqual(decoded["selected_index"], 0)
        rs = decoded["state"]
        self.assertTrue(rs.piece_pick_mode)
        self.assertTrue(rs.lamp_pick_mode)
        self.assertTrue(rs.gizmo_enabled)
        self.assertTrue(rs.invert_map)
        self.assertEqual(rs.selected_uid, uid1)
        self.assertEqual(len(rs.rows), 2)
        self.assertEqual(rs.rows[0].piece_key, state.rows[0].piece_key)
        self.assertTrue(rs.rows[0].transformed)
        self.assertFalse(rs.rows[0].hidden)
        self.assertEqual(rs.rows[0].label, "SignpostXYZ")  # 11-byte UTF-8 cap
        self.assertAlmostEqual(rs.rows[0].scale, 1.25, places=4)
        self.assertEqual(rs.rows[1].kind, "lamp")
        self.assertTrue(rs.rows[1].hidden)

    def test_dlymap01_rejects_corrupt_buffers(self):
        with self.assertRaises(ValueError):
            me.unpack_map_edit_wire(b"\x00" * 100)
        good = bytearray(me.pack_map_edit_wire(me.MapEditsState(), seq=2))
        # Odd sequence rejected.
        struct.pack_into("<I", good, 8, 3)
        with self.assertRaises(ValueError):
            me.unpack_map_edit_wire(good)
        # Bad magic rejected.
        bad_magic = bytearray(me.pack_map_edit_wire(me.MapEditsState(), seq=2))
        bad_magic[:8] = b"BADMAGIC"
        with self.assertRaises(ValueError):
            me.unpack_map_edit_wire(bad_magic)
        # Out-of-range selected_index rejected.
        bad_sel = bytearray(me.pack_map_edit_wire(me.MapEditsState(), seq=2))
        struct.pack_into("<i", bad_sel, 24, 0)  # count is 0, so index 0 invalid
        with self.assertRaises(ValueError):
            me.unpack_map_edit_wire(bad_sel)

    def test_all_lights_off_wire_json_and_restore_all_lamps(self):
        state = me.MapEditsState(all_lights_off=True, map_name="dl_midtown")
        self.assertFalse(state.is_default())
        raw = state.to_dict()
        self.assertTrue(raw.get("all_lights_off"))
        reloaded = me.MapEditsState.from_dict(raw)
        self.assertTrue(reloaded.all_lights_off)

        wire = me.pack_map_edit_wire(state, seq=4)
        decoded = me.unpack_map_edit_wire(wire)
        self.assertTrue(decoded["flags"] & me.FLAG_ALL_LIGHTS_OFF)
        self.assertTrue(decoded["state"].all_lights_off)

        cleared = state.restore_all_lamps()
        self.assertFalse(cleared.all_lights_off)
        self.assertTrue(cleared.is_default())

    def test_all_lights_off_dispatch_and_undo_redo(self):
        import copy
        from dolly import editor_dispatch, path
        from dolly.shot_history import ShotHistory

        class _Var:
            def __init__(self):
                self.value = ""
            def set(self, v):
                self.value = v

        class _App:
            def __init__(self):
                self.project = path.Project(keyframes=[])
                self.shot_history = ShotHistory(self.project)
                self.status_text = _Var()
                self.busy = False
                self._history_edit_group = None
            def _mark_dirty(self):
                self.shot_history.record(self.project, merge_key=self._history_edit_group)

        app = _App()
        app.project.map_edits = me.MapEditsState(lamp_pick_mode=True)
        editor_dispatch.dispatch(
            app,
            {"action": "map_edit_action", "value": me.OP_TOGGLE_ALL_LIGHTS_OFF, "pose": [1.0, 0, 0, 0, 0, 0, 0]},
            bridge=None,
            publish=lambda: None,
        )
        self.assertTrue(app.project.map_edits.all_lights_off)
        self.assertFalse(app.project.map_edits.lamp_pick_mode)

        snap = app.shot_history.move(redo=False)
        self.assertIsNotNone(snap)
        app.project = copy.deepcopy(snap.project)
        self.assertFalse(app.project.map_edits.all_lights_off)

        snap_redo = app.shot_history.move(redo=True)
        self.assertIsNotNone(snap_redo)
        app.project = copy.deepcopy(snap_redo.project)
        self.assertTrue(app.project.map_edits.all_lights_off)


if __name__ == "__main__":
    unittest.main()
