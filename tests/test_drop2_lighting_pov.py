"""Tests for Tier 1 Drop 2 (C3-1, C3-3, C3-4): Light Mounts, Beam Haze,
Hero-Only Isolation Lights, Clean Kill-Feed, Follow-Only Projectile Follow,
and Replay True POV replacing Replay F9 native UI handoff.
"""
from __future__ import annotations

import dataclasses
from types import SimpleNamespace
import unittest

from dolly import (
    editor_dispatch as ed,
    editor_wire as ew,
    killfeed_wire as kfw,
    light_mount_wire as lmw,
    native_bridge,
    object_picker as picks,
    object_wire,
    path,
    replay_events,
    viewport_pick,
)


class _DummyVar:
    def __init__(self, value=""):
        self._v = value

    def get(self):
        return self._v

    def set(self, value):
        self._v = value


class Drop2WireAndModelTests(unittest.TestCase):
    def test_dlylgt02_round_trip_and_hero_isolation_row_flag(self):
        proj = path.Project()
        proj = picks.place_light(proj, "spot", [10.0, 20.0, 30.0])
        proj = picks.set_properties(
            proj, 0,
            mount_mode="orbit",
            mount_target_uid=lmw.REPLAY_UID_BIT | 11,
            mount_anchor="head",
            mount_offset=[150.0, 30.0, 75.0],
            orbit_speed_deg=60.0,
            mount_lag=0.35,
            lock_on_mode="target",
            lock_target_uid=lmw.REPLAY_UID_BIT | 11,
            lock_anchor="chest",
            isolation_mode="specific_hero",
            isolation_target_uid=lmw.REPLAY_UID_BIT | 11,
            beam_haze=True,
            beam_haze_intensity=1.4,
            beam_haze_g=0.62,
            beam_haze_falloff=1.5,
        )
        obj = proj.objects[0]
        self.assertTrue(obj.has_light_mount_ext)
        self.assertTrue(object_wire.scene_row_flags(obj) & object_wire.SCENE_SANDBOX_ROW_FLAG_HERO_ISOLATION)

        packed = lmw.pack_light_mounts(proj.objects, sequence=2)
        self.assertEqual(len(packed), lmw.BLOCK_STRUCT.size)
        unpacked = lmw.unpack_light_mounts(packed)
        self.assertEqual(unpacked["sequence"], 2)
        self.assertEqual(len(unpacked["rows"]), 1)
        row = unpacked["rows"][0]
        self.assertEqual(row["uid"], obj.uid)
        self.assertEqual(row["mount_mode"], "orbit")
        self.assertEqual(row["isolation_mode"], "specific_hero")
        self.assertEqual(row["isolation_target_uid"], lmw.REPLAY_UID_BIT | 11)
        self.assertTrue(row["beam_haze"])
        self.assertAlmostEqual(row["beam_haze_intensity"], 1.4, places=3)

        # Project JSON round-trip preserves v31 light mount & kill_feed.
        proj = dataclasses.replace(
            proj,
            kill_feed=kfw.KillFeedConfig(
                enabled=True,
                filter_mode="followed_team",
                corner="bottom_left",
                max_rows=6,
                projectile_follow=True,
                projectile_behind=180.0,
            ),
        )
        data = proj.to_dict()
        self.assertEqual(data["version"], path.TIER1_CRAFT_FORMAT_VERSION)
        reloaded = path.Project.from_dict(data)
        self.assertEqual(reloaded.objects[0].mount_mode, "orbit")
        self.assertEqual(reloaded.objects[0].isolation_mode, "specific_hero")
        self.assertTrue(reloaded.objects[0].beam_haze)
        self.assertTrue(reloaded.kill_feed.enabled)
        self.assertEqual(reloaded.kill_feed.filter_mode, "followed_team")
        self.assertTrue(reloaded.kill_feed.projectile_follow)

    def test_dlykfd01_pack_unpack_and_replay_index_teams(self):
        cfg = kfw.KillFeedConfig(
            enabled=True,
            filter_mode="followed_hero",
            corner="top_left",
            max_rows=7,
            duration_s=6.5,
            fade_s=0.4,
            scale=1.15,
            show_portraits=True,
            team_colors=True,
            projectile_follow=True,
            projectile_return_hero=False,
            projectile_behind=150.0,
            projectile_height=40.0,
            projectile_return_s=0.9,
            true_pov_active=True,
        )
        raw = kfw.pack(cfg, sequence=4, player_teams=[2, 3, 2], followed_userid=12, followed_team=2)
        self.assertEqual(len(raw), 128)
        dec = kfw.unpack(raw)
        self.assertEqual(dec["sequence"], 4)
        self.assertEqual(dec["followed_userid"], 12)
        self.assertEqual(dec["followed_team"], 2)
        self.assertEqual(dec["player_teams"][:3], [2, 3, 2])
        self.assertTrue(dec["config"].enabled)
        self.assertTrue(dec["config"].projectile_follow)
        self.assertFalse(dec["config"].projectile_return_hero)
        self.assertTrue(dec["config"].true_pov_active)

        # Replay index JSON backward compat & new team/hero_id parsing.
        idx = replay_events.decode_index(
            '{"abi":1,"total_ticks":500,"kills":[{"tick":100,"killer":1,"victim":2}],'
            '"players":[{"id":1,"name":"Alice","team":2,"hero_id":14},'
            '{"id":2,"name":"Bob","team":3,"hero_id":22}]}'
        )
        self.assertEqual(idx.players, ((1, "Alice"), (2, "Bob")))
        self.assertEqual(idx.player_teams, (2, 3))
        self.assertEqual(idx.player_heroes, (14, 22))

    def test_lossless_light_type_switch_and_viewport_pick_dispatch(self):
        proj = path.Project()
        proj = picks.place_light(proj, "spot", [10.0, 20.0, 30.0])
        orig_uid = proj.objects[0].uid
        proj = picks.set_properties(proj, 0, intensity=5.76, beam_haze=True)

        class DummyApp:
            def __init__(self, p):
                self.project = p
                self.status_text = _DummyVar()
                self.attach_roster = {"sequence": 1, "players": []}
                self.controller = SimpleNamespace(
                    status=lambda: {"stage": True, "playing": False},
                    toggle_true_pov=lambda enabled=None: {"ok": True},
                )
                self.history_keys = []
                self.dirty = False
                self.busy = False
                self.playing = False

            def _mark_dirty(self):
                self.dirty = True

            def _record_history(self, *_a, **_kw):
                pass

            def _refresh_scene(self):
                pass

            def _refresh_tracks(self, *_a, **_kw):
                pass

            def _refresh_fixed(self):
                pass

            def _submit(self, _label, fn, cb=None):
                res = fn()
                if cb:
                    cb(res)

        app = DummyApp(proj)
        # Switch Spot (local, intensity 5.76) -> Directional (parallel, scaled by 1/(2.4^2) = 1.0)
        ed._scene_set_light_type(app, {"value": 0, "pose": [2.0, 0, 0, 0, 0, 0, 0]}, lambda: None)
        switched = app.project.objects[0]
        self.assertEqual(switched.uid, orig_uid)
        self.assertEqual(switched.light_type, "directional")
        self.assertAlmostEqual(switched.intensity, 1.0, places=3)
        self.assertTrue(switched.beam_haze)

        # Light mount action 262
        ed._scene_sandbox_light_mount(
            app,
            {"value": float(orig_uid), "pose": [4.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            lambda: None,
        )
        self.assertEqual(app.project.objects[0].isolation_mode, "all_heroes")

        # Viewport pick for light isolation targeting a Stage character
        app.project = picks.place_stock_prop(app.project, "models/heroes/atlas/atlas.vmdl_c", [0, 0, 0])
        hero_uid = app.project.objects[1].uid
        code = (
            viewport_pick.INTENT_LIGHT_ISOLATION
            | (viewport_pick.KIND_STAGE_CHARACTER << 8)
            | (2 << 12)
            | ((orig_uid & 0xFFFF) << 16)
        )
        viewport_pick.handle_pick_commit(
            app,
            {"value": float(code), "pose": [float(hero_uid), 0, 0, 0, 0, 0, 0]},
            None,
            lambda: None,
        )
        self.assertEqual(app.project.objects[0].isolation_mode, "specific_hero")
        self.assertEqual(app.project.objects[0].isolation_target_uid, hero_uid)

    def test_mapping_bytes_and_action_ids(self):
        self.assertEqual(native_bridge.MAPPING_BYTES, 2342912)
        self.assertEqual(ew.LAST_ACTION, 271)

    def test_replay_events_cache_progresses_and_killfeed_unpacks_player_tuples(self):
        from types import SimpleNamespace
        from dolly import editor_publication

        calls = []

        class _Bridge:
            def configure_replay_events(self, index):
                calls.append(("events", index))

            def configure_killfeed(self, cfg, **kw):
                calls.append(("killfeed", cfg, kw))

        bridge = _Bridge()
        # First pass: indexing (status=1, 0 players, 0 kills)
        idx1 = SimpleNamespace(
            status=1, kills=(), players=(), player_teams=(), player_heroes=(), player_models=(),
        )
        # Second pass: ready (status=2, 2 players as (pid, name) tuples, parallel player_teams)
        idx2 = SimpleNamespace(
            status=2,
            kills=((500, 7, 9),),
            players=((7, "Alpha"), (9, "Beta")),
            player_teams=(2, 3),
            player_heroes=(1, 2),
        )
        app = SimpleNamespace(
            controller=SimpleNamespace(
                _participant_follow={"name": "Alpha"},
                _follow_target_name="",
            ),
            project=SimpleNamespace(kill_feed=None),
            _selected_follow_hero="",
            _replay_events_cache=None,
            _replay_events_bridge=None,
        )
        # Regression: _publish_cached must transition _replay_events_cache from status=1 to status=2.
        self.assertTrue(
            editor_publication._publish_cached(
                app, bridge, "_replay_events", idx1, bridge.configure_replay_events, idx1
            )
        )
        self.assertEqual(calls[-1][1].status, 1)
        self.assertTrue(
            editor_publication._publish_cached(
                app, bridge, "_replay_events", idx2, bridge.configure_replay_events, idx2
            )
        )
        self.assertEqual(calls[-1][1].status, 2)
        self.assertEqual(len(calls[-1][1].players), 2)
        self.assertEqual(len(calls[-1][1].kills), 1)
        self.assertIs(app._replay_events_cache, idx2)

        # Regression: publish_killfeed must unpack (pid, pname) tuples and resolve followed team by slot.
        self.assertTrue(editor_publication.publish_killfeed(app, bridge=bridge, force=True))
        kf_kw = calls[-1][2]
        self.assertEqual(kf_kw["followed_userid"], 7)
        self.assertEqual(kf_kw["followed_team"], 2)
        self.assertEqual(kf_kw["player_teams"], (2, 3))

    def test_true_pov_preserves_followed_hero_and_toggles_cleanly(self):
        import threading
        from types import SimpleNamespace
        from dolly.game_ui_handoff import GameUiHandoffMixin

        class _FakeCtrl(GameUiHandoffMixin):
            def __init__(self):
                self._op_lock = threading.RLock()
                self._stage_map = None
                self._follow_active = True
                self._participant_follow = {"handle": 222, "name": "Danny"}
                self._game_ui_visible = False
                self._playing = False
                self._follow_settings = None
                self.started_with = []
                self.stopped = 0
                self.flight = 0
                self.requests = []
                self.messages = []

            def _require_demo(self, require_tick=True):
                return {}

            def _native_bridge(self):
                return SimpleNamespace(
                    editor_roster=lambda: {
                        "players": [
                            {"handle": 111, "name": "HeroOne"},
                            {"handle": 222, "name": "Danny"},
                        ]
                    }
                )

            def start_selected_game_follow(self, settings, player, _from_panel=False):
                self.started_with.append(dict(player))
                self._follow_active = True
                self._participant_follow = dict(player)

            def stop_game_follow(self):
                self.stopped += 1
                self._follow_active = False

            def _hide_game_ui(self):
                pass

            def enter_native_flight(self):
                self.flight += 1

            def _message(self, msg):
                self.messages.append(msg)

            def status(self):
                return {"game_follow_active": self._follow_active}

            def _request(self, cmd):
                self.requests.append(cmd)
                return ""

        ctrl = _FakeCtrl()
        # Already following Danny (handle=222): enabling True POV with roster_player=None
        # must NOT switch away to players[0] (handle=111).
        ctrl.toggle_true_pov(enabled=True, roster_player=None)
        self.assertEqual(ctrl.started_with, [])
        self.assertEqual(ctrl._participant_follow["handle"], 222)

        # Toggling OFF stops Follow and returns to free camera.
        ctrl.toggle_true_pov(enabled=False)
        self.assertEqual(ctrl.stopped, 1)
        self.assertEqual(ctrl.flight, 1)

        # Re-enabling True POV with Danny remembered restores Danny (handle=222), not players[0].
        ctrl.toggle_true_pov(enabled=True, roster_player={"handle": 222, "name": "Danny"})
        self.assertEqual(len(ctrl.started_with), 1)
        self.assertEqual(ctrl.started_with[0]["handle"], 222)

        # Stale handle from a previous replay safely falls back to players[0].
        ctrl._follow_active = False
        ctrl.started_with.clear()
        ctrl.toggle_true_pov(enabled=True, roster_player={"handle": 999, "name": "OldReplayHero"})
        self.assertEqual(len(ctrl.started_with), 1)
        self.assertEqual(ctrl.started_with[0]["handle"], 111)


if __name__ == "__main__":
    unittest.main()
