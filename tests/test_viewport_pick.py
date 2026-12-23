"""Tests for W1-10 Universal Click-Hero-in-Viewport Picking."""
from __future__ import annotations

from types import SimpleNamespace
import unittest

from dolly import viewport_pick as vp


class ViewportPickTests(unittest.TestCase):
    def test_decode_and_validate_replay_hero_and_reject_stale(self):
        model = (0x12345678 << 32) | 0x9ABCDEF0
        code = (vp.INTENT_FOLLOW_HERO | (vp.KIND_REPLAY_HERO << 8)
                | (3 << 12) | (0 << 16))
        event = {
            "action": "viewport_pick_commit",
            "value": float(code),
            "pose": [float(vp.REPLAY_UID_BIT | 5), 777.0, 5.0,
                     float(model & 0xFFFFFFFF), float(model >> 32), 1.0, 12.0],
        }
        commit = vp.decode_pick_commit(event)
        self.assertEqual(commit.intent, vp.INTENT_FOLLOW_HERO)
        self.assertEqual(commit.kind, vp.KIND_REPLAY_HERO)
        self.assertEqual(commit.anchor, 3)
        self.assertEqual(commit.model, model)

        roster = {"players": [
            {"handle": 111, "entity_index": 2, "model": 1},
            {"handle": 777, "entity_index": 5, "model": model},
        ]}
        ok, err, res = vp.validate_pick_commit(commit, roster, ())
        self.assertTrue(ok, err)
        self.assertEqual(res["roster_index"], 1)

        # Recycled handle -> must reject stale pick!
        stale_roster = {"players": [{"handle": 888, "entity_index": 5, "model": model}]}
        ok2, err2, _ = vp.validate_pick_commit(commit, stale_roster, ())
        self.assertFalse(ok2)
        self.assertIn("no longer in the live roster", err2)

    def test_stage_object_and_world_surface_validation(self):
        code = vp.INTENT_CINEMA_LOOK_AT | (vp.KIND_STAGE_CHARACTER << 8) | (2 << 12)
        ev = {"value": float(code), "pose": [42.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]}
        c = vp.decode_pick_commit(ev)
        obj = SimpleNamespace(uid=42, name="Mina")
        ok, _, res = vp.validate_pick_commit(c, None, [obj])
        self.assertTrue(ok)
        self.assertIs(res["object"], obj)
        ok_missing, _, _ = vp.validate_pick_commit(c, None, [])
        self.assertFalse(ok_missing)

        surf_code = vp.INTENT_DOF_FOCUS_TARGET | (vp.KIND_WORLD_SURFACE << 8)
        surf_ev = {"value": float(surf_code), "pose": [100.0, 200.0, 50.0, 412.5, 0.0, 0.0, 0.0]}
        sc = vp.decode_pick_commit(surf_ev)
        ok_s, _, res_s = vp.validate_pick_commit(sc, None, ())
        self.assertTrue(ok_s)
        self.assertAlmostEqual(res_s["distance"], 412.5)


if __name__ == "__main__":
    unittest.main()
