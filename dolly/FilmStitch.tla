---- MODULE FilmStitch ----
\* Bounded model of atomic multi-shot film stitching in dolly/film_export.py
\* (stitch_film_outputs): probe -> optional lossless concat demuxer stream copy ->
\* fallback normalized xfade + acrossfade re-encode -> atomic publish via
\* replace_retrying(partial_path, out_path) -> OTIO/EDL sidecars.
\*
\* Proves:
\*   1. NoPartialLeakOnTerminal: terminal states never leave .partial or concat list files behind.
\*   2. AtomicFinalOutput: final output file only appears once validated.
\*   3. SidecarsOnlyAfterFinal: .otio and .edl sidecars are written only after final output exists.
\*   4. CancelNeverPublishes: cancellation never publishes the final output file.
\*   5. CompletedImpliesValidFinal: completion requires a valid published final output with a mode.
\*   6. StitchTerminates: every stitch run eventually reaches completed, cancelled, or failed.

VARIABLES
    pc,               \* "idle" | "probed" | "concat_try" | "concat_ok" |
                      \* "xfade_try" | "xfade_ok" | "publishing" | "sidecars" | "done"
    partialExists,    \* BOOLEAN
    finalExists,      \* BOOLEAN
    finalValid,       \* BOOLEAN
    concatListExists, \* BOOLEAN
    cancelReq,        \* BOOLEAN
    mode,             \* "none" | "concat" | "xfade"
    otioWritten,      \* BOOLEAN
    edlWritten,       \* BOOLEAN
    outcome           \* "running" | "completed" | "cancelled" | "failed"

vars == <<pc, partialExists, finalExists, finalValid, concatListExists,
          cancelReq, mode, otioWritten, edlWritten, outcome>>

Pcs == {"idle", "probed", "concat_try", "concat_ok", "xfade_try",
        "xfade_ok", "publishing", "sidecars", "done"}
Modes == {"none", "concat", "xfade"}
Outcomes == {"running", "completed", "cancelled", "failed"}

Init ==
    /\ pc = "idle"
    /\ partialExists = FALSE
    /\ finalExists = FALSE
    /\ finalValid = FALSE
    /\ concatListExists = FALSE
    /\ cancelReq = FALSE
    /\ mode = "none"
    /\ otioWritten = FALSE
    /\ edlWritten = FALSE
    /\ outcome = "running"

RequestCancel ==
    /\ outcome = "running"
    /\ ~cancelReq
    /\ cancelReq' = TRUE
    /\ UNCHANGED <<pc, partialExists, finalExists, finalValid, concatListExists,
                   mode, otioWritten, edlWritten, outcome>>

ProbeClips ==
    /\ pc = "idle"
    /\ outcome = "running"
    /\ IF cancelReq
       THEN /\ pc' = "done"
            /\ outcome' = "cancelled"
       ELSE /\ pc' = "probed"
            /\ outcome' = outcome
    /\ UNCHANGED <<partialExists, finalExists, finalValid, concatListExists,
                   cancelReq, mode, otioWritten, edlWritten>>

ProbeFail ==
    /\ pc = "idle"
    /\ outcome = "running"
    /\ ~cancelReq
    /\ pc' = "done"
    /\ outcome' = "failed"
    /\ UNCHANGED <<partialExists, finalExists, finalValid, concatListExists,
                   cancelReq, mode, otioWritten, edlWritten>>

StartConcatTry ==
    /\ pc = "probed"
    /\ outcome = "running"
    /\ IF cancelReq
       THEN /\ pc' = "done"
            /\ outcome' = "cancelled"
            /\ UNCHANGED <<partialExists, concatListExists>>
       ELSE /\ partialExists' = TRUE
            /\ concatListExists' = TRUE
            /\ pc' = "concat_try"
            /\ outcome' = outcome
    /\ UNCHANGED <<finalExists, finalValid, cancelReq, mode, otioWritten, edlWritten>>

SkipToXfadeTry ==
    /\ pc = "probed"
    /\ outcome = "running"
    /\ IF cancelReq
       THEN /\ pc' = "done"
            /\ outcome' = "cancelled"
            /\ UNCHANGED partialExists
       ELSE /\ partialExists' = TRUE
            /\ pc' = "xfade_try"
            /\ outcome' = outcome
    /\ UNCHANGED <<finalExists, finalValid, concatListExists, cancelReq,
                   mode, otioWritten, edlWritten>>

ConcatSucceed ==
    /\ pc = "concat_try"
    /\ outcome = "running"
    /\ concatListExists' = FALSE
    /\ mode' = "concat"
    /\ pc' = "concat_ok"
    /\ UNCHANGED <<partialExists, finalExists, finalValid, cancelReq,
                   otioWritten, edlWritten, outcome>>

ConcatFallbackToXfade ==
    /\ pc = "concat_try"
    /\ outcome = "running"
    /\ concatListExists' = FALSE
    /\ IF cancelReq
       THEN /\ partialExists' = FALSE
            /\ pc' = "done"
            /\ outcome' = "cancelled"
       ELSE /\ partialExists' = TRUE
            /\ pc' = "xfade_try"
            /\ outcome' = outcome
    /\ UNCHANGED <<finalExists, finalValid, cancelReq, mode, otioWritten, edlWritten>>

XfadeSucceed ==
    /\ pc = "xfade_try"
    /\ outcome = "running"
    /\ mode' = "xfade"
    /\ pc' = "xfade_ok"
    /\ UNCHANGED <<partialExists, finalExists, finalValid, concatListExists,
                   cancelReq, otioWritten, edlWritten, outcome>>

XfadeFail ==
    /\ pc = "xfade_try"
    /\ outcome = "running"
    /\ partialExists' = FALSE
    /\ pc' = "done"
    /\ outcome' = "failed"
    /\ UNCHANGED <<finalExists, finalValid, concatListExists, cancelReq,
                   mode, otioWritten, edlWritten>>

BeginPublish ==
    /\ pc \in {"concat_ok", "xfade_ok"}
    /\ outcome = "running"
    /\ IF cancelReq
       THEN /\ partialExists' = FALSE
            /\ pc' = "done"
            /\ outcome' = "cancelled"
            /\ UNCHANGED <<finalExists, finalValid, concatListExists, cancelReq,
                           mode, otioWritten, edlWritten>>
       ELSE /\ partialExists' = FALSE
            /\ finalExists' = TRUE
            /\ finalValid' = TRUE
            /\ pc' = "publishing"
            /\ UNCHANGED <<concatListExists, cancelReq, mode, otioWritten,
                           edlWritten, outcome>>

PublishFail ==
    /\ pc \in {"concat_ok", "xfade_ok"}
    /\ outcome = "running"
    /\ ~cancelReq
    /\ partialExists' = FALSE
    /\ pc' = "done"
    /\ outcome' = "failed"
    /\ UNCHANGED <<finalExists, finalValid, concatListExists, cancelReq,
                   mode, otioWritten, edlWritten>>

WriteSidecars ==
    /\ pc = "publishing"
    /\ outcome = "running"
    /\ otioWritten' \in BOOLEAN
    /\ edlWritten' \in BOOLEAN
    /\ pc' = "sidecars"
    /\ UNCHANGED <<partialExists, finalExists, finalValid, concatListExists,
                   cancelReq, mode, outcome>>

SidecarFail ==
    /\ pc = "publishing"
    /\ outcome = "running"
    /\ partialExists' = FALSE
    /\ pc' = "done"
    /\ outcome' = "failed"
    /\ UNCHANGED <<finalExists, finalValid, concatListExists, cancelReq,
                   mode, otioWritten, edlWritten>>

CompleteStitch ==
    /\ pc = "sidecars"
    /\ outcome = "running"
    /\ pc' = "done"
    /\ outcome' = "completed"
    /\ UNCHANGED <<partialExists, finalExists, finalValid, concatListExists,
                   cancelReq, mode, otioWritten, edlWritten>>

Done ==
    /\ pc = "done"
    /\ outcome \in {"completed", "cancelled", "failed"}
    /\ UNCHANGED vars

Next ==
    \/ RequestCancel
    \/ ProbeClips
    \/ ProbeFail
    \/ StartConcatTry
    \/ SkipToXfadeTry
    \/ ConcatSucceed
    \/ ConcatFallbackToXfade
    \/ XfadeSucceed
    \/ XfadeFail
    \/ BeginPublish
    \/ PublishFail
    \/ WriteSidecars
    \/ SidecarFail
    \/ CompleteStitch
    \/ Done

Fairness ==
    /\ WF_vars(ProbeClips)
    /\ WF_vars(StartConcatTry)
    /\ WF_vars(ConcatSucceed)
    /\ WF_vars(XfadeSucceed)
    /\ WF_vars(BeginPublish)
    /\ WF_vars(WriteSidecars)
    /\ WF_vars(CompleteStitch)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ pc \in Pcs
    /\ partialExists \in BOOLEAN
    /\ finalExists \in BOOLEAN
    /\ finalValid \in BOOLEAN
    /\ concatListExists \in BOOLEAN
    /\ cancelReq \in BOOLEAN
    /\ mode \in Modes
    /\ otioWritten \in BOOLEAN
    /\ edlWritten \in BOOLEAN
    /\ outcome \in Outcomes

\* ---- Safety Invariants ----
NoPartialLeakOnTerminal ==
    outcome \in {"completed", "cancelled", "failed"} =>
        (~partialExists /\ ~concatListExists)

AtomicFinalOutput ==
    finalExists => finalValid

SidecarsOnlyAfterFinal ==
    (otioWritten \/ edlWritten) => finalExists

CancelNeverPublishes ==
    outcome = "cancelled" => ~finalExists

CompletedImpliesValidFinal ==
    outcome = "completed" => (finalExists /\ finalValid /\ mode /= "none")

\* ---- Liveness ----
StitchTerminates ==
    <>(outcome \in {"completed", "cancelled", "failed"})
====
