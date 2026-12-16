---- MODULE FastReplayHandoff ----
EXTENDS Naturals
\* Bounded lifecycle model of Fast Replay Stream <-> Native F9 handoff and
\* Windows shared-memory ring (Local\DollyReplayRing_<pid>) teardown across:
\*   dolly/fast_replay_control.py (handoff_to_native_f9, return_to_fast_stream)
\*   dolly/fast_replay.py (close, attach)
\*   native/src/dolly_replay_stream_win.cpp (poll detach on server_gone /\ paused)
\*   native/replay_server/internal/ipc/mapping_windows.go (ring create/retry)
\*
\* Covers one F9 round-trip (stream -> classic F9 -> stream or classic fallback)
\* with 2 server generations, panel/flight input_mode preservation, loop hold
\* across reloads, and ring handle release before recreating the next server.
VARIABLES pc, classicF9, loopHold, inputMode, savedOwner, finalOwner,
          server, serverGen, ringGen, serverRingHeld, gameRingHeld,
          engineHoldsStream, gamePaused, demoLoaded
vars == <<pc, classicF9, loopHold, inputMode, savedOwner, finalOwner,
          server, serverGen, ringGen, serverRingHeld, gameRingHeld,
          engineHoldsStream, gamePaused, demoLoaded>>

SettledStates == {"stream", "classic_f9", "done"}
HandoffStates == {"to_f9_pause", "to_f9_close", "to_f9_load",
                  "to_stream_snap", "to_stream_start", "to_stream_attach",
                  "to_stream_fallback"}

Init == /\ pc = "stream"
        /\ classicF9 = FALSE
        /\ loopHold = FALSE
        /\ inputMode \in {"flight", "panel"}
        /\ savedOwner = "flight"
        /\ finalOwner = "none"
        /\ server = "attached"
        /\ serverGen = 1
        /\ ringGen = 1
        /\ serverRingHeld = TRUE
        /\ gameRingHeld = TRUE
        /\ engineHoldsStream = TRUE
        /\ gamePaused = FALSE
        /\ demoLoaded = "stub"

\* 1. Enter Native F9 from Fast Replay Stream: suspend loop and pause stream
\*    before closing DollyReplayServer.exe so dolly_replay_stream_win.cpp sees
\*    server_gone /\ gamePaused and swaps out + closes its ring handle at once.
StartF9Handoff ==
    /\ pc = "stream"
    /\ pc' = "to_f9_pause"
    /\ loopHold' = TRUE
    /\ UNCHANGED <<classicF9, inputMode, savedOwner, finalOwner, server, serverGen,
                   ringGen, serverRingHeld, gameRingHeld, engineHoldsStream,
                   gamePaused, demoLoaded>>

PauseStreamBeforeClose ==
    /\ pc = "to_f9_pause"
    /\ gamePaused' = TRUE
    /\ pc' = "to_f9_close"
    /\ UNCHANGED <<classicF9, loopHold, inputMode, savedOwner, finalOwner, server,
                   serverGen, ringGen, serverRingHeld, gameRingHeld,
                   engineHoldsStream, demoLoaded>>

CloseServerForF9 ==
    /\ pc = "to_f9_close"
    /\ server = "attached"
    /\ server' = "none"
    /\ serverRingHeld' = FALSE
    /\ pc' = "to_f9_load"
    /\ UNCHANGED <<classicF9, loopHold, inputMode, savedOwner, finalOwner, serverGen,
                   ringGen, gameRingHeld, engineHoldsStream, gamePaused, demoLoaded>>

\* Native worker polls replay_stream_poll(): when server is gone and engine is
\* paused (or stream already unattached), it swaps back to stock and closes the
\* game-side handle to Local\DollyReplayRing_<pid>.
GamePollDetach ==
    /\ gameRingHeld
    /\ server = "none"
    /\ (gamePaused \/ ~engineHoldsStream)
    /\ gameRingHeld' = FALSE
    /\ engineHoldsStream' = FALSE
    /\ UNCHANGED <<pc, classicF9, loopHold, inputMode, savedOwner, finalOwner,
                   server, serverGen, ringGen, serverRingHeld, gamePaused,
                   demoLoaded>>

\* Load the real .dem file for Native F9; demo_stop/playdemo unloads the stub
\* and clears engineHoldsStream even if poll had not run yet.
LoadRealDemoForF9 ==
    /\ pc = "to_f9_load"
    /\ ~gameRingHeld
    /\ demoLoaded' = "real"
    /\ engineHoldsStream' = FALSE
    /\ classicF9' = TRUE
    /\ loopHold' = FALSE
    /\ pc' = "classic_f9"
    /\ UNCHANGED <<inputMode, savedOwner, finalOwner, server, serverGen, ringGen,
                   serverRingHeld, gameRingHeld, gamePaused>>

\* 2. User returns from Native F9 to Fast Replay Stream: snapshot editor
\*    input_mode ("panel" vs "flight") before load_replay resets owner.
StartReturnToStream ==
    /\ pc = "classic_f9"
    /\ serverGen = 1
    /\ loopHold' = TRUE
    /\ pc' = "to_stream_snap"
    /\ UNCHANGED <<classicF9, inputMode, savedOwner, finalOwner, server, serverGen,
                   ringGen, serverRingHeld, gameRingHeld, engineHoldsStream,
                   gamePaused, demoLoaded>>

SnapshotEditorMode ==
    /\ pc = "to_stream_snap"
    /\ savedOwner' = inputMode
    /\ pc' = "to_stream_start"
    /\ UNCHANGED <<classicF9, loopHold, inputMode, finalOwner, server, serverGen,
                   ringGen, serverRingHeld, gameRingHeld, engineHoldsStream,
                   gamePaused, demoLoaded>>

\* Start gen-2 DollyReplayServer.exe: ring creation only admits when neither
\* side still holds the old ring handle.
StartServerGen2 ==
    /\ pc = "to_stream_start"
    /\ ~serverRingHeld /\ ~gameRingHeld
    /\ server' = "running"
    /\ serverGen' = 2
    /\ ringGen' = 2
    /\ serverRingHeld' = TRUE
    /\ pc' = "to_stream_attach"
    /\ UNCHANGED <<classicF9, loopHold, inputMode, savedOwner, finalOwner,
                   gameRingHeld, engineHoldsStream, gamePaused, demoLoaded>>

\* Helper start refused or timed out waiting for ring: stay in classic F9.
StartServerGen2Fail ==
    /\ pc = "to_stream_start"
    /\ pc' = "to_stream_fallback"
    /\ UNCHANGED <<classicF9, loopHold, inputMode, savedOwner, finalOwner, server,
                   serverGen, ringGen, serverRingHeld, gameRingHeld,
                   engineHoldsStream, gamePaused, demoLoaded>>

\* Attach succeeds: stub loaded, game maps gen-2 ring, panel/flight owner restored.
AttachGen2Ok ==
    /\ pc = "to_stream_attach"
    /\ server = "running"
    /\ server' = "attached"
    /\ gameRingHeld' = TRUE
    /\ engineHoldsStream' = TRUE
    /\ demoLoaded' = "stub"
    /\ classicF9' = FALSE
    /\ finalOwner' = savedOwner
    /\ loopHold' = FALSE
    /\ pc' = "done"
    /\ UNCHANGED <<inputMode, savedOwner, serverGen, ringGen, serverRingHeld,
                   gamePaused>>

\* Attach fails or cancelled: close unattached server cleanly and fall back to
\* classic F9 so no zombie DollyReplayServer.exe or leaked ring stays alive.
AttachGen2Fail ==
    /\ pc = "to_stream_attach"
    /\ server = "running"
    /\ server' = "none"
    /\ serverRingHeld' = FALSE
    /\ pc' = "to_stream_fallback"
    /\ UNCHANGED <<classicF9, loopHold, inputMode, savedOwner, finalOwner, serverGen,
                   ringGen, gameRingHeld, engineHoldsStream, gamePaused, demoLoaded>>

CompleteClassicFallback ==
    /\ pc = "to_stream_fallback"
    /\ classicF9' = TRUE
    /\ demoLoaded' = "real"
    /\ loopHold' = FALSE
    /\ finalOwner' = savedOwner
    /\ pc' = "done"
    /\ UNCHANGED <<inputMode, savedOwner, server, serverGen, ringGen,
                   serverRingHeld, gameRingHeld, engineHoldsStream, gamePaused>>

\* Allow clean stuttering once settled or blocked in handoff (so liveness rules
\* catch stuck handoffs rather than masking them as deadlocks).
Idle ==
    /\ (pc = "done" \/ pc = "to_f9_load")
    /\ UNCHANGED vars

Next == \/ StartF9Handoff \/ PauseStreamBeforeClose \/ CloseServerForF9
        \/ GamePollDetach \/ LoadRealDemoForF9
        \/ StartReturnToStream \/ SnapshotEditorMode
        \/ StartServerGen2 \/ StartServerGen2Fail
        \/ AttachGen2Ok \/ AttachGen2Fail \/ CompleteClassicFallback
        \/ Idle

Fairness ==
    /\ WF_vars(PauseStreamBeforeClose)
    /\ WF_vars(CloseServerForF9)
    /\ WF_vars(GamePollDetach)
    /\ WF_vars(LoadRealDemoForF9)
    /\ WF_vars(SnapshotEditorMode)
    /\ WF_vars(StartServerGen2)
    /\ WF_vars(AttachGen2Ok)
    /\ WF_vars(CompleteClassicFallback)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ pc \in SettledStates \cup HandoffStates
    /\ classicF9 \in BOOLEAN
    /\ loopHold \in BOOLEAN
    /\ inputMode \in {"flight", "panel"}
    /\ savedOwner \in {"flight", "panel"}
    /\ finalOwner \in {"none", "flight", "panel"}
    /\ server \in {"none", "running", "attached"}
    /\ serverGen \in 1..2
    /\ ringGen \in 1..2
    /\ serverRingHeld \in BOOLEAN
    /\ gameRingHeld \in BOOLEAN
    /\ engineHoldsStream \in BOOLEAN
    /\ gamePaused \in BOOLEAN
    /\ demoLoaded \in {"stub", "real"}

NoLeakedUnattachedServer ==
    pc \in SettledStates => server \in {"none", "attached"}

NoRingCollision ==
    server \in {"running", "attached"} => (serverRingHeld /\ ringGen = serverGen)

ClassicF9PreservedOnFailure ==
    (pc = "classic_f9" \/ (pc = "done" /\ server = "none")) => classicF9

PanelOwnerPreserved ==
    (pc = "done" /\ server = "attached" /\ inputMode = "panel") => finalOwner = "panel"

LoopHeldAcrossHandoff ==
    pc \in HandoffStates => loopHold

HandoffSettles ==
    [](pc \in HandoffStates => <>(pc \in SettledStates))
====
