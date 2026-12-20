"""Stage mode: stage, animate and record on a live map without a replay.

A Stage session launches the same isolated editing game as Replay mode, stays
in the Hideout or loads Midtown, and starts the user on a playable hero with
the normal HUD. Entering the Native Camera (F8 / F9 / F10 or the Dolly panel)
hides the HUD and drives the native camera under the ``stage:<map>`` identity
instead of a ``.dem`` name; Play hero returns to the walking hero. The native
bridge admits that identity only while no replay plays (fault 12 otherwise),
runs its shot clock from QPC (or speed / fps per view during a fixed-step take)
and hides whichever local hero is spawned from the camera's frame. Nothing here
touches Replay mode: every controller hook dispatches on ``_stage_map`` and
leaves the replay path as is.
"""
from __future__ import annotations

import logging
import math
import re
import threading
import time

from .camera_commands import numeric
from .console import ConsoleError, ConsoleTimeout, parse_demo_info
from .convar_response import read_cvar_value
from .native_effects import compile_effects
from .pacing import FrameWait
from .path import Project

LOG = logging.getLogger("dolly")

STAGE_PREFIX = "stage:"
HIDEOUT_MAP = "dl_hideout"
MIDTOWN_MAP = "dl_midtown"
STAGE_MAPS = (HIDEOUT_MAP, MIDTOWN_MAP)
STAGE_NPC_CLEAR_SETTLE_SECONDS = 0.30
_MAP_NAME = re.compile(r"[a-z0-9_]{1,64}")

# Midtown is a live match. Stop lane troopers, neutrals and practice bots
# before the map loads (so no wave ever spawns), and remove any live ones once
# it has. The ~190 ``npc_trooper`` entities Midtown keeps afterwards are its
# dormant pool (EF_NODRAW, LIFE_DEAD, Inert, no nav area), not walking units.
NPC_OFF_CVARS = {"citadel_trooper_spawn_enabled": 0, "citadel_npc_spawn_enabled": 0,
                 "citadel_neutral_spawn_enabled": 0, "citadel_spawn_practice_bots": 0}
# Midtown also runs periodic passive tick-gold (soul) payouts and soul-crate
# spawns while the match clock advances. Silence them opportunistically (and
# journal any present cvar for disconnect restoration) so the hidden playable
# hero does not emit repeated soul-earn chimes while staging.
STAGE_QUIET_CVARS = {
    "citadel_tick_gold_payout_for_lowest": 0,
    "citadel_tick_gold_payout_for_second_lowest": 0,
    "citadel_tick_gold_comeback_redirect_payout": 0,
    "citadel_tick_gold_start_time": 999999,
    "citadel_bot_passive_gold_enabled": 0,
    "citadel_crate_spawn_enabled": 0,
    "citadel_crate_disable_early_spawn": 1,
    "citadel_crate_spawn_initial_delay": 999999,
    "citadel_tick_gold_periods": 0,
    "citadel_tick_gold_pulse_per_period": 0,
    "citadel_pickup_spawner_enabled": 0,
    "citadel_powerup_spawn_enabled": 0,
    "citadel_koth_enabled": 0,
    "citadel_midboss_initial_spawn_time_override": 999999,
    # Hero chatter and announcer voice lines (build 6897, server.dll and
    # soundsystem.dll). Only the voice bus is muted: footsteps, gunfire and
    # other Stage sound effects keep playing. Journaled and restored like the rest.
    "announcer_vo_disable_hero_test": 1,
    "announcer_vo_disable_hideout": 1,
    "snd_gamevoicevolume": 0,
}
NPC_CLEAR_COMMAND = "citadel_destroy_all_npcs; citadel_force_kill troopers"
# Second post-spawn sweep removes any Patron (Hidden King / Archmother),
# Shrine, Guardian or NPC that finished spawning during changeteam / selecthero
# without force-killing troopers into soul orbs after the hero joined a team.
POST_SPAWN_NPC_CLEAR_COMMAND = "citadel_destroy_all_npcs"
# Source 2's netcon/CCommand line buffer caps single lines at 512 bytes; batch
# multi-cvar queries and writes well under that limit so no tail cvar truncates.
_STAGE_CVAR_BATCH = 4
# "Pause map events" (the Scene drawer's Stage setting, on by default) keeps
# STAGE_QUIET_CVARS silenced; turning it off writes their journaled originals
# back so Midtown's passive soul payouts and soul crates run again. Only these
# journaled, read-back cvars are ever written, and only in a Stage session.
# Lane troopers, neutrals and practice bots stay off either way.
# The Native Camera hides the game HUD, its free cursor and the view model, and
# the playable hero's own world-space health bar, which citadel_hud_visible 0
# leaves floating where the hidden Midtown hero stands. Deadlock's photo mode
# also stops the particle systems attached to the local hero (Abrams' blue
# book), which the native mesh hide cannot reach; placed sandbox objects,
# lights and world particles keep drawing.
STAGE_PHOTOMODE = "citadel_photomode_enabled"
STAGE_HUD_VALUES = {"citadel_hud_visible": 0, "citadel_hide_replay_hud": 1,
                    "hud_free_cursor": 0, "r_drawviewmodel": 0,
                    "citadel_hud_hide_own_health": 1, STAGE_PHOTOMODE: 1}
# Play hero returns these to the user's journaled originals.
STAGE_PLAY_RESTORED = ("citadel_hide_replay_hud", "citadel_hud_hide_own_health", STAGE_PHOTOMODE)
# Photo mode stops the hero's particles from emitting; the live ones fade out
# over about two seconds (measured on build 6894). A take prepared sooner
# waits for the rest of this, so its first frames carry no fading glow.
STAGE_PARTICLE_SETTLE_S = 2.5
# Playing the hero shows the normal playable HUD and view model with mouse
# look. The free cursor stays off: it would turn walking into a menu cursor.
STAGE_PLAY_HUD_VALUES = {"citadel_hud_visible": 1, "hud_free_cursor": 0, "r_drawviewmodel": 1}
# A fresh Midtown player has no team and sits on the Choose Hero popup, where
# ``selecthero`` does nothing. Joining The Hidden King first (``changeteam 2``)
# lets ``selecthero`` spawn the playable hero; the testing controller then
# enables Deadlock's sandbox controls behind Esc -> SWAP HERO.
STAGE_TEAM = 2
STAGE_TEAM_COMMAND = "changeteam %d" % STAGE_TEAM
STAGE_HERO = "hero_atlas"
STAGE_SELECT_HERO_COMMAND = "selecthero " + STAGE_HERO
STAGE_SWAP_HERO_COMMAND = "spawn_hero_testing_controller"
STAGE_PLAYER_QUERY = "ent_find player"
_PLAYER_ENTITY = re.compile(r"'player'\s*:\s*'([a-z0-9_]*)'")
STAGE_READY_MESSAGE = ("Stage ready. Walk around or press Esc to swap hero; use your Dolly panel "
                       "or free camera bind to enter Native Camera.")


def validate_stage_map(name) -> str:
    """The supported Stage map for ``name``, or ValueError."""
    if not isinstance(name, str) or not _MAP_NAME.fullmatch(name):
        raise ValueError("Stage maps are lowercase names such as dl_hideout or dl_midtown.")
    if name not in STAGE_MAPS:
        raise ValueError("Stage mode supports dl_hideout and dl_midtown.")
    return name


def is_stage_session_name(name) -> bool:
    """Exactly the native ``stage:[a-z0-9_]{1,64}`` sentinel."""
    return (isinstance(name, str) and name.startswith(STAGE_PREFIX)
            and _MAP_NAME.fullmatch(name[len(STAGE_PREFIX):]) is not None)


def stage_session_name(stage_map) -> str:
    name = STAGE_PREFIX + str(stage_map)
    if not is_stage_session_name(name):
        raise ValueError("Stage maps are lowercase names such as dl_hideout or dl_midtown.")
    return name


def stage_map_of(name):
    """The map of a Stage session name, or None for anything else."""
    return name[len(STAGE_PREFIX):] if is_stage_session_name(name) else None


class StageModeMixin:
    """Stage-session behaviour on the Controller; inert while ``_stage_map`` is None."""

    _stage_map = None

    # -- identity -------------------------------------------------------------

    def _session_name(self):
        """The native camera identity: ``stage:<map>`` or the replay's file name."""
        if self._stage_map:
            return stage_session_name(self._stage_map)
        if self._demo is None:
            raise RuntimeError("Launch the local replay from Dolly first.")
        return self._demo.name

    def _session_key(self):
        """What a take or export binds to besides the game session."""
        return (STAGE_PREFIX, self._stage_map) if self._stage_map else self._demo

    def _require_session(self, require_tick=True, *, timeout=3):
        return self._require_demo(require_tick, timeout=timeout)

    def _require_stage(self, require_tick=True, *, timeout=3):
        """A live stage: no replay may be playing. There is no replay tick."""
        output = self._request("demo_info", allow_error=True, timeout=timeout)
        try:
            info = parse_demo_info(output)
        except ValueError:
            info = {"playing": None}
        if info.get("playing") is True:
            raise RuntimeError("A replay started during the stage session. Close the game and start the stage again.")
        with self._state_lock:
            self._state["tick"] = None
            self._state["total_ticks"] = None
        return {"playing": False, "paused": False, "stage": self._stage_map,
                "name": stage_session_name(self._stage_map), "tick": 0, "time": 0.0,
                "total_ticks": None}

    def _require_native_stage(self, status, *, allow_idle=False):
        name = status.get("demo_name")
        state = status.get("state")
        idle = allow_idle and not name and state in ("probe", "stopped")
        if name != stage_session_name(self._stage_map) and not idle:
            raise RuntimeError("The native stage camera lost its session. Camera playback stopped; "
                               "start the stage again through Dolly.")
        disallowed = (("fault", "unsupported", "starting") if allow_idle
                      else ("fault", "unsupported", "starting", "probe", "stopped"))
        if state in disallowed:
            raise RuntimeError("Native camera is unavailable: " + str(status.get("message") or state))

    # -- startup --------------------------------------------------------------

    def start_stage(self, game_path, stage_map, protocol="netcon", native=True,
                    launch_options="", cancel_event=None, graphics_profile="",
                    allow_mod_overrides=False, nvidia_dlss=False, skip_game_mods=False,
                    classic_map_no_snow=False):
        """Launch, initialize in the Hideout, enter the stage map on a playable hero."""
        stage_map = validate_stage_map(stage_map)
        if not native:
            raise ValueError("Stage mode needs the Native camera driver.")
        with self._op_lock:
            self._refuse_second_launch()
            try:
                self._check_startup_cancelled(cancel_event)
                options = {"graphics_profile": graphics_profile} if graphics_profile else {}
                if nvidia_dlss:
                    options["nvidia_dlss"] = True
                if skip_game_mods:
                    options["skip_game_mods"] = True
                if classic_map_no_snow:
                    options["classic_map_no_snow"] = True
                self.launch(game_path, None, protocol, native=True, launch_options=launch_options,
                            allow_mod_overrides=allow_mod_overrides, stage=stage_map, **options)
                self._message("Starting Deadlock for the stage. Waiting for its console connection...",
                              startup_stage="waiting_console")

                def connected():
                    if not self._session.owns_console_port():
                        return None
                    try:
                        return self.connect()
                    except (RuntimeError, OSError) as exc:
                        self._startup_evidence["connection_wait"] = str(exc)
                        return None

                self._startup_wait(connected, "waiting for the game console", cancel_event)
                bridge = self._native_bridge()
                if bridge is None:
                    raise RuntimeError("Stage mode needs the native camera bridge. Rebuild the complete Windows package.")
                initial_frame = int(bridge.status().get("frame_count", 0))
                self._message("Connected. Waiting for the rendered hideout and unlocker command...",
                              startup_stage="waiting_hideout")
                readiness = self._startup_wait(lambda: self._automatic_hideout_check(initial_frame),
                                               "waiting for hideout readiness", cancel_event)
                self._message("Hideout ready. Initializing the camera CVAR unlocker...",
                              startup_stage="initializing_unlocker")
                self._check_startup_cancelled(cancel_event)
                self.initialize_unlocker()
                self._startup_evidence["automatic_readiness"] = readiness
                self._check_startup_cancelled(cancel_event)
                try:
                    self._wait_dashboard_preload(initial_frame, cancel_event)
                except Exception as exc:
                    # The stage never opens a replay, so a dashboard preload that
                    # never starts does not block it. Cancellation still does.
                    self._check_startup_cancelled(cancel_event)
                    if not self._alive():
                        raise
                    LOG.info("Stage startup continues without a dashboard preload: %s", exc)
                    self._startup_evidence["stage_preload"] = str(exc)
                self._check_startup_cancelled(cancel_event)
                self._enter_stage_map(bridge, cancel_event)
                # Weather bakes this map's collision grid; without its name
                # every Stage weather block arrives with no map and never draws.
                self._publish_stage_weather_map(bridge)
                # The stage opens on the playable hero with its normal HUD. The
                # game keeps input; only the configured Panel, Game UI and
                # Flight shortcuts reach Dolly until the Native Camera opens.
                self._native_active = self._native_manual = False
                self._game_ui_visible = True
                bridge.configure_editor(enabled=True, stage=True, owner="game_ui")
                self.probe()
                self._check_startup_cancelled(cancel_event)
                self._apply_default_scene_appearance()
                self._message("Opening the playable stage...", startup_stage="entering_editor")
                self.toggle_console(False)
                bridge.configure_editor(enabled=True, stage=True, owner="game_ui")
                self._message(STAGE_READY_MESSAGE, startup_stage="editing_ready")
                self._record_native_renderer()
                return self.status()
            except Exception as exc:
                failure = self._startup_failed(exc, cancel_event)
                if failure is not exc:
                    raise failure from exc
                raise

    def _publish_stage_weather_map(self, bridge):
        """Tell the native weather which map the Stage stands on (start tick 0)."""
        setter = getattr(bridge, "set_weather_map", None)
        if callable(setter) and self._stage_map:
            setter(self._stage_map)

    def _enter_stage_map(self, bridge, cancel_event):
        if self._stage_map == HIDEOUT_MAP:
            # The Hideout is already a live local map with a playable hero. The
            # native camera hides that hero only while the stage camera owns
            # the view.
            self._startup_evidence["stage"] = {"map": HIDEOUT_MAP, "loaded": False}
            # The Hideout keeps its announcer and hero voice lines otherwise.
            self._stage_silence_economy()
            return
        # NPC spawning is off before the match world exists, so no lane
        # trooper wave or practice bot is ever created.
        self._stage_npc_preamble(clear=False)
        before = bridge.scene_sandbox_status() or {}
        generation = before.get("world_generation")
        frames = int(bridge.status().get("frame_count", 0))
        self._message("Loading the Midtown stage...", startup_stage="loading_stage")
        try:
            self._request("map " + self._stage_map, timeout=8, allow_error=True)
        except ConsoleTimeout:
            LOG.info("Map load did not answer the console in time; waiting for the new world")

        def loaded():
            native = bridge.status()
            if native.get("state") in ("fault", "unsupported"):
                raise RuntimeError("Native camera failed while loading the stage: " + str(native.get("message")))
            sandbox = bridge.scene_sandbox_status() or {}
            if sandbox.get("world_generation") == generation or not sandbox.get("world_ready"):
                return None
            if int(native.get("frame_count", 0)) <= frames + 60:
                return None
            return {"world_generation": sandbox.get("world_generation"),
                    "frame_count": int(native.get("frame_count", 0))}

        evidence = self._startup_wait(loaded, "loading the Midtown stage", cancel_event, timeout=240)
        self._check_startup_cancelled(cancel_event)

        def answering():
            try:
                self._request("echo DOLLY_STAGE_READY", timeout=4)
            except ConsoleError:
                return None
            return True

        self._startup_wait(answering, "waiting for the Midtown console", cancel_event, timeout=60)
        # Replays leave sv_cheats at 0; re-enable it on the local Stage server
        # before applying cheat-protected Stage NPC and hero ConVars.
        self._request("sv_cheats 1", timeout=4, allow_error=True)
        # The map's own config may reset the spawn switches; set them again
        # and remove any live NPC while the player has no team yet, so the
        # clear awards no souls, boons or kill-feed entries to the hero.
        self._stage_npc_preamble(clear=True)
        # Let client scene-object light updates (C_BarnLight / deleted NPC
        # attachments) drain before changeteam triggers player entity spawn.
        if STAGE_NPC_CLEAR_SETTLE_SECONDS > 0:
            if cancel_event is not None:
                cancel_event.wait(STAGE_NPC_CLEAR_SETTLE_SECONDS)
            else:
                time.sleep(STAGE_NPC_CLEAR_SETTLE_SECONDS)
        self._check_startup_cancelled(cancel_event)
        if not self._alive():
            raise RuntimeError(self._game_death_message("clearing Midtown NPCs"))
        hero = self._stage_spawn_playable_hero(cancel_event)
        self._check_startup_cancelled(cancel_event)
        if not self._alive():
            raise RuntimeError(self._game_death_message("spawning the playable stage hero"))
        # Spawning the hero and its testing controller must not bring back any
        # soul drip, pickup, Patron or voice line: silence quiet cvars once
        # more and sweep any late-spawning NPCs/Patrons after hero spawn.
        self._request(STAGE_SWAP_HERO_COMMAND, allow_error=True)
        self._stage_silence_economy()
        self._request(POST_SPAWN_NPC_CLEAR_COMMAND, allow_error=True)
        evidence.update(map=self._stage_map, loaded=True, hero=STAGE_HERO, team=STAGE_TEAM,
                        hero_spawned=hero == STAGE_HERO)
        self._startup_evidence["stage"] = evidence

    def _stage_player_hero(self):
        """The local player's hero name ('' while unspawned), or None without a player."""
        try:
            output = str(self._request(STAGE_PLAYER_QUERY, timeout=4, allow_error=True))
        except ConsoleError:
            return None
        match = _PLAYER_ENTITY.search(output)
        return match.group(1) if match else None

    def _stage_spawn_playable_hero(self, cancel_event, timeout=10.0):
        """Join a team, then pick the stage hero; returns the hero that spawned."""
        self._message("Spawning the playable stage hero...", startup_stage="loading_stage")
        self._request(STAGE_TEAM_COMMAND, allow_error=True)
        hero = None
        deadline = time.monotonic() + timeout
        selected = None
        while time.monotonic() < deadline:
            self._check_startup_cancelled(cancel_event)
            if not self._alive():
                return hero
            hero = self._stage_player_hero()
            if hero == STAGE_HERO:
                return hero
            # The team's player entity exists before selecthero can apply;
            # repeat it while the hero has not spawned.
            now = time.monotonic()
            if hero is not None and (selected is None or now - selected >= 2):
                self._request(STAGE_SELECT_HERO_COMMAND, allow_error=True)
                selected = now
            if cancel_event is not None:
                cancel_event.wait(.25)
            else:
                time.sleep(.25)
        self._check_startup_cancelled(cancel_event)
        if selected is None and self._alive():
            self._request(STAGE_SELECT_HERO_COMMAND, allow_error=True)
            hero = self._stage_player_hero()
        if hero != STAGE_HERO:
            LOG.warning("Midtown stage hero did not spawn (player hero %r)", hero)
        return hero

    def _stage_journal(self):
        journal = getattr(self, "_stage_restore", None)
        if journal is None:
            journal = self._stage_restore = {}
        return journal

    def _stage_silence_economy(self):
        """Journal and silence the map's passive soul-drip, pickup, crate and
        voice-line cvars (skipped while the user resumed map events)."""
        if not self.stage_map_events_paused():
            return
        journal = self._stage_journal()
        missing = [name for name in STAGE_QUIET_CVARS if name not in journal]
        for start in range(0, len(missing), _STAGE_CVAR_BATCH):
            batch = missing[start:start + _STAGE_CVAR_BATCH]
            output = str(self._request("; ".join(batch), allow_error=True))
            for name in batch:
                try:
                    journal[name] = read_cvar_value(name, output)
                except ValueError:
                    pass
        present = [name for name in STAGE_QUIET_CVARS if name in journal]
        for start in range(0, len(present), _STAGE_CVAR_BATCH):
            batch = present[start:start + _STAGE_CVAR_BATCH]
            self._request(
                "; ".join(name + " " + numeric(STAGE_QUIET_CVARS[name]) for name in batch),
                allow_error=True,
            )

    def stage_map_events_paused(self) -> bool:
        """True while a Stage session keeps its map events paused (the
        default); always False outside Stage."""
        return bool(self._stage_map) and getattr(self, "_stage_events_paused", True)

    def set_stage_map_events(self, paused):
        """Pause (True) or resume (False) Midtown's map events in a Stage
        session: silence STAGE_QUIET_CVARS (journaling the originals first) or
        write those journaled originals back. Replay sessions refuse it and
        send nothing."""
        if not self._stage_map:
            raise RuntimeError("Pause map events is a Stage setting.")
        if type(paused) is not bool:
            raise ValueError("Pause map events must be on or off.")
        with self._op_lock:
            self._stage_events_paused = paused
            if self._alive() and self._console is not None:
                if paused:
                    self._stage_silence_economy()
                else:
                    self._stage_resume_economy()
            self._message("Map events paused." if paused else "Map events running.")
        return self.status()

    def _stage_resume_economy(self):
        """Write the journaled originals of STAGE_QUIET_CVARS back and drop
        them from the journal (a later pause journals them again)."""
        journal = self._stage_journal()
        present = [name for name in STAGE_QUIET_CVARS if name in journal]
        if not present:
            return
        for start in range(0, len(present), _STAGE_CVAR_BATCH):
            batch = present[start:start + _STAGE_CVAR_BATCH]
            self._request("; ".join(name + " " + numeric(journal[name]) for name in batch),
                          allow_error=True)
        for name in present:
            journal.pop(name, None)

    def _stage_npc_preamble(self, clear=True):
        """Journal the NPC spawn switches once, turn them off, optionally clear."""
        journal = self._stage_journal()
        missing = [name for name in NPC_OFF_CVARS if name not in journal]
        if missing:
            output = self._request("; ".join(missing))
            for name in missing:
                journal[name] = read_cvar_value(name, output)
        self._request("; ".join(name + " " + numeric(value) for name, value in NPC_OFF_CVARS.items()))
        self._stage_silence_economy()
        if clear:
            self._request(NPC_CLEAR_COMMAND, allow_error=True)

    def _apply_stage_hud(self):
        """Hide the HUD, free cursor and view model; originals return on disconnect."""
        current = self._journal_stage_hud()[1]
        self._request("; ".join(name + " " + numeric(value) for name, value in STAGE_HUD_VALUES.items()))
        self._verify_game_ui_values(dict(STAGE_HUD_VALUES))
        if current.get(STAGE_PHOTOMODE) != STAGE_HUD_VALUES[STAGE_PHOTOMODE]:
            self._stage_particles_hidden_at = time.monotonic()

    def _stage_wait_particles_settled(self):
        """Let the hero's stopped particles finish fading before a take starts."""
        if self._stop_event.is_set():
            raise RuntimeError("Recording preparation was cancelled.")
        hidden_at = getattr(self, "_stage_particles_hidden_at", None)
        if hidden_at is None:
            return 0.0
        remaining = hidden_at + STAGE_PARTICLE_SETTLE_S - time.monotonic()
        if remaining > 0 and self._stop_event.wait(remaining):
            raise RuntimeError("Recording preparation was cancelled.")
        return max(0.0, remaining)

    def _journal_stage_hud(self):
        """Save the first originals of every HUD control either view writes.

        Returns the journal and the values read now.
        """
        journal = self._stage_journal()
        output = self._request("; ".join(STAGE_HUD_VALUES))
        current = {name: read_cvar_value(name, output) for name in STAGE_HUD_VALUES}
        for name, value in current.items():
            journal.setdefault(name, value)
        return journal, current

    def _apply_stage_play_hud(self):
        """The normal playable HUD, view model and mouse look; NPCs stay off."""
        journal = self._journal_stage_hud()[0]
        values = dict(STAGE_PLAY_HUD_VALUES)
        for name in STAGE_PLAY_RESTORED:
            original = journal.get(name)
            values[name] = original if original is not None else 0
        self._request("; ".join(name + " " + numeric(value) for name, value in values.items()))
        self._verify_game_ui_values(values)

    def _stage_play_hero(self):
        """Play hero: release the stage camera and hand the walking hero back.

        Called by toggle_game_ui(True) once the game owns input. The native
        bridge clears the stage hide as the lease releases, so whichever hero
        the user spawned or swapped to reappears. Placed sandbox objects,
        lights, rigs and Anim timelines are left untouched.
        """
        self._halt(native_action="release")
        self._invalidate_paused_camera()
        restoration_error = self._restore_playback_settings()
        if restoration_error:
            raise RuntimeError(restoration_error)
        self._apply_stage_play_hud()
        self._stage_particles_hidden_at = None
        self._game_ui_visible = True
        self._message("Playing the hero. Press Esc to swap hero; use your Dolly panel or free "
                      "camera bind to return to Native Camera.", playing=False, paused_flight=False)
        return self.status()

    # -- live Play-Hero take recorder (L2-13) ---------------------------------

    def stage_hero_take_recorder(self):
        """Return this controller's lazy :class:`HeroTakeRecorder` instance."""
        recorder = getattr(self, "_hero_take_recorder", None)
        if recorder is None:
            from .hero_take_recorder import HeroTakeRecorder
            recorder = self._hero_take_recorder = HeroTakeRecorder()
        return recorder

    def hero_take_recording_active(self) -> bool:
        """True while a live Play-Hero take is actively sampling."""
        recorder = getattr(self, "_hero_take_recorder", None)
        return bool(recorder is not None and recorder.is_recording)

    def _stage_sample_playable_hero(self):
        """Read one live Play-Hero ``(x, y, z, yaw)`` sample from the active Stage."""
        from .hero_take_recorder import HeroTakeSample
        bridge = self._native_bridge() if hasattr(self, "_native_bridge") else None
        pose = None
        if bridge is not None:
            try:
                status = bridge.status() or {}
                raw_pose = status.get("original_pose")
                if raw_pose and len(raw_pose) >= 5 and all(
                    isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)
                    for v in raw_pose[:5]
                ):
                    pose = (float(raw_pose[0]), float(raw_pose[1]), float(raw_pose[2]), float(raw_pose[4]))
            except Exception:
                pose = None
        if pose is None:
            return None
        recorder = self.stage_hero_take_recorder()
        return HeroTakeSample(
            t=time.monotonic(),
            x=pose[0],
            y=pose[1],
            z=pose[2],
            yaw=pose[3],
            speed=0.0,
            grounded=True,
            crouch=False,
            hero_id=recorder.hero_id or STAGE_HERO,
        )

    def start_hero_take_recording(self, actor_uid, *, start_time_s=0.0, hero_id="",
                                  sample_hz=30.0, sampler=None):
        """Start sampling live Play-Hero motion for Stage actor ``actor_uid``."""
        if not self._stage_map:
            raise RuntimeError("Live hero take recording is a Stage feature.")
        resolved_hero = str(hero_id or "")
        if not resolved_hero and self._alive() and getattr(self, "_console", None) is not None:
            resolved_hero = self._stage_player_hero() or STAGE_HERO
        recorder = self.stage_hero_take_recorder()
        recorder.start(
            int(actor_uid),
            hero_id=resolved_hero or STAGE_HERO,
            start_time_s=float(start_time_s),
            sample_hz=float(sample_hz),
            sampler=sampler if sampler is not None else self._stage_sample_playable_hero,
        )
        self._message("Recording live hero take. Walk in Stage and stop to bake onto timeline.")
        return self.status()

    def stop_hero_take_recording(self, *, cancel=False):
        """Stop (or cancel) the active Play-Hero take and return captured samples."""
        recorder = getattr(self, "_hero_take_recorder", None)
        if recorder is None:
            return []
        if cancel:
            recorder.cancel()
            self._message("Live hero take recording cancelled.")
            return []
        samples = recorder.stop()
        self._message(f"Live hero take stopped ({len(samples)} samples captured).")
        return samples

    def _stage_enter_camera_view(self):
        """A shot started while walking hides the playable HUD first."""
        if self._game_ui_visible:
            self._apply_stage_hud()
            self._game_ui_visible = False

    def _restore_stage_settings(self):
        recorder = getattr(self, "_hero_take_recorder", None)
        if recorder is not None and recorder.is_recording:
            recorder.cancel()
        journal = getattr(self, "_stage_restore", None)
        if not journal or not self._alive() or self._console is None:
            if not self._alive():
                self._stage_restore = {}
                self._stage_particles_hidden_at = None
            return None
        try:
            items = sorted(journal.items())
            for start in range(0, len(items), _STAGE_CVAR_BATCH):
                batch = items[start:start + _STAGE_CVAR_BATCH]
                self._request("; ".join(name + " " + numeric(value) for name, value in batch))
            self._stage_restore = {}
            self._stage_particles_hidden_at = None
            self._game_ui_visible = True
        except Exception as exc:  # noqa: BLE001 - disconnect must still finish
            LOG.warning("Stage settings restoration remains pending: %s", exc)
            return "Stage HUD settings could not be restored. " + str(exc)
        return None

    # -- game UI handoff (stage keeps its own session-long HUD journal) --------

    def _remember_game_ui_settings(self):
        if self._stage_map:
            return None
        return super()._remember_game_ui_settings()

    def _hide_game_ui(self):
        if self._stage_map:
            return self._apply_stage_hud()
        return super()._hide_game_ui()

    def _restore_game_ui_settings(self):
        if self._stage_map:
            return None
        return super()._restore_game_ui_settings()

    def _detach_spectator_view(self):
        # No spectated replay hero: Midtown already spectates, the Hideout
        # hero is hidden by the native stage camera.
        if self._stage_map:
            return None
        return super()._detach_spectator_view()

    def _suppress_own_health_hud(self):
        if self._stage_map:
            return None
        return super()._suppress_own_health_hud()

    # -- probe ----------------------------------------------------------------

    def _stage_probe(self):
        from .camera_commands import ASPECT_CVAR
        self.stop()
        self._require_unlocker()
        self._request("version", allow_error=True)
        info = self._require_stage(require_tick=False)
        names = ["spec_goto", "spec_pos", "cl_citadel_forceangles", "host_framerate", ASPECT_CVAR,
                 "r_citadel_depthoffield_enable", "r_citadel_depthoffield_aperture_diameter",
                 "r_citadel_depthoffield_focus_distance", "r_depth_of_field"]
        capabilities = {}
        for name in names:
            if name.startswith("r_") or name == "host_framerate":
                try:
                    read_cvar_value(name, self._request(name, allow_error=True))
                    capabilities[name] = True
                except ValueError:
                    capabilities[name] = False
            else:
                capabilities[name] = self._console_command_available(name) is not False
        self._probe_result = {"capabilities": capabilities, "demo": info, "stage": self._stage_map,
                              "live_tick_available": False, "camera_effect_verified": False,
                              "replay_tick_rate": None,
                              "note": "Stage session: no replay. Command availability only."}
        bridge = self._native_bridge()
        if bridge is None:
            raise RuntimeError("Stage mode needs the native camera bridge.")
        native = bridge.status()
        self._native_last_status = native
        self._probe_result["native_camera"] = native
        if native.get("state") in ("starting", "fault", "unsupported"):
            raise RuntimeError("Native camera is not ready: " + str(native.get("message") or native.get("state")))
        if int(native.get("frame_count", 0)) <= 0:
            raise RuntimeError("Native camera has not seen a rendered stage view.")
        needed = ("spec_goto", "cl_citadel_forceangles", "host_framerate", self.lens_cvar)
        missing = [name for name in needed if not capabilities.get(name)]
        if missing:
            raise RuntimeError("Required controls were not confirmed: " + ", ".join(missing) + ". Export diagnostics.")
        self._message("Stage camera controls found.", startup_stage="stage_ready")
        return self._probe_result

    # -- recording preparation ------------------------------------------------

    def _stage_prepare_recording(self, project=None, *, frozen=False):
        self._recording_replay = None
        self._recording_warmup = None
        if self._recorder_active():
            raise RuntimeError("Finish the current recording before preparing another.")
        self._require_probe()
        self._require_stage()
        bridge = self._native_bridge()
        if bridge is None:
            raise RuntimeError("Recording preparation requires the native camera.")
        pose = self._native_pose(bridge.status(), "applied_pose" if self._native_active else "original_pose")
        self.stop()
        self._stop_event.clear()
        if project is not None:
            project = Project.from_dict(project.to_dict())
            compile_effects(project)
            pose = project.evaluate(0)
        self.enter_native_flight(pose=pose)
        if project is None:
            self._resume_debug_view()
        # Started from Play hero, the hero's particles began fading just now.
        self._stage_wait_particles_settled()
        self._recording_replay = (self._session, self._session_name(), 0)
        self._message("Stage prepared for recording. Play the shot once, then finish recording.")

    def _stage_prepare_shot(self):
        if self._recorder_active():
            prepared, self._recording_replay = self._recording_replay, None
            self._recording_warmup = None
            if (prepared is None or prepared[0] is not self._session
                    or prepared[1] != self._session_name()):
                raise RuntimeError("This recording has no unused prepared shot. Finish recording and "
                                   "start a new recording before playing again.")
            self._wait_for_recorder_ready()
            return None
        self._recording_replay = None
        self._recording_warmup = None
        return None

    # -- playback ---------------------------------------------------------------

    def _stage_play(self, project, time=0, speed=1, rate=60, frozen=False, hide_hud=True):
        native = self._native_bridge()
        if native is None:
            raise RuntimeError("Stage mode needs the native camera bridge.")
        compile_effects(project)
        with self._op_lock:
            resume_free_camera = self._native_manual
            return_to_panel = self._note_playback_origin()
            if self._recorder_active():
                self._stop_before_new_shot(preserve_layers=True)
            else:
                self._stop_before_new_shot()
            self._native_pause_intent = None
            if self._playback_restore or self._restore:
                raise RuntimeError("Previous settings still need restoration. Reconnect and use Stop / restore before playing again.")
            self._stop_event.clear()
            self._require_probe()
            self._require_stage()
            self._stage_enter_camera_view()
            self._require_native_dof_support(project)
            project = Project.from_dict(project.to_dict())
            speed, rate = float(speed), float(rate)
            if not math.isfinite(speed) or not .05 <= speed <= 4:
                raise ValueError("Playback speed must be between 0.05 and 4.")
            export = getattr(self, "_export_timing", None)
            if export and export.get("speed"):
                speed = float(export["speed"])
            elif export is None:
                self._publish_stage_fixed_step(0, required=False)
            self.suspend_export_timing()
            if rate not in (30, 60, 120):
                raise ValueError("Choose a command rate of 30, 60, or 120.")
            start = self._shot_time(project, time)
            self._stage_prepare_shot()
            self._snapshot(project)
            self._playback_details = {"project": project.to_dict(), "start_time": start,
                                      "resume_free_camera": resume_free_camera,
                                      "return_to_panel": return_to_panel, "speed": speed,
                                      "rate": rate, "frozen": False, "hide_hud": bool(hide_hud),
                                      "camera_backend": "native", "stage": self._stage_map,
                                      "camera_rate": "main view callbacks",
                                      "clock": "stage QPC; speed / fps per view in fixed step"}
            if project.speed_keys:
                from . import speed_curve
                speed_map = speed_curve.compile_map(project.speed_keys, project.duration, speed)
                self._playback_details["speed_curve"] = {
                    "keys": len(project.speed_keys), "out_duration": speed_map.out_duration}
            self._playback_metrics = {"updates": 0, "requested_updates_per_second": rate,
                                      "elapsed_seconds": 0}
            self._playback_samples.clear()
            try:
                self._temporary_playback_value("engine_no_focus_sleep", 0.0)
                frame = project.evaluate(start)
                frame["cvars"] = {}
                self.resume_export_timing()
                self._native_active = True
                native.prepare(project, start, speed, False, self._session_name())
                self._native_last_status = native.status()
                self._require_native_demo(self._native_last_status)
                self._resume_debug_view()
                native.play()
                self._applied_pose = frame
                self._message("Playing the stage camera path at render time.", playing=True,
                              playback_error=None, time=start)
                self._thread = threading.Thread(target=self._run_stage_native,
                                                args=(project, start, speed, rate), daemon=True,
                                                name="DollyStagePlayback")
                try:
                    self._thread.start()
                except RuntimeError:
                    self._thread = None
                    raise
            except Exception as exc:
                if self._debug_view.suspended:
                    self._resume_debug_view()
                self._playback_details["error"] = str(exc)
                cleanup = self._finish_native_playback()
                if cleanup:
                    LOG.warning("Native stage startup cleanup: %s", cleanup)
                raise

    def _run_stage_native(self, project, start, speed, rate):
        """Monitor the native stage camera; the shot clock runs in the renderer."""
        bridge = self._native_bridge()
        began = time.perf_counter()
        last_fresh = began
        next_identity = began + 1
        previous_frame = None
        first_frame = None
        previous_phase = start
        expected_effects = len(project.evaluate(start)["cvars"])
        updates = 0
        finished = False
        failure = None
        identity_misses = 0
        waiter = FrameWait()
        try:
            while not self._stop_event.is_set():
                self._require_connection()
                now = time.perf_counter()
                status = bridge.status()
                if self._stop_event.is_set():
                    break
                self._native_last_status = status
                self._require_native_demo(status)
                if status.get("state") not in ("playing", "completed"):
                    raise RuntimeError("Native stage playback was interrupted. The camera remains held.")
                phase = float(status["phase"])
                if (not math.isfinite(phase) or phase < previous_phase - 1e-5
                        or phase > project.duration + 1e-5):
                    raise RuntimeError("Native stage camera time changed unexpectedly. Playback stopped.")
                frame_count = int(status["frame_count"])
                if previous_frame is not None and frame_count < previous_frame:
                    raise RuntimeError("The native view callback restarted unexpectedly. Relaunch the stage.")
                if frame_count != previous_frame:
                    last_fresh = now
                    if first_frame is None:
                        first_frame = frame_count
                paced = self._player_capture_pacing_active(now)
                if paced:
                    last_fresh = now
                if now - last_fresh > (15 if getattr(self, "_export_timing", None) is not None else 3):
                    raise RuntimeError("The native camera stopped receiving rendered views. Restore the game window and export diagnostics.")
                if now >= next_identity and not paced:
                    try:
                        self._require_stage(timeout=3)
                        identity_misses = 0
                    except ConsoleTimeout:
                        if (not self._player_capture_pacing_active(time.perf_counter())
                                and not self._fixed_step_writer_backpressure()):
                            identity_misses += 1
                            if identity_misses > 1:
                                raise
                    next_identity = time.perf_counter() + 1
                evaluated = project.evaluate(min(project.duration, max(0, phase)))
                if status.get("effect_count", 0) != expected_effects:
                    raise RuntimeError("Native effect count does not match the shot. Rebuild the complete Windows package.")
                if expected_effects and (status.get("effect_error", 0) or
                        abs(float(status.get("effect_phase", -1)) - phase) > 1e-9):
                    raise RuntimeError("Native effects did not acknowledge the camera phase. Playback stopped.")
                pose = self._native_pose(status)
                pose.update(time=phase, cvars=dict(evaluated.get("cvars", {})))
                self._applied_pose = pose
                updates += 1
                elapsed = max(0, time.perf_counter() - began)
                with self._state_lock:
                    self._state.update(time=phase, tick=None)
                    self._playback_samples.append(dict(status, time=phase, camera_backend="native"))
                    self._playback_metrics = {
                        "camera_backend": "native", "updates": updates, "elapsed_seconds": elapsed,
                        "monitor_updates_per_second": rate,
                        "rendered_view_updates": frame_count - first_frame,
                        "rendered_views_per_second": (frame_count - first_frame) / elapsed if elapsed else 0,
                        "native_frame_interval_ms": status.get("frame_interval_ms"),
                        "native_max_frame_interval_ms": status.get("max_frame_interval_ms")}
                if status.get("state") == "completed":
                    if abs(phase - project.duration) > 1e-5:
                        raise RuntimeError("Native completion did not reach the authored endpoint.")
                    finished = True
                    break
                previous_frame, previous_phase = frame_count, phase
                waiter.wait(max(0, 1 / rate - (time.perf_counter() - now)), self._stop_event)
        except Exception as exc:
            LOG.exception("Native stage playback stopped")
            failure = str(exc)
            if self._playback_details is not None:
                self._playback_details["error"] = failure
        finally:
            waiter.close()
            details = self._playback_details or {}
            # A stage shot from the Dolly UI comes back to it when it finishes
            # and also when it fails mid-playback, so the error banner shows.
            return_to_panel = ((finished or failure is not None)
                               and self._playback_return_to_panel(details))
            return_to_flight = (finished and bool(details.get("resume_free_camera"))
                                and not self._recorder_active())
            restoration = self._finish_native_playback(return_to_flight=return_to_flight,
                                                       return_to_panel=return_to_panel)
            if failure or restoration:
                self._message(" ".join(part for part in (failure, restoration) if part),
                              playing=False, playback_error=failure or restoration)
            elif finished and return_to_panel:
                self._message("Stage shot finished. Back in the Dolly UI.",
                              playing=False, shot_finished=True,
                              paused_flight=bool(return_to_flight and self._native_manual))
            elif finished and return_to_flight and self._native_manual:
                self._message("Cinematic finished. Free camera controls are ready.",
                              playing=False, paused_flight=True)
            elif finished:
                self._message("Stage shot finished. The final camera is held; Stop / restore returns the game view.",
                              playing=False, shot_finished=True)

    def _stage_handoff(self):
        """No replay spectator to settle: keep the final stage view held."""
        bridge = self._native_bridge()
        if bridge is None or not self._native_active:
            return
        if not self._alive():
            self._native_active = False
            return
        status = bridge.status()
        self._native_last_status = status
        try:
            self._require_native_demo(status)
        except Exception:
            bridge.release()
            self._native_active = False
            return
        if status.get("state") == "playing":
            bridge.hold()
        self._native_handoff_details = {"verified": True, "pending": False, "method": "stage_hold"}
