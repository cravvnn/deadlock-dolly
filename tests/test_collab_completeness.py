"""Automated Stage Collab completeness contracts.

Any new field on Project / PlacedObject / WeatherSettings or any new
EditorAction added to editor_wire.py MUST be explicitly classified here and
wired for Stage Collab (shared state, per-player timeline, Viewer guard, or
explicit local-only allowlist) so future Dolly features never silently drift
out of sync in Stage Collab mode.
"""
from __future__ import annotations

import dataclasses
from pathlib import Path
from types import SimpleNamespace
import unittest

from dolly import (
    anim_timeline,
    collab_session as cs,
    collab_wire as cw,
    editor_actions,
    editor_dispatch as ed,
    editor_wire as ew,
    object_model,
    path,
    weather,
)


# Project fields intentionally kept local per user (not synced across a Collab room).
COLLAB_LOCAL_ONLY_PROJECT_FIELDS = frozenset({
    "name",                         # local .json shot filename / title
    "tracks",                       # legacy Replay track channels
    "interpolation",                # local camera path spline mode
    "rotation_mode",                # local camera rotation interpolation mode
    "start_tick",                   # Replay demo start tick (Stage always uses 0)
    "tick_rate",                    # Replay demo tick rate
    "warmup_seconds",               # Replay demo pre-roll
    "setup_values",                 # Replay / local console setup cvars
    "standard_aspect",              # local viewport aspect option
    "lens_interpolation",           # local lens curve mode
    "confetti_enabled",             # Replay/local particle overlay (Viewer-blocked)
    "confetti_spawn_height",        # Replay/local particle overlay (Viewer-blocked)
    "confetti_despawn_on_ground",   # Replay/local particle overlay (Viewer-blocked)
    "particles_preset",             # Replay/local particle overlay (Viewer-blocked)
    "particles_intensity",          # Replay/local particle overlay (Viewer-blocked)
    "anim_audio",                   # local audio file path (never leaked to room)
    "cinema",                       # local camera Look-At / Shake / Rack Focus
})

# Project fields synced per-player under tl:<peer_id>:* (mirrored during True Follow).
COLLAB_TIMELINE_PROJECT_FIELDS = frozenset(cs.TIMELINE_FIELDS)

# Project fields synced across the shared Stage room (scene:*, rig:*, weather:*, atmo:*).
COLLAB_SHARED_PROJECT_FIELDS = frozenset({
    "objects",
    "weather",
})

# Editor actions explicitly allowed for local navigation / viewing (including Viewers).
COLLAB_EXPLICIT_LOCAL_ACTIONS = frozenset({
    # Base flight / camera navigation & playback controls (ACTION_ORDER)
    "play_pause", "play_path", "stop", "previous_view", "next_view",
    "seek_back", "seek_forward", "panel", "game_ui", "flight",
    "move_forward", "move_back", "move_left", "move_right",
    "move_up", "move_down", "move_fast", "move_slow",
    "look_left", "look_right", "look_up", "look_down", "roll_left", "roll_right",
    # Local view / preview / replay-only / cancel / collab actions (EXTRA_ACTIONS)
    "console", "set_speed", "select_view", "set_playback_speed", "set_playback_rate",
    "stop_video", "cancel_renderlock", "attach_preview",
    "seek_shot", "step_replay_ticks", "seek_replay_tick", "focus_replay_player",
    "open_bone_picker", "cancel_bone_picker", "finish_bone_picker",
    "start_game_follow", "stop_game_follow", "set_replay_hud",
    "select_camera", "view_camera", "camera_page", "framing_grid",
    "save_shot", "prepare_cinematic", "select_curve_camera",
    "preview_camera_curve_value", "preview_camera_position_tangents",
    "clear_camera_curve_preview", "level_view", "seek_camera",
    "collab_command",
})


class CollabCompletenessContractTests(unittest.TestCase):
    def test_every_weather_field_syncs_in_collab(self):
        defaults = weather.WeatherSettings()
        non_default = weather.WeatherSettings(
            preset=weather.WEATHER_IDS[1],
            intensity=0.75,
            wind_direction=135.0,
            wind_speed=0.65,
            gusts=0.4,
            coating=0.55,
            height_ceiling=720.0,
            build_up=0.35,
            flake_size=1.4,
            density=0.8,
            hero_wakes=False,
            include_in_effects=False,
            lens_rain=True,
            hero_tracks=False,
            quality="high",
            lens_amount=0.6,
            lens_size=1.25,
            lens_slide=0.5,
            lens_trails=0.45,
            lens_refraction=0.7,
            lens_softness=0.3,
            lens_motion_reaction=0.8,
            wet_ground=0.65,
            fog_color=(0.3, 0.4, 0.5),
            fog_alpha=0.45,
            fog_start=250.0,
            fog_end=4200.0,
            fog_clear_indoors=True,
            sky=weather.SKY_CUSTOM,
            sky_path="sunset_hdr.png",
            sky_yaw=110.0,
            sky_exposure=1.35,
            sky_tint=(0.9, 0.75, 0.6),
        )
        # Verify every field differs from default so the round-trip actually tests it.
        for f in dataclasses.fields(weather.WeatherSettings):
            self.assertNotEqual(
                getattr(non_default, f.name), getattr(defaults, f.name),
                f"Test fixture must set a non-default value for WeatherSettings.{f.name}",
            )
        src = dataclasses.replace(path.Project(), weather=non_default)
        flat = cs.project_to_flat(src)
        rebuilt = cs.apply_flat_changes(path.Project(), flat, flat)
        for f in dataclasses.fields(weather.WeatherSettings):
            if f.name == "sky_path":
                # Custom sky syncs only by basename unless the file exists locally.
                self.assertEqual(flat["atmo:sky_path"], "sunset_hdr.png")
                continue
            self.assertEqual(
                getattr(rebuilt.weather, f.name), getattr(non_default, f.name),
                f"WeatherSettings.{f.name} failed to round-trip through Stage Collab!",
            )

    def test_every_placed_object_field_syncs_in_collab(self):
        from dolly import object_picker as picks

        src = path.Project()
        src = picks.place_stock_prop(src, "models/heroes/atlas/atlas.vmdl_c", [12.0, -34.0, 56.0])
        src = picks.place_stock_prop(src, "models/props_street/citi_crate_01.vmdl_c", [1.0, 2.0, 3.0])
        src = picks.place_light(src, "spot", [100.0, 200.0, 300.0], color=[1.0, 0.85, 0.65])
        hero = dataclasses.replace(
            src.objects[0],
            angles=[1.0, 90.0, -2.0],
            scale=1.25,
            name="Atlas Lead",
            visible=False,
            include_in_players=True,
            cast_shadows=False,
            rig_pose={"controls": {"head_yaw": 18.0}},
        )
        prop = dataclasses.replace(
            src.objects[1],
            angles=[4.0, 5.0, 6.0],
            scale=0.8,
            name="Held Crate",
            attach_uid=hero.uid,
            attach_bone="hand_R",
        )
        light = dataclasses.replace(
            src.objects[2],
            angles=[-35.0, 45.0, 0.0],
            name="Key Spot",
            intensity=8.5,
            radius=480.0,
            inner_cone=18.0,
            outer_cone=42.0,
            softness=0.4,
            soft_y=0.65,
            luminaire_scale=1.8,
            cast_shadows=True,
            include_in_players=False,
            visible=True,
            volumetric_fog=True,
            attach_camera=True,
            natural_falloff=True,
        )
        src = dataclasses.replace(src, objects=[hero, prop, light])
        flat = cs.project_to_flat(src)
        rebuilt = cs.apply_flat_changes(path.Project(), flat, flat)
        by_uid = {o.uid: o for o in rebuilt.objects}
        self.assertEqual(set(by_uid), {hero.uid, prop.uid, light.uid})
        for orig in (hero, prop, light):
            got = by_uid[orig.uid]
            for f in dataclasses.fields(object_model.PlacedObject):
                self.assertEqual(
                    getattr(got, f.name), getattr(orig, f.name),
                    f"PlacedObject.{f.name} (uid={orig.uid}) failed to round-trip through Stage Collab!",
                )

    def test_every_project_field_is_classified_for_collab(self):
        actual = {f.name for f in dataclasses.fields(path.Project)}
        classified = (COLLAB_SHARED_PROJECT_FIELDS | COLLAB_TIMELINE_PROJECT_FIELDS
                      | COLLAB_LOCAL_ONLY_PROJECT_FIELDS)
        missing = sorted(actual - classified)
        stale = sorted(classified - actual)
        self.assertEqual(
            missing, [],
            f"New Project field(s) not wired or classified for Stage Collab: {missing}. "
            "Sync them in dolly/collab_session.py or add them to COLLAB_LOCAL_ONLY_PROJECT_FIELDS.",
        )
        self.assertEqual(stale, [], f"Removed Project field(s) still listed in Collab contract: {stale}")

    def test_every_editor_action_has_an_explicit_collab_policy(self):
        all_actions = list(editor_actions.ACTION_ORDER) + list(ew.EXTRA_ACTIONS)
        self.assertEqual(len(all_actions), ew.LAST_ACTION + 1)
        unclassified = []
        for action in all_actions:
            is_guarded = (
                ed.collab_stage_edit(action)
                or action in ed._COLLAB_CAMERA_ACTIONS
                or action in ed._COLLAB_VIEWER_ONLY_BLOCKED
                or action in ed._COLLAB_LOCAL_ACTIONS
                or action in ed._COLLAB_LOCAL_OPS
                or action in COLLAB_EXPLICIT_LOCAL_ACTIONS
            )
            if not is_guarded:
                unclassified.append(action)
        self.assertEqual(
            unclassified, [],
            f"New EditorAction(s) have no Stage Collab Viewer/sync policy: {unclassified}. "
            "Wire them in dolly/editor_dispatch.py (_collab_guard / collab_stage_edit) "
            "or document them in COLLAB_EXPLICIT_LOCAL_ACTIONS.",
        )

    def test_viewer_blocked_actions_are_refused_for_read_only_viewer(self):
        class ViewerApp:
            def __init__(self):
                self.project = path.Project()
                self.collab_session = SimpleNamespace(
                    connected=True,
                    is_read_only_viewer=lambda: True,
                    mirroring_timeline=False,
                    is_host=False,
                )

        app = ViewerApp()
        for action in sorted(ed._COLLAB_VIEWER_ONLY_BLOCKED | ed._COLLAB_CAMERA_ACTIONS):
            with self.assertRaises(ValueError, msg=f"Read-only Viewer was allowed to run {action!r}"):
                ed._collab_guard(app, action, {"action": action, "value": 1, "pose": [0] * 7})

    def test_empty_and_camera_only_timeline_duration_and_loop_mirror_and_restore(self):
        from test_collab_session import TwoSessionTests

        # Run a live 2-session test covering:
        # 1) Host has camera-only / empty anim_timeline, sets 30s + loop=False in _anim_idle
        # 2) Viewer follows Host -> Viewer's _anim_idle immediately becomes 30s + loop=False
        #    and DLYANM01 packs duration=30.0, loop=False (so a 22s playhead never wraps!)
        # 3) Host toggles loop=True -> Viewer's _anim_idle updates live to loop=True
        # 4) Viewer unfollows -> Viewer's own 15s + loop=True _anim_idle is restored cleanly.
        harness = TwoSessionTests("runTest")
        harness.setUp()
        try:
            harness.connect()
            host, guest = harness.host, harness.guest
            host_app, guest_app = harness.host_app, harness.guest_app
            # Start both peers on empty/camera-only timelines (anim_timeline == {})
            # where Duration and Loop live in app._anim_idle.
            host_app.edit(dataclasses.replace(host_app.project, anim_timeline={}), host)
            guest_app.edit(dataclasses.replace(guest_app.project, anim_timeline={}), guest)
            host_app._anim_idle = {"duration_s": 30.0, "loop": False}
            guest_app._anim_idle = {"duration_s": 15.0, "loop": True}
            host.set_local_playback(playing=True, playhead_s=22.0, loop=False, duration_s=30.0)

            # Poll pushes host's _anim_idle into tl:<host>:meta even with no character tracks.
            harness.pump(
                lambda: cs.owned_timeline(guest._last_flat, host.peer_id).get("anim_meta")
                == {"duration_s": 30.0, "loop": False},
                message="host empty-timeline duration=30s/loop=False never synced to guest",
            )

            guest.follow(host.peer_id)
            self.assertTrue(guest.mirroring_timeline)
            self.assertEqual(guest_app._anim_idle, {"duration_s": 30.0, "loop": False})
            packed = anim_timeline.pack(2, guest_app.project.anim_timeline or guest_app._anim_idle,
                                        playhead=22.0)
            hdr = anim_timeline.HEADER.unpack_from(packed)
            self.assertEqual(hdr[9], 30.0)
            self.assertFalse(bool(hdr[3] & anim_timeline.FLAG_LOOP))
            self.assertEqual(hdr[10], 22.0)

            # Live Loop toggle by the director propagates to the watching viewer.
            host_app._anim_idle = {"duration_s": 30.0, "loop": True}
            host.set_local_playback(playing=True, playhead_s=22.5, loop=True, duration_s=30.0)
            harness.pump(
                lambda: guest_app._anim_idle == {"duration_s": 30.0, "loop": True},
                message="host Loop toggle never reached mirroring viewer",
            )

            # Unfollow restores the viewer's own idle timeline settings cleanly.
            guest.follow(0)
            self.assertFalse(guest.mirroring_timeline)
            self.assertEqual(guest_app._anim_idle, {"duration_s": 15.0, "loop": True})

            # Copy to mine on a camera-only/empty timeline copies duration + loop too.
            guest.copy_peer_timeline(host.peer_id)
            self.assertEqual(guest_app._anim_idle, {"duration_s": 30.0, "loop": True})
        finally:
            harness.tearDown()


if __name__ == "__main__":
    unittest.main()
