---- MODULE CollabLayerMerge ----
EXTENDS Naturals
\* Drop 7A (C5-1): Per-key_id CRDT merge for animation layers across 2 peers.
\* Keys are keyed by (uid, layer_id, key_id) — modeled here as two pose keys
\* K1 and K2 on the same layer — with LWW HLC (ts, peer) + tombstones.
\* Verifies:
\*   1. NoDroppedConcurrentKeys: P1 editing K1 and P2 editing K2 concurrently
\*      converge with BOTH keys preserved.
\*   2. Convergence: once all in-flight ops are delivered, peers agree bit-for-bit
\*      even under concurrent same-key same-timestamp edits (peer id tie-break).
\*   3. IdempotentDelivery: re-applying an already-applied op never changes state.
\*   4. TombstoneMonotone: an older write can never resurrect a tombstoned key.

Peers == {1, 2}
Keys == {"K1", "K2"}
EmptyEntry == [ts |-> 0, peer |-> 0, val |-> 0, deleted |-> FALSE]

VARIABLES state, clock, net, edited1, edited2, sameKey2, idempOk, tombOk

vars == <<state, clock, net, edited1, edited2, sameKey2, idempOk, tombOk>>

Beats(a, b) ==
    \/ a.ts > b.ts
    \/ (a.ts = b.ts /\ a.peer > b.peer)
    \/ (a.ts = b.ts /\ a.peer = b.peer /\ a.deleted /\ ~b.deleted)

MergeEntry(cur, op) ==
    IF Beats(op, cur) THEN op ELSE cur

Init ==
    /\ state = [p \in Peers |-> [k \in Keys |-> EmptyEntry]]
    /\ clock = [p \in Peers |-> 0]
    /\ net = {}
    /\ edited1 = FALSE
    /\ edited2 = FALSE
    /\ sameKey2 = FALSE
    /\ idempOk = TRUE
    /\ tombOk = TRUE

\* Peer 1 edits pose key K1 on layer (uid, layer_id).
Peer1EditK1 ==
    /\ ~edited1 /\ clock[1] < 2
    /\ LET ts1 == clock[1] + 1
           op == [key |-> "K1", ts |-> ts1, peer |-> 1, val |-> 1, deleted |-> FALSE]
       IN /\ clock' = [clock EXCEPT ![1] = ts1]
          /\ state' = [state EXCEPT ![1]["K1"] = MergeEntry(state[1]["K1"], op)]
          /\ net' = net \union {op}
          /\ edited1' = TRUE
    /\ UNCHANGED <<edited2, sameKey2, idempOk, tombOk>>

\* Peer 2 concurrently edits sibling pose key K2 on the SAME layer.
Peer2EditK2 ==
    /\ ~edited2 /\ clock[2] < 2
    /\ LET ts2 == clock[2] + 1
           op == [key |-> "K2", ts |-> ts2, peer |-> 2, val |-> 2, deleted |-> FALSE]
           ops == {op}
       IN /\ clock' = [clock EXCEPT ![2] = ts2]
          /\ state' = [state EXCEPT ![2]["K2"] = MergeEntry(state[2]["K2"], op)]
          /\ net' = net \union ops
          /\ edited2' = TRUE
    /\ UNCHANGED <<edited1, sameKey2, idempOk, tombOk>>

\* Peer 2 concurrently edits the SAME key K1 at the same logical ts (tests HLC tie-break).
Peer2ConcurrentEditK1 ==
    /\ ~sameKey2 /\ clock[2] = 0
    /\ LET ts2 == clock[2] + 1
           op == [key |-> "K1", ts |-> ts2, peer |-> 2, val |-> 3, deleted |-> FALSE]
       IN /\ clock' = [clock EXCEPT ![2] = ts2]
          /\ state' = [state EXCEPT ![2]["K1"] = MergeEntry(state[2]["K1"], op)]
          /\ net' = net \union {op}
          /\ sameKey2' = TRUE
    /\ UNCHANGED <<edited1, edited2, idempOk, tombOk>>

\* Peer 2 deletes K1 with a strictly higher HLC after observing K1.
Peer2DeleteK1 ==
    /\ state[2]["K1"].val # 0 /\ ~state[2]["K1"].deleted /\ clock[2] < 3
    /\ LET ts2 == (IF clock[2] >= state[2]["K1"].ts THEN clock[2] ELSE state[2]["K1"].ts) + 1
           op == [key |-> "K1", ts |-> ts2, peer |-> 2, val |-> 0, deleted |-> TRUE]
       IN /\ clock' = [clock EXCEPT ![2] = ts2]
          /\ state' = [state EXCEPT ![2]["K1"] = MergeEntry(state[2]["K1"], op)]
          /\ net' = net \union {op}
    /\ UNCHANGED <<edited1, edited2, sameKey2, idempOk, tombOk>>

\* Deliver any op from the network to peer p (allows arbitrary reordering and
\* duplicate delivery to verify commutativity and idempotence).
Deliver(p) ==
    \E op \in net :
        LET cur == state[p][op.key]
            merged == MergeEntry(cur, op)
            again == MergeEntry(merged, op)
            nextClk == IF clock[p] >= op.ts THEN clock[p] ELSE op.ts
        IN /\ state' = [state EXCEPT ![p][op.key] = merged]
           /\ clock' = [clock EXCEPT ![p] = nextClk]
           /\ idempOk' = (idempOk /\ (again = merged))
           /\ tombOk' = (tombOk /\ (~(cur.deleted /\ op.ts < cur.ts /\ ~merged.deleted)))
           /\ UNCHANGED <<net, edited1, edited2, sameKey2>>

AllDelivered ==
    \A p \in Peers : \A op \in net : ~Beats(op, state[p][op.key])

Done == UNCHANGED vars

Next ==
    \/ Peer1EditK1
    \/ Peer2EditK2
    \/ Peer2ConcurrentEditK1
    \/ Peer2DeleteK1
    \/ Deliver(1)
    \/ Deliver(2)
    \/ Done

Spec == Init /\ [][Next]_vars

\* Invariants -----------------------------------------------------------------

NoDroppedConcurrentKeys ==
    (edited1 /\ edited2 /\ AllDelivered) =>
        (/\ state[1]["K2"].val = 2 /\ state[2]["K2"].val = 2
         /\ (state[1]["K1"].val \in {1, 3} \/ state[1]["K1"].deleted)
         /\ (state[2]["K1"].val \in {1, 3} \/ state[2]["K1"].deleted))

Convergence ==
    AllDelivered => (state[1] = state[2])

IdempotentDelivery == idempOk

TombstoneMonotone == tombOk
====
