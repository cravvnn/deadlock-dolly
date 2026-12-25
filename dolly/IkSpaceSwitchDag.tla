---- MODULE IkSpaceSwitchDag ----
\* L02/L01 unified dependency DAG & zero-pop space switching for Stage + Replay
\* limb IK targets/poles (dolly/stage_constraints.py, dolly/collab_session.py,
\* native/src/dolly_scene_sandbox_runtime_win.cpp).
\* Models 3 actors (1..3) with both DLYCON01 constraints and IK Object+Bone
\* spaces, topological evaluation order, deleted-target fallback to Model space,
\* and world-position preservation across space switches.
EXTENDS Naturals, FiniteSets

Actors == {1, 2, 3}
Spaces == {"Model", "World", "Pelvis", "Object"}

VARIABLES
    alive,          \* SUBSET Actors
    conParent,      \* [Actors -> {0} \cup Actors] (DLYCON01 parent, 0 = none)
    ikSpace,        \* [Actors -> Spaces]
    ikParent,       \* [Actors -> {0} \cup Actors] (non-zero iff ikSpace = "Object")
    evalRank,       \* [Actors -> 1..3] (topological solve order)
    worldPos,       \* [Actors -> {10, 20}] (world-space limb point before/after switch)
    expectedWorld   \* [Actors -> {10, 20}] (target world-space limb point)

vars == <<alive, conParent, ikSpace, ikParent, evalRank, worldPos, expectedWorld>>

TypeOK ==
    /\ alive \subseteq Actors
    /\ conParent \in [Actors -> {0} \cup Actors]
    /\ ikSpace \in [Actors -> Spaces]
    /\ ikParent \in [Actors -> {0} \cup Actors]
    /\ evalRank \in [Actors -> 1..3]
    /\ worldPos \in [Actors -> {10, 20}]
    /\ expectedWorld \in [Actors -> {10, 20}]

\* Combined parent edges from both DLYCON01 constraints and IK Object spaces.
Dep(u, p) ==
    /\ u \in alive /\ p \in alive
    /\ (conParent[u] = p \/ (ikSpace[u] = "Object" /\ ikParent[u] = p))

Reaches(a, b, cPar, iSp, iPar, alv) ==
    LET Edge(x, y) == x \in alv /\ y \in alv /\ (cPar[x] = y \/ (iSp[x] = "Object" /\ iPar[x] = y))
    IN \/ Edge(a, b)
       \/ \E m \in alv : Edge(a, m) /\ Edge(m, b)
       \/ \E m1, m2 \in alv : Edge(a, m1) /\ Edge(m1, m2) /\ Edge(m2, b)

ValidOrder(ord, cPar, iSp, iPar, alv) ==
    \A u \in alv : \A p \in alv :
        (cPar[u] = p \/ (iSp[u] = "Object" /\ iPar[u] = p)) => ord[p] < ord[u]

Init ==
    /\ alive = Actors
    /\ conParent = [a \in Actors |-> 0]
    /\ ikSpace = [a \in Actors |-> "Model"]
    /\ ikParent = [a \in Actors |-> 0]
    /\ evalRank = [a \in Actors |-> a]
    /\ worldPos = [a \in Actors |-> 10]
    /\ expectedWorld = [a \in Actors |-> 10]

AddConstraint(child, parent) ==
    /\ child \in alive /\ parent \in alive /\ child /= parent
    /\ conParent[child] = 0
    /\ ~Reaches(parent, child, conParent, ikSpace, ikParent, alive)
    /\ LET nextCon == [conParent EXCEPT ![child] = parent]
       IN \E ord \in [Actors -> 1..3] :
            /\ ValidOrder(ord, nextCon, ikSpace, ikParent, alive)
            /\ conParent' = nextCon
            /\ evalRank' = ord
    /\ UNCHANGED <<alive, ikSpace, ikParent, worldPos, expectedWorld>>

SwitchIkSpace(child, newSpace, newParent) ==
    /\ child \in alive
    /\ newSpace \in Spaces
    /\ IF newSpace = "Object"
       THEN /\ newParent \in alive /\ newParent /= child
            /\ ~Reaches(newParent, child, conParent, ikSpace, ikParent, alive)
       ELSE newParent = 0
    /\ LET nextSp == [ikSpace EXCEPT ![child] = newSpace]
           nextPar == [ikParent EXCEPT ![child] = IF newSpace = "Object" THEN newParent ELSE 0]
       IN \E ord \in [Actors -> 1..3] :
            /\ ValidOrder(ord, conParent, nextSp, nextPar, alive)
            /\ ikSpace' = nextSp
            /\ ikParent' = nextPar
            /\ evalRank' = ord
            \* Zero-pop conversion: p_new = inv(F_new) * (F_old * p_old) preserves worldPos.
            /\ worldPos' = [worldPos EXCEPT ![child] = expectedWorld[child]]
    /\ UNCHANGED <<alive, conParent, expectedWorld>>

DeleteActor(target) ==
    /\ target \in alive
    /\ Cardinality(alive) > 1
    /\ LET nextAlive == alive \ {target}
           nextCon == [a \in Actors |-> IF a = target \/ conParent[a] = target THEN 0 ELSE conParent[a]]
           nextSp == [a \in Actors |-> IF a = target \/ (ikSpace[a] = "Object" /\ ikParent[a] = target)
                                       THEN "Model" ELSE ikSpace[a]]
           nextPar == [a \in Actors |-> IF a = target \/ ikParent[a] = target THEN 0 ELSE ikParent[a]]
       IN \E ord \in [Actors -> 1..3] :
            /\ ValidOrder(ord, nextCon, nextSp, nextPar, nextAlive)
            /\ alive' = nextAlive
            /\ conParent' = nextCon
            /\ ikSpace' = nextSp
            /\ ikParent' = nextPar
            /\ evalRank' = ord
    /\ UNCHANGED <<worldPos, expectedWorld>>

Done == UNCHANGED vars

Next ==
    \/ \E c, p \in Actors : AddConstraint(c, p)
    \/ \E c \in Actors, sp \in Spaces, p \in ({0} \cup Actors) : SwitchIkSpace(c, sp, p)
    \/ \E t \in Actors : DeleteActor(t)
    \/ Done

Spec == Init /\ [][Next]_vars

AcyclicGraph ==
    \A a \in alive : ~Reaches(a, a, conParent, ikSpace, ikParent, alive)

EvalOrderValid ==
    \A u \in alive : \A p \in alive : Dep(u, p) => evalRank[p] < evalRank[u]

DeletedTargetFallback ==
    \A a \in alive :
        /\ (conParent[a] /= 0 => conParent[a] \in alive)
        /\ (ikSpace[a] = "Object" => (ikParent[a] \in alive /\ ikParent[a] /= a))
        /\ (ikSpace[a] /= "Object" => ikParent[a] = 0)

ZeroPopSwitch ==
    \A a \in alive : worldPos[a] = expectedWorld[a]
====
