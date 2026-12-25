---- MODULE StageLightMount ----
EXTENDS Naturals

CONSTANTS Lights, Targets

VARIABLES
    mountMode,       \* [Lights -> {"world", "camera", "mounted", "chase", "orbit"}]
    mountTarget,     \* [Lights -> Targets \cup {0}]
    lockTarget,      \* [Lights -> Targets \cup {0}]
    lightType,       \* [Lights -> {"local", "parallel"}]
    keysPreserved,   \* [Lights -> BOOLEAN]
    isolated,        \* [Lights -> BOOLEAN]
    engineSpawned,   \* [Lights -> BOOLEAN]
    shadowSlotUsed,  \* [Lights -> BOOLEAN]
    targetAlive,     \* [Targets -> BOOLEAN]
    chaseStale       \* [Lights -> BOOLEAN]

vars == <<mountMode, mountTarget, lockTarget, lightType, keysPreserved,
          isolated, engineSpawned, shadowSlotUsed, targetAlive, chaseStale>>

TypeOK ==
    /\ mountMode \in [Lights -> {"world", "camera", "mounted", "chase", "orbit"}]
    /\ mountTarget \in [Lights -> Targets \cup {0}]
    /\ lockTarget \in [Lights -> Targets \cup {0}]
    /\ lightType \in [Lights -> {"local", "parallel"}]
    /\ keysPreserved \in [Lights -> BOOLEAN]
    /\ isolated \in [Lights -> BOOLEAN]
    /\ engineSpawned \in [Lights -> BOOLEAN]
    /\ shadowSlotUsed \in [Lights -> BOOLEAN]
    /\ targetAlive \in [Targets -> BOOLEAN]
    /\ chaseStale \in [Lights -> BOOLEAN]

Init ==
    /\ mountMode = [l \in Lights |-> "world"]
    /\ mountTarget = [l \in Lights |-> 0]
    /\ lockTarget = [l \in Lights |-> 0]
    /\ lightType = [l \in Lights |-> "local"]
    /\ keysPreserved = [l \in Lights |-> TRUE]
    /\ isolated = [l \in Lights |-> FALSE]
    /\ engineSpawned = [l \in Lights |-> TRUE]
    /\ shadowSlotUsed = [l \in Lights |-> TRUE]
    /\ targetAlive = [t \in Targets |-> TRUE]
    /\ chaseStale = [l \in Lights |-> FALSE]

SetMount(l, m, t) ==
    /\ m \in {"world", "camera", "mounted", "chase", "orbit"}
    /\ IF m \in {"mounted", "chase", "orbit"}
       THEN /\ t \in Targets
            /\ t /= l
            /\ targetAlive[t]
            /\ mountMode' = [mountMode EXCEPT ![l] = m]
            /\ mountTarget' = [mountTarget EXCEPT ![l] = t]
       ELSE /\ t = 0
            /\ mountMode' = [mountMode EXCEPT ![l] = m]
            /\ mountTarget' = [mountTarget EXCEPT ![l] = 0]
    /\ chaseStale' = [chaseStale EXCEPT ![l] = FALSE]
    /\ UNCHANGED <<lockTarget, lightType, keysPreserved, isolated, engineSpawned, shadowSlotUsed, targetAlive>>

SetLockOn(l, t) ==
    /\ t \in Targets \cup {0}
    /\ t /= l
    /\ (IF t = 0 THEN TRUE ELSE targetAlive[t])
    /\ lockTarget' = [lockTarget EXCEPT ![l] = t]
    /\ UNCHANGED <<mountMode, mountTarget, lightType, keysPreserved, isolated, engineSpawned, shadowSlotUsed, targetAlive, chaseStale>>

SwitchLightType(l, nt) ==
    /\ nt \in {"local", "parallel"}
    /\ nt /= lightType[l]
    /\ lightType' = [lightType EXCEPT ![l] = nt]
    /\ keysPreserved' = [keysPreserved EXCEPT ![l] = TRUE]
    /\ UNCHANGED <<mountMode, mountTarget, lockTarget, isolated, engineSpawned, shadowSlotUsed, targetAlive, chaseStale>>

ToggleIsolation(l) ==
    /\ LET nextIso == ~isolated[l] IN
       /\ isolated' = [isolated EXCEPT ![l] = nextIso]
       /\ engineSpawned' = [engineSpawned EXCEPT ![l] = ~nextIso]
       /\ shadowSlotUsed' = [shadowSlotUsed EXCEPT ![l] = ~nextIso]
    /\ UNCHANGED <<mountMode, mountTarget, lockTarget, lightType, keysPreserved, targetAlive, chaseStale>>

DeleteTarget(t) ==
    /\ targetAlive[t]
    /\ targetAlive' = [targetAlive EXCEPT ![t] = FALSE]
    /\ mountMode' = [l \in Lights |-> IF mountTarget[l] = t THEN "world" ELSE mountMode[l]]
    /\ mountTarget' = [l \in Lights |-> IF mountTarget[l] = t THEN 0 ELSE mountTarget[l]]
    /\ lockTarget' = [l \in Lights |-> IF lockTarget[l] = t THEN 0 ELSE lockTarget[l]]
    /\ chaseStale' = [l \in Lights |-> IF mountTarget[l] = t THEN FALSE ELSE chaseStale[l]]
    /\ UNCHANGED <<lightType, keysPreserved, isolated, engineSpawned, shadowSlotUsed>>

SeekOrTeleport ==
    /\ chaseStale' = [l \in Lights |-> FALSE]
    /\ UNCHANGED <<mountMode, mountTarget, lockTarget, lightType, keysPreserved, isolated, engineSpawned, shadowSlotUsed, targetAlive>>

Next ==
    \/ \E l \in Lights, m \in {"world", "camera", "mounted", "chase", "orbit"}, t \in Targets \cup {0} : SetMount(l, m, t)
    \/ \E l \in Lights, t \in Targets \cup {0} : SetLockOn(l, t)
    \/ \E l \in Lights, nt \in {"local", "parallel"} : SwitchLightType(l, nt)
    \/ \E l \in Lights : ToggleIsolation(l)
    \/ \E t \in Targets : DeleteTarget(t)
    \/ SeekOrTeleport

Spec == Init /\ [][Next]_vars

NoSelfTarget ==
    \A l \in Lights : mountTarget[l] /= l /\ lockTarget[l] /= l

DeletedTargetCleared ==
    \A l \in Lights :
        /\ (IF mountTarget[l] = 0 THEN TRUE ELSE targetAlive[mountTarget[l]])
        /\ (IF lockTarget[l] = 0 THEN TRUE ELSE targetAlive[lockTarget[l]])
        /\ (mountMode[l] \in {"mounted", "chase", "orbit"} => mountTarget[l] /= 0)

IsolationSuppressesEngineAndShadows ==
    \A l \in Lights :
        isolated[l] => (~engineSpawned[l] /\ ~shadowSlotUsed[l])

TypeSwitchPreservesKeys ==
    \A l \in Lights : keysPreserved[l]

NoStaleChaseLag ==
    \A l \in Lights : ~chaseStale[l]

====
