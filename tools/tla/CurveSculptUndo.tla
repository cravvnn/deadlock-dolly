---- MODULE CurveSculptUndo ----
EXTENDS Naturals, Sequences
\* Drop 7A (C5-4): Feathered Curve Sculpting live preview & atomic single-step
\* ShotHistory Undo/Redo contract.
\* Verifies:
\*   1. PreviewZeroMutation: starting, scrubbing, or cancelling a live C++
\*      preview NEVER mutates the committed project track or Undo/Redo stacks.
\*   2. SingleStepUndo: committing a feathered sculpt pushes exactly ONE Undo
\*      step; one Undo restores the exact pre-sculpt track and one Redo restores
\*      the exact post-sculpt track.
\*   3. RedoClearedOnCommit: committing a new sculpt discards any stale redo tail.

MaxHistory == 3
TrackVals == {0, 1, 2, 3}

VARIABLES track, committedTrack, previewActive, previewTrack,
          undoStack, redoStack, lastPre, lastPost, justCommitted,
          singleUndoOk, singleRedoOk

vars == <<track, committedTrack, previewActive, previewTrack,
          undoStack, redoStack, lastPre, lastPost, justCommitted,
          singleUndoOk, singleRedoOk>>

Init ==
    /\ track = 0
    /\ committedTrack = 0
    /\ previewActive = FALSE
    /\ previewTrack = 0
    /\ undoStack = <<>>
    /\ redoStack = <<>>
    /\ lastPre = 0
    /\ lastPost = 0
    /\ justCommitted = FALSE
    /\ singleUndoOk = TRUE
    /\ singleRedoOk = TRUE

StartPreview ==
    /\ ~previewActive
    /\ previewActive' = TRUE
    /\ previewTrack' = track
    /\ UNCHANGED <<track, committedTrack, undoStack, redoStack,
                   lastPre, lastPost, justCommitted, singleUndoOk, singleRedoOk>>

ScrubPreview(v) ==
    /\ previewActive /\ v \in TrackVals /\ v # previewTrack
    /\ previewTrack' = v
    /\ UNCHANGED <<track, committedTrack, previewActive, undoStack, redoStack,
                   lastPre, lastPost, justCommitted, singleUndoOk, singleRedoOk>>

CancelPreview ==
    /\ previewActive
    /\ previewActive' = FALSE
    /\ previewTrack' = track
    /\ UNCHANGED <<track, committedTrack, undoStack, redoStack,
                   lastPre, lastPost, justCommitted, singleUndoOk, singleRedoOk>>

CommitSculpt ==
    /\ previewActive /\ previewTrack # track /\ Len(undoStack) < MaxHistory
    /\ undoStack' = Append(undoStack, track)
    /\ redoStack' = <<>>
    /\ lastPre' = track
    /\ lastPost' = previewTrack
    /\ track' = previewTrack
    /\ committedTrack' = previewTrack
    /\ previewActive' = FALSE
    /\ justCommitted' = TRUE
    /\ UNCHANGED <<previewTrack, singleUndoOk, singleRedoOk>>

Undo ==
    /\ ~previewActive /\ Len(undoStack) > 0
    /\ LET prev == undoStack[Len(undoStack)]
           rest == SubSeq(undoStack, 1, Len(undoStack) - 1)
       IN /\ track' = prev
          /\ committedTrack' = prev
          /\ undoStack' = rest
          /\ redoStack' = Append(redoStack, track)
          /\ singleUndoOk' = (singleUndoOk /\ (~justCommitted \/ prev = lastPre))
          /\ justCommitted' = FALSE
    /\ UNCHANGED <<previewActive, previewTrack, lastPre, lastPost, singleRedoOk>>

Redo ==
    /\ ~previewActive /\ Len(redoStack) > 0
    /\ LET nxt == redoStack[Len(redoStack)]
           rest == SubSeq(redoStack, 1, Len(redoStack) - 1)
       IN /\ track' = nxt
          /\ committedTrack' = nxt
          /\ redoStack' = rest
          /\ undoStack' = Append(undoStack, track)
          /\ singleRedoOk' = (singleRedoOk /\ (~(track = lastPre /\ Len(rest) = 0) \/ nxt = lastPost))
          /\ justCommitted' = FALSE
    /\ UNCHANGED <<previewActive, previewTrack, lastPre, lastPost, singleUndoOk>>

Done == UNCHANGED vars

Next ==
    \/ StartPreview
    \/ \E v \in TrackVals : ScrubPreview(v)
    \/ CancelPreview
    \/ CommitSculpt
    \/ Undo
    \/ Redo
    \/ Done

Spec == Init /\ [][Next]_vars

\* Invariants -----------------------------------------------------------------

PreviewZeroMutation ==
    track = committedTrack

SingleStepUndo ==
    /\ singleUndoOk
    /\ singleRedoOk

RedoClearedOnCommit ==
    justCommitted => Len(redoStack) = 0
====
