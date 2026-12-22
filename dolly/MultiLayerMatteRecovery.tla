---- MODULE MultiLayerMatteRecovery ----
EXTENDS Naturals
\* Bounded model of multi-layer and Pillar 1 AOV export scene-class visibility,
\* matte ConVar, debug-view (mat_debug NORMAL_WS), shadow/indirect ConVar, and
\* render-scale pinning recovery across:
\*   dolly/layer_modes.py (apply_layer_mode, reset_layer_modes,
\*                         begin_matte_layer, end_matte_layer, MATTE_CVARS)
\*   dolly/aov_export.py  (AOV pass state transitions, journals & restore)
\*   dolly/gui.py         (_start_next_layer_take, _start_player_capture,
\*                         _combine_layer, _finalize_layered_take)
\*   dolly/controller.py  (stop: propagates all restoration errors)
\*
\* Models a complete Color -> EffectsBlack -> EffectsWhite -> Combine ->
\* PlayersArm -> PlayersCap -> AovNormals -> AovEmission -> AovShadows ->
\* Finalize run with up to 2 console faults, abort/stop recovery, and deferred
\* sidecar finalization.
VARIABLES stage, gameClasses, layerHiddenTracked, cleanSessionCache,
          gameMatte, matteJournal, gameDebugView, debugJournal,
          gameShadows, shadowJournal, renderScalePinned,
          sidecarFinalized, faults, reportedError, pendingRestores
vars == <<stage, gameClasses, layerHiddenTracked, cleanSessionCache,
          gameMatte, matteJournal, gameDebugView, debugJournal,
          gameShadows, shadowJournal, renderScalePinned,
          sidecarFinalized, faults, reportedError, pendingRestores>>

Stages == {"color", "effects_black", "effects_white", "effects_combine",
           "players_arm", "players_cap",
           "aov_normals", "aov_emission", "aov_shadows",
           "restoring", "done", "aborted"}

Init == /\ stage = "color"
        /\ gameClasses = "all_visible"
        /\ layerHiddenTracked = "none"
        /\ cleanSessionCache = TRUE
        /\ gameMatte = "user"
        /\ matteJournal = "none"
        /\ gameDebugView = "none"
        /\ debugJournal = "none"
        /\ gameShadows = "user"
        /\ shadowJournal = "none"
        /\ renderScalePinned = FALSE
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
    /\ UNCHANGED <<gameDebugView, debugJournal, gameShadows, shadowJournal,
                   renderScalePinned, sidecarFinalized, faults, reportedError,
                   pendingRestores>>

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
    /\ UNCHANGED <<gameMatte, matteJournal, gameDebugView, debugJournal,
                   gameShadows, shadowJournal, renderScalePinned,
                   sidecarFinalized, reportedError, pendingRestores>>

AdvanceEffectsWhite ==
    /\ stage = "effects_black"
    /\ stage' = "effects_white"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, gameDebugView, debugJournal, gameShadows,
                   shadowJournal, renderScalePinned, sidecarFinalized, faults,
                   reportedError, pendingRestores>>

CombineEffects ==
    /\ stage = "effects_white"
    /\ gameMatte' = IF matteJournal # "none" THEN matteJournal ELSE gameMatte
    /\ matteJournal' = "none"
    /\ stage' = "players_arm"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache,
                   gameDebugView, debugJournal, gameShadows, shadowJournal,
                   renderScalePinned, sidecarFinalized, faults, reportedError,
                   pendingRestores>>

\* _start_player_capture MUST call reset_layer_modes() before arming Players
\* so SkinnedObject/Default are visible during native player draw capture.
ResetAndArmPlayers ==
    /\ stage = "players_arm"
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ stage' = "players_cap"
    /\ UNCHANGED <<gameMatte, matteJournal, gameDebugView, debugJournal,
                   gameShadows, shadowJournal, renderScalePinned,
                   sidecarFinalized, faults, reportedError, pendingRestores>>

\* Enter AOV Normal pass: pin render scale to 100%, journal mat_debug NONE,
\* then apply mat_debug NORMAL_WS.
StartAovNormals ==
    /\ stage = "players_cap"
    /\ renderScalePinned' = TRUE
    /\ debugJournal' = "restore_none"
    /\ gameDebugView' = "normal_ws"
    /\ stage' = "aov_normals"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, gameShadows, shadowJournal, sidecarFinalized,
                   faults, reportedError, pendingRestores>>

\* Transition AOV Normal -> Emission: MUST restore mat_debug NONE first, then
\* record class tracking and hide light scene classes.
AdvanceAovEmission ==
    /\ stage = "aov_normals"
    /\ gameDebugView' = "none"
    /\ debugJournal' = "none"
    /\ cleanSessionCache' = FALSE
    /\ layerHiddenTracked' = "tracked"
    /\ gameClasses' = "lights_hidden"
    /\ stage' = "aov_emission"
    /\ UNCHANGED <<gameMatte, matteJournal, gameShadows, shadowJournal,
                   renderScalePinned, sidecarFinalized, faults, reportedError,
                   pendingRestores>>

\* Transition AOV Emission -> Shadows: MUST restore light scene classes first,
\* then journal original shadow/AO ConVars before disabling dynamic shadows.
AdvanceAovShadows ==
    /\ stage = "aov_emission"
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ shadowJournal' = IF shadowJournal = "none" THEN gameShadows ELSE shadowJournal
    /\ gameShadows' = "disabled"
    /\ stage' = "aov_shadows"
    /\ UNCHANGED <<gameMatte, matteJournal, gameDebugView, debugJournal,
                   renderScalePinned, sidecarFinalized, faults, reportedError,
                   pendingRestores>>

\* Final pass completes -> restore shadow ConVars and render scale -> finalize
\* take sidecar ONLY after every pass has completed and restored cleanly.
FinishLayeredRun ==
    /\ stage \in {"players_cap", "aov_shadows"}
    /\ gameShadows' = IF shadowJournal # "none" THEN shadowJournal ELSE gameShadows
    /\ shadowJournal' = "none"
    /\ renderScalePinned' = FALSE
    /\ sidecarFinalized' = TRUE
    /\ stage' = "done"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, gameDebugView, debugJournal, faults,
                   reportedError, pendingRestores>>

\* User cancels or any pass fails mid-run -> enter restoring state.
AbortMidRun ==
    /\ stage \in {"effects_black", "effects_white", "players_arm", "players_cap",
                  "aov_normals", "aov_emission", "aov_shadows"}
    /\ stage' = "restoring"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, gameDebugView, debugJournal, gameShadows,
                   shadowJournal, renderScalePinned, sidecarFinalized, faults,
                   reportedError, pendingRestores>>

\* Stop / restore attempts ALL journals (matte, classes, debug_view, shadows)
\* and releases render-scale pin.
RestoreAllOk ==
    /\ stage = "restoring"
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ gameMatte' = IF matteJournal # "none" THEN matteJournal ELSE gameMatte
    /\ matteJournal' = "none"
    /\ gameDebugView' = "none"
    /\ debugJournal' = "none"
    /\ gameShadows' = IF shadowJournal # "none" THEN shadowJournal ELSE gameShadows
    /\ shadowJournal' = "none"
    /\ renderScalePinned' = FALSE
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
    /\ gameDebugView' = "none"
    /\ debugJournal' = "none"
    /\ gameShadows' = IF shadowJournal # "none" THEN shadowJournal ELSE gameShadows
    /\ shadowJournal' = "none"
    /\ renderScalePinned' = FALSE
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
    /\ gameDebugView' = "none"
    /\ debugJournal' = "none"
    /\ gameShadows' = IF shadowJournal # "none" THEN shadowJournal ELSE gameShadows
    /\ shadowJournal' = "none"
    /\ renderScalePinned' = FALSE
    /\ pendingRestores' = pendingRestores \cup {"matte"}
    /\ reportedError' = TRUE
    /\ stage' = "aborted"
    /\ UNCHANGED <<gameMatte, matteJournal, sidecarFinalized>>

RestoreDebugViewFail ==
    /\ stage = "restoring"
    /\ gameDebugView # "none"
    /\ faults < 2
    /\ faults' = faults + 1
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ gameMatte' = IF matteJournal # "none" THEN matteJournal ELSE gameMatte
    /\ matteJournal' = "none"
    /\ gameShadows' = IF shadowJournal # "none" THEN shadowJournal ELSE gameShadows
    /\ shadowJournal' = "none"
    /\ renderScalePinned' = FALSE
    /\ pendingRestores' = pendingRestores \cup {"debug_view"}
    /\ reportedError' = TRUE
    /\ stage' = "aborted"
    /\ UNCHANGED <<gameDebugView, debugJournal, sidecarFinalized>>

RestoreShadowsFail ==
    /\ stage = "restoring"
    /\ gameShadows # "user"
    /\ faults < 2
    /\ faults' = faults + 1
    /\ gameClasses' = "all_visible"
    /\ layerHiddenTracked' = "none"
    /\ cleanSessionCache' = TRUE
    /\ gameMatte' = IF matteJournal # "none" THEN matteJournal ELSE gameMatte
    /\ matteJournal' = "none"
    /\ gameDebugView' = "none"
    /\ debugJournal' = "none"
    /\ renderScalePinned' = FALSE
    /\ pendingRestores' = pendingRestores \cup {"shadows"}
    /\ reportedError' = TRUE
    /\ stage' = "aborted"
    /\ UNCHANGED <<gameShadows, shadowJournal, sidecarFinalized>>

\* User clicks Stop / restore again to retry any pending restoration.
RetryRestore ==
    /\ stage = "aborted"
    /\ pendingRestores # {}
    /\ stage' = "restoring"
    /\ UNCHANGED <<gameClasses, layerHiddenTracked, cleanSessionCache, gameMatte,
                   matteJournal, gameDebugView, debugJournal, gameShadows,
                   shadowJournal, renderScalePinned, sidecarFinalized, faults,
                   reportedError, pendingRestores>>

\* Terminal settled states stutter cleanly (all layers done or fully restored).
Done ==
    /\ (stage = "done" \/ (stage = "aborted" /\ pendingRestores = {}))
    /\ UNCHANGED vars

Next == \/ StartEffectsBlack \/ StartEffectsBlackFail
        \/ AdvanceEffectsWhite \/ CombineEffects
        \/ ResetAndArmPlayers \/ StartAovNormals
        \/ AdvanceAovEmission \/ AdvanceAovShadows
        \/ FinishLayeredRun \/ AbortMidRun
        \/ RestoreAllOk \/ RestoreClassesFail \/ RestoreMatteFail
        \/ RestoreDebugViewFail \/ RestoreShadowsFail
        \/ RetryRestore \/ Done

Fairness ==
    /\ WF_vars(RestoreAllOk)
    /\ WF_vars(RetryRestore)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ stage \in Stages
    /\ gameClasses \in {"all_visible", "effects_only", "lights_hidden", "partial_dirty"}
    /\ layerHiddenTracked \in {"none", "tracked"}
    /\ cleanSessionCache \in BOOLEAN
    /\ gameMatte \in {"user", "zeroed"}
    /\ matteJournal \in {"none", "user"}
    /\ gameDebugView \in {"none", "normal_ws"}
    /\ debugJournal \in {"none", "restore_none"}
    /\ gameShadows \in {"user", "disabled"}
    /\ shadowJournal \in {"none", "user"}
    /\ renderScalePinned \in BOOLEAN
    /\ sidecarFinalized \in BOOLEAN
    /\ faults \in 0..2
    /\ reportedError \in BOOLEAN
    /\ pendingRestores \subseteq {"matte", "classes", "debug_view", "shadows"}

DirtyClassesNeverUncached ==
    gameClasses # "all_visible" => (layerHiddenTracked = "tracked" /\ ~cleanSessionCache)

MatteOriginalsNeverLost ==
    gameMatte = "zeroed" => matteJournal = "user"

DebugViewRestoredOrJournaled ==
    gameDebugView # "none" => debugJournal = "restore_none"

ShadowOriginalsNeverLost ==
    gameShadows = "disabled" => shadowJournal = "user"

PlayersSeesAllClasses ==
    stage = "players_cap" => gameClasses = "all_visible"

PriorAovRestoredBeforeNextPass ==
    /\ (stage = "aov_normals" => (gameClasses = "all_visible" /\ gameMatte = "user" /\ gameShadows = "user"))
    /\ (stage = "aov_emission" => (gameDebugView = "none" /\ gameMatte = "user" /\ gameShadows = "user"))
    /\ (stage = "aov_shadows" => (gameClasses = "all_visible" /\ gameDebugView = "none" /\ gameMatte = "user"))

NoAovPassAtUnpinnedRenderScale ==
    stage \in {"aov_normals", "aov_emission", "aov_shadows"} => renderScalePinned

SidecarNeverFinalizedMidRun ==
    stage \in {"color", "effects_black", "effects_white", "effects_combine",
               "players_arm", "players_cap",
               "aov_normals", "aov_emission", "aov_shadows"} => ~sidecarFinalized

PendingRestorationHonest ==
    (stage \in {"aborted", "done"} /\
     (gameClasses # "all_visible" \/ gameMatte # "user" \/
      gameDebugView # "none" \/ gameShadows # "user"))
        => (pendingRestores # {} /\ reportedError)

RetryRestoresScene ==
    [](stage = "aborted" => <>(gameClasses = "all_visible" /\ gameMatte = "user" /\
                               gameDebugView = "none" /\ gameShadows = "user"))
====
