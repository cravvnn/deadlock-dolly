"""Replay UI, spectator-hero and own-health-panel handoff shared by the controller.

Methods moved verbatim out of the controller into a mixin so this stateful
handoff owns its own module while remaining on the Controller instance. The
controller re-exports the extracted constant for existing callers and tests.
"""
from __future__ import annotations

import logging
import time

from .camera_commands import numeric
from .convar_response import read_cvar_value

LOG = logging.getLogger("dolly")
OWN_HEALTH_HUD = "citadel_hud_hide_own_health"


class GameUiHandoffMixin:
    def toggle_game_ui(self, enabled=None, *, _preserve_participant=False, _allow_during_recording=False):
        """Hand camera/mouse ownership to Deadlock's match/hero HUD, or return.

        Stays directly on the live Fast Replay Stream with zero reload: Deadlock's
        match HUD (clickable top hero portraits, abilities, minimap, follow camera)
        is shown via ``citadel_hud_visible 1; hud_free_cursor 1`` while Valve's
        classic bottom replay scrubber stays hidden (``citadel_hide_replay_hud 1``).
        """
        with self._op_lock:
            enabled = not self._game_ui_visible if enabled is None else enabled
            if not isinstance(enabled, bool):
                raise ValueError("Game UI visibility must be a boolean.")
            if not enabled:
                self._require_probe()
            elif (not _allow_during_recording
                  and callable(getattr(self, "_recorder_active", None))
                  and self._recorder_active()):
                if self._stage_map:
                    raise RuntimeError("Finish recording before playing the hero.")
                raise RuntimeError("Finish recording before opening the game UI.")
            self._require_demo(require_tick=False)
            # Deadlock has no registered `demoui` command in the reviewed build.
            # These readable cvars control the hero HUD and its real cursor;
            # explicit values also survive manual UI changes and delayed events.
            self._remember_game_ui_settings()
            bridge = self._native_bridge()
            configure = getattr(bridge, "configure_editor", None)
            if callable(configure):
                configure(owner="game_ui")
            if self._console_open:
                self.toggle_console(enabled=False)
                if callable(configure):
                    configure(owner="game_ui")
            if enabled and self._stage_map:
                return self._stage_play_hero()
            if enabled:
                if _preserve_participant:
                    self._halt(native_action="release", _preserve_participant=True)
                else:
                    self._halt(native_action="release")
                self._invalidate_paused_camera()
                restoration_error = self._restore_playback_settings()
                if restoration_error:
                    raise RuntimeError(restoration_error)
                self._restore_spectator_view()
                hero_pending = False
                try:
                    self._restore_spectator_hero()
                except (RuntimeError, ValueError, OSError) as exc:
                    # A stock HUD context that cannot be verified must not block
                    # the hero-HUD return; keep the saved hero pending instead.
                    LOG.warning("Saved spectator hero handoff remains pending: %s", exc)
                    hero_pending = True
                values = {"citadel_hud_visible": 1, "citadel_hide_replay_hud": 1, "hud_free_cursor": 1}
                if OWN_HEALTH_HUD in self._game_ui_restore:
                    values[OWN_HEALTH_HUD] = self._game_ui_restore[OWN_HEALTH_HUD]
                if hero_pending:
                    values = self._defer_health_reveal(values, keep_hud=True)
                    health_pending = True
                else:
                    values, health_pending = self._safe_health_hud_values(values, keep_hud=True)
                    values, deferred = self._require_own_health_hud(values, keep_hud=True)
                    health_pending = health_pending or deferred
                self._request("; ".join(name + " " + numeric(value) for name, value in values.items()))
                self._verify_game_ui_values(values)
                self._game_ui_visible = True
                self._message("Deadlock owns the camera and hero HUD. Select a hero, then return to Dolly editing."
                              + (" Health panel restoration awaits a valid hero view." if health_pending else ""))
                return self.status()
            camera_live = (bridge is not None and bridge.status().get("state") == "armed")
            editor_status = getattr(bridge, "editor_status", None)
            native_manual_live = (
                bool(editor_status().get("manual_active", True))
                if callable(editor_status) else True
            )
            if self._game_ui_visible or not (self._native_active and self._native_manual
                                             and camera_live and native_manual_live):
                self.enter_native_flight()
            else:
                self._hide_game_ui()
                if callable(configure):
                    configure(owner="flight")
            self._game_ui_visible = False
            return self.status()

    def toggle_true_pov(self, enabled=None, *, roster_player=None):
        """Enter or leave Dolly's native Replay True POV without Deadlock's F9 demo UI.

        Uses Deadlock's live spectator follow camera with ``hud_free_cursor 0`` and
        ``citadel_hide_replay_hud 1`` so Replay F9 / True POV never steals the
        cursor or opens Valve's legacy F9 overlay. Stage F9 (``Play hero``) is
        untouched and continues to use ``toggle_game_ui``.
        """
        with self._op_lock:
            if self._stage_map:
                return self.toggle_game_ui(enabled=enabled)
            target_on = (not bool(getattr(self, "_follow_active", False))) if enabled is None else bool(enabled)
            if not target_on:
                if getattr(self, "_follow_active", False):
                    stop_fn = getattr(self, "stop_game_follow", None)
                    if callable(stop_fn):
                        stop_fn()
                try:
                    self._hide_game_ui()
                except Exception:
                    pass
                self._game_ui_visible = False
                self.enter_native_flight()
                self._message("Returned to Dolly free camera.")
                return self.status()
            self._require_demo(require_tick=False)
            bridge = self._native_bridge()
            roster_players = []
            if callable(getattr(bridge, "editor_roster", None)):
                roster = bridge.editor_roster() or {}
                roster_players = list(roster.get("players") or [])
            player = dict(roster_player) if isinstance(roster_player, dict) else None
            if player is not None and roster_players:
                want_handle = player.get("handle")
                matched = next((dict(p) for p in roster_players if p.get("handle") == want_handle), None)
                player = matched
            if getattr(self, "_follow_active", False):
                # Keep the currently followed hero intact unless the caller explicitly
                # requested a different valid roster hero.
                pf = getattr(self, "_participant_follow", None)
                cur_handle = pf.get("handle") if isinstance(pf, dict) else None
                if player is None or (cur_handle is not None and player.get("handle") == cur_handle):
                    self._request("citadel_hud_visible 1; citadel_hide_replay_hud 1; "
                                  "citadel_hud_hide_own_health 0; hud_free_cursor 0")
                    self._game_ui_visible = False
                    self._message("True POV active on current followed hero.")
                    return self.status()
            if player is None and roster_players:
                player = dict(roster_players[0])
            from .follow_camera import FollowSettings
            settings = getattr(self, "_follow_settings", None)
            if not isinstance(settings, FollowSettings):
                settings = FollowSettings()
            if player is not None and callable(getattr(self, "start_selected_game_follow", None)):
                pause_fn = getattr(self, "pause_replay", None)
                if getattr(self, "_playing", False) and callable(pause_fn):
                    try:
                        pause_fn()
                    except Exception:
                        pass
                self.start_selected_game_follow(settings, player, _from_panel=True)
                # Show clean player POV HUD (health/abilities) while keeping Valve's F9 replay bar hidden.
                self._request("citadel_hud_visible 1; citadel_hide_replay_hud 1; "
                              "citadel_hud_hide_own_health 0; hud_free_cursor 0")
                self._game_ui_visible = False
                self._message("True POV active (Replay F9 native demo UI bypassed).")
                return self.status()
            # Fallback when roster has not populated yet: release only the manual
            # camera override (keeping the Kara overlay alive) into clean spectator
            # view without showing hud_free_cursor or native F9 UI.
            self._remember_game_ui_settings()
            if "citadel_spectator_mode" not in self._game_ui_restore:
                cur_spec = read_cvar_value("citadel_spectator_mode", self._request("citadel_spectator_mode"))
                if cur_spec is not None:
                    self._game_ui_restore["citadel_spectator_mode"] = cur_spec
            if callable(getattr(bridge, "release_camera", None)):
                try:
                    bridge.release_camera()
                except Exception:
                    pass
            self._native_manual = False
            self._request("citadel_spectator_mode 3; citadel_hud_visible 1; "
                          "citadel_hide_replay_hud 1; citadel_hud_hide_own_health 0; hud_free_cursor 0")
            self._game_ui_visible = False
            self._message("True POV active.")
            return self.status()

    def set_ally_enemy_team_colors(self, enabled: bool):
        """Switch Deadlock's POV team/minimap color scheme via ``citadel_use_spectator_team_colors``.

        Verified on Build 6959: ``citadel_use_spectator_team_colors 0`` switches
        the live HUD & minimap to Ally-Green / Enemy-Red POV colors; ``1`` uses
        Amber / Sapphire spectator colors. Original value is journaled in
        ``_game_ui_restore`` and restored on Stop / Close (and cleared immediately
        when switched back to its original value so playback is never blocked).
        """
        with self._op_lock:
            if self._stage_map:
                return self.status()
            cvar = "citadel_use_spectator_team_colors"
            if cvar not in self._game_ui_restore:
                cur = read_cvar_value(cvar, self._request(cvar))
                if cur is not None:
                    self._game_ui_restore[cvar] = cur
            want = 0 if enabled else 1
            self._request(f"{cvar} {want}")
            if self._game_ui_restore.get(cvar) == want:
                self._game_ui_restore.pop(cvar, None)
            return self.status()

    def _detach_spectator_view(self):
        self._remember_spectator_hero()
        self._suppress_own_health_hud()
        name = "citadel_spectator_mode"
        current = read_cvar_value(name, self._request(name))
        if current not in (0, 1, 2, 3):
            raise RuntimeError("The game's spectator mode is unrecognized; camera handoff stopped.")
        self._game_ui_restore.setdefault(name, current)
        if current != 1:
            self._request(name + " 1")
            self._verify_game_ui_values({name: 1})

    def _restore_spectator_view(self):
        name = "citadel_spectator_mode"
        if name in self._game_ui_restore:
            self._suppress_own_health_hud()
            value = self._game_ui_restore[name]
            self._request(name + " " + numeric(value))
            self._verify_game_ui_values({name: value})
            del self._game_ui_restore[name]

    def _remember_spectator_hero(self):
        command = getattr(self._session, 'command', ())
        bridge = self._native_bridge()
        if (self._game_hero_restore is not None or not isinstance(command, (tuple, list)) or not command
                or not callable(getattr(bridge, 'editor_roster', None))):
            return
        from .follow_target import FollowTargetMonitor
        monitor = None
        try:
            monitor = FollowTargetMonitor(self._session)
            selected = monitor.sample_target(require_chase=False)
            roster = bridge.editor_roster()
            matches = [p for p in (roster or {}).get('players', [])
                       if p.get('handle') == selected['handle'] and p.get('model_path')]
            if len(matches) == 1:
                self._game_hero_restore = (self._session, self._demo, matches[0]['model_path'])
        except (RuntimeError, ValueError, OSError) as exc:
            LOG.info('No verified spectator hero to preserve: %s', exc)
        finally:
            if monitor is not None:
                monitor.close()

    def _restore_spectator_hero(self):
        if self._game_hero_restore is None:
            return
        session, demo, model_path = self._game_hero_restore
        if self._session is not session or self._demo != demo:
            raise RuntimeError('Saved spectator hero belongs to a different replay session.')
        if self._native_active or self._native_manual:
            raise RuntimeError('Release Dolly camera before restoring the game hero.')
        self._require_demo(require_tick=False)
        from .follow_target import FollowTargetMonitor, valid_pawn_identity
        bridge = self._native_bridge()
        def fresh_player():
            roster = bridge.editor_roster()
            matches = [p for p in (roster or {}).get('players', []) if p.get('model_path') == model_path]
            if not (roster or {}).get('available') or len(matches) != 1:
                raise RuntimeError('Saved spectator hero is absent or ambiguous in the current replay.')
            row = matches[0]
            if not valid_pawn_identity(row.get('handle'), row.get('entity_index')) or not row.get('model'):
                raise RuntimeError('Saved spectator hero has no verified current identity.')
            return row
        monitor = FollowTargetMonitor(session)
        try:
            monitor.sample_selection_context()
            expected = fresh_player()
            self._suppress_own_health_hud()
            self._request('spec_target ' + str(expected['entity_index']))
            deadline = time.monotonic() + 5
            last_error = None
            while True:
                self._require_demo(require_tick=False)
                current = fresh_player()
                if any(current.get(key) != expected.get(key) for key in ('handle', 'entity_index', 'model', 'model_path')):
                    raise RuntimeError('Saved spectator hero identity changed during handoff.')
                try:
                    selected = monitor.sample_health_hud_context()
                    if selected['handle'] != expected['handle']:
                        raise RuntimeError('The game did not select the saved spectator hero.')
                    self._game_hero_restore = None
                    return
                except (RuntimeError, ValueError, OSError) as exc:
                    last_error = exc
                    text = str(exc).lower()
                    if ("reviewed build" in text or "predicates differ" in text
                            or "object type differs" in text):
                        raise RuntimeError('Saved spectator hero handoff remains pending: ' + str(exc)) from exc
                if time.monotonic() >= deadline:
                    raise RuntimeError('Saved spectator hero handoff remains pending: ' + str(last_error))
                time.sleep(.05)
        finally:
            monitor.close()

    def _remember_game_ui_settings(self):
        names = ("citadel_hud_visible", "citadel_hide_replay_hud", "hud_free_cursor")
        missing = [name for name in names if name not in self._game_ui_restore]
        output = self._request("; ".join(names))
        current = {name: read_cvar_value(name, output) for name in names}
        own_health = self._own_health_hud_value()
        if own_health is not None:
            current[OWN_HEALTH_HUD] = own_health
            if OWN_HEALTH_HUD not in self._game_ui_restore:
                missing.append(OWN_HEALTH_HUD)
        self._game_ui_restore.update({name: self._playback_restore.get(name, value)
                                      for name, value in current.items() if name in missing})

    def _hide_game_ui(self):
        values = {"citadel_hud_visible": 0, "citadel_hide_replay_hud": 1, "hud_free_cursor": 0}
        if OWN_HEALTH_HUD in self._game_ui_restore:
            values[OWN_HEALTH_HUD] = 1
        values, _ = self._require_own_health_hud(values)
        self._request("; ".join(name + " " + numeric(value) for name, value in values.items()))
        self._verify_game_ui_values(values)

    def _verify_game_ui_values(self, values):
        output = self._request("; ".join(values))
        for name, expected in values.items():
            if read_cvar_value(name, output) != expected:
                raise RuntimeError("The game did not apply " + name + ". Retry the replay UI control.")

    def _own_health_hud_value(self):
        command = getattr(self._session, 'command', ())
        if not isinstance(command, (tuple, list)) or not command:
            return None
        from .follow_capabilities import FollowCapabilityMonitor
        monitor = None
        try:
            monitor = FollowCapabilityMonitor(self._session)
            return monitor.sample_own_health()['value']
        except (RuntimeError, ValueError, OSError) as exc:
            LOG.info("Optional health HUD panel control unavailable: %s", exc)
            return None
        finally:
            if monitor is not None:
                monitor.close()

    def _suppress_own_health_hud(self):
        value = self._own_health_hud_value()
        if value is not None:
            self._game_ui_restore.setdefault(OWN_HEALTH_HUD, value)
            for name, hidden in (('citadel_hud_visible', 0), ('citadel_hide_replay_hud', 1)):
                current = read_cvar_value(name, self._request(name))
                self._game_ui_restore.setdefault(name, self._playback_restore.get(name, current))
                if current != hidden:
                    self._request(name + ' ' + numeric(hidden))
                    self._verify_game_ui_values({name: hidden})
            if value != 1:
                self._request(OWN_HEALTH_HUD + ' 1')
                self._verify_game_ui_values({OWN_HEALTH_HUD: 1})

    def _require_own_health_hud(self, values, *, keep_hud=False):
        if OWN_HEALTH_HUD in values and self._own_health_hud_value() is None:
            raise RuntimeError('Health HUD panel verification is unavailable; saved settings remain pending.')
        if (values.get(OWN_HEALTH_HUD) == 0 or
                ((values.get('citadel_hud_visible') == 1 or values.get('citadel_hide_replay_hud') == 0) and
                 (OWN_HEALTH_HUD in self._game_ui_restore or self._own_health_hud_value() is not None))):
            try:
                self._verify_health_hud_handoff()
            except (RuntimeError, ValueError, OSError) as exc:
                LOG.info('Health panel reveal deferred: %s', exc)
                return self._defer_health_reveal(values, keep_hud=keep_hud), True
        return dict(values), False

    def _verify_health_hud_handoff(self):
        if self._native_active or self._native_manual:
            raise RuntimeError('Dolly still owns the camera; health panel restoration remains pending.')
        self._require_demo(require_tick=False)
        from .follow_target import FollowTargetMonitor
        monitor = None
        try:
            monitor = FollowTargetMonitor(self._session)
            monitor.sample_health_hud_context()
        finally:
            if monitor is not None:
                monitor.close()

    def _safe_health_hud_values(self, values, *, keep_hud=False):
        values = dict(values)
        reveal_health = values.get(OWN_HEALTH_HUD) == 0
        reveal_hud = (values.get('citadel_hud_visible') == 1 and
                      (OWN_HEALTH_HUD in self._game_ui_restore or self._own_health_hud_value() is not None))
        reveal_replay = (values.get('citadel_hide_replay_hud') == 0 and
                         (OWN_HEALTH_HUD in self._game_ui_restore or self._own_health_hud_value() is not None))
        if not reveal_health and not reveal_hud and not reveal_replay:
            return values, False
        try:
            self._verify_health_hud_handoff()
        except (RuntimeError, ValueError, OSError) as exc:
            LOG.info('Health panel reveal deferred: %s', exc)
            return self._defer_health_reveal(values, keep_hud=keep_hud), True
        return values, False

    def _defer_health_reveal(self, values, *, keep_hud=False):
        values = dict(values)
        if OWN_HEALTH_HUD in values and values[OWN_HEALTH_HUD] == 0:
            self._game_ui_restore.setdefault(OWN_HEALTH_HUD, 0)
            values[OWN_HEALTH_HUD] = 1
        if not keep_hud:
            if values.get('citadel_hud_visible') == 1:
                self._game_ui_restore.setdefault('citadel_hud_visible', 1)
                values['citadel_hud_visible'] = 0
            if values.get('citadel_hide_replay_hud') == 0:
                self._game_ui_restore.setdefault('citadel_hide_replay_hud', 0)
                values['citadel_hide_replay_hud'] = 1
        return values

    def _health_panel_held(self, *, require_full_hud=True):
        """An intentional own-health hide that can span shots or a guarded reload.

        ``require_full_hud`` keeps the stricter reload rule: the main HUD hide
        must still be in place so an in-process replay reload cannot expose the
        panel. Playback only needs the own-health panel to stay safely hidden,
        so it passes ``require_full_hud=False`` and is not dead-ended once the
        main HUD has been restored and a verified health handoff is unavailable.
        """
        originals = self._game_ui_restore
        if (self._native_active or self._native_manual or not originals
                or set(originals) - {OWN_HEALTH_HUD, 'citadel_hud_visible', 'citadel_hide_replay_hud',
                                     'citadel_use_spectator_team_colors'}
                or (OWN_HEALTH_HUD in originals and originals[OWN_HEALTH_HUD] != 0)
                or self._own_health_hud_value() != 1):
            return False
        for name, original, hidden in (('citadel_hud_visible', 1, 0), ('citadel_hide_replay_hud', 0, 1)):
            current = read_cvar_value(name, self._request(name))
            if name not in originals:
                if require_full_hud and current != hidden:
                    return False
                continue
            if originals[name] != original or current != hidden:
                return False
        return True

    def _restore_game_ui_settings(self):
        if not self._game_ui_restore and self._game_hero_restore is None:
            return None
        process = getattr(self._session, "process", None)
        if process is None or process.poll() is not None:
            # The process that held these temporary settings is gone; a new
            # launch starts from the saved configuration, so drop the stale
            # journal silently instead of warning on every future launch.
            self._game_ui_restore.clear()
            self._game_hero_restore = None
            self._replay_hud_restore = {}
            self._replay_hud_session = None
            return None
        try:
            self._require_connection()
            self._restore_spectator_view()
            try:
                self._restore_spectator_hero()
            except (RuntimeError, ValueError, OSError) as exc:
                # A hero handoff that cannot verify must not hold the whole HUD/
                # cursor restore hostage; keep it pending and restore the rest so
                # playback and export are not dead-ended by a cosmetic panel.
                LOG.warning("Saved spectator hero handoff remains pending: %s", exc)
            requested = dict(self._game_ui_restore)
            if (not self._stage_map
                    and callable(getattr(self, "_fast_active", None))
                    and self._fast_active()
                    and "citadel_hide_replay_hud" in requested):
                requested["citadel_hide_replay_hud"] = 1
            values, health_pending = self._safe_health_hud_values(requested, keep_hud=True)
            values, deferred = self._require_own_health_hud(values, keep_hud=True)
            health_pending = health_pending or deferred
            self._request("; ".join(name + " " + numeric(value) for name, value in values.items()))
            self._verify_game_ui_values(values)
            for name in values:
                if values[name] == requested.get(name):
                    self._game_ui_restore.pop(name, None)
            self._game_ui_visible = False
            if health_pending:
                return ('Health panel restoration is pending. Open replay controls, select a hero '
                        'and wait for its camera, then return to Dolly and use Stop / restore.')
        except (RuntimeError, ValueError, OSError) as exc:
            LOG.warning("Replay UI restoration remains pending: %s", exc)
            return "Replay UI settings could not be restored; reconnect and use Stop / restore. " + str(exc)
        return None
