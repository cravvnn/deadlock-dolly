"""Tests for D1-5 Unified 1-Step Timeline Undo (dolly/edit_order.py)."""
from __future__ import annotations

import unittest

from dolly import edit_order as eo


class EditClockTests(unittest.TestCase):
    def test_monotonic_stamps_and_reentrant_groups(self):
        clock = eo.EditClock()
        self.assertEqual(clock.stamp(), 1)
        self.assertEqual(clock.stamp(), 2)

        with clock.group() as g1:
            self.assertEqual(g1, 3)
            self.assertEqual(clock.stamp(), 3)
            self.assertEqual(clock.stamp(), 3)
            # Nested re-entrant group reuses outer stamp.
            with clock.group() as g_inner:
                self.assertEqual(g_inner, 3)
                self.assertEqual(clock.stamp(), 3)
            self.assertEqual(clock.stamp(), 3)

        self.assertEqual(clock.stamp(), 4)
        clock.reset()
        self.assertEqual(clock.stamp(), 1)

    def test_pick_undo_and_redo_domain_masks(self):
        self.assertEqual(eo.pick_undo_domains(0, 0, 0, 0, 0), eo.DOMAIN_NONE)
        self.assertEqual(eo.pick_redo_domains(0, 0, 0, 0, 0), eo.DOMAIN_NONE)
        # Highest undo seq is 5 shared by anim + stage.
        self.assertEqual(
            eo.pick_undo_domains(2, 5, 5, 3, 1),
            eo.DOMAIN_ANIM | eo.DOMAIN_STAGE,
        )
        # Lowest non-zero redo seq is 4 shared by camera + map.
        self.assertEqual(
            eo.pick_redo_domains(4, 0, 7, 9, 4),
            eo.DOMAIN_CAMERA | eo.DOMAIN_MAP,
        )

    def test_playback_scroll_matches_cpp_contract(self):
        scroll = eo.PlaybackScrollState()
        # First sample primes last_playhead inside [0, 10].
        moved, t0, t1 = scroll.update(True, 5.0, 60.0, 0.0, 10.0)
        self.assertFalse(moved)
        # Still inside window -> no page.
        moved, t0, t1 = scroll.update(True, 9.5, 60.0, 0.0, 10.0)
        self.assertFalse(moved)
        # Runs off right edge -> pages so playhead sits 12% from left edge.
        moved, t0, t1 = scroll.update(True, 10.5, 60.0, 0.0, 10.0)
        self.assertTrue(moved)
        self.assertAlmostEqual(t0, 10.5 - 1.2, places=6)
        self.assertAlmostEqual(t1, t0 + 10.0, places=6)
        # User scrolled away (playhead outside window before step) -> does NOT hijack view.
        moved, t0, t1 = scroll.update(True, 11.0, 60.0, 30.0, 40.0)
        self.assertFalse(moved)
        moved, t0, t1 = scroll.update(True, 12.0, 60.0, 30.0, 40.0)
        self.assertFalse(moved)


class UnifiedUndoCoordinatorTests(unittest.TestCase):
    def test_cross_dock_single_and_grouped_undo_redo_atomicity(self):
        state = {
            "camera": "c0",
            "anim": "a0",
            "stage": "s0",
            "film": "f0",
            "map": "m0",
        }
        coord = eo.UnifiedUndoCoordinator()
        for dom in eo.DOMAINS:
            coord.register_handler(
                dom,
                on_undo=lambda e, d=dom: state.__setitem__(d, e.before),
                on_redo=lambda e, d=dom: state.__setitem__(d, e.after),
            )

        # Step 1: camera edit.
        state["camera"] = "c1"
        e1 = coord.record("camera", label="move cam", before="c0", after="c1")
        self.assertEqual(e1.seq, 1)

        # Step 2: coupled anim + stage + map grouped transaction.
        with coord.group() as gseq:
            self.assertEqual(gseq, 2)
            state["anim"] = "a1"
            coord.record("anim", label="key pose", before="a0", after="a1")
            state["stage"] = "s1"
            coord.record("stage", label="place prop", before="s0", after="s1")
            state["map"] = "m1"
            coord.record("map", label="hide wall", before="m0", after="m1")

        # Step 3: film edit.
        state["film"] = "f1"
        e3 = coord.record("film", label="add cut", before="f0", after="f1")
        self.assertEqual(e3.seq, 3)

        self.assertTrue(coord.can_undo)
        self.assertFalse(coord.can_redo)
        self.assertEqual(coord.next_undo_domains(), ("film",))

        # Undo 1 -> unwinds film only (seq 3).
        r1 = coord.undo()
        self.assertIsNotNone(r1)
        self.assertEqual(r1.seq, 3)
        self.assertEqual(r1.domains, ("film",))
        self.assertEqual(state["film"], "f0")
        self.assertEqual(state["anim"], "a1")

        # Undo 2 -> unwinds anim + stage + map atomically in 1 step (seq 2)!
        self.assertEqual(coord.next_undo_domains(), ("anim", "stage", "map"))
        r2 = coord.undo()
        self.assertEqual(r2.seq, 2)
        self.assertEqual(r2.domain_mask, eo.DOMAIN_ANIM | eo.DOMAIN_STAGE | eo.DOMAIN_MAP)
        self.assertEqual(r2.domains, ("anim", "stage", "map"))
        self.assertEqual(state["anim"], "a0")
        self.assertEqual(state["stage"], "s0")
        self.assertEqual(state["map"], "m0")
        self.assertEqual(state["camera"], "c1")

        # Undo 3 -> unwinds camera (seq 1).
        r3 = coord.undo()
        self.assertEqual(r3.seq, 1)
        self.assertEqual(state, {"camera": "c0", "anim": "a0", "stage": "s0", "film": "f0", "map": "m0"})
        self.assertFalse(coord.can_undo)
        self.assertIsNone(coord.undo())

        # Redo 1 -> replays camera (seq 1).
        rr1 = coord.redo()
        self.assertEqual(rr1.seq, 1)
        self.assertEqual(state["camera"], "c1")

        # Redo 2 -> replays anim + stage + map atomically in 1 step (seq 2)!
        self.assertEqual(coord.next_redo_domains(), ("anim", "stage", "map"))
        rr2 = coord.redo()
        self.assertEqual(rr2.seq, 2)
        self.assertEqual(rr2.domains, ("anim", "stage", "map"))
        self.assertEqual(state["anim"], "a1")
        self.assertEqual(state["stage"], "s1")
        self.assertEqual(state["map"], "m1")

        # Redo 3 -> replays film (seq 3).
        rr3 = coord.redo()
        self.assertEqual(rr3.seq, 3)
        self.assertEqual(state, {"camera": "c1", "anim": "a1", "stage": "s1", "film": "f1", "map": "m1"})
        self.assertFalse(coord.can_redo)

    def test_new_edit_invalidates_redo_across_all_domains(self):
        coord = eo.UnifiedUndoCoordinator()
        coord.record("camera", before=0, after=1)
        with coord.group():
            coord.record("anim", before=0, after=1)
            coord.record("map", before=0, after=1)
        coord.undo()
        self.assertTrue(coord.can_redo)
        self.assertEqual(coord.domain_redo_depth("anim"), 1)
        self.assertEqual(coord.domain_redo_depth("map"), 1)

        # New edit on stage clears redo on anim and map as well.
        e = coord.record("stage", before=0, after=1)
        self.assertEqual(e.seq, 3)
        self.assertFalse(coord.can_redo)
        self.assertEqual(coord.domain_redo_depth("anim"), 0)
        self.assertEqual(coord.domain_redo_depth("map"), 0)
        self.assertEqual(coord.next_undo_seq(), 3)

    def test_intra_group_reverse_undo_and_forward_redo_order(self):
        log: list[str] = []
        coord = eo.UnifiedUndoCoordinator()
        with coord.group():
            coord.record("stage", undo_fn=lambda: log.append("u1"), redo_fn=lambda: log.append("r1"))
            coord.record("anim", undo_fn=lambda: log.append("u2"), redo_fn=lambda: log.append("r2"))
            coord.record("stage", undo_fn=lambda: log.append("u3"), redo_fn=lambda: log.append("r3"))

        coord.undo()
        self.assertEqual(log, ["u3", "u2", "u1"])
        log.clear()
        coord.redo()
        self.assertEqual(log, ["r1", "r2", "r3"])

    def test_max_steps_trims_whole_grouped_sequences(self):
        coord = eo.UnifiedUndoCoordinator(max_steps=2)
        with coord.group():
            coord.record("camera", before=0, after=1)
            coord.record("map", before=0, after=1)
        coord.record("anim", before=0, after=1)
        coord.record("stage", before=0, after=1)
        # Oldest grouped step (seq 1) must be dropped completely from BOTH camera and map.
        self.assertEqual(coord.domain_undo_depth("camera"), 0)
        self.assertEqual(coord.domain_undo_depth("map"), 0)
        self.assertEqual(coord.domain_undo_depth("anim"), 1)
        self.assertEqual(coord.domain_undo_depth("stage"), 1)


if __name__ == "__main__":
    unittest.main()
