---- MODULE RenderQueue ----
\* L03/L02 crash-safe render queue (dolly/render_queue.py + dolly/recording_session.py).
\* Models 2 ordered jobs (job 2 depends on job 1, e.g. film_shot -> film_stitch),
\* atomic WAL journaling before recorder admission, PID-liveness-gated partial
\* cleanup on crash recovery, no automatic resume on reopen after crash,
\* external queue.json edit reconciliation via spec_sha256, and bounded retries.
EXTENDS Naturals

CONSTANTS MaxRetries

Jobs == {1, 2, 3}

VARIABLES
    qState,        \* "idle" | "running" | "pausing" | "paused" | "paused_after_crash" | "completed"
    jobState,      \* [Jobs -> {"pending","running","paused_crash","completed","failed","skipped"}]
    journalState,  \* [Jobs -> {"pending","running","paused_crash","completed","failed","skipped"}]
    attempts,      \* [Jobs -> 0..MaxRetries]
    partialClean,  \* [Jobs -> BOOLEAN]
    recorderOwner, \* 0 or job in Jobs
    leaseHeld,     \* BOOLEAN
    runnerAlive,   \* BOOLEAN
    specVersion    \* [Jobs -> {0, 1}]

vars == <<qState, jobState, journalState, attempts, partialClean,
          recorderOwner, leaseHeld, runnerAlive, specVersion>>

TypeOK ==
    /\ qState \in {"idle", "running", "pausing", "paused", "paused_after_crash", "completed"}
    /\ jobState \in [Jobs -> {"pending", "running", "paused_crash", "completed", "failed", "skipped"}]
    /\ journalState \in [Jobs -> {"pending", "running", "paused_crash", "completed", "failed", "skipped"}]
    /\ attempts \in [Jobs -> Nat]
    /\ partialClean \in [Jobs -> BOOLEAN]
    /\ recorderOwner \in {0} \cup Jobs
    /\ leaseHeld \in BOOLEAN
    /\ runnerAlive \in BOOLEAN
    /\ specVersion \in [Jobs -> {0, 1}]

Init ==
    /\ qState = "idle"
    /\ jobState = [j \in Jobs |-> "pending"]
    /\ journalState = [j \in Jobs |-> "pending"]
    /\ attempts = [j \in Jobs |-> 0]
    /\ partialClean = [j \in Jobs |-> TRUE]
    /\ recorderOwner = 0
    /\ leaseHeld = FALSE
    /\ runnerAlive = TRUE
    /\ specVersion = [j \in Jobs |-> 0]

CanRunJob(j) ==
    /\ jobState[j] = "pending"
    /\ attempts[j] < MaxRetries
    /\ (j /= 2 \/ jobState[1] = "completed")

\* Journal WAL write happens atomically BEFORE recorder admission.
StartJob(j) ==
    /\ runnerAlive
    /\ qState \in {"idle", "running"}
    /\ recorderOwner = 0
    /\ ~leaseHeld
    /\ CanRunJob(j)
    /\ qState' = "running"
    /\ jobState' = [jobState EXCEPT ![j] = "running"]
    /\ journalState' = [journalState EXCEPT ![j] = "running"]
    /\ attempts' = [attempts EXCEPT ![j] = attempts[j] + 1]
    /\ partialClean' = [partialClean EXCEPT ![j] = FALSE]
    /\ recorderOwner' = j
    /\ leaseHeld' = TRUE
    /\ UNCHANGED <<runnerAlive, specVersion>>

CompleteJob(j) ==
    /\ runnerAlive
    /\ recorderOwner = j
    /\ jobState[j] = "running"
    /\ jobState' = [jobState EXCEPT ![j] = "completed"]
    /\ journalState' = [journalState EXCEPT ![j] = "completed"]
    /\ partialClean' = [partialClean EXCEPT ![j] = TRUE]
    /\ recorderOwner' = 0
    /\ leaseHeld' = FALSE
    /\ qState' = IF qState = "pausing" THEN "paused"
                 ELSE IF \A k \in Jobs : (IF k = j THEN "completed" ELSE jobState[k]) \in {"completed", "skipped"}
                      THEN "completed"
                      ELSE "running"
    /\ UNCHANGED <<attempts, runnerAlive, specVersion>>

FailJob(j) ==
    /\ runnerAlive
    /\ recorderOwner = j
    /\ jobState[j] = "running"
    /\ jobState' = [jobState EXCEPT ![j] = "failed"]
    /\ journalState' = [journalState EXCEPT ![j] = "failed"]
    /\ partialClean' = [partialClean EXCEPT ![j] = TRUE]
    /\ recorderOwner' = 0
    /\ leaseHeld' = FALSE
    /\ qState' = IF qState = "pausing" THEN "paused" ELSE "running"
    /\ UNCHANGED <<attempts, runnerAlive, specVersion>>

RequestPause ==
    /\ runnerAlive
    /\ qState = "running"
    /\ IF recorderOwner = 0
       THEN qState' = "paused"
       ELSE qState' = "pausing"
    /\ UNCHANGED <<jobState, journalState, attempts, partialClean, recorderOwner, leaseHeld, runnerAlive, specVersion>>

SkipJob(j) ==
    /\ runnerAlive
    /\ jobState[j] \in {"pending", "running"}
    /\ (jobState[j] = "running" => recorderOwner = j)
    /\ jobState' = [jobState EXCEPT ![j] = "skipped"]
    /\ journalState' = [journalState EXCEPT ![j] = "skipped"]
    /\ partialClean' = [partialClean EXCEPT ![j] = TRUE]
    /\ recorderOwner' = IF recorderOwner = j THEN 0 ELSE recorderOwner
    /\ leaseHeld' = IF recorderOwner = j THEN FALSE ELSE leaseHeld
    /\ qState' = IF recorderOwner = j /\ qState = "pausing" THEN "paused" ELSE qState
    /\ UNCHANGED <<attempts, runnerAlive, specVersion>>

RetryJob(j) ==
    /\ runnerAlive
    /\ recorderOwner = 0
    /\ jobState[j] \in {"failed", "paused_crash"}
    /\ attempts[j] < MaxRetries
    /\ jobState' = [jobState EXCEPT ![j] = "pending"]
    /\ journalState' = [journalState EXCEPT ![j] = "pending"]
    /\ qState' = IF qState \in {"paused_after_crash", "paused", "completed"} THEN "idle" ELSE qState
    /\ UNCHANGED <<attempts, partialClean, recorderOwner, leaseHeld, runnerAlive, specVersion>>

ResumeQueue ==
    /\ runnerAlive
    /\ qState \in {"paused", "paused_after_crash"}
    /\ recorderOwner = 0
    /\ ~leaseHeld
    /\ qState' = "idle"
    /\ UNCHANGED <<jobState, journalState, attempts, partialClean, recorderOwner, leaseHeld, runnerAlive, specVersion>>

\* Crash kills the live runner; in-flight job remains "running" in WAL with dirty partial.
Crash ==
    /\ runnerAlive
    /\ runnerAlive' = FALSE
    /\ recorderOwner' = 0
    /\ leaseHeld' = FALSE
    /\ UNCHANGED <<qState, jobState, journalState, attempts, partialClean, specVersion>>

\* Reopen after crash: confirms old runner_pid dead, cleans partials of interrupted jobs,
\* marks interrupted jobs paused_crash, and enters paused_after_crash (NEVER auto-resumes).
RecoverAfterCrash ==
    /\ ~runnerAlive
    /\ runnerAlive' = TRUE
    /\ jobState' = [j \in Jobs |-> IF journalState[j] = "running" THEN "paused_crash" ELSE journalState[j]]
    /\ journalState' = [j \in Jobs |-> IF journalState[j] = "running" THEN "paused_crash" ELSE journalState[j]]
    /\ partialClean' = [j \in Jobs |-> TRUE]
    /\ qState' = IF \E j \in Jobs : journalState[j] = "running" THEN "paused_after_crash" ELSE "idle"
    /\ UNCHANGED <<attempts, recorderOwner, leaseHeld, specVersion>>

\* External edit to queue.json changes spec_sha256 for job j when idle/paused -> resets j to pending.
ExternalEditSpec(j) ==
    /\ runnerAlive
    /\ recorderOwner = 0
    /\ qState \in {"idle", "paused", "paused_after_crash", "completed"}
    /\ specVersion[j] = 0
    /\ specVersion' = [specVersion EXCEPT ![j] = 1]
    /\ jobState' = [jobState EXCEPT ![j] = "pending"]
    /\ journalState' = [journalState EXCEPT ![j] = "pending"]
    /\ attempts' = [attempts EXCEPT ![j] = 0]
    /\ partialClean' = [partialClean EXCEPT ![j] = TRUE]
    /\ qState' = IF qState = "completed" THEN "idle" ELSE qState
    /\ UNCHANGED <<recorderOwner, leaseHeld, runnerAlive>>

Next ==
    \/ \E j \in Jobs : StartJob(j)
    \/ \E j \in Jobs : CompleteJob(j)
    \/ \E j \in Jobs : FailJob(j)
    \/ RequestPause
    \/ \E j \in Jobs : SkipJob(j)
    \/ \E j \in Jobs : RetryJob(j)
    \/ ResumeQueue
    \/ Crash
    \/ RecoverAfterCrash
    \/ \E j \in Jobs : ExternalEditSpec(j)

Spec == Init /\ [][Next]_vars

\* ---- Safety Invariants ----
SingleActiveJob ==
    \A a \in Jobs, b \in Jobs :
        (jobState[a] = "running" /\ jobState[b] = "running") => a = b

StitchRespectsDeps ==
    jobState[2] = "running" => jobState[1] = "completed"

RecorderOwnedByActiveJob ==
    recorderOwner /= 0 =>
        /\ runnerAlive
        /\ leaseHeld
        /\ jobState[recorderOwner] = "running"
        /\ journalState[recorderOwner] = "running"

CompletedDurable ==
    \A j \in Jobs :
        jobState[j] = "completed" => (journalState[j] = "completed" /\ partialClean[j])

CrashRecoverySafe ==
    /\ (qState = "paused_after_crash" => (recorderOwner = 0 /\ ~leaseHeld))
    /\ (runnerAlive /\ recorderOwner = 0 => (\A j \in Jobs : partialClean[j]))

AttemptsBounded ==
    \A j \in Jobs : attempts[j] <= MaxRetries

IdleClean ==
    qState \in {"idle", "paused", "paused_after_crash", "completed"} =>
        (recorderOwner = 0 /\ ~leaseHeld)
====
