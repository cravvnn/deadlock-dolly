---- MODULE MultiLayerMatteRecovery ----
EXTENDS Naturals
\* Bounded model of multi-layer export scene-class visibility and matte ConVar
\* recovery across:
\*   dolly/layer_modes.py (apply_layer_mode, reset_layer_modes,
\*                         begin_matte_layer, end_matte_layer, MATTE_CVARS)
\*   dolly/gui.py (_start_next_layer_take, _start_player_capture,
\*                 _combine_layer, _finalize_layered_take)
\*   dolly/controller.py (stop: propagates both end_matte_layer and
\*                        reset_layer_modes restoration errors)
\*
\* Models a complete Color -> EffectsBlack -> EffectsWhite -> Combine ->
\* PlayersArm -> PlayersCap -> Finalize run with up to 2 console faults,
\* abort/stop recovery, and deferred sidecar finalization.
VARIABLES stage, gameClasses, layerHiddenTracked, cleanSessionCache,
          gameMatte, matteJournal, sidecarFinalized, faults,
          reportedError, pendingRestores
vars == <<stage, gameClasses, layerHiddenTracked, cleanSessionCache,
          gameMatte, matteJournal, sidecarFinalized, faults,
          reportedError, pendingRestores>>

Stages == {"color", "effects_black", "effects_white", "effects_combine",
           "players_arm", "players_cap", "restoring", "done", "aborted"}

Init == /\ stage = "color"
        /\ gameClasses = "all_visible"
        /\ layerHiddenTracked = "none"
        /\ cleanSessionCache = TRUE
        /\ gameMatte = "user"
        /\ matteJournal = "none"
        /\ sidecarFinalized = FALSE
        /\ faults = 0
        /\ reportedError = FALSE
        /\ pendingRestores = {}

\* Enter EffectsBlack: record tracking and matte originals BEFORE mutating the
\* game console so a mid-batch failure never loses the ability to restore.
StartEffectsBlack ==
    /\ stage = "color"
    /\ cleanSessionCache' = FALSE
    /\ layerHiddenTracked' = "tracked"
    /\ gameClasses' = "effects_only"
    /\ matteJournal' = IF matteJournal = "none" THEN gameMatte ELSE matteJournal
    /\ gameMatte' = "zeroed"
    /\ stage' = "effects_black"
    /\ UNCHANGED <<sidecarFinalized, faults, reportedError, pendingRestores>>

\* Mid-batch console failure during apply_layer_mode: leaves partial_dirty
\* classes, keeps layerHiddenTracked = "tracked" and cleanSessionCache = FALSE.
StartEffectsBlackFail ==
    /\ stage = "color"
    /\ faults < 1
    /\ faults' = faults + 1
    /\ cleanSessionCache' = FALSE
    /\ layerHiddenTracked' = "tracked"
    /\ gameClasses' = "partial_dirty"
    /\ stage' = "restoring"
    /\ UNCHANGED <<gameMatte, matteJournal, sidecarFinalized, reportedError,
                   pendingRestores>>

AdvanceEffectsWhite ==
    /\ stage = "effects_black"
    /\ stage' = "effects_white"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, sidecarFinalized, faults, reportedError,
                   pendingRestores>>

CombineEffects ==
    /\ stage = "effects_white"
    /\ gameMatte' = IF matteJournal # "none" THEN matteJournal ELSE gameMatte
    /\ matteJournal' = "none"
    /\ stage' = "players_arm"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache,
                   sidecarFinalized, faults, reportedError, pendingRestores>>

\* _start_player_capture MUST call reset_layer_modes() before arming Players
\* so SkinnedObject/Default are visible during native player draw capture.
ResetAndArmPlayers ==
    /\ stage = "players_arm"
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ stage' = "players_cap"
    /\ UNCHANGED <<gameMatte, matteJournal, sidecarFinalized, faults,
                   reportedError, pendingRestores>>

\* Players completes -> audit runs -> finalize_take_sidecar runs ONLY after all
\* passes complete.
FinishLayeredRun ==
    /\ stage = "players_cap"
    /\ sidecarFinalized' = TRUE
    /\ stage' = "done"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, faults, reportedError, pendingRestores>>

\* User cancels or a layer pass fails mid-run -> enter restoring state.
AbortMidRun ==
    /\ stage \in {"effects_black", "effects_white", "players_arm", "players_cap"}
    /\ stage' = "restoring"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, sidecarFinalized, faults, reportedError,
                   pendingRestores>>

\* Stop / restore attempts BOTH end_matte_layer and reset_layer_modes.
\* Any failure keeps its journal and records pendingRestores + reportedError.
RestoreAllOk ==
    /\ stage = "restoring"
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ gameMatte' = IF matteJournal # "none" THEN matteJournal ELSE gameMatte
    /\ matteJournal' = "none"
    /\ pendingRestores' = {}
    /\ stage' = "aborted"
    /\ UNCHANGED <<sidecarFinalized, faults, reportedError>>

RestoreClassesFail ==
    /\ stage = "restoring"
    /\ gameClasses # "all_visible"
    /\ faults < 2
    /\ faults' = faults + 1
    /\ gameMatte' = IF matteJournal # "none" THEN matteJournal ELSE gameMatte
    /\ matteJournal' = "none"
    /\ pendingRestores' = pendingRestores \cup {"classes"}
    /\ reportedError' = TRUE
    /\ stage' = "aborted"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache,
                   sidecarFinalized>>

RestoreMatteFail ==
    /\ stage = "restoring"
    /\ gameMatte # "user"
    /\ faults < 2
    /\ faults' = faults + 1
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ pendingRestores' = pendingRestores \cup {"matte"}
    /\ reportedError' = TRUE
    /\ stage' = "aborted"
    /\ UNCHANGED <<gameMatte, matteJournal, sidecarFinalized>>

\* User clicks Stop / restore again to retry any pending restoration.
RetryRestore ==
    /\ stage = "aborted"
    /\ pendingRestores # {}
    /\ stage' = "restoring"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, sidecarFinalized, faults, reportedError,
                   pendingRestores>>

\* Terminal settled states stutter cleanly (all layers done or fully restored).
Done ==
    /\ (stage = "done" \/ (stage = "aborted" /\ pendingRestores = {}))
    /\ UNCHANGED vars

Next == \/ StartEffectsBlack \/ StartEffectsBlackFail
        \/ AdvanceEffectsWhite \/ CombineEffects
        \/ ResetAndArmPlayers \/ FinishLayeredRun
        \/ AbortMidRun \/ RestoreAllOk \/ RestoreClassesFail
        \/ RestoreMatteFail \/ RetryRestore \/ Done

Fairness ==
    /\ WF_vars(RestoreAllOk)
    /\ WF_vars(RetryRestore)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ stage \in Stages
    /\ gameClasses \in {"all_visible", "effects_only", "partial_dirty"}
    /\ layerHiddenTracked \in {"none", "tracked"}
    /\ cleanSessionCache \in BOOLEAN
    /\ gameMatte \in {"user", "zeroed"}
    /\ matteJournal \in {"none", "user"}
    /\ sidecarFinalized \in BOOLEAN
    /\ faults \in 0..2
    /\ reportedError \in BOOLEAN
    /\ pendingRestores \subseteq {"matte", "classes"}

DirtyClassesNeverUncached ==
    gameClasses # "all_visible" => (layerHiddenTracked = "tracked" /\ ~cleanSessionCache)

MatteOriginalsNeverLost ==
    gameMatte = "zeroed" => matteJournal = "user"

PlayersSeesAllClasses ==
    stage = "players_cap" => gameClasses = "all_visible"

SidecarNeverFinalizedMidRun ==
    stage \in {"color", "effects_black", "effects_white", "effects_combine",
               "players_arm", "players_cap"} => ~sidecarFinalized

PendingRestorationHonest ==
    (stage \in {"aborted", "done"} /\ (gameClasses # "all_visible" \/ gameMatte # "user"))
        => (pendingRestores # {} /\ reportedError)

RetryRestoresScene ==
    [](stage = "aborted" => <>(gameClasses = "all_visible" /\ gameMatte = "user"))
====
