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

    def test_stale_roster_sequence_and_optical_dof_surface_pick(self):
        from dolly import optical_dof, path

        model = 0x1122334455667788
        code = vp.INTENT_FOLLOW_HERO | (vp.KIND_REPLAY_HERO << 8)
        ev = {
            "value": float(code),
            "pose": [float(vp.REPLAY_UID_BIT | 5), 777.0, 5.0,
                     float(model & 0xFFFFFFFF), float(model >> 32), 0.0, 42.0],
        }
        commit = vp.decode_pick_commit(ev)
        # H7: mismatched roster sequence rejects stale click even if player still exists
        roster = {"sequence": 44, "players": [{"handle": 777, "entity_index": 5, "model": model}]}
        ok, err, _ = vp.validate_pick_commit(commit, roster, ())
        self.assertFalse(ok)
        self.assertIn("changed while picking", err)

        # M3: WorldSurface pick updates active Optical DOF focus distance directly
        published = []
        status = []
        app = SimpleNamespace(
            project=path.Project(optical_dof=optical_dof.OpticalDof(enabled=True, focus_distance=320.0)),
            attach_roster=None,
            status_text=SimpleNamespace(set=status.append),
            _mark_dirty=lambda: None,
        )
        bridge = SimpleNamespace(configure_optical_dof=published.append)
        surf_code = vp.INTENT_WORLD_FOCUS_POINT | (vp.KIND_WORLD_SURFACE << 8)
        surf_ev = {"value": float(surf_code), "pose": [10.0, 20.0, 30.0, 625.0, 0.0, 0.0, 0.0]}
        vp.handle_pick_commit(app, surf_ev, bridge, lambda: None)
        self.assertAlmostEqual(app.project.optical_dof.focus_distance, 625.0)
        self.assertEqual(len(published), 1)
        self.assertAlmostEqual(published[0].focus_distance, 625.0)

    def test_hero_pick_enables_optical_dof_rack_link(self):
        from unittest.mock import patch
        from dolly import cinema, editor_dispatch, optical_dof, path

        model = 0x1122334455667788
        dispatched = []
        published = []
        app = SimpleNamespace(
            project=path.Project(
                optical_dof=optical_dof.OpticalDof(enabled=True, rack_link=False, focus_distance=320.0),
                cinema=cinema.CINEMA_DEFAULT,
            ),
            attach_roster={"sequence": 7, "players": [{"handle": 777, "entity_index": 5, "model": model}]},
            status_text=SimpleNamespace(set=lambda _msg: None),
            _mark_dirty=lambda: None,
        )
        bridge = SimpleNamespace(configure_optical_dof=published.append)
        head_anchor = vp.ANCHOR_NAMES.index("head")
        hero_code = vp.INTENT_DOF_FOCUS_TARGET | (vp.KIND_REPLAY_HERO << 8) | (head_anchor << 16)
        hero_ev = {
            "value": float(hero_code),
            "pose": [float(vp.REPLAY_UID_BIT | 5), 777.0, 5.0,
                     float(model & 0xFFFFFFFF), float(model >> 32), 0.0, 7.0],
        }
        with patch.object(editor_dispatch, "dispatch", side_effect=lambda _a, ev, _b, publish=None: dispatched.append(ev)):
            vp.handle_pick_commit(app, hero_ev, bridge, lambda: None)
        self.assertTrue(app.project.optical_dof.rack_link)
        self.assertEqual(len(published), 1)
        self.assertTrue(published[0].rack_link)
        self.assertEqual(dispatched[0]["action"], "set_camera_focus_target")
        self.assertEqual(int(dispatched[0]["value"]), vp.REPLAY_UID_BIT | 5)


if __name__ == "__main__":
    unittest.main()
