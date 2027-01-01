"""Stage mode: the stage:<map> identity, its wire bits, controller hooks and
fixed-step timing, without a game. Replay mode keeps its exact behaviour."""
from __future__ import annotations

from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from core_helpers import FakeConsole
from dolly import editor_wire, object_picker as picks, stage_mode
from dolly.controller import Controller
from dolly.native_bridge import _check_stage_name
from dolly.path import Keyframe, Project
from dolly.video_export import _session_key

NOT_PLAYING = "Error - Not currently playing back a demo."
BEBOP = "models/heroes_staging/bebop/bebop.vmdl_c"
CRATE = "models/props_street/citi_crate_01.vmdl_c"


class StageConsole(FakeConsole):
    """A live map: no replay plays; Stage cvars read back."""

    def __init__(self):
        super().__init__()
        self.demo_output = NOT_PLAYING
        self.values.update(r_drawviewmodel=1.0, snd_mute_losefocus=1.0, host_framerate=0.0,
                           r_wait_on_present=0.0, citadel_trooper_spawn_enabled=1.0,
                           citadel_npc_spawn_enabled=1.0, citadel_neutral_spawn_enabled=1.0,
                           citadel_spawn_practice_bots=1.0, citadel_hud_hide_own_health=0.0,
                           citadel_photomode_enabled=0.0)


class FakeBridge:
    def __init__(self, name="stage:dl_midtown"):
        self.state = "armed"
        self.name = name
        self.calls = []

    def status(self):
        return {"state": self.state, "demo_name": self.name, "frame_count": 10, "phase": 1.0,
                "tick": 0, "paused": False, "message": "", "applied_fov": 90.0, "original_fov": 90.0,
                "applied_pose": [1, 2, 3, 4, 5, 6, 1.0], "original_pose": [1, 2, 3, 4, 5, 6, 1.0]}

    def editor_status(self):
        return {"ready": True, "stage": True, "paused": True, "owner": "panel", "input_mode": "panel"}

    def prepare(self, project, shot_time, speed, hold, session_name):
        self.calls.append(("prepare", float(shot_time), bool(hold), session_name))
        self.state = "armed"
        return self.status()

    def start_flight(self, session_name, owner=None, pose=None, **kwargs):
        self.calls.append(("start_flight", session_name, owner) + ((pose,) if pose is not None else ()))
        self.state = "armed"
        return self.status()

    def configure_editor(self, **kwargs):
        self.calls.append(("configure_editor", kwargs))
        return self.editor_status()

    def hold(self):
        self.calls.append("hold")
        self.state = "armed"

    def release(self):
        self.calls.append("release")
        self.state = "stopped"


def stage_controller(stage="dl_midtown", bridge=None):
    controller = Controller()
    console = StageConsole()
    controller._console = console
    controller._session = SimpleNamespace(process=SimpleNamespace(poll=lambda: None), pid=1234,
                                          session_dir=Path("unused"), owns_console_port=lambda: True,
                                          native=bridge)
    controller._stage_map = stage
    controller._unlocker_pid = 1234
    return controller, console


class StageIdentityTests(unittest.TestCase):
    def test_sentinel_matches_the_native_rule(self):
        for name in ("stage:dl_hideout", "stage:dl_midtown", "stage:a", "stage:" + "a" * 64):
            self.assertTrue(stage_mode.is_stage_session_name(name), name)
        for name in ("", "stage:", "stage", "Stage:dl_hideout", "stage:DL_MIDTOWN",
                     "stage:dl.midtown", "stage:dl_midtown.dem", "stage:../x", "stage:a b",
                     " stage:dl_hideout", "stage:" + "a" * 65, "example.dem", None, 5):
            self.assertFalse(stage_mode.is_stage_session_name(name), name)
        self.assertEqual(stage_mode.stage_session_name("dl_midtown"), "stage:dl_midtown")
        self.assertEqual(stage_mode.stage_map_of("stage:dl_hideout"), "dl_hideout")
        self.assertIsNone(stage_mode.stage_map_of("example.dem"))

    def test_only_the_supported_maps_are_stages(self):
        self.assertEqual(stage_mode.validate_stage_map("dl_hideout"), "dl_hideout")
        self.assertEqual(stage_mode.validate_stage_map("dl_midtown"), "dl_midtown")
        for bad in ("DL_MIDTOWN", "dl_midtown ", "street_test", "", None, "../dl_midtown"):
            with self.assertRaises(ValueError):
                stage_mode.validate_stage_map(bad)

    def test_bridge_refuses_a_malformed_stage_name(self):
        _check_stage_name("stage:dl_midtown")
        _check_stage_name("example.dem")  # Replay names are unchanged.
        for bad in ("stage:", "stage:DL", "stage:a.b", "stage:" + "a" * 65):
            with self.assertRaises(ValueError):
                _check_stage_name(bad)


class StageWireTests(unittest.TestCase):
    def test_stage_bit_rides_in_reserved_bit_28(self):
        baseline = editor_wire.pack_config(2, 0, 0, {"confetti_enabled": True})
        staged = editor_wire.pack_config(2, 0, 0, {"confetti_enabled": True, "stage": True})
        self.assertEqual(len(staged), len(baseline))
        before, after = editor_wire.CONFIG.unpack(baseline), editor_wire.CONFIG.unpack(staged)
        self.assertEqual(after[10], before[10] | 1 << 28)
        self.assertEqual(after[10] & ((1 << 28) - 1), before[10] & ((1 << 28) - 1))
        self.assertEqual([a for i, a in enumerate(after) if i != 10],
                         [b for i, b in enumerate(before) if i != 10])
        with self.assertRaises(ValueError):
            editor_wire.pack_config(2, 0, 0, {"stage": 1})

    def test_stage_fixed_step_fps_rides_in_reserved_bits_29_to_31(self):
        base = {"confetti_enabled": True, "confetti_intensity": 3.0, "stage": True}
        plain = editor_wire.CONFIG.unpack(editor_wire.pack_config(2, 0, 0, base))
        for code, fps in enumerate((0, 30, 60, 120, 300, 600)):
            packed = editor_wire.pack_config(2, 0, 0, dict(base, stage_fixed_step_fps=fps))
            values = editor_wire.CONFIG.unpack(packed)
            self.assertEqual(len(packed), editor_wire.CONFIG.size)
            self.assertEqual(values[10] >> 29, code)
            self.assertEqual(editor_wire.stage_step_fps(values[10]), fps)
            # Particles and the Stage bit are untouched; nothing else moves.
            self.assertEqual(values[10] & ((1 << 29) - 1), plain[10] & ((1 << 29) - 1))
            self.assertEqual([a for i, a in enumerate(values) if i != 10],
                             [b for i, b in enumerate(plain) if i != 10])
        self.assertEqual(editor_wire.stage_step_fps(6 << 29), 0)
        self.assertEqual(editor_wire.stage_step_fps(7 << 29), 0)
        # Replay sessions never carry a Stage rate.
        replay = editor_wire.CONFIG.unpack(editor_wire.pack_config(
            2, 0, 0, {"stage": False, "stage_fixed_step_fps": 60}))
        self.assertEqual(replay[10] >> 28, 0)
        for bad in (45, -1, True, 60.0, "60"):
            with self.assertRaises(ValueError):
                editor_wire.pack_config(2, 0, 0, dict(base, stage_fixed_step_fps=bad))

    def status_bytes(self, flags):
        data = bytearray(editor_wire.STATUS_BYTES)
        editor_wire.HEADER.pack_into(
            data, 0, editor_wire.STATUS_MAGIC, 2, editor_wire.EDITOR_ABI, 2, flags, 0, 0, 0, 0,
            320.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, b"", 0.0, 100, 0, 1)
        return bytes(data)

    def test_status_flag_bit_7_reports_stage(self):
        replay = editor_wire.unpack_status(self.status_bytes(1 | 4 | 16))
        stage = editor_wire.unpack_status(self.status_bytes(1 | 4 | 16 | 128))
        self.assertFalse(replay["stage"])
        self.assertTrue(stage["stage"] and stage["ready"] and stage["paused"])
        with self.assertRaises(ValueError):
            editor_wire.unpack_status(self.status_bytes(1 | 256))


# Plausible live values for every quiet cvar, so restore can be checked.
QUIET_ORIGINALS = {
    "citadel_tick_gold_payout_for_lowest": 60.0,
    "citadel_tick_gold_payout_for_second_lowest": 30.0,
    "citadel_tick_gold_comeback_redirect_payout": 15.0,
    "citadel_tick_gold_start_time": 120.0,
    "citadel_bot_passive_gold_enabled": 1.0,
    "citadel_crate_spawn_enabled": 1.0,
    "citadel_crate_disable_early_spawn": 0.0,
    "citadel_crate_spawn_initial_delay": 120.0,
    "citadel_tick_gold_periods": 4.0,
    "citadel_tick_gold_pulse_per_period": 2.0,
    "citadel_pickup_spawner_enabled": 1.0,
    "citadel_powerup_spawn_enabled": 1.0,
    "citadel_koth_enabled": 1.0,
    "citadel_midboss_initial_spawn_time_override": -1.0,
    "announcer_vo_disable_hero_test": 0.0,
    "announcer_vo_disable_hideout": 0.0,
    "snd_gamevoicevolume": 0.8,
}


class StageControllerTests(unittest.TestCase):
    def test_launch_takes_no_replay(self):
        controller = Controller()
        with self.assertRaises(ValueError):
            controller._launch("game", "x.dem", "netcon", native=True, stage="dl_midtown")
        with self.assertRaises(ValueError):
            controller._launch("game", None, "netcon", native=False, stage="dl_midtown")
        with self.assertRaises(ValueError):
            controller._launch("game", None, "netcon", native=True, stage="street_test")
        session = SimpleNamespace(pid=7, session_dir=Path("s"), process=SimpleNamespace(poll=lambda: None))
        with patch("dolly.controller.launcher.launch", return_value=session) as launch:
            controller._launch("game", None, "netcon", native=True, stage="dl_hideout")
        self.assertIsNone(launch.call_args.args[1])
        self.assertIsNone(controller._demo)
        self.assertEqual(controller._stage_map, "dl_hideout")
        self.assertEqual(controller._session_name(), "stage:dl_hideout")
        self.assertEqual(controller.status()["stage_map"], "dl_hideout")
        self.assertEqual(_session_key(controller), ("stage:", "dl_hideout"))
        # Replay launches clear the stage.
        with patch("dolly.controller.launcher.launch", return_value=session), \
                patch.object(Path, "is_file", return_value=True):
            controller._session = None
            controller._launch("game", "replays/x.dem", "netcon", native=True)
        self.assertIsNone(controller._stage_map)
        self.assertEqual(controller._session_name(), "x.dem")

    def test_stage_identity_requires_no_replay(self):
        controller, console = stage_controller()
        info = controller._require_demo()
        self.assertEqual(info["name"], "stage:dl_midtown")
        self.assertEqual(info["tick"], 0)
        self.assertNotIn("demo_goto", console.requests)
        console.demo_output = None  # A replay is now playing.
        with self.assertRaises(RuntimeError):
            controller._require_session()

    def test_native_identity_is_the_stage_sentinel(self):
        controller, _ = stage_controller()
        controller._require_native_demo({"state": "armed", "demo_name": "stage:dl_midtown"})
        for status in ({"state": "armed", "demo_name": "stage:dl_hideout"},
                       {"state": "armed", "demo_name": "example.dem"},
                       {"state": "fault", "demo_name": "stage:dl_midtown"},
                       {"state": "probe", "demo_name": ""}):
            with self.assertRaises(RuntimeError):
                controller._require_native_demo(status)
        controller._require_native_demo({"state": "probe", "demo_name": ""}, allow_idle=True)
        controller._require_native_demo({"state": "stopped", "demo_name": ""}, allow_idle=True)

    def test_stage_hud_and_npc_journal_restore_on_disconnect(self):
        controller, console = stage_controller()
        controller._stage_npc_preamble()
        controller._apply_stage_hud()
        for name, value in {**stage_mode.NPC_OFF_CVARS, **stage_mode.STAGE_HUD_VALUES}.items():
            self.assertEqual(console.values[name], value, name)
        self.assertIn(stage_mode.NPC_CLEAR_COMMAND, console.requests)
        # The session-long HUD is not undone by an editing Stop / restore.
        self.assertIsNone(controller._restore_game_ui_settings())
        self.assertEqual(console.values["citadel_hud_visible"], 0)
        controller._apply_stage_hud()  # Re-entry keeps the first originals.
        self.assertIsNone(controller._restore_stage_settings())
        self.assertEqual(console.values["citadel_hud_visible"], 1)
        self.assertEqual(console.values["r_drawviewmodel"], 1)
        self.assertEqual(console.values["citadel_trooper_spawn_enabled"], 1)
        self.assertEqual(controller._stage_restore, {})

    def test_stage_npc_preamble_silences_and_restores_passive_souls(self):
        controller, console = stage_controller()
        originals = dict(QUIET_ORIGINALS)
        console.values.update(originals)
        controller._stage_npc_preamble()
        # Every console line stays well below Source 2's 512-byte CCommand limit.
        self.assertTrue(all(len(cmd) < 256 for cmd in console.requests),
                        [len(cmd) for cmd in console.requests])
        for name, quiet in stage_mode.STAGE_QUIET_CVARS.items():
            self.assertEqual(console.values[name], quiet, name)
            self.assertEqual(controller._stage_restore[name], originals[name], name)
        # Re-running the preamble after map load preserves the first originals.
        controller._stage_npc_preamble()
        for name, orig in originals.items():
            self.assertEqual(controller._stage_restore[name], orig, name)
        self.assertIsNone(controller._restore_stage_settings())
        for name, orig in originals.items():
            self.assertEqual(console.values[name], orig, name)
        # Missing quiet cvars on another build are skipped without breaking startup.
        controller2, console2 = stage_controller()
        controller2._stage_npc_preamble()
        for name in stage_mode.STAGE_QUIET_CVARS:
            self.assertNotIn(name, controller2._stage_restore)

    def test_pause_map_events_is_stage_only_and_journaled(self):
        originals = dict(QUIET_ORIGINALS)
        controller, console = stage_controller()
        console.values.update(originals)
        # On by default: the preamble pauses them and the flag publishes bit 3.
        self.assertTrue(controller.stage_map_events_paused())
        controller._stage_npc_preamble()
        self.assertEqual(controller.status()["scene_appearance_flags"] & 8, 8)
        # Off: only the journaled quiet cvars are written back.
        console.requests.clear()
        controller.set_stage_map_events(False)
        for name, original in originals.items():
            self.assertEqual(console.values[name], original, name)
            self.assertNotIn(name, controller._stage_restore)
        sent = " ; ".join(console.requests)
        for command in sent.replace(";", " ").split():
            if command.startswith("citadel_"):
                self.assertIn(command, stage_mode.STAGE_QUIET_CVARS)
        self.assertFalse(controller.stage_map_events_paused())
        self.assertEqual(controller.status()["scene_appearance_flags"] & 8, 0)
        # A later map-entry preamble keeps them running.
        controller._stage_npc_preamble()
        self.assertEqual(console.values["citadel_crate_spawn_enabled"], 1.0)
        # On again: silenced and journaled; disconnect restores the originals.
        controller.set_stage_map_events(True)
        for name, quiet in stage_mode.STAGE_QUIET_CVARS.items():
            self.assertEqual(console.values[name], quiet, name)
            self.assertEqual(controller._stage_restore[name], originals[name], name)
        self.assertIsNone(controller._restore_stage_settings())
        self.assertEqual(console.values["citadel_tick_gold_start_time"], 120.0)
        with self.assertRaises(ValueError):
            controller.set_stage_map_events(1)

    def test_hideout_stage_silences_voice_lines_and_restores_them(self):
        controller, console = stage_controller(stage=stage_mode.HIDEOUT_MAP)
        console.values.update(QUIET_ORIGINALS)
        controller._enter_stage_map(None, None)
        self.assertEqual(controller._startup_evidence["stage"]["map"], stage_mode.HIDEOUT_MAP)
        for name in ("snd_gamevoicevolume", "announcer_vo_disable_hero_test",
                     "announcer_vo_disable_hideout", "citadel_tick_gold_start_time"):
            self.assertEqual(console.values[name], stage_mode.STAGE_QUIET_CVARS[name], name)
            self.assertEqual(controller._stage_restore[name], QUIET_ORIGINALS[name], name)
        self.assertIsNone(controller._restore_stage_settings())
        for name, original in QUIET_ORIGINALS.items():
            self.assertEqual(console.values[name], original, name)

    def test_voice_and_pickup_cvars_are_quiet_and_resume_restores_them(self):
        quiet = stage_mode.STAGE_QUIET_CVARS
        for name, value in {"snd_gamevoicevolume": 0, "announcer_vo_disable_hero_test": 1,
                            "announcer_vo_disable_hideout": 1, "citadel_tick_gold_periods": 0,
                            "citadel_tick_gold_pulse_per_period": 0, "citadel_pickup_spawner_enabled": 0,
                            "citadel_powerup_spawn_enabled": 0, "citadel_koth_enabled": 0,
                            "citadel_midboss_initial_spawn_time_override": 999999}.items():
            self.assertEqual(quiet[name], value, name)
        controller, console = stage_controller()
        console.values.update(QUIET_ORIGINALS)
        controller._stage_silence_economy()
        self.assertEqual(console.values["snd_gamevoicevolume"], 0)
        controller.set_stage_map_events(False)
        self.assertEqual(console.values["snd_gamevoicevolume"], 0.8)
        self.assertEqual(console.values["announcer_vo_disable_hideout"], 0.0)
        self.assertNotIn("snd_gamevoicevolume", controller._stage_restore)

    def test_midtown_silences_again_after_the_hero_spawns(self):
        controller, console = stage_controller()
        calls = []
        original_request = controller._request

        def record_request(command, *args, **kwargs):
            if command == stage_mode.STAGE_SWAP_HERO_COMMAND:
                calls.append(("swap_hero_controller",))
            elif command == stage_mode.POST_SPAWN_NPC_CLEAR_COMMAND:
                calls.append(("post_spawn_npc_clear",))
            return original_request(command, *args, **kwargs)

        bridge = SimpleNamespace(scene_sandbox_status=lambda: {"world_generation": 1},
                                 status=lambda: {"frame_count": 0})
        controller._request = record_request
        controller._stage_npc_preamble = lambda clear=True: calls.append(("preamble", clear))
        controller._stage_silence_economy = lambda: calls.append(("silence",))
        controller._stage_spawn_playable_hero = lambda cancel: calls.append(("hero",)) or stage_mode.STAGE_HERO
        controller._startup_wait = lambda *args, **kwargs: {}
        controller._message = lambda *args, **kwargs: None
        controller._enter_stage_map(bridge, None)
        self.assertLess(calls.index(("hero",)), calls.index(("swap_hero_controller",)))
        self.assertLess(calls.index(("swap_hero_controller",)), calls.index(("silence",)))
        self.assertLess(calls.index(("silence",)), calls.index(("post_spawn_npc_clear",)))

    def test_pause_map_events_never_touches_a_replay(self):
        controller, console = stage_controller()
        controller._stage_map = None  # a Replay session
        console.requests.clear()
        with self.assertRaises(RuntimeError):
            controller.set_stage_map_events(False)
        with self.assertRaises(RuntimeError):
            controller.set_stage_map_events(True)
        self.assertEqual(console.requests, [])
        self.assertFalse(controller.stage_map_events_paused())
        self.assertEqual(controller.status()["scene_appearance_flags"] & 8, 0)

    def test_pause_map_events_action_is_stage_only(self):
        from dolly import editor_dispatch
        self.assertEqual(editor_wire.STAGE_SETTING_ACTIONS, ("set_stage_map_events",))
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-91], "set_stage_map_events")
        header = (Path(__file__).resolve().parents[1] / "native" / "include"
                  / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SetStageMapEvents) == 197", header)
        import test_scene_sandbox_wire as sandbox_cases
        harness = sandbox_cases.DispatchTests()
        app = harness.make_app()
        calls = []
        app.controller._stage_map = None  # a Replay session
        app.controller.set_stage_map_events = lambda paused: calls.append(paused)
        event = sandbox_cases.DispatchTests.event
        with self.assertRaises(ValueError):
            editor_dispatch.dispatch(app, event("set_stage_map_events", 0, None),
                                     bridge=None, publish=lambda: None)
        self.assertEqual(calls, [])
        app.controller._stage_map = "dl_midtown"
        editor_dispatch.dispatch(app, event("set_stage_map_events", 0, None),
                                 bridge=None, publish=lambda: None)
        editor_dispatch.dispatch(app, event("set_stage_map_events", 1, None),
                                 bridge=None, publish=lambda: None)
        self.assertEqual(calls, [False, True])
        for bad in (2, 0.5, True):
            with self.subTest(value=bad), self.assertRaises(ValueError):
                editor_dispatch.dispatch(app, event("set_stage_map_events", bad, None),
                                         bridge=None, publish=lambda: None)

    def test_fixed_step_timing_has_no_replay_timescale(self):
        controller, console = stage_controller()
        console.values["demo_timescale"] = 0.5
        controller.set_export_timing(60, .5)
        self.assertEqual(console.values["host_framerate"], 120)
        self.assertEqual(console.values["r_wait_on_present"], 1)
        self.assertEqual(console.values["snd_mute_losefocus"], 0)
        self.assertFalse(any("demo_timescale" in sent for sent in console.requests))
        controller.suspend_export_timing()
        self.assertEqual(console.values["host_framerate"], 0)
        controller.resume_export_timing()
        self.assertEqual(console.values["host_framerate"], 120)
        controller.clear_export_timing()
        self.assertEqual((console.values["host_framerate"], console.values["r_wait_on_present"],
                          console.values["snd_mute_losefocus"]), (0, 0, 1))
        self.assertFalse(any("demo_timescale" in sent for sent in console.requests))
        self.assertEqual(console.values["demo_timescale"], 0.5)

    def test_fixed_step_timing_publishes_the_stage_clock_rate(self):
        bridge = FakeBridge()
        controller, console = stage_controller(bridge=bridge)

        def published():
            return [c[1]["stage_fixed_step_fps"] for c in bridge.calls
                    if isinstance(c, tuple) and c[0] == "configure_editor"
                    and "stage_fixed_step_fps" in c[1]]

        controller.set_export_timing(60, 1.0)
        self.assertEqual(published(), [60])
        controller.suspend_export_timing()
        self.assertEqual(published(), [60, 0])
        controller.resume_export_timing()
        self.assertEqual(published(), [60, 0, 60])
        controller.clear_export_timing()
        self.assertEqual(published(), [60, 0, 60, 0])
        # Disconnect with export timing active clears it too.
        controller.set_export_timing(120, 1.0)
        controller.disconnect()
        self.assertEqual(published(), [60, 0, 60, 0, 120, 0])

    def test_replay_fixed_step_timing_does_not_publish_a_stage_rate(self):
        bridge = FakeBridge("example.dem")
        controller, console = stage_controller(stage=None, bridge=bridge)
        controller._demo = Path("/chosen/example.dem")
        console.demo_output = None
        controller.set_export_timing(60, 1.0)
        controller.clear_export_timing()
        self.assertFalse(any(isinstance(c, tuple) and c[0] == "configure_editor"
                             and "stage_fixed_step_fps" in c[1] for c in bridge.calls))

    def test_replay_fixed_step_timing_is_unchanged(self):
        controller, console = stage_controller(stage=None)
        controller._demo = Path("/chosen/example.dem")
        console.demo_output = None
        console.values.update(host_framerate=90, r_wait_on_present=0)
        controller.set_export_timing(60, .5)
        self.assertEqual(console.values["demo_timescale"], .5)
        self.assertEqual(console.values["snd_mute_losefocus"], 0)
        controller.clear_export_timing()
        self.assertEqual((console.values["host_framerate"], console.values["r_wait_on_present"],
                          console.values["snd_mute_losefocus"]), (90, 0, 1))

    def test_stage_probe_needs_no_replay_controls(self):
        bridge = FakeBridge()
        bridge.state = "probe"
        controller, console = stage_controller(bridge=bridge)
        result = controller._probe()
        self.assertEqual(result["stage"], "dl_midtown")
        self.assertTrue(all(result["capabilities"][name] for name in
                            ("spec_goto", "cl_citadel_forceangles", "host_framerate")))
        self.assertFalse(any(name.startswith("demo_") for name in result["capabilities"]))
        controller._require_probe()

    def test_stage_handoff_holds_the_final_view(self):
        bridge = FakeBridge()
        bridge.state = "playing"
        controller, console = stage_controller(bridge=bridge)
        controller._native_active = True
        controller._handoff_native_camera(allow_hold=False)
        self.assertEqual(bridge.calls, ["hold"])
        self.assertTrue(controller._native_active)
        self.assertNotIn("demo_pause", console.requests)
        self.assertEqual(controller._native_handoff_details["method"], "stage_hold")
        bridge.name = "example.dem"  # The stage was lost: release, never reposition.
        controller._handoff_native_camera()
        self.assertEqual(bridge.calls[-1], "release")
        self.assertFalse(controller._native_active)

    def test_prepared_take_binds_the_stage_identity(self):
        controller, _ = stage_controller()
        controller._recorder_active = lambda: True
        controller._wait_for_recorder_ready = lambda: {"state": "recording"}
        controller._recording_replay = (controller._session, "stage:dl_midtown", 0)
        self.assertIsNone(controller._prepare_native_shot_replay(Project(), 0))
        self.assertIsNone(controller._recording_replay)
        with self.assertRaises(RuntimeError):
            controller._prepare_native_shot_replay(Project(), 0)
        controller._recording_replay = (controller._session, "stage:dl_hideout", 0)
        with self.assertRaises(RuntimeError):
            controller._prepare_native_shot_replay(Project(), 0)

    def test_finish_playback_sends_no_replay_pause(self):
        controller, console = stage_controller()
        self.assertIsNone(controller._finish_playback())
        self.assertNotIn("demo_pause", console.requests)

    def test_reconstructed_audio_is_refused_on_a_stage(self):
        from dolly.clip_audio import ClipAudioCapture
        controller, _ = stage_controller()
        with self.assertRaises(RuntimeError):
            ClipAudioCapture(Path("take.mp4"), game_audio=True, reconstructed=True, bridge=None,
                             game=Path("a/b/c/d/deadlock.exe"), game_pid=1, controller=controller)

    def test_stage_capture_seek_select_and_dof_preview_work_without_demo_pause(self):
        bridge = FakeBridge()
        controller, console = stage_controller(bridge=bridge)
        controller._probe()
        controller._native_active = True
        controller._native_manual = True
        bridge.calls.clear()
        console.requests.clear()
        # Desktop capture + in-game snapshot capture (pause=True and pause=False).
        sampled = controller._sample_paused_native_view()
        self.assertEqual((sampled["tick"], sampled["paused"]), (0, True))
        for pause in (True, False):
            key, tick = controller.capture_native_snapshot(sampled, time=1.5, pause=pause)
            self.assertEqual((key.time, tick), (1.5, 0))
        # Path seek (Play cinematic, SeekCamera, Seek here), saved camera select, and live DOF preview.
        project = Project(name="Stage", keyframes=[
            Keyframe(time=0.0, x=1, y=2, z=3, pitch=4, yaw=5, roll=6, aspect_ratio=1.0),
            Keyframe(time=2.0, x=10, y=20, z=30, pitch=4, yaw=5, roll=6, aspect_ratio=1.0),
        ])
        controller.seek(project, 1.0)
        controller.select_paused_camera(project, 0.5)
        controller.preview_native_effects(project, 0.5)
        self.assertFalse(any("demo_pause" in sent or "demo_gototick" in sent for sent in console.requests))
        prepare_sessions = [c[3] for c in bridge.calls if isinstance(c, tuple) and c[0] == "prepare"]
        self.assertEqual(prepare_sessions, ["stage:dl_midtown"] * 3)

    def test_stage_guards_refuse_replay_only_controller_actions(self):
        bridge = FakeBridge()
        controller, _ = stage_controller(bridge=bridge)
        controller._native_active = True
        with self.assertRaises(RuntimeError):
            controller.load_replay()
        self.assertEqual(bridge.calls, [])  # Did not stop/release the live stage camera.
        with self.assertRaises(RuntimeError):
            controller.toggle_replay()
        with self.assertRaises(RuntimeError):
            controller.step_replay_ticks(5)
        with self.assertRaises(RuntimeError):
            controller.prepare_pov_recording(Project(name="POV", keyframes=[
                Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
                Keyframe(time=1.0, x=1, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
            ]))

    def test_stage_disconnect_restores_export_timing_and_probe_emits_stage_ready(self):
        bridge = FakeBridge()
        bridge.state = "probe"
        controller, console = stage_controller(bridge=bridge)
        controller._probe()
        self.assertEqual(controller.status().get("startup_stage"), "stage_ready")
        controller.set_export_timing(60, 0.5)
        self.assertEqual(console.values["snd_mute_losefocus"], 0)
        self.assertEqual(console.values["host_framerate"], 120)
        controller.disconnect()
        self.assertEqual(console.values["snd_mute_losefocus"], 1)
        self.assertEqual(console.values["host_framerate"], 0)
        self.assertFalse(any("demo_timescale" in sent for sent in console.requests))


class MidtownBridge(FakeBridge):
    """A bridge whose world reloads after ``map``; frames keep advancing."""

    def __init__(self, name="stage:dl_midtown"):
        super().__init__(name)
        self.state = "probe"
        self.generation = 1
        self.frames = 10

    def status(self):
        self.frames += 100
        return dict(super().status(), frame_count=self.frames)

    def scene_sandbox_status(self):
        return {"world_generation": self.generation, "world_ready": True}


class StageConsoleWithMap(StageConsole):
    """Midtown as the game behaves: a fresh map has no team and no hero, and
    ``selecthero`` only spawns a hero once ``changeteam`` joined a team."""

    def __init__(self, bridge):
        super().__init__()
        self.bridge = bridge
        self.team = 0
        self.hero = None  # No player entity until a team is joined.
        self.npc_values_at_map = None

    def request(self, command, *args, **kwargs):
        if command.startswith("map ") and self.bridge is not None:
            self.bridge.generation += 1
            self.team, self.hero = 0, None
            self.npc_values_at_map = {name: self.values.get(name) for name in stage_mode.NPC_OFF_CVARS}
        return super().request(command, *args, **kwargs)

    def _request_item(self, command):
        if command.startswith("changeteam "):
            self.team = int(command.split()[1])
            self.hero = self.hero or ""
            return ""
        if command.startswith("selecthero "):
            if self.team:
                self.hero = command.split()[1]
            return ""
        if command == "ent_find player":
            rows = ([f"   'player' : '{self.hero}' (entindex 2252) "] if self.hero is not None else [])
            rows.append("   'citadel_player_controller' : '' (entindex 1) ")
            return ("Searching for entities with class/target name containing substrings: \"player\"\n"
                    + "\n".join(rows) + f"\nFound {len(rows)} matches.")
        return super()._request_item(command)


def startup_controller(stage, bridge_cls=None):
    bridge = (bridge_cls or MidtownBridge)("stage:" + stage)
    controller, _ = stage_controller(stage=stage, bridge=bridge)
    console = StageConsoleWithMap(bridge)
    controller._console = console
    controller._stage_map = None  # start_stage chooses the map.

    def startup_wait(check, label, cancel_event, timeout=120):
        for _ in range(20):
            result = check()
            if result is not None:
                return result
        raise AssertionError("Startup wait never settled: " + label)

    def launch(*args, stage=None, **kwargs):
        controller._stage_map = stage

    patches = [patch.object(controller, name, value) for name, value in (
        ("_refuse_second_launch", lambda: None), ("launch", launch),
        ("connect", lambda: {"connected": True}), ("_startup_wait", startup_wait),
        ("_automatic_hideout_check", lambda frame: {"ready": True}),
        ("initialize_unlocker", lambda: None), ("_wait_dashboard_preload", lambda *a: None),
        ("_record_native_renderer", lambda: None))]
    for active in patches:
        active.start()
    return controller, console, bridge, patches


class StagePlayableHeroTests(unittest.TestCase):
    """Stage starts on a playable hero; F8 / F9 / F10 enter the Native Camera
    and Play hero returns to walking, with the NPC journal kept throughout."""

    def start(self, stage):
        controller, console, bridge, patches = startup_controller(stage)
        self.addCleanup(lambda: [active.stop() for active in patches])
        controller.start_stage("game", stage)
        return controller, console, bridge

    def owners(self, bridge):
        return [c[1]["owner"] for c in bridge.calls
                if isinstance(c, tuple) and c[0] == "configure_editor" and "owner" in c[1]]

    def assert_playable(self, controller, console, bridge):
        self.assertTrue(controller._game_ui_visible)
        self.assertFalse(controller._native_active or controller._native_manual)
        self.assertEqual(self.owners(bridge)[-1], "game_ui")
        self.assertFalse(any(c[0] == "start_flight" for c in bridge.calls if isinstance(c, tuple)))
        self.assertFalse(any(sent.startswith(("citadel_spectator_mode 1", "spec_goto "))
                             for sent in console.requests))
        # The normal HUD stays: Stage HUD hiding is never applied at startup.
        self.assertEqual(console.values["citadel_hud_visible"], 1)
        self.assertEqual(console.values["r_drawviewmodel"], 1)
        self.assertNotIn("hud_free_cursor 1", " ; ".join(console.requests))
        for name, value in stage_mode.NPC_OFF_CVARS.items():
            self.assertEqual(console.values[name], value, name)

    def test_midtown_starts_on_a_playable_hero_with_swap_hero(self):
        controller, console, bridge = self.start("dl_midtown")
        self.assert_playable(controller, console, bridge)
        self.assertEqual(stage_mode.STAGE_TEAM_COMMAND, "changeteam 2")
        self.assertEqual(stage_mode.STAGE_SELECT_HERO_COMMAND, "selecthero hero_atlas")
        self.assertEqual(stage_mode.NPC_CLEAR_COMMAND,
                         "citadel_destroy_all_npcs; citadel_force_kill troopers")
        loaded = console.requests.index("map dl_midtown")
        team = console.requests.index("changeteam 2")
        select = console.requests.index(stage_mode.STAGE_SELECT_HERO_COMMAND)
        swap = console.requests.index("spawn_hero_testing_controller")
        clear = console.requests.index(stage_mode.NPC_CLEAR_COMMAND)
        # Spawning is off before the match world exists ...
        self.assertEqual(console.npc_values_at_map, dict(stage_mode.NPC_OFF_CVARS))
        # ... then the live-NPC clear while no team can earn its rewards, then
        # team, hero and Esc -> SWAP HERO, in order.
        self.assertLess(loaded, clear)
        self.assertLess(clear, team)
        self.assertLess(team, select)
        self.assertLess(select, swap)
        self.assertEqual((console.team, console.hero), (2, "hero_atlas"))
        evidence = controller._startup_evidence["stage"]
        self.assertEqual((evidence["hero"], evidence["team"], evidence["hero_spawned"]),
                         ("hero_atlas", 2, True))
        configured = [c[1] for c in bridge.calls if isinstance(c, tuple) and c[0] == "configure_editor"]
        self.assertIn({"enabled": True, "stage": True, "owner": "game_ui"}, configured)
        self.assertEqual(controller.status()["message"], stage_mode.STAGE_READY_MESSAGE)
        self.assertEqual(controller.status()["startup_stage"], "editing_ready")
        # Spawn switches keep the user's originals for disconnect, journaled once.
        self.assertEqual({name: controller._stage_restore[name] for name in stage_mode.NPC_OFF_CVARS},
                         dict.fromkeys(stage_mode.NPC_OFF_CVARS, 1.0))
        self.assertIsNone(controller._restore_stage_settings())
        for name in stage_mode.NPC_OFF_CVARS:
            self.assertEqual(console.values[name], 1, name)

    def test_selecthero_without_a_team_spawns_no_hero(self):
        # The Stage 27 failure: selecthero on a fresh Midtown is a no-op.
        console = StageConsoleWithMap(None)
        console.request("selecthero hero_atlas")
        self.assertIsNone(console.hero)
        console.request("changeteam 2")
        console.request("selecthero hero_atlas")
        self.assertEqual(console.hero, "hero_atlas")

    def test_midtown_hero_that_never_spawns_is_reported_not_fatal(self):
        controller, console, bridge, patches = startup_controller("dl_midtown")
        self.addCleanup(lambda: [active.stop() for active in patches])
        original = console._request_item

        def no_team(command):
            if command.startswith("changeteam "):
                return ""
            return original(command)

        console._request_item = no_team
        clock = iter(range(0, 10_000, 5))
        with patch.object(stage_mode.time, "sleep", lambda seconds: None), \
                patch.object(stage_mode.time, "monotonic", lambda: float(next(clock))), \
                self.assertLogs("dolly", "WARNING") as logged:
            controller.start_stage("game", "dl_midtown")
        self.assertIn("did not spawn", "\n".join(logged.output))
        self.assertFalse(controller._startup_evidence["stage"]["hero_spawned"])
        self.assertIn(stage_mode.STAGE_SELECT_HERO_COMMAND, console.requests)
        self.assertIn(stage_mode.NPC_CLEAR_COMMAND, console.requests)

    def test_hideout_starts_on_its_playable_hero(self):
        controller, console, bridge = self.start("dl_hideout")
        # The Hideout is not reloaded and already has its own hero.
        self.assertFalse(any(sent.startswith(("map ", "selecthero")) for sent in console.requests))
        self.assertTrue(controller._game_ui_visible)
        self.assertFalse(controller._native_active or controller._native_manual)
        self.assertEqual(self.owners(bridge)[-1], "game_ui")
        self.assertEqual(console.values["citadel_hud_visible"], 1)
        self.assertEqual(console.values["r_drawviewmodel"], 1)
        self.assertFalse(any(c[0] == "start_flight" for c in bridge.calls if isinstance(c, tuple)))

    def test_f9_and_f10_enter_native_camera_and_play_hero_returns(self):
        controller, console, bridge = self.start("dl_midtown")
        bridge.state = "armed"
        for enter in (lambda: controller.toggle_game_ui(False),        # F8 / F9 from walking
                      lambda: controller.enter_native_flight()):       # F10 from walking
            bridge.calls.clear()
            enter()
            flights = [c for c in bridge.calls if isinstance(c, tuple) and c[0] == "start_flight"]
            # Seeded from the rendered view (no pose) under the stage identity.
            self.assertEqual(flights, [("start_flight", "stage:dl_midtown", None)])
            self.assertTrue(controller._native_active and controller._native_manual)
            self.assertFalse(controller._game_ui_visible)
            for name, value in stage_mode.STAGE_HUD_VALUES.items():
                self.assertEqual(console.values[name], value, name)
            # Play hero (F9 from the camera, or a failed arm's recovery).
            console.requests.clear()
            bridge.calls.clear()
            controller.toggle_game_ui(True)
            self.assertIn("release", bridge.calls)
            self.assertEqual(self.owners(bridge)[0], "game_ui")
            self.assertFalse(controller._native_active or controller._native_manual)
            self.assertTrue(controller._game_ui_visible)
            self.assertEqual((console.values["citadel_hud_visible"], console.values["hud_free_cursor"],
                              console.values["r_drawviewmodel"]), (1, 0, 1))
            self.assertEqual(console.values["citadel_hide_replay_hud"], 0)  # Its original.
            # The own health bar shows again for walking (its original), and
            # photo mode is off so the hero's own particles draw again.
            self.assertEqual(console.values["citadel_hud_hide_own_health"], 0)
            self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 0)
            for name, value in stage_mode.NPC_OFF_CVARS.items():
                self.assertEqual(console.values[name], value, name)
            self.assertFalse(any("spec_target" in sent or "citadel_spectator_mode" in sent
                                 for sent in console.requests))
            bridge.state = "armed"
        # Toggling back and forth keeps the first originals for disconnect.
        controller.disconnect()
        self.assertEqual(controller._stage_restore, {})
        for name in stage_mode.NPC_OFF_CVARS:
            self.assertEqual(console.values[name], 1, name)
        self.assertEqual((console.values["citadel_hud_visible"], console.values["r_drawviewmodel"],
                          console.values["citadel_hide_replay_hud"]), (1, 1, 0))
        self.assertEqual(console.values["citadel_hud_hide_own_health"], 0)
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 0)

    def test_play_hero_skips_replay_spectator_and_health_checks(self):
        bridge = FakeBridge()
        bridge.editor_status = lambda: {"enabled": True, "stage": True, "owner": "game_ui"}
        controller, console = stage_controller(bridge=bridge)
        controller._probe()
        controller._native_active = controller._native_manual = True
        controller._stage_npc_preamble()
        controller._apply_stage_hud()
        for name in ("_restore_spectator_view", "_restore_spectator_hero",
                     "_safe_health_hud_values", "_require_own_health_hud"):
            setattr(controller, name, lambda *a, **k: self.fail("Replay-only handoff ran in Stage"))
        controller.toggle_game_ui(True)
        self.assertEqual((console.values["citadel_hud_visible"], console.values["hud_free_cursor"],
                          console.values["r_drawviewmodel"]), (1, 0, 1))
        for name, value in stage_mode.NPC_OFF_CVARS.items():
            self.assertEqual(console.values[name], value, name)
        # Stop while walking keeps the game's input.
        controller.stop()
        self.assertEqual(controller._native_bridge().calls[-1], ("configure_editor", {"owner": "game_ui"}))
        # With no Native Camera ever entered, disconnect still restores NPCs.
        fresh, fresh_console = stage_controller()
        fresh._stage_npc_preamble()
        self.assertIsNone(fresh._restore_stage_settings())
        self.assertEqual(fresh_console.values["citadel_trooper_spawn_enabled"], 1)

    def test_shot_started_while_walking_hides_the_playable_hud(self):
        controller, console = stage_controller()
        controller._game_ui_visible = True
        controller._stage_enter_camera_view()
        self.assertFalse(controller._game_ui_visible)
        for name, value in stage_mode.STAGE_HUD_VALUES.items():
            self.assertEqual(console.values[name], value, name)
        console.requests.clear()
        controller._stage_enter_camera_view()  # Already in the camera view: no writes.
        self.assertEqual(console.requests, [])

    def test_replay_game_ui_return_is_unchanged(self):
        source = Path(stage_mode.__file__).with_name("game_ui_handoff.py").read_text(encoding="utf-8")
        self.assertIn('values = {"citadel_hud_visible": 1, "citadel_hide_replay_hud": 1, "hud_free_cursor": 1}',
                      source)
        self.assertIn("if enabled and self._stage_map:", source)

    def test_native_play_hero_label_and_in_game_shortcuts(self):
        native = Path(stage_mode.__file__).resolve().parents[1] / "native"
        rail = (native / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        header = (native / "include" / "dolly_stage.hpp").read_text(encoding="utf-8")
        editor = (native / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn('return stage ? "Play hero" : "Heroes / game UI";', header)
        # Stage mode exposes Fly camera | Play hero with the user's F9 shortcut chip;
        # Replay mode omits F9 and uses Follow's Game HUD choice boxes instead.
        self.assertIn('const char* mode_labels[2]{"Fly camera", "Play hero"};', rail)
        self.assertIn("EditorAction::GameUI", rail)
        self.assertIn('const auto f9_key = binding(EditorAction::GameUI, "F9");', rail)
        self.assertIn("k::ShortcutChip(f9_key.c_str(), f9_w);", rail)
        self.assertIn("owner == EditorOwner::GameUI && !in_game_shortcut(i)", editor)
        self.assertIn("owner == EditorOwner::Disabled && !in_game_shortcut(i)", editor)
        self.assertIn("(state.paused || state.stage) && !state.manual_active", editor)


class RecordingBridge(MidtownBridge):
    """A Midtown bridge with the native recorder's start / stop / status."""

    def __init__(self, name="stage:dl_midtown"):
        super().__init__(name)
        self.video = {"state": "idle", "ack": 0}
        self.videos = []

    def video_status(self):
        return dict(self.video, width=1280, height=720, fps=60)

    def start_video(self, path, **options):
        self.videos.append((path, options))
        self.video.update(state="recording", ack=self.video["ack"] + 1)

    def stop_video(self, *, cancel=False):
        self.video.update(state="cancelled" if cancel else "completed", ack=self.video["ack"] + 1)


class RecordedWaits:
    """A stop event whose waits are recorded instead of slept."""

    def __init__(self):
        self.waits = []
        self._set = False

    def wait(self, timeout=None):
        self.waits.append(timeout)
        return self._set

    def set(self):
        self._set = True

    def clear(self):
        self._set = False

    def is_set(self):
        return self._set


class StageParticleTests(unittest.TestCase):
    def test_photomode_hides_the_hero_particles_and_play_hero_restores_them(self):
        controller, console = stage_controller()
        self.assertEqual(stage_mode.STAGE_HUD_VALUES[stage_mode.STAGE_PHOTOMODE], 1)
        self.assertIn(stage_mode.STAGE_PHOTOMODE, stage_mode.STAGE_PLAY_RESTORED)
        controller._apply_stage_hud()
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 1)
        self.assertIsNotNone(controller._stage_particles_hidden_at)
        # Re-applying while photo mode is already on does not restart the fade.
        controller._stage_particles_hidden_at = first = 5.0
        controller._apply_stage_hud()
        self.assertEqual(controller._stage_particles_hidden_at, first)
        self.assertEqual(controller._stage_restore[stage_mode.STAGE_PHOTOMODE], 0)
        controller._apply_stage_play_hud()
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 0)
        controller._apply_stage_hud()
        self.assertIsNone(controller._restore_stage_settings())
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 0)

    def test_a_user_who_already_uses_photo_mode_keeps_it(self):
        controller, console = stage_controller()
        console.values[stage_mode.STAGE_PHOTOMODE] = 1.0
        controller._apply_stage_hud()
        self.assertIsNone(getattr(controller, "_stage_particles_hidden_at", None))
        controller._apply_stage_play_hud()
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 1)

    def test_settle_waits_only_for_the_rest_of_the_fade(self):
        controller, _ = stage_controller()
        controller._stop_event = waits = RecordedWaits()
        self.assertEqual(controller._stage_wait_particles_settled(), 0.0)
        with patch.object(stage_mode.time, "monotonic", return_value=100.0):
            controller._stage_particles_hidden_at = 99.0
            self.assertAlmostEqual(controller._stage_wait_particles_settled(),
                                   stage_mode.STAGE_PARTICLE_SETTLE_S - 1.0)
            controller._stage_particles_hidden_at = 90.0
            self.assertEqual(controller._stage_wait_particles_settled(), 0.0)
        self.assertEqual(len(waits.waits), 1)
        self.assertAlmostEqual(waits.waits[0], stage_mode.STAGE_PARTICLE_SETTLE_S - 1.0)


class StageVideoExportTests(unittest.TestCase):
    """VideoExport on a Stage project: no replay tick, start from either view."""

    REPLAY_ONLY = ("demo_pause", "demo_resume", "demo_goto", "demo_gototick", "demo_timescale",
                   "playdemo")

    def take(self, root, *, from_camera):
        from dolly.video_export import VideoExport, VideoOptions, recording_ready
        controller, console, bridge, patches = startup_controller("dl_midtown", RecordingBridge)
        self.addCleanup(lambda: [active.stop() for active in patches])
        controller.start_stage("game", "dl_midtown")
        bridge.state = "armed"
        controller._stop_event = waits = RecordedWaits()
        if from_camera:
            controller.enter_native_flight()
            controller._stage_particles_hidden_at -= 60  # Long settled.
        # Play hero keeps the session ready for recording.
        real = Controller.status(controller)
        self.assertEqual(real["startup_stage"], "editing_ready")
        self.assertEqual(real["game_ui_visible"], not from_camera)
        # A Stage shot has no replay tick: start_tick stays at its default.
        project = Project(name="Stage", keyframes=[Keyframe(0, 0, 0, 100, 0, 90, 0),
                                                   Keyframe(1, 100, 50, 120, 5, 80, 0),
                                                   Keyframe(2, 200, 0, 100, 0, 70, 0)])
        self.assertEqual(project.start_tick, 0)
        self.assertTrue(recording_ready(dict(real, connected=True, camera_backend="native")))
        console.values["mat_viewportscale"] = 1.0
        bridge.calls.clear()
        console.requests.clear()
        events = []
        options = VideoOptions(root / "take.mp4", fps=60, codec="h264_nvenc",
                               ffmpeg_path=root / "ffmpeg.exe", fixed_step=True, depth=True,
                               depth_exr=True, camera_track=True, bundle_audio=True)

        def ready_status():
            return dict(Controller.status(controller), connected=True, camera_backend="native")

        with patch.object(controller, "status", ready_status), \
                patch("dolly.video_export.resolve_ffmpeg", lambda configured: root / "ffmpeg.exe"), \
                patch("dolly.video_export.ffmpeg_encoder_names", lambda ffmpeg: None):
            export = VideoExport(controller)
            status = export.start(options, project=project, before_record=lambda: events.append("movie"))
            self.assertEqual(status["state"], "recording")
            self.assertEqual(events, ["movie"])
            (path, native), = bridge.videos
            self.assertEqual(Path(path), root / "take" / "take.mp4")
            for key in ("fixed_step", "depth", "depth_exr", "camera_track", "shot_only"):
                self.assertIs(native[key], True, key)
            self.assertEqual(native["fps"], 60)
            # The camera opened on the shot's first key under the stage identity.
            flights = [c for c in bridge.calls if isinstance(c, tuple) and c[0] == "start_flight"]
            first = project.evaluate(0)
            self.assertEqual(flights[-1][1], "stage:dl_midtown")
            self.assertEqual(tuple(flights[-1][3][:5]),
                             tuple(first[k] for k in ("x", "y", "z", "pitch", "yaw")))
            self.assertFalse(controller._game_ui_visible)
            for name, value in stage_mode.STAGE_HUD_VALUES.items():
                self.assertEqual(console.values[name], value, name)
            # Fixed-step timing drives the stage clock; no replay timescale.
            self.assertEqual(console.values["host_framerate"], 60)
            self.assertIn(("configure_editor", {"stage_fixed_step_fps": 60}), bridge.calls)
            self.assertEqual(controller._recording_replay, (controller._session, "stage:dl_midtown", 0))
            # The prepared shot is consumed by Play, then the take finishes.
            controller._wait_for_recorder_ready = lambda: {"state": "recording"}
            self.assertIsNone(controller._prepare_native_shot_replay(project, 0))
            final = export.stop()
        self.assertEqual(final["state"], "completed")
        self.assertFalse(export.finish_pending)
        self.assertIsNone(controller._export_timing)
        self.assertIsNone(controller._export_resolution)
        self.assertEqual(console.values["mat_viewportscale"], 1)
        self.assertEqual(console.values["host_framerate"], 0)
        self.assertIn(("configure_editor", {"stage_fixed_step_fps": 0}), bridge.calls)
        sent = " ; ".join(console.requests)
        for command in self.REPLAY_ONLY:
            self.assertNotIn(command, sent)
        # Play hero after the export brings the walking hero and its particles back.
        controller.toggle_game_ui(True)
        self.assertTrue(controller._game_ui_visible)
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 0)
        self.assertEqual(console.values["citadel_hud_visible"], 1)
        return waits.waits

    def test_multipass_take_started_while_playing_the_hero(self):
        import tempfile
        with tempfile.TemporaryDirectory() as root:
            waits = self.take(Path(root), from_camera=False)
        # Photo mode turned on as the take opened the camera: wait out the fade.
        self.assertEqual(len(waits), 1)
        self.assertGreater(waits[0], stage_mode.STAGE_PARTICLE_SETTLE_S - 1.0)

    def test_multipass_take_started_in_the_native_camera(self):
        import tempfile
        with tempfile.TemporaryDirectory() as root:
            waits = self.take(Path(root), from_camera=True)
        self.assertEqual(waits, [])

    def test_seek_and_select_camera_from_play_hero_hide_hud_and_switch_owner(self):
        bridge = FakeBridge()
        controller, console = stage_controller("dl_midtown", bridge)
        controller.probe()
        controller._game_ui_visible = True
        project = Project(name="Stage", keyframes=[Keyframe(0, 0, 0, 100, 0, 90, 0),
                                                   Keyframe(2, 200, 0, 100, 0, 70, 0)])
        controller.select_paused_camera(project, 0.0)
        self.assertFalse(controller._game_ui_visible)
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 1)
        self.assertEqual(console.values["citadel_hud_visible"], 0)
        self.assertIn(("configure_editor", {"owner": "panel"}), bridge.calls)
        controller.toggle_game_ui(True)
        self.assertTrue(controller._game_ui_visible)
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 0)
        bridge.calls.clear()
        controller.seek(project, 1.0)
        self.assertFalse(controller._game_ui_visible)
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 1)
        self.assertEqual(console.values["citadel_hud_visible"], 0)
        self.assertIn(("configure_editor", {"owner": "panel"}), bridge.calls)

    def test_prepare_recording_frozen_from_play_hero_still_enters_camera_and_settles(self):
        bridge = FakeBridge()
        controller, console = stage_controller("dl_midtown", bridge)
        controller.probe()
        controller._game_ui_visible = True
        waits = RecordedWaits()
        controller._stop_event = waits
        project = Project(name="Stage", keyframes=[Keyframe(0, 0, 0, 100, 0, 90, 0),
                                                   Keyframe(2, 200, 0, 100, 0, 70, 0)])
        controller._stage_prepare_recording(project, frozen=True)
        self.assertFalse(controller._game_ui_visible)
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 1)
        self.assertEqual(len(waits.waits), 1)
        self.assertEqual(controller._recording_replay, (controller._session, "stage:dl_midtown", 0))

    def test_particle_settle_wait_honors_stop_cancellation(self):
        bridge = FakeBridge()
        controller, _console = stage_controller("dl_midtown", bridge)
        controller._stage_particles_hidden_at = stage_mode.time.monotonic()
        controller._stop_event.set()
        with self.assertRaisesRegex(RuntimeError, "cancelled"):
            controller._stage_wait_particles_settled()

    def test_disconnect_and_dead_session_reset_stage_ui_and_particle_state(self):
        bridge = FakeBridge()
        controller, console = stage_controller("dl_midtown", bridge)
        controller._apply_stage_hud()
        controller._game_ui_visible = False
        self.assertIsNotNone(controller._stage_particles_hidden_at)
        self.assertIsNone(controller._restore_stage_settings())
        self.assertEqual(controller._stage_restore, {})
        self.assertIsNone(controller._stage_particles_hidden_at)
        self.assertTrue(controller._game_ui_visible)
        self.assertEqual(console.values[stage_mode.STAGE_PHOTOMODE], 0)


class StageSandboxTests(unittest.TestCase):
    def test_placed_characters_join_the_players_matte(self):
        project = picks.place_stock_prop(Project(name="Stage"), BEBOP, [0.0, 0.0, 0.0])
        project = picks.place_stock_prop(project, CRATE, [10.0, 0.0, 0.0])
        self.assertTrue(project.objects[0].include_in_players)
        self.assertFalse(project.objects[1].include_in_players)
        # Older saved shots keep their stored choice.
        restored = Project.from_dict(project.to_dict())
        self.assertTrue(restored.objects[0].include_in_players)


class StageTimescaleTests(unittest.TestCase):
    """Stage Timescale reuses the published playback speed (no demo, no cvar)."""

    def test_stage_timescale_needs_no_replay_and_sends_no_timescale_cvar(self):
        controller, console = stage_controller()
        self.assertIsNone(controller._demo)
        for speed in (.05, .25, 1, 2, 4):
            status = controller.set_playback_speed(speed)
            self.assertEqual(controller._chosen_speed, float(speed))
            self.assertEqual(status["message"], f"Stage timescale set to {speed:g}x.")
        self.assertFalse(any("demo_timescale" in sent or "host_timescale" in sent
                             or "sv_cheats" in sent for sent in console.requests))

    def test_stage_timescale_refuses_invalid_speeds(self):
        controller, _ = stage_controller()
        controller.set_playback_speed(.5)
        for bad in (0, .01, 4.5, -1, float("nan"), float("inf"), True, "1"):
            with self.assertRaises(ValueError):
                controller.set_playback_speed(bad)
        self.assertEqual(controller._chosen_speed, .5)

    def test_a_playing_stage_shot_keeps_its_speed_until_it_plays_again(self):
        controller, _ = stage_controller()
        controller._playback_details = {"stage": "dl_midtown", "speed": 1.0,
                                        "camera_backend": "native"}
        controller._thread = SimpleNamespace(is_alive=lambda: True)
        status = controller.set_playback_speed(.25)
        self.assertEqual(controller._playback_details["speed"], 1.0)
        self.assertIn("Stage timescale set to 0.25x.", status["message"])
        self.assertIn("keeps its speed until it plays again", status["message"])

    def test_replay_without_a_demo_keeps_its_message(self):
        controller = Controller()
        status = controller.set_playback_speed(.5)
        self.assertEqual(status["message"], "Replay speed set to 0.5x for the next replay.")


def _stage_camera_track(path, project, fps, speed, *, fixed_step=True):
    """A complete v2 camera track as the native view hook writes it for a
    Stage take: one row per encoded frame, the shot phase advancing
    speed / fps per frame. Returns the matching recorder status."""
    import json
    from dolly import camera_export
    duration = project.duration
    frames = int(round(duration * fps / speed))
    rows = []
    for index in range(frames):
        phase = min(duration, index * speed / fps)
        pose = project.evaluate(phase)
        rows.append([index, index / fps, phase, pose["x"], pose["y"], pose["z"], pose["pitch"],
                     pose["yaw"], pose["roll"], 90.0, index / fps])
    data = {"format": "deadlock-dolly-camera-track", "version": 2,
            "fields": camera_export.CAMERA_FIELDS_V2, "fps": fps, "fixed_step": fixed_step,
            "frames_written": frames, "frames": rows, "complete": True,
            "width": 1920, "height": 1080, "first_qpc": 1000, "qpc_frequency": 10000000,
            "source": "native-view-hook", "depth": False}
    path.write_text(json.dumps(data), encoding="utf-8")
    return {"frames_written": frames, "video_first_qpc": 1000, "qpc_frequency": 10000000,
            "width": 1920, "height": 1080, "fps": fps}


class StageCameraExportTests(unittest.TestCase):
    """After Effects (.jsx) and USD / Blender (.usda) camera files from a Stage take."""

    def setUp(self):
        import tempfile
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.project = Project(name="Stage", start_tick=0, keyframes=[
            Keyframe(time=0.0, x=0, y=0, z=100, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
            Keyframe(time=2.0, x=200, y=50, z=120, pitch=10, yaw=45, roll=0, aspect_ratio=1.0)])

    def tearDown(self):
        self.temp.cleanup()

    def export(self, fps, speed, fixed_step):
        from dolly import capture_estimate
        from dolly.gui import DollyApp, stage_take_speed
        # The speed _start_video_recording hands the camera exporters on a stage.
        take_speed = stage_take_speed(fixed_step, speed, True)
        self.assertEqual(take_speed, speed)
        video = self.root / f"stage_{fps}_{speed:g}.mp4"
        track = video.with_name(video.name + ".camera-track.json")
        status = _stage_camera_track(track, self.project, fps, take_speed, fixed_step=fixed_step)
        # The take's progress estimate (stage: Export speed applies) agrees
        # with the recorded frame count.
        self.assertEqual(capture_estimate.take_frames(self.project.duration, fps, speed, True),
                         status["frames_written"])
        logged = []
        camera_take = (self.project, fps, take_speed, False)
        stub = SimpleNamespace(_ae_camera_take=camera_take, _usd_camera_take=camera_take,
                               _log=logged.append,
                               status_text=SimpleNamespace(set=logged.append),
                               _submit=lambda _title, work, done: done(work()))
        DollyApp._export_camera(stub, video, status)
        return video, logged, status

    def check(self, video, logged, status):
        jsx = video.with_name(video.stem + "_camera.jsx")
        usda = video.with_name(video.stem + "_camera.usda")
        self.assertTrue(jsx.is_file(), logged)
        self.assertTrue(usda.is_file(), logged)
        self.assertFalse([line for line in logged if "was not saved" in line], logged)
        self.assertIn(f"After Effects camera saved to {jsx}", logged)
        self.assertIn(f"USD camera saved to {usda}", logged)
        text = usda.read_text(encoding="utf-8")
        self.assertTrue(text.startswith("#usda 1.0"), text[:40])
        self.assertIn(str(status["frames_written"] - 1), text)
        self.assertIn(video.name, jsx.read_text(encoding="utf-8"))

    def test_real_time_stage_take_at_1x(self):
        video, logged, status = self.export(30, 1.0, False)
        self.assertEqual(status["frames_written"], 60)
        self.check(video, logged, status)

    def test_real_time_stage_take_in_slow_motion(self):
        video, logged, status = self.export(30, .25, False)
        self.assertEqual(status["frames_written"], 240)
        self.check(video, logged, status)

    def test_fixed_step_stage_take_in_slow_motion(self):
        video, logged, status = self.export(30, .25, True)
        self.assertEqual(status["frames_written"], 240)
        self.check(video, logged, status)

    def test_a_replay_real_time_take_still_records_at_1x(self):
        from dolly.gui import stage_status_active, stage_take_speed
        self.assertEqual(stage_take_speed(False, .25, False), 1.0)
        self.assertEqual(stage_take_speed(True, .25, False), .25)
        self.assertEqual(stage_take_speed(False, .25, True), .25)
        self.assertTrue(stage_status_active({"stage_map": "dl_midtown", "game_running": True}))
        self.assertFalse(stage_status_active({"stage_map": "dl_midtown", "game_running": False}))
        self.assertFalse(stage_status_active({"stage_map": None}))
        self.assertFalse(stage_status_active(None))


class StageRigResetTests(unittest.TestCase):
    """The Rig drawer Reset ends every pose edit and keeps the Anim clips,
    the cloth settings and the base pose."""

    def test_reset_keeps_the_anim_clips_and_cloth(self):
        import test_anim_timeline as anim_cases
        import test_rig_pose as rig_cases
        from dolly import rig_pose

        case = anim_cases.DispatchTests()
        app = case.make_app()
        case.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        hero = len(app.project.objects) - 1
        self.assertTrue(app.project.objects[hero].is_character)
        case.dispatch(app, "scene_anim_clip", hero, [0, 0x1001, 0.0, 1.0, 1.0, 3, 0])
        case.dispatch(app, "scene_anim_clip", hero, [0, 0x1002, 0.6, 1.6, 1.0, 2, 0])
        clips = [dict(clip) for clip in app.project.anim_timeline["clips"]]
        self.assertEqual(len(clips), 2)
        # Quick pose, a bone, hands, limb IK and cloth (Tails is flag bit 4).
        case.dispatch(app, "scene_sandbox_rig_control", hero, [1, 35, 0, 0, 0, 0, 0])
        key = rig_pose.bone_key("head")
        case.dispatch(app, "scene_sandbox_rig_bone", hero, [key, 10, 20, 30, 0, 0, 0])
        case.dispatch(app, "scene_sandbox_rig_detail", hero,
                      [0, *rig_cases.packed([0, 0, 0, 0, 2, 100, 0, 90]), 0, 0, 0, 0])
        case.dispatch(app, "scene_sandbox_rig_ik", hero, [2, -10.8, 8.6, 8.8, -3.7, 1, 0])
        case.dispatch(app, "scene_sandbox_rig_cloth", hero, [1 | 4, .5, .5, 1, 1, 0])
        posed = app.project.objects[hero].rig_pose
        for part in ("controls", "bones", "hands", "ik"):
            self.assertIn(part, posed)
        cloth = rig_pose.cloth_of(posed)
        self.assertTrue(cloth["tails"] and cloth["enabled"])
        case.dispatch(app, "scene_sandbox_rig_reset", hero, [0, 0, 0, 0, 0, 0, 0])
        reset = app.project.objects[hero].rig_pose
        for part in ("controls", "bones", "hands", "face", "extras", "ik", "clip"):
            self.assertNotIn(part, reset)
        self.assertEqual(rig_pose.cloth_of(reset), cloth)
        self.assertEqual(rig_pose.preset_of(reset), rig_pose.preset_of(posed))
        self.assertEqual([dict(clip) for clip in app.project.anim_timeline["clips"]], clips)

    def test_reset_with_anim_pose_keys_keeps_clips_and_zeros_playhead_pose(self):
        import test_anim_timeline as anim_cases
        from dolly import anim_timeline, rig_pose

        case = anim_cases.DispatchTests()
        app = case.make_app()
        case.dispatch(app, "scene_sandbox_place_prop", 2, [10, 20, 30, 0, 0, 0, 1])
        hero = len(app.project.objects) - 1
        uid = app.project.objects[hero].uid
        case.dispatch(app, "scene_anim_clip", hero, [0, 0x1001, 0.0, 1.0, 1.0, 3, 0])
        case.dispatch(app, "scene_sandbox_rig_control", hero, [1, 35, 0, 0, 0, 0, 0])
        # Key the posed character at 0.0 s, then click Rig Reset.
        case.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.anim_timeline["poses"]), 1)
        case.dispatch(app, "scene_sandbox_rig_reset", hero, [0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.project.anim_timeline["clips"]), 1)
        shown = anim_timeline.evaluate_pose(app.project.anim_timeline, uid, 0.0)
        self.assertEqual(shown, {})
        for part in ("controls", "bones", "hands", "face", "extras", "ik", "clip"):
            self.assertNotIn(part, app.project.objects[hero].rig_pose)


class SessionCarryoverPromptTests(unittest.TestCase):
    def _make_app(self, *, objects=(), keyframes=(), dirty=False, origin=None):
        from dolly.gui import DollyApp
        from dolly.path import Project

        resets = []
        saves = []
        app = SimpleNamespace(
            project=Project(name="Test shot", keyframes=list(keyframes), objects=list(objects)),
            dirty=dirty,
            _session_origin=origin,
            root=None,
            save=lambda: (saves.append(True) or True),
            _reset_project_fresh=lambda: resets.append(True),
        )
        app._project_work_summary = lambda: DollyApp._project_work_summary(app)
        app._confirm_session_carryover = lambda mode, ref: DollyApp._confirm_session_carryover(
            app, mode, ref)
        return app, saves, resets

    def test_stage_to_replay_prompts_and_handles_all_choices(self):
        from unittest.mock import patch
        from dolly import gui
        from dolly.object_model import PlacedObject

        obj = PlacedObject(uid=1, name="Hero", model="models/heroes/hornet/hornet.vmdl",
                           position=(0, 0, 0), angles=(0, 0, 0), scale=1.0)
        for choice, want_ok, want_save, want_reset in (
            ("first", True, 1, 1),
            ("second", True, 0, 1),
            ("third", True, 0, 0),
            (None, False, 0, 0),
        ):
            with self.subTest(choice=choice):
                app, saves, resets = self._make_app(objects=[obj], origin=("stage", "dl_midtown"))
                with patch.object(gui.messagebox, "askthreechoice", return_value=choice) as ask:
                    ok = app._confirm_session_carryover("replay", "c:\\replays\\match1.dem")
                self.assertEqual(ok, want_ok)
                self.assertEqual(len(saves), want_save)
                self.assertEqual(len(resets), want_reset)
                ask.assert_called_once()

    def test_save_cancelled_aborts_launch_without_clearing(self):
        from unittest.mock import patch
        from dolly import gui
        from dolly.path import Keyframe

        key = Keyframe(0, 1, 2, 3, 4, 5, 6, 90)
        app, _saves, resets = self._make_app(keyframes=[key], origin=("stage", "dl_midtown"))
        app.save = lambda: False
        with patch.object(gui.messagebox, "askthreechoice", return_value="first"):
            ok = app._confirm_session_carryover("replay", "c:\\replays\\match1.dem")
        self.assertFalse(ok)
        self.assertEqual(resets, [])

    def test_different_demo_replay_prompts_while_same_demo_does_not(self):
        from unittest.mock import patch
        from dolly import gui
        from dolly.path import Keyframe

        key = Keyframe(0, 1, 2, 3, 4, 5, 6, 90)
        demo_a = gui.DollyApp._normalize_demo_ref("C:/replays/match_a.dem")
        demo_b = gui.DollyApp._normalize_demo_ref("C:/replays/match_b.dem")
        app, _saves, resets = self._make_app(keyframes=[key], origin=("replay", demo_a))
        with patch.object(gui.messagebox, "askthreechoice", return_value="second") as ask:
            self.assertTrue(app._confirm_session_carryover("replay", demo_a))
            ask.assert_not_called()
            self.assertTrue(app._confirm_session_carryover("replay", demo_b))
            ask.assert_called_once()
        self.assertEqual(len(resets), 1)

    def test_empty_project_never_prompts(self):
        from unittest.mock import patch
        from dolly import gui

        app, _saves, _resets = self._make_app(origin=("stage", "dl_midtown"))
        with patch.object(gui.messagebox, "askthreechoice") as ask:
            self.assertTrue(app._confirm_session_carryover("replay", "c:\\replays\\match1.dem"))
        ask.assert_not_called()

    def test_stage_map_switch_prompts(self):
        from unittest.mock import patch
        from dolly import gui
        from dolly.object_model import PlacedObject

        obj = PlacedObject(uid=1, name="Hero", model="models/heroes/hornet/hornet.vmdl",
                           position=(0, 0, 0), angles=(0, 0, 0), scale=1.0)
        app, _saves, resets = self._make_app(objects=[obj], origin=("stage", "dl_hideout"))
        with patch.object(gui.messagebox, "askthreechoice", return_value="second") as ask:
            self.assertTrue(app._confirm_session_carryover("stage", "dl_hideout"))
            ask.assert_not_called()
            self.assertTrue(app._confirm_session_carryover("stage", "dl_midtown"))
            ask.assert_called_once()
        self.assertEqual(len(resets), 1)


class StageCrashReportingTests(unittest.TestCase):
    def test_require_connection_reports_crash_exit_code_after_socket_drop(self):
        controller, console = stage_controller()
        console.is_connected = False
        exited = [None]

        class DyingProcess:
            def poll(self):
                return exited[0]

            def wait(self, timeout=None):
                exited[0] = -1073741819  # 0xC0000005 access violation
                return exited[0]

        controller._session.process = DyingProcess()
        with self.assertRaises(RuntimeError) as ctx:
            controller._require_connection()
        self.assertIn("Deadlock crashed", str(ctx.exception))
        self.assertIn("0xC0000005", str(ctx.exception))

    def test_midtown_startup_settles_between_npc_clear_and_changeteam(self):
        bridge = FakeBridge()
        bridge.scene_sandbox_status = lambda: {"world_generation": 1, "world_ready": True}
        controller, console = stage_controller(bridge=bridge)
        events = []

        orig_request = controller._request

        def recording_request(command, **kwargs):
            events.append(("cmd", command))
            if command == stage_mode.STAGE_PLAYER_QUERY:
                return f"C_CitadelPlayerPawn: {stage_mode.STAGE_HERO}"
            return orig_request(command, **kwargs)

        controller._request = recording_request
        controller._startup_wait = lambda fn, _desc, _cancel, timeout=0: {"world_generation": 2, "frame_count": 100}
        controller._message = lambda *_a, **_kw: None
        controller._startup_evidence = {}

        class FakeCancel:
            def is_set(self):
                return False

            def wait(self, seconds):
                events.append(("settle", seconds))
                return False

        controller._enter_stage_map(bridge, FakeCancel())
        npc_idx = next(i for i, e in enumerate(events) if e[0] == "cmd" and "citadel_destroy_all_npcs" in e[1])
        settle_idx = next(i for i, e in enumerate(events) if e[0] == "settle")
        team_idx = next(i for i, e in enumerate(events) if e[0] == "cmd" and e[1] == stage_mode.STAGE_TEAM_COMMAND)
        self.assertLess(npc_idx, settle_idx)
        self.assertLess(settle_idx, team_idx)
        self.assertAlmostEqual(events[settle_idx][1], stage_mode.STAGE_NPC_CLEAR_SETTLE_SECONDS)

    def test_stage_play_does_not_call_removed_native_dof_helper(self):
        import inspect
        src = inspect.getsource(stage_mode.StageModeMixin._stage_play)
        self.assertNotIn("_require_native_dof_support", src)
        self.assertFalse(hasattr(Controller, "_require_native_dof_support"))


class StageLiveMapPropSyncTests(unittest.TestCase):
    def test_stage_pause_map_movers_issues_stop_start_and_restores_on_disconnect(self):
        bridge = FakeBridge()
        controller, console = stage_controller(bridge=bridge, stage="dl_hideout")
        console.requests.clear()

        controller._stage_pause_map_movers(True)
        self.assertTrue(any("ent_fire func_mover Stop" in cmd for cmd in console.requests))
        self.assertTrue(controller._stage_movers_paused)

        # Idempotent pause does not spam duplicate Stop commands.
        before = len(console.requests)
        controller._stage_pause_map_movers(True)
        self.assertEqual(len(console.requests), before)

        controller._stage_pause_map_movers(False)
        self.assertTrue(any("ent_fire func_mover Start" in cmd for cmd in console.requests))
        self.assertFalse(controller._stage_movers_paused)

        # Leaving movers paused before disconnect safely resets state.
        controller._stage_pause_map_movers(True)
        controller.disconnect()
        self.assertFalse(controller._stage_movers_paused)

    def test_players_capture_preserves_shutter_samples_when_not_frozen(self):
        from dolly import video_export
        import inspect
        src = inspect.getsource(video_export.VideoExport._start)
        self.assertIn("if options.shutter_samples > 1 and frozen:", src)
        self.assertNotIn("if options.shutter_samples > 1 and (frozen or capture_only):", src)

    def test_stage_speed_curve_starting_at_1x_journals_and_restores_host_timescale(self):
        controller, console = stage_controller(stage="dl_hideout")
        console.values["host_timescale"] = 1.0
        controller._temporary_playback_value("host_timescale", 1.0, force_journal=True)
        self.assertEqual(controller._playback_restore.get("host_timescale"), 1.0)
        # Simulate speed curve ramping host_timescale during playback.
        controller._request("host_timescale 0.25")
        self.assertAlmostEqual(console.values["host_timescale"], 0.25)
        controller._restore_playback_settings()
        self.assertAlmostEqual(console.values["host_timescale"], 1.0)

    def test_stage_movers_not_resumed_by_journal_and_reset_on_stop_and_dead_session(self):
        bridge = FakeBridge()
        controller, console = stage_controller(bridge=bridge, stage="dl_hideout")
        controller._stage_pause_map_movers(True)
        self.assertTrue(controller._stage_movers_paused)
        # Touching _stage_journal (e.g. HUD journal before native.play) must NOT unpause movers early.
        controller._stage_journal()
        self.assertTrue(controller._stage_movers_paused)
        # stop() MUST resume movers cleanly.
        controller.stop()
        self.assertFalse(controller._stage_movers_paused)
        # Dead session must clear _stage_movers_paused so the next session can pause cleanly.
        controller._stage_pause_map_movers(True)
        self.assertTrue(controller._stage_movers_paused)
        controller._alive = lambda: False
        controller._stage_pause_map_movers(False)
        self.assertFalse(controller._stage_movers_paused)

    def test_effects_matte_passes_disable_shutter_linear(self):
        from dolly import aov_profile, gui
        from dolly.video_export import VideoOptions

        base = VideoOptions(
            Path("take.mp4"), 60, 20_000_000, fixed_step=True, shutter_samples=8,
            shutter_angle=180,
            aov_profile=aov_profile.AovProfile(shutter_linear=True, odt_mode="agx"),
        ).validated()
        eb = gui.DollyApp._pass_options(base, Path("eb.mp4"), plate="effects_black")
        ew = gui.DollyApp._pass_options(base, Path("ew.mp4"), plate="effects_white", white_clear=True)
        w = gui.DollyApp._pass_options(base, Path("w.mp4"), plate="world")
        self.assertFalse(eb.aov_profile.shutter_linear)
        self.assertFalse(ew.aov_profile.shutter_linear)
        self.assertTrue(w.aov_profile.shutter_linear)


if __name__ == "__main__":
    unittest.main()
