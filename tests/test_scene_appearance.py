"""Scene toggles: verified choices, exact off values, retry, fixed-size wire."""
import unittest
from unittest.mock import Mock, patch
from dolly.controller import (
    Controller,
    HEALTHBAR_DRAW_LOCAL_CVAR,
    HEALTHBAR_ENABLED_CVAR,
    HEALTHBAR_HIDE_NAMES_CVAR,
    HEALTHBAR_NAME_MODE_CVAR,
    HEALTHBAR_SCALE_CVARS,
    HEALTHBAR_SCALE_DEFAULTS,
    HEALTHBAR_SWITCH_CVARS,
)
from dolly.editor_wire import CONFIG, pack_config
from core_helpers import FakeConsole


class SceneAppearance(unittest.TestCase):
    def setUp(self):
        self.c = Controller(lambda *args, **kwargs: None)
        self.console = FakeConsole()
        self.c._console = self.console
        self.c._request = lambda command, **kwargs: self.console.request(command)
        self.c._require_quiet_session = Mock()
        self.opacity = {"citadel_camera_fade_viewed_near_opacity": .25,
                        "citadel_camera_fade_other_near_opacity": .625}
        self.console.values.update(self.opacity)

    def test_opacity_exact_restore_failure_retry_and_unreadable_enable(self):
        self.c.near_player_opacity_fix()
        self.assertEqual(self.c._near_opacity_restore, self.opacity)
        self.assertEqual([self.console.values[n] for n in self.opacity], [1, 1])
        self.assertEqual(self.c.status()["scene_appearance_flags"], 4)
        with patch.object(self.c, "_console_cvar", return_value=None):
            with self.assertRaisesRegex(RuntimeError, "remains pending"):
                self.c.near_player_opacity_fix()
        self.assertEqual(self.c._near_opacity_restore, self.opacity)
        self.assertEqual(self.c.status()["scene_appearance_flags"], 4)
        self.c.near_player_opacity_fix()
        self.assertEqual({n: self.console.values[n] for n in self.opacity}, self.opacity)
        self.assertEqual(self.c.status()["scene_appearance_flags"], 0)
        with patch.object(self.c, "_console_cvar", return_value=None):
            before = dict(self.console.values)
            with self.assertRaisesRegex(RuntimeError, "No settings were changed"):
                self.c.near_player_opacity_fix()
            self.assertEqual(self.console.values, before)
        self.assertFalse(self.c._near_opacity_restore)

    def test_glow_and_both_healthbar_backends_publish_confirmed_state(self):
        self.console.values.update({"citadel_boss_glow_disabled": 0,
            "citadel_player_glow_disabled": 0, "citadel_trooper_glow_disabled": 0,
            "r_citadel_glow_health_bars": 1})
        # External game settings must never make a Hide click turn glow on.
        self.console.values["citadel_boss_glow_disabled"] = 1
        self.c.toggle_citadel_glow()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 1)
        self.c.toggle_citadel_glow()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 0)
        for backend in (HEALTHBAR_SCALE_CVARS, HEALTHBAR_SWITCH_CVARS):
            self.console.values.update(dict.fromkeys(backend, 1))
            self.c.toggle_healthbars()
            self.assertEqual(self.c.status()["scene_appearance_flags"], 2)
            self.c.toggle_healthbars()
            self.assertEqual(self.c.status()["scene_appearance_flags"], 0)
            self.assertTrue(all(self.console.values[n] == 1 for n in backend))
            # Already hidden externally: Hide owns the off state; Show actively
            # enables overhead health bars with journaled originals, and hiding
            # again restores the external zero values cleanly.
            self.console.values.update(dict.fromkeys(backend, 0))
            self.c.toggle_healthbars()
            self.assertEqual(self.c.status()["scene_appearance_flags"], 2)
            self.assertTrue(all(self.console.values[n] == 0 for n in backend))
            self.c.toggle_healthbars()
            self.assertEqual(self.c.status()["scene_appearance_flags"], 0)
            self.assertTrue(all(self.console.values[n] > 0 for n in backend))
            self.assertTrue(self.c._healthbar_show_restore)
            self.c.toggle_healthbars()
            self.assertEqual(self.c.status()["scene_appearance_flags"], 2)
            self.assertEqual(self.c._healthbar_show_restore, {})
            self.assertTrue(all(self.console.values[n] == 0 for n in backend))
            self.c._healthbar_restore.clear()
            self.c._healthbars_hidden = False
            for n in backend:
                self.console.values.pop(n)

    def test_failed_healthbar_restore_keeps_the_journal_for_retry(self):
        self.console.values.update(dict.fromkeys(HEALTHBAR_SCALE_CVARS, 1.0))
        self.c.toggle_healthbars()
        journal = dict(self.c._healthbar_restore)
        self.assertTrue(journal)
        with patch.object(self.c, "_console_cvar", return_value=None):
            with self.assertRaisesRegex(RuntimeError, "did not restore " + next(iter(journal))):
                self.c.toggle_healthbars()
        self.assertEqual(self.c._healthbar_restore, journal)
        self.assertEqual(self.c.status()["scene_appearance_flags"], 2)
        self.c.toggle_healthbars()
        self.assertEqual(self.c._healthbar_restore, {})
        self.assertEqual(self.c.status()["scene_appearance_flags"], 0)
        self.assertTrue(all(self.console.values[n] == 1 for n in HEALTHBAR_SCALE_CVARS))

    def test_rejected_healthbar_scale_hide_keeps_no_restore_journal(self):
        self.console.values.update(dict.fromkeys(HEALTHBAR_SCALE_CVARS, 1.0))
        request = self.c._request
        self.c._request = lambda command, **kwargs: (
            "" if command.split()[0] in HEALTHBAR_SCALE_CVARS and command.split()[1:] == ["0"]
            else request(command))
        with self.assertRaisesRegex(RuntimeError, "did not accept"):
            self.c.toggle_healthbars()
        self.assertEqual(self.c._healthbar_restore, {})
        self.c._request = request
        self.c.toggle_healthbars()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 2)
        self.assertTrue(all(self.console.values[n] == 0 for n in HEALTHBAR_SCALE_CVARS))
        self.c.toggle_healthbars()
        self.assertTrue(all(self.console.values[n] == 1 for n in HEALTHBAR_SCALE_CVARS))

    def test_wire_uses_only_previously_reserved_last_byte(self):
        baseline = pack_config(2, 0, 0, {})
        self.assertEqual(len(baseline), 448)
        for flags in range(128):
            data = pack_config(2, 0, 0, {"scene_appearance_flags": flags})
            self.assertEqual(data[:-1], baseline[:-1])
            self.assertEqual(data[-1], flags)
        for flags in (-1, 128, True, 1.5):
            with self.assertRaises(ValueError):
                pack_config(2, 0, 0, {"scene_appearance_flags": flags})

    def test_b01_friendly_trooper_glow_clip_sphere_no_pop_in_and_particle_cleanup(self):
        from dolly.controller import NO_POP_IN_CVARS, REPLAY_CLEANUP_COMMANDS
        self.assertIn("particle_stop_all", REPLAY_CLEANUP_COMMANDS)
        self.console.values.update({
            "citadel_boss_glow_disabled": 0,
            "citadel_player_glow_disabled": 0,
            "citadel_trooper_glow_disabled": 0,
            "citadel_trooper_friendly_glow_disabled": 0,
            "r_citadel_glow_health_bars": 1,
            "r_citadel_clip_sphere_min_opacity": 0.1,
            "sc_fade_distance_scale_override": -1.0,
            "r_size_cull_threshold": 0.8,
            "r_size_cull_threshold_fade": 0.2,
        })
        self.c.toggle_citadel_glow()
        self.assertEqual(self.console.values["citadel_trooper_friendly_glow_disabled"], 1)
        self.c.toggle_citadel_glow()
        self.assertEqual(self.console.values["citadel_trooper_friendly_glow_disabled"], 0)
        self.c.near_player_opacity_fix()
        self.assertEqual(self.console.values["r_citadel_clip_sphere_min_opacity"], 1)
        self.c.near_player_opacity_fix()
        self.assertEqual(self.console.values["r_citadel_clip_sphere_min_opacity"], 0.1)
        self.c.toggle_no_pop_in()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 16)
        for name, target in NO_POP_IN_CVARS.items():
            self.assertEqual(self.console.values[name], target)
        self.c.toggle_no_pop_in()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 0)
        self.assertEqual(self.console.values["sc_fade_distance_scale_override"], -1.0)
        self.assertEqual(self.console.values["r_size_cull_threshold"], 0.8)
        self.assertEqual(self.console.values["r_size_cull_threshold_fade"], 0.2)

    def test_default_scene_appearance_enables_glow_healthbars_and_opacity_and_restores_cleanly(self):
        self.console.values.update({
            "citadel_boss_glow_disabled": 0,
            "citadel_player_glow_disabled": 0,
            "citadel_trooper_glow_disabled": 0,
            "citadel_trooper_friendly_glow_disabled": 0,
            "r_citadel_glow_health_bars": 1,
            **dict.fromkeys(HEALTHBAR_SCALE_CVARS, 1.0),
        })
        self.c._apply_default_scene_appearance()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 7)
        self.assertTrue(self.c._glow_disabled)
        self.assertTrue(self.c._healthbars_hidden)
        self.assertEqual(self.c._near_opacity_restore, self.opacity)
        # Idempotent if called again.
        self.c._apply_default_scene_appearance()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 7)
        # Unchecking each toggle restores exact original values.
        self.c.toggle_citadel_glow()
        self.c.toggle_healthbars()
        self.c.near_player_opacity_fix()
        self.assertEqual(self.c.status()["scene_appearance_flags"], 0)
        self.assertEqual({n: self.console.values[n] for n in self.opacity}, self.opacity)
        self.assertTrue(all(self.console.values[n] == 1.0 for n in HEALTHBAR_SCALE_CVARS))

    def test_overhead_healthbars_and_names_sole_toggle_independent_of_game_hud(self):
        # Game HUD is No HUD (citadel_hud_visible=0), names were hidden (mode=2),
        # hide_names=1, and unit_status_enabled=1 with standard distance scales.
        self.console.values.update({
            "citadel_hud_visible": 0.0,
            HEALTHBAR_ENABLED_CVAR: 1.0,
            HEALTHBAR_SCALE_CVARS[0]: 0.2,
            HEALTHBAR_SCALE_CVARS[1]: 1.0,
            HEALTHBAR_HIDE_NAMES_CVAR: 1.0,
            HEALTHBAR_NAME_MODE_CVAR: 2.0,
        })
        # Hide overhead bars (default clean state): hides unit_status + scales, leaves HUD alone.
        self.c.toggle_healthbars()
        self.assertTrue(self.c._healthbars_hidden)
        self.assertEqual(self.console.values["citadel_hud_visible"], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_ENABLED_CVAR], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[0]], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[1]], 0.0)
        # Toggle SOLELY ON while Game HUD stays No HUD: enables unit_status + scales + player names.
        self.c.toggle_healthbars()
        self.assertFalse(self.c._healthbars_hidden)
        self.assertEqual(self.console.values["citadel_hud_visible"], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_ENABLED_CVAR], 1.0)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[0]], 0.2)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[1]], 1.0)
        self.assertEqual(self.console.values[HEALTHBAR_HIDE_NAMES_CVAR], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_NAME_MODE_CVAR], 0.0)
        self.assertEqual(self.c._healthbar_show_restore, {
            HEALTHBAR_HIDE_NAMES_CVAR: 1.0,
            HEALTHBAR_NAME_MODE_CVAR: 2.0,
        })
        # Toggle OFF again while Game HUD is Spectator HUD (citadel_hud_visible=1):
        # restores name overrides and hides ONLY overhead bars without touching Game HUD.
        self.console.values["citadel_hud_visible"] = 1.0
        self.c.toggle_healthbars()
        self.assertTrue(self.c._healthbars_hidden)
        self.assertEqual(self.console.values["citadel_hud_visible"], 1.0)
        self.assertEqual(self.console.values[HEALTHBAR_ENABLED_CVAR], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_HIDE_NAMES_CVAR], 1.0)
        self.assertEqual(self.console.values[HEALTHBAR_NAME_MODE_CVAR], 2.0)

    def test_stage_overhead_healthbars_clears_photomode_and_restores_on_hide(self):
        self.c._stage_map = "dl_midtown"
        self.console.values.update({
            "citadel_hud_visible": 0.0,
            "citadel_photomode_enabled": 1.0,
            HEALTHBAR_ENABLED_CVAR: 1.0,
            HEALTHBAR_SCALE_CVARS[0]: 0.2,
            HEALTHBAR_SCALE_CVARS[1]: 1.0,
            HEALTHBAR_DRAW_LOCAL_CVAR: 1.0,
        })
        self.c.toggle_healthbars()
        self.assertTrue(self.c._healthbars_hidden)
        # Showing overhead bars in Stage clears photomode while keeping Game HUD hidden
        # and suppressing the hidden local hero's own floating bar.
        self.c.toggle_healthbars()
        self.assertFalse(self.c._healthbars_hidden)
        self.assertEqual(self.console.values["citadel_hud_visible"], 0.0)
        self.assertEqual(self.console.values["citadel_photomode_enabled"], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_DRAW_LOCAL_CVAR], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_ENABLED_CVAR], 1.0)
        # Hiding again restores Stage photomode and draw_local originals cleanly.
        self.c.toggle_healthbars()
        self.assertTrue(self.c._healthbars_hidden)
        self.assertEqual(self.console.values["citadel_photomode_enabled"], 1.0)
        self.assertEqual(self.console.values[HEALTHBAR_DRAW_LOCAL_CVAR], 1.0)

    def test_aux_layer_mode_suppresses_overhead_bars_and_restores_cleanly(self):
        self.console.values.update({
            HEALTHBAR_ENABLED_CVAR: 1.0,
            HEALTHBAR_SCALE_CVARS[0]: 0.2,
            HEALTHBAR_SCALE_CVARS[1]: 1.0,
        })
        self.c.begin_overhead_bars_suppression()
        self.assertEqual(self.console.values[HEALTHBAR_ENABLED_CVAR], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[0]], 0.0)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[1]], 0.0)
        self.c.end_overhead_bars_suppression()
        self.assertEqual(self.console.values[HEALTHBAR_ENABLED_CVAR], 1.0)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[0]], 0.2)
        self.assertEqual(self.console.values[HEALTHBAR_SCALE_CVARS[1]], 1.0)
