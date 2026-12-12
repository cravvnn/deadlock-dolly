"""Tests for L2-07 Keyframable Bone & Object Constraints + 1-Click Prop Hand-Off (DLYCON01)."""
from __future__ import annotations

from dataclasses import dataclass, field
import math
import mmap
from pathlib import Path
import unittest

from dolly import (
    anim_timeline,
    collab_crdt,
    collab_protocol,
    collab_session,
    editor_dispatch,
    native_bridge,
    object_wire,
    stage_constraints,
)

ROOT = Path(__file__).resolve().parents[1]


def _dist3(a, b) -> float:
    return math.sqrt(sum((float(a[i]) - float(b[i])) ** 2 for i in range(3)))


def _quat_dot_abs(ang_a, ang_b) -> float:
    qa = stage_constraints.angles_to_quat(ang_a)
    qb = stage_constraints.angles_to_quat(ang_b)
    return abs(sum(qa[i] * qb[i] for i in range(4)))


class LayoutAndWireTests(unittest.TestCase):
    def test_dlycon01_appended_after_dlyfx002_with_exact_parity(self):
        self.assertEqual(object_wire.SCENE_FX_CP_OFFSET, 2297856)
        self.assertEqual(object_wire.SCENE_FX_CP_MAPPING_BYTES, 2314240)
        self.assertEqual(object_wire.SCENE_CONSTRAINTS_OFFSET, 2314240)
        self.assertEqual(object_wire.SCENE_CONSTRAINTS_PAGE_BYTES, 16384)
        self.assertEqual(object_wire.SCENE_CONSTRAINTS_MAPPING_BYTES, 2330624)
        self.assertEqual(stage_constraints.OFFSET, object_wire.SCENE_CONSTRAINTS_OFFSET)
        self.assertEqual(stage_constraints.PAGE_BYTES, object_wire.SCENE_CONSTRAINTS_PAGE_BYTES)
        self.assertEqual(stage_constraints.BLOCK_BYTES, 13088)
        self.assertLessEqual(stage_constraints.BLOCK_BYTES, stage_constraints.PAGE_BYTES)
        self.assertEqual(native_bridge.MAPPING_BYTES, object_wire.SCENE_CONSTRAINTS_MAPPING_BYTES)
        self.assertEqual(native_bridge.MAPPING_BYTES, 2330624)

        protocol = (ROOT / "native" / "include" / "dolly_protocol.hpp").read_text(encoding="utf-8")
        self.assertIn("kEditorStageConstraintsOffset == 2314240", protocol)
        self.assertIn("kMappingBytes == 2330624", protocol)

        header = (ROOT / "native" / "include" / "dolly_stage_constraints.hpp").read_text(encoding="utf-8")
        self.assertIn("sizeof(WireHeader) == 32", header)
        self.assertIn("sizeof(WireConstraint) == 108", header)
        self.assertIn("sizeof(WireInfluenceKey) == 12", header)
        self.assertIn("sizeof(WireBlock) == 13088", header)

    def test_pack_unpack_roundtrip_all_kinds_and_bones(self):
        items = [
            {
                "id": 1,
                "slave_uid": 10,
                "target_uid": 20,
                "kind": "parent",
                "target_anchor": "hand_r",
                "influence": 1.0,
                "maintain_offset": True,
                "offset_pos": [4.5, -2.25, 1.0],
                "offset_rot": [10.0, -45.0, 5.0],
                "muted": False,
                "influence_keys": [
                    {"time_s": 0.0, "influence": 1.0, "easing": "step"},
                    {"time_s": 2.5, "influence": 0.0, "easing": "smooth"},
                ],
            },
            {
                "id": 2,
                "slave_uid": 11,
                "target_uid": 21,
                "kind": "point",
                "target_anchor": "bip_spine_2",  # shorthand custom bone name
                "influence": 0.75,
                "maintain_offset": False,
                "offset_pos": [0.0, 0.0, 0.0],
                "offset_rot": [0.0, 0.0, 0.0],
                "muted": True,
            },
            {
                "id": 3,
                "slave_uid": 12,
                "target_uid": 22,
                "kind": "orient",
                "target_anchor": "head",
                "influence": 0.5,
                "maintain_offset": True,
                "offset_pos": [0.0, 0.0, 0.0],
                "offset_rot": [0.0, 90.0, 0.0],
                "muted": False,
            },
            {
                "id": 4,
                "slave_uid": 13,
                "target_uid": 0,
                "kind": "aim",
                "target_anchor": "origin",
                "influence": 1.0,
                "maintain_offset": False,
                "offset_pos": [0.0, 0.0, 0.0],
                "offset_rot": [0.0, 0.0, 0.0],
                "muted": False,
            },
        ]
        blob = stage_constraints.pack(42, items)
        self.assertEqual(len(blob), stage_constraints.BLOCK_BYTES)
        seq, unpacked = stage_constraints.unpack(blob)
        self.assertEqual(seq, 42)
        self.assertEqual(len(unpacked), 4)
        self.assertEqual(unpacked[0]["kind"], "parent")
        self.assertEqual(unpacked[0]["target_anchor"], "hand_r")
        self.assertEqual(len(unpacked[0]["influence_keys"]), 2)
        self.assertEqual(unpacked[1]["target_anchor"], "bone")
        self.assertEqual(unpacked[1]["target_bone"], "bip_spine_2")
        self.assertTrue(unpacked[1]["muted"])
        self.assertEqual(unpacked[2]["kind"], "orient")
        self.assertEqual(unpacked[3]["kind"], "aim")
        self.assertEqual(unpacked[3]["target_uid"], 0)

    def test_unpack_rejects_corrupt_header_and_duplicates(self):
        blob = bytearray(stage_constraints.pack(2, []))
        blob[0:8] = b"BADMAGIC"
        with self.assertRaises(ValueError):
            stage_constraints.unpack(blob)

        with self.assertRaises(ValueError):
            stage_constraints.validate([
                {"id": 1, "slave_uid": 2, "target_uid": 3, "kind": "parent"},
                {"id": 1, "slave_uid": 4, "target_uid": 5, "kind": "parent"},
            ])

    def test_native_bridge_publishes_dlycon01_seqlocked(self):
        mem = mmap.mmap(-1, native_bridge.MAPPING_BYTES)
        try:
            bridge = native_bridge.NativeBridge(
                mem, 1, 1, lambda: 0.0, lambda _s: None, False
            )
            constraints = [
                {
                    "id": 7,
                    "slave_uid": 100,
                    "target_uid": 200,
                    "kind": "parent",
                    "target_anchor": "hand_l",
                    "influence": 1.0,
                    "maintain_offset": True,
                    "offset_pos": [1.0, 2.0, 3.0],
                    "offset_rot": [0.0, 15.0, 0.0],
                }
            ]
            bridge.configure_stage_constraints(constraints)
            raw = mem[stage_constraints.OFFSET:stage_constraints.OFFSET + stage_constraints.BLOCK_BYTES]
            seq, unpacked = stage_constraints.unpack(raw)
            self.assertEqual(seq % 2, 0)
            self.assertGreater(seq, 0)
            self.assertEqual(len(unpacked), 1)
            self.assertEqual(unpacked[0]["id"], 7)
            self.assertEqual(unpacked[0]["target_anchor"], "hand_l")
        finally:
            mem.close()


class TopologicalSortAndCycleGuardTests(unittest.TestCase):
    def test_linear_chain_evaluates_targets_before_slaves(self):
        # 30 follows 20, 20 follows 10 (given in reverse order).
        constraints = [
            {"id": 1, "slave_uid": 30, "target_uid": 20, "kind": "parent"},
            {"id": 2, "slave_uid": 20, "target_uid": 10, "kind": "parent"},
        ]
        order = stage_constraints.resolve_constraint_order(constraints)
        self.assertEqual(order.rejected_ids, [])
        self.assertEqual(order.cycle_uids, [])
        self.assertEqual([c["slave_uid"] for c in order.ordered], [20, 30])

    def test_self_constraint_and_two_cycle_rejected_deterministically(self):
        constraints = [
            {"id": 1, "slave_uid": 5, "target_uid": 5, "kind": "parent"},   # self-cycle
            {"id": 2, "slave_uid": 10, "target_uid": 20, "kind": "parent"},  # 2-cycle
            {"id": 3, "slave_uid": 20, "target_uid": 10, "kind": "parent"},  # 2-cycle
            {"id": 4, "slave_uid": 40, "target_uid": 30, "kind": "point"},   # valid
        ]
        order = stage_constraints.resolve_constraint_order(constraints)
        self.assertEqual([c["id"] for c in order.ordered], [4])
        self.assertEqual(order.rejected_ids, [1, 2, 3])
        self.assertEqual(order.cycle_uids, [5, 10, 20])

    def test_add_constraint_refuses_cycle(self):
        cons, _ = stage_constraints.add_constraint([], slave_uid=20, target_uid=10)
        with self.assertRaises(ValueError):
            stage_constraints.add_constraint(cons, slave_uid=10, target_uid=20)
        with self.assertRaises(ValueError):
            stage_constraints.add_constraint(cons, slave_uid=10, target_uid=10)


class PropHandoffAndSolverTests(unittest.TestCase):
    def test_zero_pop_instant_prop_handoff_between_two_heroes(self):
        # Hero A (uid 1) moves along +X and rotates yaw; Hero B (uid 2) is elsewhere.
        # Crate prop (uid 10) starts attached to Hero A's right hand.
        def scene_at(t: float):
            hero_a = ([100.0 + 20.0 * t, 50.0, 0.0], [0.0, 30.0 * t, 0.0])
            hero_b = ([200.0, 80.0 + 40.0 * t, 10.0], [5.0, -45.0 + 15.0 * t, 0.0])
            crate_base = ([0.0, 0.0, 0.0], [0.0, 0.0, 0.0])
            return {1: hero_a, 2: hero_b, 10: crate_base}

        # Attach crate to Hero A at t=0 with offset [12, -4, 40].
        cons = [
            {
                "id": 1,
                "slave_uid": 10,
                "target_uid": 1,
                "kind": "parent",
                "target_anchor": "hand_r",
                "influence": 1.0,
                "maintain_offset": True,
                "offset_pos": [12.0, -4.0, 40.0],
                "offset_rot": [0.0, 15.0, 0.0],
            }
        ]
        handoff_t = 2.5
        before_solved, _ = stage_constraints.evaluate_constraints(cons, scene_at(handoff_t), handoff_t)
        expected_pos, expected_ang = before_solved[10]

        # Perform 1-Click Prop Hand-Off from Hero A -> Hero B at t = 2.5.
        updated, created = stage_constraints.handoff_prop_constraint(
            cons,
            prop_uid=10,
            new_target_uid=2,
            time_s=handoff_t,
            base_transforms=scene_at(handoff_t),
            new_target_anchor="hand_l",
        )
        self.assertEqual(created["target_uid"], 2)
        self.assertEqual(created["target_anchor"], "hand_l")

        # At t = handoff_t: ZERO world-space pop!
        after_solved, _ = stage_constraints.evaluate_constraints(updated, scene_at(handoff_t), handoff_t)
        got_pos, got_ang = after_solved[10]
        self.assertLess(_dist3(expected_pos, got_pos), 1e-2)
        self.assertGreater(_quat_dot_abs(expected_ang, got_ang), 0.9999)

        # Before handoff (t = 1.0): crate still follows Hero A identically.
        pre_orig, _ = stage_constraints.evaluate_constraints(cons, scene_at(1.0), 1.0)
        pre_new, _ = stage_constraints.evaluate_constraints(updated, scene_at(1.0), 1.0)
        self.assertLess(_dist3(pre_orig[10][0], pre_new[10][0]), 1e-3)

        # After handoff (t = 4.0): crate now rides Hero B, not Hero A.
        post_new, _ = stage_constraints.evaluate_constraints(updated, scene_at(4.0), 4.0)
        post_old, _ = stage_constraints.evaluate_constraints(cons, scene_at(4.0), 4.0)
        self.assertGreater(_dist3(post_new[10][0], post_old[10][0]), 5.0)
        # Verify distance from crate to Hero B stays rigid (constant offset magnitude).
        dist_at_handoff = _dist3(after_solved[10][0], scene_at(handoff_t)[2][0])
        dist_at_post = _dist3(post_new[10][0], scene_at(4.0)[2][0])
        self.assertAlmostEqual(dist_at_handoff, dist_at_post, places=2)

    def test_smooth_handoff_no_origin_drift(self):
        base = {
            1: ([100.0, 0.0, 0.0], [0.0, 0.0, 0.0]),
            2: ([120.0, 0.0, 0.0], [0.0, 0.0, 0.0]),
            10: ([0.0, 0.0, 0.0], [0.0, 0.0, 0.0]),
        }
        cons = [
            {
                "id": 1,
                "slave_uid": 10,
                "target_uid": 1,
                "kind": "point",
                "maintain_offset": False,
                "influence": 1.0,
            }
        ]
        updated, _ = stage_constraints.handoff_prop_constraint(
            cons,
            prop_uid=10,
            new_target_uid=2,
            time_s=1.0,
            base_transforms=base,
            kind="point",
            transition_s=1.0,
        )
        # At midpoint t = 1.5, weights are 0.5 and 0.5 -> prop should stay at x=100
        # (because maintain_offset locked Hero B's offset to x=100) and never drift toward 0!
        mid, _ = stage_constraints.evaluate_constraints(updated, base, 1.5)
        self.assertAlmostEqual(mid[10][0][0], 100.0, places=2)


class BakeAndCrdtAndDispatchTests(unittest.TestCase):
    def test_bake_constraints_to_timeline_matches_solved_trajectory(self):
        # Animate Hero (uid 1) from x=0 to x=100 over 0..2s via standard Move keys.
        tl = {}
        tl, _ = anim_timeline.capture_move(
            tl, 1, 0.0, {"position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0]}, easing="linear"
        )
        tl, _ = anim_timeline.capture_move(
            tl, 1, 2.0, {"position": [100.0, 0.0, 0.0], "angles": [0.0, 90.0, 0.0]}, easing="linear"
        )
        cons = [
            {
                "id": 1,
                "slave_uid": 10,
                "target_uid": 1,
                "kind": "parent",
                "maintain_offset": True,
                "offset_pos": [10.0, 0.0, 5.0],
                "offset_rot": [0.0, 0.0, 0.0],
            }
        ]
        tl = anim_timeline.set_constraints(tl, cons)

        baked_tl, new_cons, keys_written = stage_constraints.bake_constraints_to_timeline(
            tl,
            slave_uid=10,
            t_start=0.0,
            t_end=2.0,
            fps=10.0,
            remove_constraints=False,
        )
        self.assertGreaterEqual(keys_written, 20)
        self.assertTrue(new_cons[0]["muted"])
        self.assertTrue(baked_tl["constraints"][0]["muted"])

        # At t=0: hero at (0,0,0) yaw=0 -> prop at (10, 0, 5)
        s0 = anim_timeline.evaluate_move(baked_tl, 10, 0.0)
        self.assertIsNotNone(s0)
        self.assertLess(_dist3(s0["position"], [10.0, 0.0, 5.0]), 1e-2)

        # At t=2: hero at (100,0,0) yaw=90 -> local +X (10,0,0) rotates to +Y (0,10,0) -> (100, 10, 5)
        s2 = anim_timeline.evaluate_move(baked_tl, 10, 2.0)
        self.assertIsNotNone(s2)
        self.assertLess(_dist3(s2["position"], [100.0, 10.0, 5.0]), 1e-2)

    def test_crdt_namespace_and_collab_roundtrip(self):
        self.assertIn("anim_con", collab_protocol.ID_NAMESPACES)
        self.assertEqual(collab_protocol.TIMELINE_KINDS.get("con"), "anim_con")
        self.assertEqual(collab_crdt.NAMESPACE_DOMAINS.get("anim_con"), "anim_constraints")
        self.assertTrue(collab_protocol.is_valid_key("anim_con:1"))
        self.assertTrue(collab_protocol.is_valid_key("tl:5:con:1"))

        tl = anim_timeline.set_constraints({}, [
            {
                "id": 3,
                "slave_uid": 10,
                "target_uid": 20,
                "kind": "orient",
                "target_anchor": "head",
                "influence": 0.8,
            }
        ])
        items = collab_session._anim_items(tl)
        self.assertIn("anim_con:3", items)
        rebuilt = collab_session._anim_from_items(items)
        self.assertEqual(rebuilt["constraints"][0]["id"], 3)
        self.assertEqual(rebuilt["constraints"][0]["target_anchor"], "head")

    def test_editor_dispatch_undo_safe_helpers(self):
        @dataclass
        class DummyObj:
            uid: int
            position: list[float]
            angles: list[float]
            scale: float = 1.0
            visible: bool = True

        @dataclass
        class DummyProject:
            objects: list = field(default_factory=list)
            anim_timeline: dict = field(default_factory=dict)

        class DummyStatus:
            def __init__(self):
                self.messages = []

            def set(self, msg):
                self.messages.append(msg)

        class DummyApp:
            def __init__(self):
                self.project = DummyProject(objects=[
                    DummyObj(1, [0.0, 0.0, 0.0], [0.0, 0.0, 0.0]),
                    DummyObj(2, [50.0, 20.0, 0.0], [0.0, 45.0, 0.0]),
                    DummyObj(10, [10.0, 0.0, 5.0], [0.0, 0.0, 0.0]),
                ])
                self._anim_playhead = 1.0
                self.dirty_count = 0
                self.status_text = DummyStatus()

            def _mark_dirty(self):
                self.dirty_count += 1

        app = DummyApp()
        published = []
        created = editor_dispatch.add_stage_constraint(
            app, 10, 1, kind="parent", target_anchor="hand_r", publish=lambda: published.append("add")
        )
        self.assertEqual(created["id"], 1)
        self.assertEqual(len(app.project.anim_timeline["constraints"]), 1)

        handed = editor_dispatch.handoff_stage_prop(
            app, 10, 2, time_s=1.0, new_target_anchor="hand_l", publish=lambda: published.append("handoff")
        )
        self.assertEqual(handed["id"], 2)
        self.assertEqual(len(app.project.anim_timeline["constraints"]), 2)

        keys = editor_dispatch.bake_stage_constraints(
            app, 10, t_start=0.0, t_end=1.0, fps=5.0, remove_constraints=True,
            publish=lambda: published.append("bake"),
        )
        self.assertGreaterEqual(keys, 5)
        self.assertNotIn("constraints", app.project.anim_timeline)
        self.assertGreaterEqual(len(app.project.anim_timeline.get("moves", [])), 5)
        self.assertEqual(published, ["add", "handoff", "bake"])


if __name__ == "__main__":
    unittest.main()
