---- MODULE ReplayToStageTransition ----
EXTENDS Naturals
\* Bounded model of in-place Replay -> Stage transition joined with
\* native/src/bridge_win.cpp on_view readiness, Mode::Release handling,
\* and Stage local-hero hiding:
\*   dolly/controller.py (transition_replay_to_stage_in_place)
\*   dolly/stage_mode.py (_enter_stage_map, _restore_game_ui_settings no-op)
\*   native/src/bridge_win.cpp (setup_hook: active_command, stage_session,
\*                              editor_ready, set_stage_hidden_handle)
VARIABLES tpc, stageMap, fastOn, replayJournals, svCheats, npcPreambleRan,
          gCmdMode, editorStageBit, demoPlaying, viewState, editorReady,
          stageHeroHidden
vars == <<tpc, stageMap, fastOn, replayJournals, svCheats, npcPreambleRan,
          gCmdMode, editorStageBit, demoPlaying, viewState, editorReady,
          stageHeroHidden>>

Init == /\ tpc = "replay"
        /\ stageMap = FALSE
        /\ fastOn \in BOOLEAN
        /\ replayJournals = "dirty"
        /\ svCheats = 0
        /\ npcPreambleRan = FALSE
        /\ gCmdMode = "play_replay"
        /\ editorStageBit = FALSE
        /\ demoPlaying = TRUE
        /\ viewState = "armed"
        /\ editorReady = TRUE
        /\ stageHeroHidden = FALSE

\* Step 1: Release armed Replay camera BEFORE demo_stop so bridge transitions
\* to Mode::Release / stopped instead of faulting on demo_stop.
BridgeRelease ==
    /\ tpc = "replay"
    /\ gCmdMode' = "release_replay"
    /\ viewState' = "stopped"
    /\ stageHeroHidden' = FALSE
    /\ tpc' = "released"
    /\ UNCHANGED <<stageMap, fastOn, replayJournals, svCheats, npcPreambleRan,
                   editorStageBit, demoPlaying, editorReady>>

\* Step 2: Pause and close Fast Replay Stream if active.
CloseFast ==
    /\ tpc = "released"
    /\ fastOn' = FALSE
    /\ tpc' = "fast_closed"
    /\ UNCHANGED <<stageMap, replayJournals, svCheats, npcPreambleRan, gCmdMode,
                   editorStageBit, demoPlaying, viewState, editorReady,
                   stageHeroHidden>>

\* Step 3: Flush replay HUD/UI journals BEFORE assigning _stage_map (which
\* switches _restore_game_ui_settings into Stage mode's no-op override).
FlushReplayJournals ==
    /\ tpc = "fast_closed"
    /\ replayJournals' = "clean"
    /\ tpc' = "journals_flushed"
    /\ UNCHANGED <<stageMap, fastOn, svCheats, npcPreambleRan, gCmdMode,
                   editorStageBit, demoPlaying, viewState, editorReady,
                   stageHeroHidden>>

\* Step 4: Stop demo and assert sv_cheats 1. If gCmdMode was still armed on
\* play_replay, demo_stop triggers a native view fault.
DemoStopAndCheats ==
    /\ tpc = "journals_flushed"
    /\ demoPlaying' = FALSE
    /\ svCheats' = 1
    /\ viewState' = IF gCmdMode = "play_replay" THEN "fault" ELSE viewState
    /\ tpc' = "demo_stopped"
    /\ UNCHANGED <<stageMap, fastOn, replayJournals, npcPreambleRan, gCmdMode,
                   editorStageBit, editorReady, stageHeroHidden>>

\* Step 5: Switch session mode to Stage map and run Stage NPC preamble.
LoadStageMapAndPreamble ==
    /\ tpc = "demo_stopped"
    /\ stageMap' = TRUE
    /\ npcPreambleRan' = TRUE
    /\ tpc' = "map_loaded"
    /\ UNCHANGED <<fastOn, replayJournals, svCheats, gCmdMode, editorStageBit,
                   demoPlaying, viewState, editorReady, stageHeroHidden>>

\* Step 6: Configure native editor with stage=True bit.
ConfigureEditorStage ==
    /\ tpc = "map_loaded"
    /\ editorStageBit' = TRUE
    /\ tpc' = "configured"
    /\ UNCHANGED <<stageMap, fastOn, replayJournals, svCheats, npcPreambleRan,
                   gCmdMode, demoPlaying, viewState, editorReady, stageHeroHidden>>

\* Native bridge_win.cpp on_view evaluation (commit 7286b174 contract):
\* Mode::Release is NOT an active command, so stage_session defers to
\* editorStageBit instead of staying stuck on the released replay command.
OnView ==
    LET activeCmd == gCmdMode # "release_replay"
        stageSession == IF activeCmd THEN (gCmdMode = "stage_armed") ELSE editorStageBit
        admitted == IF stageSession THEN ~demoPlaying ELSE demoPlaying
        faulted == viewState = "fault"
        leaseActive == (viewState = "armed") /\ activeCmd
    IN  /\ editorReady' = (admitted /\ ~faulted)
        /\ stageHeroHidden' = (stageSession /\ admitted /\ ~faulted /\ leaseActive)
        /\ tpc' = IF tpc = "configured" /\ admitted /\ ~faulted THEN "ready" ELSE tpc
        /\ UNCHANGED <<stageMap, fastOn, replayJournals, svCheats, npcPreambleRan,
                       gCmdMode, editorStageBit, demoPlaying, viewState>>

\* Once ready in Stage, user can arm Stage camera or release/fault cleanly.
StageArm ==
    /\ tpc = "ready"
    /\ gCmdMode' = "stage_armed"
    /\ viewState' = "armed"
    /\ UNCHANGED <<tpc, stageMap, fastOn, replayJournals, svCheats, npcPreambleRan,
                   editorStageBit, demoPlaying, editorReady, stageHeroHidden>>

StageRelease ==
    /\ tpc = "ready"
    /\ gCmdMode = "stage_armed"
    /\ gCmdMode' = "release_replay"
    /\ viewState' = "stopped"
    /\ stageHeroHidden' = FALSE
    /\ UNCHANGED <<tpc, stageMap, fastOn, replayJournals, svCheats, npcPreambleRan,
                   editorStageBit, demoPlaying, editorReady>>

Next == \/ BridgeRelease \/ CloseFast \/ FlushReplayJournals
        \/ DemoStopAndCheats \/ LoadStageMapAndPreamble
        \/ ConfigureEditorStage \/ OnView \/ StageArm \/ StageRelease

Fairness ==
    /\ WF_vars(BridgeRelease)
    /\ WF_vars(CloseFast)
    /\ WF_vars(FlushReplayJournals)
    /\ WF_vars(DemoStopAndCheats)
    /\ WF_vars(LoadStageMapAndPreamble)
    /\ WF_vars(ConfigureEditorStage)
    /\ WF_vars(OnView)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ tpc \in {"replay", "released", "fast_closed", "journals_flushed",
                "demo_stopped", "map_loaded", "configured", "ready"}
    /\ stageMap \in BOOLEAN
    /\ fastOn \in BOOLEAN
    /\ replayJournals \in {"dirty", "clean"}
    /\ svCheats \in {0, 1}
    /\ npcPreambleRan \in BOOLEAN
    /\ gCmdMode \in {"play_replay", "release_replay", "stage_armed"}
    /\ editorStageBit \in BOOLEAN
    /\ demoPlaying \in BOOLEAN
    /\ viewState \in {"armed", "stopped", "fault"}
    /\ editorReady \in BOOLEAN
    /\ stageHeroHidden \in BOOLEAN

NoFaultOnDemoStop ==
    tpc \in {"demo_stopped", "map_loaded", "configured", "ready"} => viewState # "fault"

JournalsFlushedBeforeStageSwitch ==
    stageMap => replayJournals = "clean"

CheatsBeforeStageNpc ==
    npcPreambleRan => svCheats = 1

NoOrphanStageHeroHide ==
    (viewState \in {"stopped", "fault"} \/ gCmdMode = "release_replay") => ~stageHeroHidden

TransitionBecomesReady ==
    [](tpc = "configured" => <>(tpc = "ready" /\ editorReady))
====
