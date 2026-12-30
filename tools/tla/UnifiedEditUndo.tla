---- MODULE UnifiedEditUndo ----
EXTENDS Naturals, Sequences
\* Wave D1-5: Unified 1-Step Cross-Dock Timeline Undo (EditOrder::Clock).
\* Models independent per-domain undo/redo stacks coordinated by one monotonic
\* sequence clock (dolly_edit_order.hpp / dolly/edit_order.py).
\* Verifies:
\*   1. MonotonicStampOrdering: undo stacks are strictly increasing, redo stacks
\*      are strictly decreasing (lowest redo seq on top), and every undo stamp
\*      is strictly less than every redo stamp across all domains.
\*   2. GroupedAtomicity: every grouped multi-domain sequence is either present
\*      in all participating undo stacks, or in all participating redo stacks,
\*      or in neither (never partially undone or redone).
\*   3. RedoInvalidatedOnNewEdit: committing any new edit immediately empties
\*      the redo stack of every domain.
\*   4. ZeroLostEdits: undo/redo never drops a live sequence number; the union
\*      of sequences across undo and redo always equals liveSeqs.

Domains == {1, 2}
MaxSeq == 4

VARIABLES nextSeq, undoStack, redoStack, groupedSeqs, liveSeqs, justCommitted

vars == <<nextSeq, undoStack, redoStack, groupedSeqs, liveSeqs, justCommitted>>

TopSeq(stack) ==
    IF Len(stack) > 0 THEN stack[Len(stack)] ELSE 0

PopSeq(stack) ==
    IF Len(stack) > 0 THEN SubSeq(stack, 1, Len(stack) - 1) ELSE <<>>

SeqElems(stack) ==
    {stack[i] : i \in 1..Len(stack)}

MaxUndoSeq ==
    IF TopSeq(undoStack[1]) >= TopSeq(undoStack[2])
    THEN TopSeq(undoStack[1])
    ELSE TopSeq(undoStack[2])

MinRedoSeq ==
    LET r1 == TopSeq(redoStack[1])
        r2 == TopSeq(redoStack[2])
    IN IF r1 = 0 THEN r2
       ELSE IF r2 = 0 THEN r1
       ELSE IF r1 <= r2 THEN r1 ELSE r2

Init ==
    /\ nextSeq = 1
    /\ undoStack = [d \in Domains |-> <<>>]
    /\ redoStack = [d \in Domains |-> <<>>]
    /\ groupedSeqs = {}
    /\ liveSeqs = {}
    /\ justCommitted = FALSE

CommitSingle(d) ==
    /\ d \in Domains
    /\ nextSeq <= MaxSeq
    /\ LET s == nextSeq
           discarded == SeqElems(redoStack[1]) \cup SeqElems(redoStack[2])
       IN /\ nextSeq' = nextSeq + 1
          /\ undoStack' = [undoStack EXCEPT ![d] = Append(undoStack[d], s)]
          /\ redoStack' = [x \in Domains |-> <<>>]
          /\ groupedSeqs' = groupedSeqs \ discarded
          /\ liveSeqs' = (liveSeqs \ discarded) \cup {s}
          /\ justCommitted' = TRUE

CommitGrouped ==
    /\ nextSeq <= MaxSeq
    /\ LET s == nextSeq
           discarded == SeqElems(redoStack[1]) \cup SeqElems(redoStack[2])
       IN /\ nextSeq' = nextSeq + 1
          /\ undoStack' = [d \in Domains |-> Append(undoStack[d], s)]
          /\ redoStack' = [x \in Domains |-> <<>>]
          /\ groupedSeqs' = (groupedSeqs \ discarded) \cup {s}
          /\ liveSeqs' = (liveSeqs \ discarded) \cup {s}
          /\ justCommitted' = TRUE

UndoStep ==
    /\ MaxUndoSeq > 0
    /\ LET best == MaxUndoSeq
       IN /\ undoStack' = [d \in Domains |->
                IF TopSeq(undoStack[d]) = best THEN PopSeq(undoStack[d]) ELSE undoStack[d]]
          /\ redoStack' = [d \in Domains |->
                IF TopSeq(undoStack[d]) = best THEN Append(redoStack[d], best) ELSE redoStack[d]]
          /\ justCommitted' = FALSE
    /\ UNCHANGED <<nextSeq, groupedSeqs, liveSeqs>>

RedoStep ==
    /\ MinRedoSeq > 0
    /\ LET best == MinRedoSeq
       IN /\ redoStack' = [d \in Domains |->
                IF TopSeq(redoStack[d]) = best THEN PopSeq(redoStack[d]) ELSE redoStack[d]]
          /\ undoStack' = [d \in Domains |->
                IF TopSeq(redoStack[d]) = best THEN Append(undoStack[d], best) ELSE undoStack[d]]
          /\ justCommitted' = FALSE
    /\ UNCHANGED <<nextSeq, groupedSeqs, liveSeqs>>

Done == UNCHANGED vars

Next ==
    \/ \E d \in Domains : CommitSingle(d)
    \/ CommitGrouped
    \/ UndoStep
    \/ RedoStep
    \/ Done

Spec == Init /\ [][Next]_vars

\* Invariants -----------------------------------------------------------------

MonotonicStampOrdering ==
    /\ \A d \in Domains :
        /\ \A i \in 1..Len(undoStack[d]) : undoStack[d][i] >= 1 /\ undoStack[d][i] < nextSeq
        /\ \A i \in 1..Len(undoStack[d]) : \A j \in 1..Len(undoStack[d]) :
            i < j => undoStack[d][i] < undoStack[d][j]
        /\ \A i \in 1..Len(redoStack[d]) : \A j \in 1..Len(redoStack[d]) :
            i < j => redoStack[d][i] > redoStack[d][j]
    /\ \A d1 \in Domains : \A d2 \in Domains :
        \A u \in SeqElems(undoStack[d1]) : \A r \in SeqElems(redoStack[d2]) : u < r

GroupedAtomicity ==
    \A s \in groupedSeqs :
        \/ (s \in SeqElems(undoStack[1]) /\ s \in SeqElems(undoStack[2])
            /\ s \notin SeqElems(redoStack[1]) /\ s \notin SeqElems(redoStack[2]))
        \/ (s \in SeqElems(redoStack[1]) /\ s \in SeqElems(redoStack[2])
            /\ s \notin SeqElems(undoStack[1]) /\ s \notin SeqElems(undoStack[2]))

RedoInvalidatedOnNewEdit ==
    justCommitted => \A d \in Domains : Len(redoStack[d]) = 0

ZeroLostEdits ==
    liveSeqs =
        SeqElems(undoStack[1]) \cup SeqElems(undoStack[2])
        \cup SeqElems(redoStack[1]) \cup SeqElems(redoStack[2])
====
