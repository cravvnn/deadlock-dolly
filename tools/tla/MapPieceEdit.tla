---- MODULE MapPieceEdit ----
EXTENDS Naturals
\* Wave D1-4: Interactive Map Pieces & Click-to-Mute Map Lamps (DLYMAP01).
\* Verifies:
\*   1. BackupBeforeMutate: no live CSceneObject in the current world is ever
\*      mutated away from its original state without an active current-world
\*      backup holding its exact original state.
\*   2. NoStaleWorldWrite: sync, reset, restore, and world reload never write
\*      to any object belonging to an older destroyed world generation.
\*   3. PersistenceRematchSafety: after a map reload with persisted desired
\*      edits, every active backup belongs strictly to the current world
\*      generation (zero stale-generation backups survive across reloads).
\*   4. RestoreAllOriginal: once desired edits are cleared and synced (or
\*      restored on live disconnect), every live object in the current world
\*      matches its exact original state and both backups and hiddenSet are empty.

Pieces == {1, 2}
Worlds == {1, 2}
EditModes == {"none", "hidden", "moved"}

VARIABLES worldGen, desired, objState, origState,
          hasBackup, backupGen, backupOrig,
          hiddenSet, staleWrites, restoreVerified

vars == <<worldGen, desired, objState, origState,
          hasBackup, backupGen, backupOrig,
          hiddenSet, staleWrites, restoreVerified>>

Init ==
    /\ worldGen = 1
    /\ desired = [p \in Pieces |-> "none"]
    /\ objState = [w \in Worlds |-> [p \in Pieces |-> "orig"]]
    /\ origState = [w \in Worlds |-> [p \in Pieces |-> "orig"]]
    /\ hasBackup = [p \in Pieces |-> FALSE]
    /\ backupGen = [p \in Pieces |-> 0]
    /\ backupOrig = [p \in Pieces |-> "orig"]
    /\ hiddenSet = {}
    /\ staleWrites = 0
    /\ restoreVerified = FALSE

EditDesired(p, mode) ==
    /\ p \in Pieces
    /\ mode \in {"hidden", "moved"}
    /\ desired[p] # mode
    /\ desired' = [desired EXCEPT ![p] = mode]
    /\ restoreVerified' = FALSE
    /\ UNCHANGED <<worldGen, objState, origState, hasBackup, backupGen, backupOrig,
                   hiddenSet, staleWrites>>

ResetOneDesired(p) ==
    /\ p \in Pieces
    /\ desired[p] # "none"
    /\ desired' = [desired EXCEPT ![p] = "none"]
    /\ restoreVerified' = FALSE
    /\ UNCHANGED <<worldGen, objState, origState, hasBackup, backupGen, backupOrig,
                   hiddenSet, staleWrites>>

RestoreAllDesired ==
    /\ \E p \in Pieces : desired[p] # "none"
    /\ desired' = [p \in Pieces |-> "none"]
    /\ restoreVerified' = FALSE
    /\ UNCHANGED <<worldGen, objState, origState, hasBackup, backupGen, backupOrig,
                   hiddenSet, staleWrites>>

\* Apply desired override for piece p in current worldGen:
\* captures backup of origState[worldGen][p] FIRST if not yet backed up.
SyncApply(p) ==
    /\ p \in Pieces
    /\ desired[p] # "none"
    /\ objState[worldGen][p] # desired[p]
    /\ LET takeBackup == ~hasBackup[p] \/ backupGen[p] # worldGen
       IN /\ hasBackup' = [hasBackup EXCEPT ![p] = TRUE]
          /\ backupGen' = [backupGen EXCEPT ![p] = IF takeBackup THEN worldGen ELSE backupGen[p]]
          /\ backupOrig' = [backupOrig EXCEPT ![p] = IF takeBackup THEN objState[worldGen][p] ELSE backupOrig[p]]
          /\ objState' = [objState EXCEPT ![worldGen][p] = desired[p]]
          /\ hiddenSet' = IF desired[p] = "hidden"
                          THEN hiddenSet \cup {p}
                          ELSE hiddenSet \ {p}
          /\ restoreVerified' = FALSE
    /\ UNCHANGED <<worldGen, desired, origState, staleWrites>>

\* Restore piece p when desired[p] = "none" and a current-world backup exists.
SyncRestore(p) ==
    /\ p \in Pieces
    /\ desired[p] = "none"
    /\ hasBackup[p]
    /\ LET targetGen == backupGen[p]
           isStale == targetGen # worldGen
       IN /\ staleWrites' = IF isStale THEN staleWrites + 1 ELSE staleWrites
          /\ objState' = IF isStale
                         THEN objState
                         ELSE [objState EXCEPT ![targetGen][p] = backupOrig[p]]
          /\ hasBackup' = [hasBackup EXCEPT ![p] = FALSE]
          /\ backupGen' = [backupGen EXCEPT ![p] = 0]
          /\ backupOrig' = [backupOrig EXCEPT ![p] = "orig"]
          /\ hiddenSet' = hiddenSet \ {p}
          /\ restoreVerified' = (\A q \in Pieces : desired[q] = "none" /\ (q = p \/ ~hasBackup[q]))
    /\ UNCHANGED <<worldGen, desired, origState>>

\* Map reload: old world is destroyed and new worldGen starts fresh.
\* Drops all old backups WITHOUT writing any old-world object, while preserving
\* desired edits so persistence re-match runs cleanly in the new world.
ReloadWorld ==
    /\ worldGen < 2
    /\ worldGen' = worldGen + 1
    /\ hasBackup' = [p \in Pieces |-> FALSE]
    /\ backupGen' = [p \in Pieces |-> 0]
    /\ backupOrig' = [p \in Pieces |-> "orig"]
    /\ hiddenSet' = {}
    /\ restoreVerified' = FALSE
    /\ UNCHANGED <<desired, objState, origState, staleWrites>>

\* Clean disconnect while current world is alive: restores every active
\* current-world backup and clears hiddenSet.
DisconnectRestore ==
    /\ \E p \in Pieces : hasBackup[p]
    /\ objState' = [objState EXCEPT ![worldGen] =
         [p \in Pieces |-> IF hasBackup[p] /\ backupGen[p] = worldGen
                           THEN backupOrig[p]
                           ELSE objState[worldGen][p]]]
    /\ desired' = [p \in Pieces |-> "none"]
    /\ hasBackup' = [p \in Pieces |-> FALSE]
    /\ backupGen' = [p \in Pieces |-> 0]
    /\ backupOrig' = [p \in Pieces |-> "orig"]
    /\ hiddenSet' = {}
    /\ restoreVerified' = TRUE
    /\ UNCHANGED <<worldGen, origState, staleWrites>>

Done == UNCHANGED vars

Next ==
    \/ \E p \in Pieces, m \in {"hidden", "moved"} : EditDesired(p, m)
    \/ \E p \in Pieces : ResetOneDesired(p)
    \/ RestoreAllDesired
    \/ \E p \in Pieces : SyncApply(p)
    \/ \E p \in Pieces : SyncRestore(p)
    \/ ReloadWorld
    \/ DisconnectRestore
    \/ Done

Spec == Init /\ [][Next]_vars

\* Invariants -----------------------------------------------------------------

BackupBeforeMutate ==
    \A p \in Pieces :
        objState[worldGen][p] # origState[worldGen][p] =>
            (hasBackup[p] /\ backupGen[p] = worldGen /\ backupOrig[p] = origState[worldGen][p])

NoStaleWorldWrite ==
    staleWrites = 0

PersistenceRematchSafety ==
    \A p \in Pieces :
        hasBackup[p] => backupGen[p] = worldGen

RestoreAllOriginal ==
    restoreVerified =>
        /\ \A p \in Pieces : objState[worldGen][p] = origState[worldGen][p]
        /\ \A p \in Pieces : ~hasBackup[p]
        /\ hiddenSet = {}
====
