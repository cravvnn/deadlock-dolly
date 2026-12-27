---- MODULE AnimLayerStack ----
EXTENDS Naturals
\* Drop 7A (C5-1): Animation Layers (DLYLAY01) evaluation & publication model.
\* Verifies:
\*   1. Solo > Mute dominance (a muted solo layer does NOT activate solo; a
\*      non-muted solo layer silences all non-solo layers).
\*   2. Deterministic stack order (layers compose strictly in ascending order).
\*   3. Bake-Down equivalence (baking the bottom layer into Base preserves the
\*      exact evaluated pose).
\*   4. Wire publication ordering (DLYLAY01 is published strictly before DLYANM01).

VARIABLES baseVal, l1Present, l1Mode, l1Val, l1Muted, l1Solo, l1Order,
          l2Mode, l2Val, l2Muted, l2Solo, l2Order,
          laySeq, anmSeq, pubPhase, targetSeq,
          bakedChecked, preBakeEval, postBakeEval

vars == <<baseVal, l1Present, l1Mode, l1Val, l1Muted, l1Solo, l1Order,
          l2Mode, l2Val, l2Muted, l2Solo, l2Order,
          laySeq, anmSeq, pubPhase, targetSeq,
          bakedChecked, preBakeEval, postBakeEval>>

ApplyOne(acc, mode, val, active) ==
    IF ~active THEN acc
    ELSE IF mode = "override" THEN val
    ELSE acc + val

AnySolo ==
    \/ (l1Present /\ ~l1Muted /\ l1Solo)
    \/ (~l2Muted /\ l2Solo)

L1Active == l1Present /\ ~l1Muted /\ (~AnySolo \/ l1Solo)
L2Active == ~l2Muted /\ (~AnySolo \/ l2Solo)

EvalStack(b, p1, m1, v1, a1, o1, m2, v2, a2, o2) ==
    IF ~p1 THEN ApplyOne(b, m2, v2, a2)
    ELSE IF o1 <= o2 THEN ApplyOne(ApplyOne(b, m1, v1, a1), m2, v2, a2)
    ELSE ApplyOne(ApplyOne(b, m2, v2, a2), m1, v1, a1)

ExpectedEval ==
    EvalStack(baseVal, l1Present, l1Mode, l1Val, L1Active, l1Order,
              l2Mode, l2Val, L2Active, l2Order)

Init ==
    /\ baseVal \in {0, 1}
    /\ l1Present = TRUE
    /\ l1Mode \in {"override", "additive"}
    /\ l1Val \in {1, 2}
    /\ l1Muted \in BOOLEAN
    /\ l1Solo \in BOOLEAN
    /\ l1Order = 0
    /\ l2Mode \in {"override", "additive"}
    /\ l2Val \in {1, 2}
    /\ l2Muted \in BOOLEAN
    /\ l2Solo \in BOOLEAN
    /\ l2Order = 1
    /\ laySeq = 0
    /\ anmSeq = 0
    /\ pubPhase = "idle"
    /\ targetSeq = 0
    /\ bakedChecked = FALSE
    /\ preBakeEval = 0
    /\ postBakeEval = 0

ToggleMute1 ==
    /\ pubPhase = "idle" /\ l1Present
    /\ l1Muted' = ~l1Muted
    /\ bakedChecked' = FALSE
    /\ UNCHANGED <<baseVal, l1Present, l1Mode, l1Val, l1Solo, l1Order,
                   l2Mode, l2Val, l2Muted, l2Solo, l2Order,
                   laySeq, anmSeq, pubPhase, targetSeq, preBakeEval, postBakeEval>>

ToggleSolo1 ==
    /\ pubPhase = "idle" /\ l1Present
    /\ l1Solo' = ~l1Solo
    /\ bakedChecked' = FALSE
    /\ UNCHANGED <<baseVal, l1Present, l1Mode, l1Val, l1Muted, l1Order,
                   l2Mode, l2Val, l2Muted, l2Solo, l2Order,
                   laySeq, anmSeq, pubPhase, targetSeq, preBakeEval, postBakeEval>>

SwapOrder ==
    /\ pubPhase = "idle" /\ l1Present
    /\ l1Order' = l2Order
    /\ l2Order' = l1Order
    /\ bakedChecked' = FALSE
    /\ UNCHANGED <<baseVal, l1Present, l1Mode, l1Val, l1Muted, l1Solo,
                   l2Mode, l2Val, l2Muted, l2Solo,
                   laySeq, anmSeq, pubPhase, targetSeq, preBakeEval, postBakeEval>>

BakeBottomDown ==
    /\ pubPhase = "idle" /\ l1Present /\ l1Order < l2Order /\ ~AnySolo
    /\ LET before == ExpectedEval
           newBase == ApplyOne(baseVal, l1Mode, l1Val, ~l1Muted)
           after == EvalStack(newBase, FALSE, l1Mode, l1Val, FALSE, l1Order,
                              l2Mode, l2Val, ~l2Muted, l2Order)
       IN /\ baseVal' = newBase
          /\ l1Present' = FALSE
          /\ bakedChecked' = TRUE
          /\ preBakeEval' = before
          /\ postBakeEval' = after
    /\ UNCHANGED <<l1Mode, l1Val, l1Muted, l1Solo, l1Order,
                   l2Mode, l2Val, l2Muted, l2Solo, l2Order,
                   laySeq, anmSeq, pubPhase, targetSeq>>

BeginPublish ==
    /\ pubPhase = "idle" /\ targetSeq < 4
    /\ targetSeq' = targetSeq + 2
    /\ pubPhase' = "layers"
    /\ UNCHANGED <<baseVal, l1Present, l1Mode, l1Val, l1Muted, l1Solo, l1Order,
                   l2Mode, l2Val, l2Muted, l2Solo, l2Order,
                   laySeq, anmSeq, bakedChecked, preBakeEval, postBakeEval>>

PublishLayers ==
    /\ pubPhase = "layers"
    /\ laySeq' = targetSeq
    /\ pubPhase' = "timeline"
    /\ UNCHANGED <<baseVal, l1Present, l1Mode, l1Val, l1Muted, l1Solo, l1Order,
                   l2Mode, l2Val, l2Muted, l2Solo, l2Order,
                   anmSeq, targetSeq, bakedChecked, preBakeEval, postBakeEval>>

PublishTimeline ==
    /\ pubPhase = "timeline"
    /\ laySeq = targetSeq
    /\ anmSeq' = targetSeq
    /\ pubPhase' = "idle"
    /\ UNCHANGED <<baseVal, l1Present, l1Mode, l1Val, l1Muted, l1Solo, l1Order,
                   l2Mode, l2Val, l2Muted, l2Solo, l2Order,
                   laySeq, targetSeq, bakedChecked, preBakeEval, postBakeEval>>

Done == UNCHANGED vars

Next ==
    \/ ToggleMute1
    \/ ToggleSolo1
    \/ SwapOrder
    \/ BakeBottomDown
    \/ BeginPublish
    \/ PublishLayers
    \/ PublishTimeline
    \/ Done

Spec == Init /\ [][Next]_vars

\* Invariants -----------------------------------------------------------------

SoloBeatsMute ==
    /\ ((l1Present /\ l1Muted /\ l1Solo /\ ~l2Muted /\ ~l2Solo) => (~L1Active /\ L2Active))
    /\ ((l1Present /\ ~l1Muted /\ l1Solo /\ ~l2Solo) => (L1Active /\ ~L2Active))
    /\ ((l1Present /\ ~l1Solo /\ ~l2Muted /\ l2Solo) => (~L1Active /\ L2Active))

DeterministicOrder ==
    (l1Present /\ L1Active /\ L2Active /\ l1Mode = "override" /\ l2Mode = "override" /\ l1Val # l2Val)
    => (IF l1Order < l2Order THEN ExpectedEval = l2Val ELSE ExpectedEval = l1Val)

BakeEquivalence ==
    bakedChecked => (postBakeEval = preBakeEval)

LayersPublishedBeforeTimeline ==
    anmSeq <= laySeq
====
