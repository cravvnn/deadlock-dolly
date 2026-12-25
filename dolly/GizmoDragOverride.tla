---- MODULE GizmoDragOverride ----
\* L02/L01 live drag-override lifecycle for 14-Pin 3D Viewport Face Controls
\* (native/src/dolly_sandbox_scene_ui.cpp + dolly_scene_sandbox_runtime_win.cpp).
\* Proves:
\*   1. OverrideClearedOnExit: Esc, cancel, Bind preset, selection change, or
\*      world stop always clears the live face-drag override.
\*   2. OneActionPerGesture: each completed drag emits at most one atomic
\*      EditorAction::SceneSandboxRigFacePins (1 Undo step across Face+FaceLR).
\*   3. OverrideNotSticky: once Python publishes a newer DLYRIG01 sequence
\*      (pubSeq > commitSeq) or the gesture cancels, the live override releases.
\*   4. NoGhostPin: pins are never projected or dragged when the rig is in Bind
\*      preset or the selected actor has no valid face rig.
EXTENDS Naturals

VARIABLES
    mode,          \* "idle" | "dragging" | "committed"
    overrideOn,    \* BOOLEAN (gFaceDrag.active in runtime)
    inBind,        \* BOOLEAN (shows_bind(pose))
    hasFaceRig,    \* BOOLEAN
    gestureCount,  \* 0..2
    actionsSent,   \* 0..2
    pubSeq,        \* 0..3
    commitSeq,     \* 0..3
    worldAlive     \* BOOLEAN

vars == <<mode, overrideOn, inBind, hasFaceRig, gestureCount, actionsSent,
          pubSeq, commitSeq, worldAlive>>

TypeOK ==
    /\ mode \in {"idle", "dragging", "committed"}
    /\ overrideOn \in BOOLEAN
    /\ inBind \in BOOLEAN
    /\ hasFaceRig \in BOOLEAN
    /\ gestureCount \in 0..2
    /\ actionsSent \in 0..2
    /\ pubSeq \in 0..3
    /\ commitSeq \in 0..3
    /\ worldAlive \in BOOLEAN

Init ==
    /\ mode = "idle"
    /\ overrideOn = FALSE
    /\ inBind \in BOOLEAN
    /\ hasFaceRig \in BOOLEAN
    /\ gestureCount = 0
    /\ actionsSent = 0
    /\ pubSeq = 0
    /\ commitSeq = 0
    /\ worldAlive = TRUE

StartDrag ==
    /\ worldAlive
    /\ mode = "idle"
    /\ ~inBind
    /\ hasFaceRig
    /\ gestureCount < 2
    /\ mode' = "dragging"
    /\ overrideOn' = TRUE
    /\ gestureCount' = gestureCount + 1
    /\ UNCHANGED <<inBind, hasFaceRig, actionsSent, pubSeq, commitSeq, worldAlive>>

UpdateDrag ==
    /\ worldAlive
    /\ mode = "dragging"
    /\ ~inBind
    /\ hasFaceRig
    \* Live preview mutates gFaceDrag in place without emitting editor actions.
    /\ UNCHANGED vars

CommitRelease ==
    /\ worldAlive
    /\ mode = "dragging"
    /\ actionsSent < 2
    /\ mode' = "committed"
    /\ actionsSent' = actionsSent + 1
    /\ commitSeq' = pubSeq
    /\ UNCHANGED <<overrideOn, inBind, hasFaceRig, gestureCount, pubSeq, worldAlive>>

PublishFromPython ==
    /\ worldAlive
    /\ pubSeq < 3
    /\ pubSeq' = pubSeq + 1
    /\ IF mode = "committed" /\ (pubSeq + 1) > commitSeq
       THEN mode' = "idle" /\ overrideOn' = FALSE
       ELSE UNCHANGED <<mode, overrideOn>>
    /\ UNCHANGED <<inBind, hasFaceRig, gestureCount, actionsSent, commitSeq, worldAlive>>

CancelOrEsc ==
    /\ mode \in {"dragging", "committed"}
    /\ mode' = "idle"
    /\ overrideOn' = FALSE
    /\ UNCHANGED <<inBind, hasFaceRig, gestureCount, actionsSent, pubSeq, commitSeq, worldAlive>>

EnterBindOrChangeSelection ==
    /\ worldAlive
    /\ inBind' = TRUE
    /\ mode' = "idle"
    /\ overrideOn' = FALSE
    /\ UNCHANGED <<hasFaceRig, gestureCount, actionsSent, pubSeq, commitSeq, worldAlive>>

WorldStop ==
    /\ worldAlive
    /\ worldAlive' = FALSE
    /\ mode' = "idle"
    /\ overrideOn' = FALSE
    /\ UNCHANGED <<inBind, hasFaceRig, gestureCount, actionsSent, pubSeq, commitSeq>>

Done == UNCHANGED vars

Next ==
    \/ StartDrag
    \/ UpdateDrag
    \/ CommitRelease
    \/ PublishFromPython
    \/ CancelOrEsc
    \/ EnterBindOrChangeSelection
    \/ WorldStop
    \/ Done

Spec == Init /\ [][Next]_vars

OverrideClearedOnExit ==
    (~worldAlive \/ inBind \/ mode = "idle") => ~overrideOn

OneActionPerGesture ==
    actionsSent <= gestureCount

OverrideNotSticky ==
    (mode = "committed" /\ pubSeq > commitSeq) => ~overrideOn

NoGhostPin ==
    (mode = "dragging") => (~inBind /\ hasFaceRig /\ worldAlive)
====
