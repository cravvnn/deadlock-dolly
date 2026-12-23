--------------------------- MODULE CryptomatteIdMap ---------------------------
EXTENDS Integers, FiniteSets

\* Formal model of Deadlock Dolly's draw-level multi-sample Cryptomatte v1.2.0
\* ID registry, handle-reuse generation tracking, rank-6 coverage resolution,
\* and fail-closed EXR emission (native/include/dolly_cryptomatte.hpp).

Handles == {1, 2}
Actors == {1, 2, 3}
MaxIds == 2
PlannedSamples == 3
MaxRanks == 2

VARIABLES
  handleOwner,      \* [Handles -> Actors \cup {0}] live actor occupying handle
  handleGen,        \* [Handles -> 0..3] monotonic generation per reused handle
  actorUid,         \* [Actors -> 0..MaxIds] assigned UID for each live actor
  uidActor,         \* [1..MaxIds -> Actors \cup {0}] reverse map (unique owner)
  nextUid,          \* 1..(MaxIds + 1)
  overflow,         \* BOOLEAN fail-closed overflow latch
  depositedSamples, \* 0..PlannedSamples
  pixelUids,        \* [1..MaxIds -> 0..PlannedSamples] accumulated coverage counts
  manifestUids,     \* SUBSET (1..MaxIds)
  resolvedRanks,    \* [1..MaxRanks -> [uid |-> 0..MaxIds, cov |-> 0..PlannedSamples]]
  exrEmitted        \* BOOLEAN

vars == <<handleOwner, handleGen, actorUid, uidActor, nextUid, overflow,
          depositedSamples, pixelUids, manifestUids, resolvedRanks, exrEmitted>>

EmptyRank == [uid |-> 0, cov |-> 0]

Init ==
  /\ handleOwner = [h \in Handles |-> 0]
  /\ handleGen = [h \in Handles |-> 0]
  /\ actorUid = [a \in Actors |-> 0]
  /\ uidActor = [u \in 1..MaxIds |-> 0]
  /\ nextUid = 1
  /\ overflow = FALSE
  /\ depositedSamples = 0
  /\ pixelUids = [u \in 1..MaxIds |-> 0]
  /\ manifestUids = {}
  /\ resolvedRanks = [r \in 1..MaxRanks |-> EmptyRank]
  /\ exrEmitted = FALSE

\* Spawn or reuse a handle for a new actor not currently holding a handle.
\* Handle reuse bumps handleGen so the new actor never inherits the old actor's UID.
SpawnOrReuse(h, a) ==
  /\ ~exrEmitted
  /\ handleOwner[h] # a
  /\ \A h2 \in Handles : handleOwner[h2] # a
  /\ (handleOwner[h] = 0 \/ handleGen[h] < 2)
  /\ handleOwner' = [handleOwner EXCEPT ![h] = a]
  /\ handleGen' = [handleGen EXCEPT ![h] = IF handleOwner[h] = 0 THEN @ ELSE @ + 1]
  /\ UNCHANGED <<actorUid, uidActor, nextUid, overflow, depositedSamples,
                 pixelUids, manifestUids, resolvedRanks, exrEmitted>>

Despawn(h) ==
  /\ ~exrEmitted
  /\ handleOwner[h] # 0
  /\ handleOwner' = [handleOwner EXCEPT ![h] = 0]
  /\ UNCHANGED <<handleGen, actorUid, uidActor, nextUid, overflow, depositedSamples,
                 pixelUids, manifestUids, resolvedRanks, exrEmitted>>

\* Draw a live actor on handle h: register UID (or latch overflow fail-closed)
\* and deposit 1 sample into the pixel accumulator.
DrawSample(h) ==
  /\ ~exrEmitted
  /\ depositedSamples < PlannedSamples
  /\ handleOwner[h] # 0
  /\ LET a == handleOwner[h]
     IN IF actorUid[a] # 0 THEN
          /\ pixelUids' = [pixelUids EXCEPT ![actorUid[a]] = @ + 1]
          /\ depositedSamples' = depositedSamples + 1
          /\ UNCHANGED <<handleOwner, handleGen, actorUid, uidActor, nextUid,
                         overflow, manifestUids, resolvedRanks, exrEmitted>>
        ELSE IF nextUid <= MaxIds /\ ~overflow THEN
          /\ actorUid' = [actorUid EXCEPT ![a] = nextUid]
          /\ uidActor' = [uidActor EXCEPT ![nextUid] = a]
          /\ nextUid' = nextUid + 1
          /\ pixelUids' = [pixelUids EXCEPT ![nextUid] = @ + 1]
          /\ depositedSamples' = depositedSamples + 1
          /\ UNCHANGED <<handleOwner, handleGen, overflow, manifestUids,
                         resolvedRanks, exrEmitted>>
        ELSE
          /\ overflow' = TRUE
          /\ UNCHANGED <<handleOwner, handleGen, actorUid, uidActor, nextUid,
                         depositedSamples, pixelUids, manifestUids, resolvedRanks, exrEmitted>>

\* Emit EXR only when sample count matches PlannedSamples and overflow is FALSE.
\* Sorts top-MaxRanks descending by coverage and populates manifestUids from all
\* registered UIDs.
EmitExr ==
  /\ ~exrEmitted
  /\ ~overflow
  /\ depositedSamples = PlannedSamples
  /\ LET active == {u \in 1..MaxIds : pixelUids[u] > 0}
         best1 == IF active = {} THEN 0
                  ELSE CHOOSE u \in active :
                         \A v \in active : pixelUids[u] > pixelUids[v]
                                           \/ (pixelUids[u] = pixelUids[v] /\ u <= v)
         rem == active \ {best1}
         best2 == IF rem = {} THEN 0
                  ELSE CHOOSE u \in rem :
                         \A v \in rem : pixelUids[u] > pixelUids[v]
                                        \/ (pixelUids[u] = pixelUids[v] /\ u <= v)
     IN
       /\ resolvedRanks' = [r \in 1..MaxRanks |->
            IF r = 1 /\ best1 # 0 THEN [uid |-> best1, cov |-> pixelUids[best1]]
            ELSE IF r = 2 /\ best2 # 0 THEN [uid |-> best2, cov |-> pixelUids[best2]]
            ELSE EmptyRank]
       /\ manifestUids' = {u \in 1..MaxIds : uidActor[u] # 0}
       /\ exrEmitted' = TRUE
       /\ UNCHANGED <<handleOwner, handleGen, actorUid, uidActor, nextUid,
                      overflow, depositedSamples, pixelUids>>

\* After EXR emission or fail-closed overflow, allow starting the next frame
\* (keeping handleGen monotonic while resetting per-frame accumulators) or
\* stuttering at terminal state so no artificial deadlock occurs.
NextFrame ==
  /\ (exrEmitted \/ overflow)
  /\ actorUid' = [a \in Actors |-> 0]
  /\ uidActor' = [u \in 1..MaxIds |-> 0]
  /\ nextUid' = 1
  /\ overflow' = FALSE
  /\ depositedSamples' = 0
  /\ pixelUids' = [u \in 1..MaxIds |-> 0]
  /\ manifestUids' = {}
  /\ resolvedRanks' = [r \in 1..MaxRanks |-> EmptyRank]
  /\ exrEmitted' = FALSE
  /\ UNCHANGED <<handleOwner, handleGen>>

Next ==
  \/ \E h \in Handles, a \in Actors : SpawnOrReuse(h, a)
  \/ \E h \in Handles : Despawn(h)
  \/ \E h \in Handles : DrawSample(h)
  \/ EmitExr
  \/ NextFrame

Spec == Init /\ [][Next]_vars

\* --- Invariants ---

\* 1. Distinct actors never share the same Cryptomatte UID (no handle-reuse aliasing).
NoHandleReuseAliasing ==
  \A a1, a2 \in Actors :
    (actorUid[a1] # 0 /\ actorUid[a1] = actorUid[a2]) => a1 = a2

\* 2. Every non-zero UID written to any emitted rank exists in the emitted manifest.
EveryPixelIdInManifest ==
  exrEmitted =>
    \A r \in 1..MaxRanks :
      resolvedRanks[r].uid # 0 => resolvedRanks[r].uid \in manifestUids

\* 3. Emitted ranks are sorted descending by coverage and bounded by PlannedSamples.
RanksSortedAndBounded ==
  exrEmitted =>
    /\ resolvedRanks[1].cov >= resolvedRanks[2].cov
    /\ resolvedRanks[1].cov + resolvedRanks[2].cov <= PlannedSamples
    /\ \A r \in 1..MaxRanks :
         (resolvedRanks[r].uid = 0) <=> (resolvedRanks[r].cov = 0)

\* 4. Overflow fails closed: no EXR is ever emitted when overflow is latched.
FailClosedOnOverflow ==
  overflow => ~exrEmitted

\* 5. Sample count parity: EXR is emitted only after all PlannedSamples are deposited.
SampleCountParity ==
  exrEmitted => depositedSamples = PlannedSamples

=============================================================================
