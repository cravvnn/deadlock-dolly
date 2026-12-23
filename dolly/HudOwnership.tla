---- MODULE HudOwnership ----
EXTENDS Naturals
\* Who owns the game HUD cvars (citadel_hud_visible, citadel_hud_hide_own_health,
\* r_drawviewmodel, citadel_hide_replay_hud) in dolly/controller.py,
\* dolly/game_ui_handoff.py, and dolly/hud_presets.py:
\*   pb   = _playback_restore     (_prepare_playback_settings / _restore_playback_settings)
\*   rh   = _replay_hud_restore   (_apply_replay_hud / _restore_replay_hud)
\*   ui   = _game_ui_restore      (_remember_game_ui_settings / _restore_game_ui_settings)
\*   pbVm = _playback_restore["r_drawviewmodel"]
\* Covers Play with or without Hide HUD, mid-shot per-camera-kind HUD preset
\* transitions (W1-8: free/path/follow/pov -> clean/clean_killfeed/broadcast/pov_full),
\* pause/resume during a shot (toggle_replay), shot finish (_finish_playback),
\* POV finish and retry (finish_pov_recording), failed Follow selection
\* (start_selected_game_follow), and Stop (_halt + stop).
VARIABLES pc, game, pb, rh, ui, worker, hide, showHud, pov, uiShown, fails, stopErr,
          kind, preset, viewmodel, pbVm, heroVerified
vars == <<pc, game, pb, rh, ui, worker, hide, showHud, pov, uiShown, fails, stopErr,
          kind, preset, viewmodel, pbVm, heroVerified>>

Values == {"user", "hidden", "shown", "pov_own_health"}
Journal == {"none", "user", "hidden", "shown", "pov_own_health"}
Kinds == {"free", "path", "follow", "pov"}
Presets == {"clean", "clean_killfeed", "broadcast", "pov_full"}
VmValues == {"user", "hidden", "shown"}
VmJournal == {"none", "user", "hidden", "shown"}
StopPhases == {"halt", "restorePb", "restoreUi"}
Restore(j) == IF j = "none" THEN game ELSE j
Keep(j) == IF j = "none" THEN game ELSE j
RestoreVm(j) == IF j = "none" THEN viewmodel ELSE j
KeepVm(j) == IF j = "none" THEN viewmodel ELSE j
Clean == pb = "none" /\ rh = "none" /\ ui = "none" /\ pbVm = "none"
\* toggle_replay: a live shot whose restore journal holds the HUD keys owns them.
OwnsHud == worker /\ pb # "none"

PresetGameValue(p, hv) ==
    IF p \in {"clean", "clean_killfeed"} THEN "hidden"
    ELSE IF p = "broadcast" THEN "shown"
    ELSE IF hv THEN "pov_own_health" ELSE "shown"

PresetVmValue(p) == IF p = "pov_full" THEN "shown" ELSE "hidden"

Init == /\ pc = "idle" /\ game = "user" /\ pb = "none" /\ rh = "none" /\ ui = "none"
        /\ worker = FALSE /\ hide = FALSE /\ showHud \in BOOLEAN /\ pov = FALSE
        /\ uiShown = FALSE /\ fails = 0 /\ stopErr = FALSE
        /\ kind = "free" /\ preset = "clean" /\ viewmodel = "user" /\ pbVm = "none"
        /\ heroVerified = FALSE

\* play(): Stop first, then hide the HUD if asked and start the worker.
Play == /\ pc \in {"idle", "stopped"} /\ Clean /\ ~worker
        /\ hide' \in BOOLEAN
        /\ pb' = IF hide' THEN game ELSE "none"
        /\ game' = IF hide' THEN "hidden" ELSE game
        /\ worker' = TRUE /\ pc' = "shot" /\ kind' = "path" /\ preset' = "clean"
        /\ heroVerified' = FALSE
        /\ UNCHANGED <<rh, ui, showHud, pov, uiShown, fails, stopErr, viewmodel, pbVm>>

\* Mid-shot / active-mode per-camera-kind HUD preset switch (W1-8).
\* Never allowed when gameUi owns the UI; never overwrites an existing pb/pbVm
\* journal; never exposes own-health HUD without a verified hero context;
\* when a shot has hide=TRUE, only clean presets may run (ShotHidesHud).
SwitchCameraKindPreset ==
        /\ ((pc \in {"shot", "follow"} /\ ~uiShown) \/ (pc = "pov" /\ pov))
        /\ \E k \in Kinds, p \in Presets, hv \in BOOLEAN :
             /\ (pc = "shot" /\ hide => p \in {"clean", "clean_killfeed"})
             /\ (k # "pov" => ~hv)
             /\ kind' = k /\ preset' = p /\ heroVerified' = hv
             /\ pb' = IF ui = "none" /\ rh = "none" THEN Keep(pb) ELSE pb
             /\ pbVm' = KeepVm(pbVm)
             /\ game' = PresetGameValue(p, hv)
             /\ viewmodel' = PresetVmValue(p)
        /\ UNCHANGED <<pc, rh, ui, worker, hide, showHud, pov, uiShown, fails, stopErr>>

PauseShot == /\ pc = "shot" /\ pc' = "shotPaused"
             /\ (IF OwnsHud
                 THEN UNCHANGED <<game, rh>>
                 ELSE /\ game' = Restore(rh) /\ rh' = "none")
             /\ UNCHANGED <<pb, ui, worker, hide, showHud, pov, uiShown, fails, stopErr,
                            kind, preset, viewmodel, pbVm, heroVerified>>

ResumeShot == /\ pc = "shotPaused" /\ pc' = "shot"
              /\ (IF OwnsHud
                  THEN UNCHANGED <<game, rh>>
                  ELSE /\ rh' = Keep(rh)
                       /\ game' = IF showHud THEN "shown" ELSE "hidden")
              /\ UNCHANGED <<pb, ui, worker, hide, showHud, pov, uiShown, fails, stopErr,
                             kind, preset, viewmodel, pbVm, heroVerified>>

\* _finish_playback on the worker: replay HUD first, then playback journal + viewmodel.
Finish == /\ pc = "shot" /\ pc' = "finished" /\ worker' = FALSE
          /\ game' = IF pb # "none" THEN pb ELSE Restore(rh)
          /\ viewmodel' = RestoreVm(pbVm)
          /\ pb' = "none" /\ rh' = "none" /\ pbVm' = "none"
          /\ UNCHANGED <<ui, hide, showHud, pov, uiShown, fails, stopErr,
                         kind, preset, heroVerified>>
FinishFail == /\ pc = "shot" /\ pb # "none" /\ fails = 0 /\ fails' = 1
              /\ pc' = "finished" /\ worker' = FALSE
              /\ game' = Restore(rh) /\ rh' = "none"
              /\ UNCHANGED <<pb, ui, hide, showHud, pov, uiShown, stopErr,
                             kind, preset, viewmodel, pbVm, heroVerified>>

\* prepare_pov_recording: remember the UI once, then hide it for recording.
PovStart == /\ pc \in {"idle", "stopped", "gameUi"} /\ pb = "none" /\ rh = "none" /\ pbVm = "none" /\ ~worker
            /\ ui' = Keep(ui) /\ game' = "hidden" /\ pov' = TRUE /\ uiShown' = TRUE
            /\ pc' = "pov" /\ kind' = "pov" /\ preset' = "clean" /\ heroVerified' = TRUE
            /\ UNCHANGED <<pb, rh, worker, hide, showHud, fails, stopErr, viewmodel, pbVm>>
PovFinish == /\ pc \in {"pov", "povPending"} /\ pov
             /\ game' = Restore(ui) /\ ui' = "none" /\ pov' = FALSE /\ uiShown' = TRUE
             /\ viewmodel' = RestoreVm(pbVm) /\ pb' = "none" /\ pbVm' = "none"
             /\ pc' = "idle" /\ heroVerified' = FALSE
             /\ UNCHANGED <<rh, worker, hide, showHud, fails, stopErr, kind, preset>>
PovFinishFail == /\ pc \in {"pov", "povPending"} /\ pov /\ fails = 0 /\ fails' = 1
                 /\ pov' = pov /\ pc' = "povPending"
                 /\ UNCHANGED <<game, pb, rh, ui, worker, hide, showHud, uiShown, stopErr,
                                kind, preset, viewmodel, pbVm, heroVerified>>
\* A finish with nothing pending returns at once and reports success.
PovNothingPending == /\ pc = "povPending" /\ ~pov /\ pc' = "idle"
                     /\ UNCHANGED <<game, pb, rh, ui, worker, hide, showHud, pov, uiShown, fails, stopErr,
                                    kind, preset, viewmodel, pbVm, heroVerified>>

\* start_selected_game_follow: hand over to the replay UI, then hide it.
FollowOk == /\ pc \in {"idle", "stopped", "gameUi"} /\ pb = "none" /\ rh = "none" /\ pbVm = "none" /\ ~worker
            /\ ui' = Keep(ui) /\ game' = "hidden" /\ uiShown' = FALSE /\ pc' = "follow"
            /\ kind' = "follow" /\ preset' = "clean" /\ heroVerified' = FALSE
            /\ UNCHANGED <<pb, rh, worker, hide, showHud, pov, fails, stopErr, viewmodel, pbVm>>
FollowFail == /\ pc \in {"idle", "stopped", "gameUi"} /\ pb = "none" /\ rh = "none" /\ pbVm = "none" /\ ~worker
              /\ ui' = Keep(ui) /\ game' = "shown" /\ uiShown' = TRUE /\ pc' = "gameUi"
              /\ heroVerified' = FALSE
              /\ UNCHANGED <<pb, rh, worker, hide, showHud, pov, fails, stopErr, kind, preset, viewmodel, pbVm>>
FollowFailHidden == /\ pc \in {"idle", "stopped", "gameUi"} /\ pb = "none" /\ rh = "none" /\ pbVm = "none" /\ ~worker
                    /\ fails = 0 /\ fails' = 1
                    /\ ui' = Keep(ui) /\ game' = "hidden" /\ uiShown' = FALSE /\ pc' = "gameUi"
                    /\ heroVerified' = FALSE
                    /\ UNCHANGED <<pb, rh, worker, hide, showHud, pov, stopErr, kind, preset, viewmodel, pbVm>>

\* stop(): _halt joins the worker, then each journal is restored in turn. A
\* failed step keeps its journal and Stop continues.
RequestStop == /\ pc \notin StopPhases /\ pc' = "halt" /\ stopErr' = FALSE
               /\ UNCHANGED <<game, pb, rh, ui, worker, hide, showHud, pov, uiShown, fails,
                              kind, preset, viewmodel, pbVm, heroVerified>>
HaltWorker == /\ pc = "halt" /\ worker /\ worker' = FALSE
              /\ UNCHANGED <<pc, game, pb, rh, ui, hide, showHud, pov, uiShown, fails, stopErr,
                             kind, preset, viewmodel, pbVm, heroVerified>>
HaltHud == /\ pc = "halt" /\ ~worker /\ game' = Restore(rh) /\ rh' = "none" /\ pc' = "restorePb"
           /\ UNCHANGED <<pb, ui, worker, hide, showHud, pov, uiShown, fails, stopErr,
                          kind, preset, viewmodel, pbVm, heroVerified>>
HaltHudFail == /\ pc = "halt" /\ worker = FALSE /\ fails = 0 /\ fails' = 1 /\ stopErr' = TRUE /\ pc' = "restorePb"
               /\ UNCHANGED <<game, pb, rh, ui, worker, hide, showHud, pov, uiShown,
                              kind, preset, viewmodel, pbVm, heroVerified>>
RestorePb == /\ pc = "restorePb" /\ game' = Restore(pb) /\ pb' = "none"
             /\ viewmodel' = RestoreVm(pbVm) /\ pbVm' = "none" /\ pc' = "restoreUi"
             /\ UNCHANGED <<rh, ui, worker, hide, showHud, pov, uiShown, fails, stopErr,
                            kind, preset, heroVerified>>
RestorePbFail == /\ pc = "restorePb" /\ fails = 0 /\ fails' = 1 /\ stopErr' = TRUE /\ pc' = "restoreUi"
                 /\ UNCHANGED <<game, pb, rh, ui, worker, hide, showHud, pov, uiShown,
                                kind, preset, viewmodel, pbVm, heroVerified>>
RestoreUi == /\ pc = "restoreUi" /\ game' = Restore(ui) /\ ui' = "none" /\ pc' = "stopped"
             /\ uiShown' = (uiShown /\ ui = "none") /\ heroVerified' = FALSE
             /\ UNCHANGED <<pb, rh, worker, hide, showHud, pov, fails, stopErr,
                            kind, preset, viewmodel, pbVm>>
RestoreUiFail == /\ pc = "restoreUi" /\ fails = 0 /\ fails' = 1 /\ stopErr' = TRUE /\ pc' = "stopped"
                 /\ UNCHANGED <<game, pb, rh, ui, worker, hide, showHud, pov, uiShown,
                                kind, preset, viewmodel, pbVm, heroVerified>>

Next == \/ Play \/ SwitchCameraKindPreset \/ PauseShot \/ ResumeShot \/ Finish \/ FinishFail
        \/ PovStart \/ PovFinish \/ PovFinishFail \/ PovNothingPending
        \/ FollowOk \/ FollowFail \/ FollowFailHidden
        \/ RequestStop \/ HaltWorker \/ HaltHud \/ HaltHudFail
        \/ RestorePb \/ RestorePbFail \/ RestoreUi \/ RestoreUiFail
Spec == Init /\ [][Next]_vars

TypeOK == /\ pc \in {"idle", "shot", "shotPaused", "finished", "pov", "povPending",
                     "follow", "gameUi", "stopped"} \cup StopPhases
          /\ game \in Values /\ pb \in Journal /\ rh \in Journal /\ ui \in Journal
          /\ worker \in BOOLEAN /\ hide \in BOOLEAN /\ showHud \in BOOLEAN
          /\ pov \in BOOLEAN /\ uiShown \in BOOLEAN /\ fails \in 0..1 /\ stopErr \in BOOLEAN
          /\ kind \in Kinds /\ preset \in Presets /\ viewmodel \in VmValues
          /\ pbVm \in VmJournal /\ heroVerified \in BOOLEAN
\* No journal ever saves one of Dolly's own values as the user's original.
NoDollyOriginal == /\ pb \in {"none", "user"} /\ rh \in {"none", "user"} /\ ui \in {"none", "user"}
                   /\ pbVm \in {"none", "user"}
\* The user's HUD is on screen or still saved for a restore, even after a failure.
UserRecoverable == game = "user" \/ pb = "user" \/ rh = "user" \/ ui = "user"
\* A shot that hides the HUD never records it.
ShotHidesHud == pc = "shot" /\ hide => game = "hidden"
\* A clean shot end gives the HUD back.
ShotEndReturnsHud == pc = "finished" /\ fails = 0 => game = "user" /\ pb = "none" /\ rh = "none" /\ viewmodel = "user" /\ pbVm = "none"
\* A POV finish that reports success has restored the user's HUD.
ReportedDone == pc = "idle" => game = "user" /\ viewmodel = "user"
\* A failed POV restore stays pending with its journal for the retry.
RetryKeepsJournal == pc = "povPending" => pov /\ ui = "user"
\* After a failed Follow selection Dolly never claims a hidden HUD is shown.
FollowFailureHonest == pc = "gameUi" /\ uiShown => game # "hidden"
\* Stop joins the worker before it ends.
StopJoinsWorker == pc \in {"restorePb", "restoreUi", "stopped"} => ~worker
\* A Stop with no failures leaves the user's HUD and no journals.
StopSettles == pc = "stopped" /\ ~stopErr => game = "user" /\ viewmodel = "user" /\ Clean
\* W1-8: own-health HUD is never enabled without a verified hero context.
PovOwnHealthGuarded == pc \in {"shot", "follow", "pov"} /\ ~heroVerified => game # "pov_own_health"
\* W1-8: viewmodel is cleanly restored to user's original on clean Stop.
ViewmodelRestoredOnStop == pc = "stopped" /\ ~stopErr => viewmodel = "user" /\ pbVm = "none"
\* W1-8: gameUi never gets overwritten by a non-clean preset while owning the UI.
NoPresetWhileGameUiOwns == pc = "gameUi" => game # "pov_own_health" /\ viewmodel = "user"
====
