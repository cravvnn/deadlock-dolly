---- MODULE ViewportPickTransaction ----
EXTENDS Naturals
\* Universal Click-Hero-in-Viewport Picking transaction (W1-10):
\* models native ViewportPickSession + Python validate_pick_commit staleness guard.
VARIABLES state, gizmoActive, playing, focused, rosterGen, latchedGen, actionsEmitted,
          committedGen
vars == <<state, gizmoActive, playing, focused, rosterGen, latchedGen, actionsEmitted,
          committedGen>>

States == {"idle", "picking", "committed", "cancelled"}
MaxGen == 2

Init == /\ state = "idle"
        /\ gizmoActive = FALSE
        /\ playing = FALSE
        /\ focused = TRUE
        /\ rosterGen = 0
        /\ latchedGen = 0
        /\ actionsEmitted = 0
        /\ committedGen = 0

\* Begin picking: preempts any active gizmo drag, requires paused & focused, latches rosterGen.
BeginPick ==
    /\ state \in {"idle", "committed", "cancelled"}
    /\ ~playing /\ focused
    /\ state' = "picking"
    /\ gizmoActive' = FALSE
    /\ latchedGen' = rosterGen
    /\ actionsEmitted' = 0
    /\ UNCHANGED <<playing, focused, rosterGen, committedGen>>

\* Commit pick on left-click: only allowed when picking, paused, focused, and
\* live rosterGen still matches latchedGen; emits exactly one ViewportPickCommit.
CommitPick ==
    /\ state = "picking"
    /\ ~playing /\ focused /\ ~gizmoActive
    /\ latchedGen = rosterGen
    /\ actionsEmitted = 0
    /\ state' = "committed"
    /\ actionsEmitted' = actionsEmitted + 1
    /\ committedGen' = latchedGen
    /\ UNCHANGED <<gizmoActive, playing, focused, rosterGen, latchedGen>>

\* Stale click when rosterGen advanced since BeginPick: rejected cleanly with 0 actions.
RejectStaleClick ==
    /\ state = "picking"
    /\ latchedGen # rosterGen
    /\ state' = "cancelled"
    /\ UNCHANGED <<gizmoActive, playing, focused, rosterGen, latchedGen, actionsEmitted, committedGen>>

\* Explicit cancel (Esc / Right-click): zero side effects.
CancelPick ==
    /\ state = "picking"
    /\ state' = "cancelled"
    /\ UNCHANGED <<gizmoActive, playing, focused, rosterGen, latchedGen, actionsEmitted, committedGen>>

\* Playback starting aborts active pick immediately.
StartPlayback ==
    /\ ~playing
    /\ playing' = TRUE
    /\ state' = IF state = "picking" THEN "cancelled" ELSE state
    /\ gizmoActive' = FALSE
    /\ UNCHANGED <<focused, rosterGen, latchedGen, actionsEmitted, committedGen>>

StopPlayback ==
    /\ playing
    /\ playing' = FALSE
    /\ UNCHANGED <<state, gizmoActive, focused, rosterGen, latchedGen, actionsEmitted, committedGen>>

\* Focus loss aborts active pick cleanly.
LoseFocus ==
    /\ focused
    /\ focused' = FALSE
    /\ state' = IF state = "picking" THEN "cancelled" ELSE state
    /\ gizmoActive' = FALSE
    /\ UNCHANGED <<playing, rosterGen, latchedGen, actionsEmitted, committedGen>>

GainFocus ==
    /\ ~focused
    /\ focused' = TRUE
    /\ UNCHANGED <<state, gizmoActive, playing, rosterGen, latchedGen, actionsEmitted, committedGen>>

\* Gizmo drag cannot begin while picking is active.
BeginGizmo ==
    /\ state # "picking" /\ ~playing /\ focused /\ ~gizmoActive
    /\ gizmoActive' = TRUE
    /\ UNCHANGED <<state, playing, focused, rosterGen, latchedGen, actionsEmitted, committedGen>>

EndGizmo ==
    /\ gizmoActive
    /\ gizmoActive' = FALSE
    /\ UNCHANGED <<state, playing, focused, rosterGen, latchedGen, actionsEmitted, committedGen>>

\* Roster refresh bumps generation counter.
AdvanceRoster ==
    /\ rosterGen < MaxGen
    /\ rosterGen' = rosterGen + 1
    /\ UNCHANGED <<state, gizmoActive, playing, focused, latchedGen, actionsEmitted, committedGen>>

Next == \/ BeginPick \/ CommitPick \/ RejectStaleClick \/ CancelPick
        \/ StartPlayback \/ StopPlayback \/ LoseFocus \/ GainFocus
        \/ BeginGizmo \/ EndGizmo \/ AdvanceRoster
Spec == Init /\ [][Next]_vars

TypeOK == /\ state \in States /\ gizmoActive \in BOOLEAN /\ playing \in BOOLEAN
          /\ focused \in BOOLEAN /\ rosterGen \in 0..MaxGen /\ latchedGen \in 0..MaxGen
          /\ actionsEmitted \in 0..2 /\ committedGen \in 0..MaxGen

SingleActionOnCommit == actionsEmitted <= 1
CancelZeroSideEffects == state = "cancelled" => actionsEmitted = 0
GizmoAndPickMutuallyExclusive == ~(state = "picking" /\ gizmoActive)
PlaybackAbortsPickCleanly == playing => state # "picking"
StaleGenerationNeverCommits == state = "committed" => committedGen = latchedGen /\ actionsEmitted = 1
====
