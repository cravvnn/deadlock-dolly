---- MODULE FilmHotSwitch ----
EXTENDS Naturals
\* Bounded model of the 4-way Multi-Shot Film (.dlyfilm) Hot Switcher (Drop 5: C4-5)
\* joined with native/src/bridge_win.cpp on_view readiness, Mode::Release handling,
\* Stage sandbox/journal teardown, and Fast Replay stream teardown:
\*   dolly/controller.py (switch_session_for_shot, switch_replay_demo_in_place,
\*                        switch_stage_map_in_place, transition_replay_to_stage_in_place,
\*                        transition_stage_to_replay_in_place)
\*   dolly/stage_mode.py (_enter_stage_map, _restore_stage_settings)
\*   native/src/bridge_win.cpp (setup_hook: active_command, stage_session,
\*                              editor_ready, set_stage_hidden_handle)

VARIABLES
    curMode,           \* "replay" | "stage"
    curAsset,          \* 1..2 (demo id when replay, map id when stage)
    targetMode,        \* "replay" | "stage"
    targetAsset,       \* 1..2
    switchPc,          \* "ready" | "released" | "torn_down" | "journals_clean" |
                       \* "world_stopped" | "world_loaded" | "configured" | "faulted"
    fastOn,            \* BOOLEAN
    replayJournals,    \* "dirty" | "clean"
    stageJournals,     \* "dirty" | "clean"
    stageSandboxDirty, \* BOOLEAN
    svCheats,          \* 0 | 1
    gCmdMode,          \* "play_replay" | "stage_armed" | "release"
    editorStageBit,    \* BOOLEAN
    demoPlaying,       \* BOOLEAN
    viewState,         \* "armed" | "stopped" | "fault"
    editorReady,       \* BOOLEAN
    stageHeroHidden,   \* BOOLEAN
    opLock             \* BOOLEAN

vars == <<curMode, curAsset, targetMode, targetAsset, switchPc, fastOn,
          replayJournals, stageJournals, stageSandboxDirty, svCheats,
          gCmdMode, editorStageBit, demoPlaying, viewState, editorReady,
          stageHeroHidden, opLock>>

Modes == {"replay", "stage"}
Assets == {1, 2}

Init ==
    /\ curMode \in Modes
    /\ curAsset \in Assets
    /\ targetMode = curMode
    /\ targetAsset = curAsset
    /\ switchPc = "ready"
    /\ fastOn = (curMode = "replay")
    /\ replayJournals = IF curMode = "replay" THEN "dirty" ELSE "clean"
    /\ stageJournals = IF curMode = "stage" THEN "dirty" ELSE "clean"
    /\ stageSandboxDirty = (curMode = "stage")
    /\ svCheats = IF curMode = "stage" THEN 1 ELSE 0
    /\ gCmdMode = IF curMode = "replay" THEN "play_replay" ELSE "stage_armed"
    /\ editorStageBit = (curMode = "stage")
    /\ demoPlaying = (curMode = "replay")
    /\ viewState = "armed"
    /\ editorReady = TRUE
    /\ stageHeroHidden = (curMode = "stage")
    /\ opLock = FALSE

\* Fast-path in-place switch when mode and backing demo/map are identical:
\* no map reload or demo_stop; clears/replaces sandbox or seeks replay cleanly.
FastSameAssetSwitch ==
    /\ switchPc = "ready"
    /\ ~opLock
    /\ gCmdMode' = "release"
    /\ viewState' = "stopped"
    /\ stageHeroHidden' = FALSE
    /\ editorReady' = TRUE
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, switchPc, fastOn,
                   replayJournals, stageJournals, stageSandboxDirty, svCheats,
                   editorStageBit, demoPlaying, opLock>>

\* Begin any cross-asset or cross-mode transition (R->R diff demo, S->S diff map,
\* R->S, S->R): acquire _op_lock and immediately release armed bridge command so
\* subsequent demo_stop/disconnect/map never triggers a native view fault.
BeginSwitch(tMode, tAsset) ==
    /\ switchPc \in {"ready", "faulted"}
    /\ ~opLock
    /\ (tMode /= curMode \/ tAsset /= curAsset)
    /\ targetMode' = tMode
    /\ targetAsset' = tAsset
    /\ opLock' = TRUE
    /\ gCmdMode' = "release"
    /\ viewState' = "stopped"
    /\ stageHeroHidden' = FALSE
    /\ switchPc' = "released"
    /\ UNCHANGED <<curMode, curAsset, fastOn, replayJournals, stageJournals,
                   stageSandboxDirty, svCheats, editorStageBit, demoPlaying,
                   editorReady>>

\* Step 2: Tear down active stream or Stage sandbox wire state.
TeardownActive ==
    /\ switchPc = "released"
    /\ fastOn' = FALSE
    /\ stageSandboxDirty' = FALSE
    /\ switchPc' = "torn_down"
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, replayJournals,
                   stageJournals, svCheats, gCmdMode, editorStageBit, demoPlaying,
                   viewState, editorReady, stageHeroHidden, opLock>>

\* Step 3: Flush replay or Stage journals BEFORE changing _stage_map / _demo.
CleanJournals ==
    /\ switchPc = "torn_down"
    /\ replayJournals' = "clean"
    /\ stageJournals' = "clean"
    /\ switchPc' = "journals_clean"
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, fastOn,
                   stageSandboxDirty, svCheats, gCmdMode, editorStageBit,
                   demoPlaying, viewState, editorReady, stageHeroHidden, opLock>>

\* Step 4: Stop demo / disconnect cleanly (and assert sv_cheats 1 for Stage).
StopWorld ==
    /\ switchPc = "journals_clean"
    /\ demoPlaying' = FALSE
    /\ svCheats' = IF targetMode = "stage" THEN 1 ELSE svCheats
    /\ viewState' = IF gCmdMode /= "release" THEN "fault" ELSE viewState
    /\ switchPc' = "world_stopped"
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, fastOn,
                   replayJournals, stageJournals, stageSandboxDirty, gCmdMode,
                   editorStageBit, editorReady, stageHeroHidden, opLock>>

\* Step 5: Load target map (Stage) or playdemo + Fast Replay attach (Replay).
LoadTargetWorld ==
    /\ switchPc = "world_stopped"
    /\ curMode' = targetMode
    /\ curAsset' = targetAsset
    /\ demoPlaying' = (targetMode = "replay")
    /\ fastOn' = (targetMode = "replay")
    /\ replayJournals' = IF targetMode = "replay" THEN "dirty" ELSE "clean"
    /\ stageJournals' = IF targetMode = "stage" THEN "dirty" ELSE "clean"
    /\ stageSandboxDirty' = (targetMode = "stage")
    /\ switchPc' = "world_loaded"
    /\ UNCHANGED <<targetMode, targetAsset, svCheats, gCmdMode, editorStageBit,
                   viewState, editorReady, stageHeroHidden, opLock>>

\* Step 6: Configure native editor stage bit matching targetMode.
ConfigureEditor ==
    /\ switchPc = "world_loaded"
    /\ editorStageBit' = (targetMode = "stage")
    /\ switchPc' = "configured"
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, fastOn,
                   replayJournals, stageJournals, stageSandboxDirty, svCheats,
                   gCmdMode, demoPlaying, viewState, editorReady,
                   stageHeroHidden, opLock>>

\* Cancel or transient timeout during switch: unwind safely to faulted with
\* bridge released, opLock released, and stageHeroHidden cleared.
CancelOrFaultSwitch ==
    /\ switchPc \in {"released", "torn_down", "journals_clean", "world_stopped", "world_loaded"}
    /\ gCmdMode' = "release"
    /\ viewState' = "stopped"
    /\ stageHeroHidden' = FALSE
    /\ editorReady' = FALSE
    /\ opLock' = FALSE
    /\ switchPc' = "faulted"
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, fastOn,
                   replayJournals, stageJournals, stageSandboxDirty, svCheats,
                   editorStageBit, demoPlaying>>

\* Native bridge_win.cpp on_view evaluation: Mode::Release defers stage_session
\* to editorStageBit. Completes a configured switch and releases _op_lock.
OnView ==
    LET activeCmd == gCmdMode /= "release"
        stageSession == IF activeCmd THEN (gCmdMode = "stage_armed") ELSE editorStageBit
        admitted == IF stageSession THEN ~demoPlaying ELSE demoPlaying
        faulted == viewState = "fault"
        leaseActive == (viewState = "armed") /\ activeCmd
    IN  /\ editorReady' = (admitted /\ ~faulted)
        /\ stageHeroHidden' = (stageSession /\ admitted /\ ~faulted /\ leaseActive)
        /\ switchPc' = IF switchPc = "configured" /\ admitted /\ ~faulted THEN "ready" ELSE switchPc
        /\ opLock' = IF switchPc = "configured" /\ admitted /\ ~faulted THEN FALSE ELSE opLock
        /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, fastOn,
                       replayJournals, stageJournals, stageSandboxDirty, svCheats,
                       gCmdMode, editorStageBit, demoPlaying, viewState>>

\* Once ready in either mode, user or RenderQueue can arm/release camera cleanly.
ArmActiveCamera ==
    /\ switchPc = "ready"
    /\ ~opLock
    /\ editorReady
    /\ gCmdMode' = IF curMode = "stage" THEN "stage_armed" ELSE "play_replay"
    /\ viewState' = "armed"
    /\ stageHeroHidden' = (curMode = "stage")
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, switchPc, fastOn,
                   replayJournals, stageJournals, stageSandboxDirty, svCheats,
                   editorStageBit, demoPlaying, editorReady, opLock>>

ReleaseActiveCamera ==
    /\ switchPc = "ready"
    /\ ~opLock
    /\ gCmdMode /= "release"
    /\ gCmdMode' = "release"
    /\ viewState' = "stopped"
    /\ stageHeroHidden' = FALSE
    /\ UNCHANGED <<curMode, curAsset, targetMode, targetAsset, switchPc, fastOn,
                   replayJournals, stageJournals, stageSandboxDirty, svCheats,
                   editorStageBit, demoPlaying, editorReady, opLock>>

Next ==
    \/ FastSameAssetSwitch
    \/ \E m \in Modes, a \in Assets : BeginSwitch(m, a)
    \/ TeardownActive
    \/ CleanJournals
    \/ StopWorld
    \/ LoadTargetWorld
    \/ ConfigureEditor
    \/ CancelOrFaultSwitch
    \/ OnView
    \/ ArmActiveCamera
    \/ ReleaseActiveCamera

Fairness ==
    /\ WF_vars(TeardownActive)
    /\ WF_vars(CleanJournals)
    /\ WF_vars(StopWorld)
    /\ WF_vars(LoadTargetWorld)
    /\ WF_vars(ConfigureEditor)
    /\ WF_vars(OnView)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ curMode \in Modes
    /\ curAsset \in Assets
    /\ targetMode \in Modes
    /\ targetAsset \in Assets
    /\ switchPc \in {"ready", "released", "torn_down", "journals_clean",
                     "world_stopped", "world_loaded", "configured", "faulted"}
    /\ fastOn \in BOOLEAN
    /\ replayJournals \in {"dirty", "clean"}
    /\ stageJournals \in {"dirty", "clean"}
    /\ stageSandboxDirty \in BOOLEAN
    /\ svCheats \in {0, 1}
    /\ gCmdMode \in {"play_replay", "stage_armed", "release"}
    /\ editorStageBit \in BOOLEAN
    /\ demoPlaying \in BOOLEAN
    /\ viewState \in {"armed", "stopped", "fault"}
    /\ editorReady \in BOOLEAN
    /\ stageHeroHidden \in BOOLEAN
    /\ opLock \in BOOLEAN

\* ---- Safety Invariants ----
NoFaultOnStopWorld ==
    viewState /= "fault"

NoOrphanStageHeroHide ==
    (viewState /= "armed" \/ gCmdMode /= "stage_armed") => ~stageHeroHidden

NoLeakedReplayJournalsInStage ==
    (switchPc = "ready" /\ curMode = "stage") => replayJournals = "clean"

NoLeakedStageJournalsInReplay ==
    (switchPc = "ready" /\ curMode = "replay") => (stageJournals = "clean" /\ ~stageSandboxDirty)

CheatsActiveForStage ==
    (switchPc = "ready" /\ curMode = "stage") => svCheats = 1

ModeBitConsistentWhenReady ==
    switchPc = "ready" =>
        /\ editorStageBit = (curMode = "stage")
        /\ demoPlaying = (curMode = "replay")
        /\ ~opLock

FaultLeavesCleanStoppedState ==
    switchPc = "faulted" =>
        /\ gCmdMode = "release"
        /\ viewState = "stopped"
        /\ ~stageHeroHidden
        /\ ~opLock

\* ---- Liveness ----
ConfiguredBecomesReady ==
    [](switchPc = "configured" => <>(switchPc = "ready" /\ editorReady))
====
