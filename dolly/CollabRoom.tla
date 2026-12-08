---- MODULE CollabRoom ----
EXTENDS Naturals, Sequences, FiniteSets
\* Stage Mode collab room (collab_ws.CollabLanServer and the relay's RoomLogic):
\* one canonical LWW register per key in the room, one optimistic replica per
\* peer. A peer edits its replica at once and sends the op; the room keeps it
\* only while the sender holds a write role and, unless the sender is host, no
\* other peer holds the object's soft-lock. A kept op goes to every connected
\* peer; the sender learns it was kept when the pong for the barrier ping it
\* sent after the op arrives (collab_ws._Request). A refused op is answered
\* with an err before that pong, and the sender restores the key from its
\* confirmed replica, which by FIFO order equals the room's value then.
\* Room-to-peer traffic is FIFO per socket. A disconnect or kick drops that
\* socket's queues and its locks; if the host leaves, the first editor (else
\* the first peer) becomes host. A join hydrates the replica from the room
\* (welcome) and is host only in an empty room. Versions are HLC pairs
\* <<ts, peer>> ordered by ts then peer id; here every edit takes the next ts
\* (an HLC after everything its author has seen), so ts alone orders edits and
\* concurrent edits are those not yet delivered. Locks expire at any time (TTL).
\* Not modeled: field values (an op's HLC stands for its value), tombstones
\* (a delete is an op like any other), snapshot chunking, presence, summon.
CONSTANTS P, MaxEdits
Peers == 1..P
Roles == {"host", "editor", "viewer"}
Zero == <<0, 0>>
VARIABLES role, connected, defaultRole, holder, canon, local, inbox, outbox, edits, viewerMerged, lockedMerged
vars == <<role, connected, defaultRole, holder, canon, local, inbox, outbox, edits, viewerMerged, lockedMerged>>

Newer(a, b) == a[1] > b[1] \/ (a[1] = b[1] /\ a[2] > b[2])
Max2(a, b) == IF Newer(a, b) THEN a ELSE b
Least(S) == CHOOSE q \in S : \A r \in S : q <= r
Live == {q \in Peers : connected[q]}
IsHost(p) == connected[p] /\ role[p] = "host"
CanWrite(p) == role[p] \in {"host", "editor"}
HeldByOther(p) == \E q \in Peers : q # p /\ holder[q]
NoLocks(S) == [q \in Peers |-> holder[q] /\ q \notin S]

Init == /\ role = [p \in Peers |-> IF p = 1 THEN "host" ELSE "editor"]
        /\ connected = [p \in Peers |-> TRUE]
        /\ defaultRole = "editor"
        /\ holder = [p \in Peers |-> FALSE]
        /\ canon = Zero
        /\ local = [p \in Peers |-> Zero]
        /\ inbox = [p \in Peers |-> <<>>]
        /\ outbox = [p \in Peers |-> <<>>]
        /\ edits = 0
        /\ viewerMerged = FALSE
        /\ lockedMerged = FALSE

\* A peer edits its replica optimistically. A stale or hostile client may send
\* while it is a viewer; only the room decides.
Edit(p) == LET op == <<edits + 1, p>> IN
           /\ connected[p] /\ edits < MaxEdits
           /\ edits' = edits + 1
           /\ local' = [local EXCEPT ![p] = Max2(@, op)]
           /\ outbox' = [outbox EXCEPT ![p] = Append(@, op)]
           /\ UNCHANGED <<role, connected, defaultRole, holder, canon, inbox, viewerMerged, lockedMerged>>

Fanout(msg) == [q \in Peers |-> IF connected[q] THEN Append(inbox[q], msg) ELSE inbox[q]]

\* The room takes the head of a peer's op stream.
ServerApply(p) == LET op == Head(outbox[p]) IN
                  /\ connected[p] /\ outbox[p] # <<>>
                  /\ outbox' = [outbox EXCEPT ![p] = Tail(@)]
                  /\ IF CanWrite(p) /\ (role[p] = "host" \/ ~HeldByOther(p))
                     THEN /\ canon' = Max2(canon, op)
                          /\ viewerMerged' = (viewerMerged \/ role[p] = "viewer")
                          /\ lockedMerged' = (lockedMerged \/ (HeldByOther(p) /\ role[p] # "host"))
                          /\ inbox' = Fanout(<<"op", op>>)
                     ELSE /\ inbox' = [inbox EXCEPT ![p] = Append(@, <<"revert", canon>>)]
                          /\ UNCHANGED <<canon, viewerMerged, lockedMerged>>
                  /\ UNCHANGED <<role, connected, defaultRole, holder, local, edits>>

PeerRecv(p) == LET m == Head(inbox[p]) IN
               /\ connected[p] /\ inbox[p] # <<>>
               /\ inbox' = [inbox EXCEPT ![p] = Tail(@)]
               /\ IF m[1] = "op"
                  THEN local' = [local EXCEPT ![p] = Max2(@, m[2])]
                  ELSE local' = [local EXCEPT ![p] = m[2]]
               /\ UNCHANGED <<role, connected, defaultRole, holder, canon, outbox, edits, viewerMerged, lockedMerged>>

\* Soft-lock on the object. The host takes it over.
Acquire(p) == /\ connected[p] /\ CanWrite(p) /\ ~holder[p]
              /\ \/ /\ ~HeldByOther(p)
                    /\ holder' = [holder EXCEPT ![p] = TRUE]
                 \/ /\ role[p] = "host" /\ HeldByOther(p)
                    /\ holder' = [q \in Peers |-> q = p]
              /\ UNCHANGED <<role, connected, defaultRole, canon, local, inbox, outbox, edits, viewerMerged, lockedMerged>>
Release(p) == /\ holder[p] /\ holder' = [holder EXCEPT ![p] = FALSE]
              /\ UNCHANGED <<role, connected, defaultRole, canon, local, inbox, outbox, edits, viewerMerged, lockedMerged>>
Expire(p) == Release(p)

\* Departure: drop the socket's queues and locks; hand host to an heir.
Heir(p) == LET rest == Live \ {p} IN
           LET editors == {q \in rest : role[q] = "editor"} IN
           IF editors # {} THEN Least(editors) ELSE Least(rest)
Depart(p) == /\ connected' = [connected EXCEPT ![p] = FALSE]
             /\ inbox' = [inbox EXCEPT ![p] = <<>>]
             /\ outbox' = [outbox EXCEPT ![p] = <<>>]
             /\ role' = IF role[p] = "host" /\ Live \ {p} # {}
                        THEN [role EXCEPT ![Heir(p)] = "host"] ELSE role
Leave(p) == /\ connected[p] /\ Depart(p)
            /\ holder' = NoLocks({p})
            /\ UNCHANGED <<defaultRole, canon, local, edits, viewerMerged, lockedMerged>>
Kick(h, p) == /\ IsHost(h) /\ p # h /\ connected[p] /\ Depart(p)
              /\ holder' = NoLocks({p})
              /\ UNCHANGED <<defaultRole, canon, local, edits, viewerMerged, lockedMerged>>
\* Welcome: host in an empty room, else the room's default role.
Join(p) == /\ ~connected[p]
           /\ connected' = [connected EXCEPT ![p] = TRUE]
           /\ role' = [role EXCEPT ![p] = IF Live = {} THEN "host" ELSE defaultRole]
           /\ local' = [local EXCEPT ![p] = canon]
           /\ UNCHANGED <<defaultRole, holder, canon, inbox, outbox, edits, viewerMerged, lockedMerged>>

\* Host role and workshop controls. A viewer keeps no locks.
SetRole(h, p, r) == /\ IsHost(h) /\ connected[p] /\ role[p] \notin {"host", r}
                    /\ role' = [role EXCEPT ![p] = r]
                    /\ holder' = IF r = "viewer" THEN NoLocks({p}) ELSE holder
                    /\ UNCHANGED <<connected, defaultRole, canon, local, inbox, outbox, edits, viewerMerged, lockedMerged>>
Workshop(h, r, all) == LET guests == {q \in Live : role[q] # "host"} IN
                       /\ IsHost(h)
                       /\ defaultRole' = r
                       /\ role' = IF all THEN [q \in Peers |-> IF q \in guests THEN r ELSE role[q]] ELSE role
                       /\ holder' = IF all /\ r = "viewer" THEN NoLocks(guests) ELSE holder
                       /\ UNCHANGED <<connected, canon, local, inbox, outbox, edits, viewerMerged, lockedMerged>>

Next == \/ \E p \in Peers : Edit(p) \/ ServerApply(p) \/ PeerRecv(p) \/ Acquire(p)
                            \/ Release(p) \/ Expire(p) \/ Leave(p) \/ Join(p)
        \/ \E h, p \in Peers : Kick(h, p)
        \/ \E h, p \in Peers, r \in {"editor", "viewer"} : SetRole(h, p, r)
        \/ \E h \in Peers, r \in {"editor", "viewer"}, all \in BOOLEAN : Workshop(h, r, all)
Spec == Init /\ [][Next]_vars

Versions == {Zero} \union ((1..MaxEdits) \X Peers)
TypeOK == /\ role \in [Peers -> Roles] /\ connected \in [Peers -> BOOLEAN]
          /\ defaultRole \in {"editor", "viewer"} /\ holder \in [Peers -> BOOLEAN]
          /\ canon \in Versions /\ local \in [Peers -> Versions]
          /\ edits \in 0..MaxEdits
          /\ viewerMerged \in BOOLEAN /\ lockedMerged \in BOOLEAN
\* viewerMerged / lockedMerged record whether the room ever merged an op from
\* a viewer, or from a guest while another peer held the object's lock.
\* A peer holding the viewer role never changes the canonical state.
ViewerCannotMutate == ~viewerMerged
\* Only the host's ops are merged while another peer holds the object's lock.
LockedEditsBlocked == ~lockedMerged
\* At most one peer holds the soft-lock on the object.
LockExclusivity == \A p, q \in Peers : holder[p] /\ holder[q] => p = q
\* A peer holding the viewer role holds no locks: viewers cannot acquire, and
\* demotion to viewer (role or workshop) drops the peer's locks.
ViewerHoldsNoLocks == \A p \in Peers : role[p] = "viewer" => ~holder[p]
\* A disconnected or kicked peer holds no locks.
DisconnectReleasesLocks == \A p \in Peers : ~connected[p] => ~holder[p]
\* A room with anyone in it has exactly one host among them.
OneHost == Live # {} => Cardinality({p \in Live : role[p] = "host"}) = 1
\* With nothing in flight, every connected replica equals the canonical value.
Quiet == \A p \in Peers : inbox[p] = <<>> /\ outbox[p] = <<>>
Convergence == Quiet => \A p \in Peers : connected[p] => local[p] = canon
====
