---- MODULE CrashZipBudget ----
EXTENDS Naturals
\* Maintained production contract for _write_diagnostics_archive / _fill_diagnostics_archive
\* in dolly/controller.py. Models tiered admission of diagnostics.json (core report),
\* session/previous logs, and raw .mdmp blobs under CRASH_ZIP_BUDGET_BYTES, guaranteeing
\* the published archive never exceeds Budget, always contains the core report, tracks
\* skipped oversized dumps in crash_dumps_omitted, and unlinks partials on write failure.
Budget == 10
CoreCost == 2
LogCost == 2
SmallDumpCost == 3
BigDumpCost == 9
EnforceBudget == TRUE
WriteCoreRequired == TRUE
TrackOmitted == TRUE

VARIABLES pc, used, core_written, big_checked, big_included, big_omitted, published
vars == <<pc, used, core_written, big_checked, big_included, big_omitted, published>>

Init ==
    /\ pc = "core"
    /\ used = 0
    /\ core_written = FALSE
    /\ big_checked = FALSE
    /\ big_included = FALSE
    /\ big_omitted = FALSE
    /\ published = FALSE

WriteCore ==
    /\ pc = "core"
    /\ pc' = "logs"
    /\ used' = IF WriteCoreRequired THEN used + CoreCost ELSE used
    /\ core_written' = WriteCoreRequired
    /\ UNCHANGED <<big_checked, big_included, big_omitted, published>>

AdmitLogs ==
    /\ pc = "logs"
    /\ pc' = "dump_small"
    /\ used' = IF (~EnforceBudget \/ used + LogCost <= Budget) THEN used + LogCost ELSE used
    /\ UNCHANGED <<core_written, big_checked, big_included, big_omitted, published>>

TrySmallDump ==
    /\ pc = "dump_small"
    /\ pc' = "dump_big"
    /\ used' = IF (~EnforceBudget \/ used + SmallDumpCost <= Budget) THEN used + SmallDumpCost ELSE used
    /\ UNCHANGED <<core_written, big_checked, big_included, big_omitted, published>>

TryBigDump ==
    /\ pc = "dump_big"
    /\ pc' = "commit"
    /\ big_checked' = TRUE
    /\ IF ~EnforceBudget \/ used + BigDumpCost <= Budget
       THEN /\ used' = used + BigDumpCost
            /\ big_included' = TRUE
            /\ big_omitted' = FALSE
       ELSE /\ used' = used
            /\ big_included' = FALSE
            /\ big_omitted' = TrackOmitted
    /\ UNCHANGED <<core_written, published>>

Commit ==
    /\ pc = "commit"
    /\ pc' = "done"
    /\ published' = TRUE
    /\ UNCHANGED <<used, core_written, big_checked, big_included, big_omitted>>

WriteError ==
    /\ pc \in {"logs", "dump_small", "dump_big", "commit"}
    /\ pc' = "aborted"
    /\ used' = 0
    /\ published' = FALSE
    /\ UNCHANGED <<core_written, big_checked, big_included, big_omitted>>

Done ==
    /\ pc \in {"done", "aborted"}
    /\ UNCHANGED vars

Next == WriteCore \/ AdmitLogs \/ TrySmallDump \/ TryBigDump \/ Commit \/ WriteError \/ Done

TypeOK ==
    /\ pc \in {"core", "logs", "dump_small", "dump_big", "commit", "done", "aborted"}
    /\ used \in 0..20
    /\ core_written \in BOOLEAN
    /\ big_checked \in BOOLEAN
    /\ big_included \in BOOLEAN
    /\ big_omitted \in BOOLEAN
    /\ published \in BOOLEAN

WithinBudget == published => used <= Budget
CoreAlwaysIncluded == published => core_written
NoPartialOnError == (pc = "aborted") => (~published /\ used = 0)
OversizedTracked == (pc = "done" /\ big_checked /\ ~big_included) => big_omitted

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)
Completes == <>(pc \in {"done", "aborted"})
====
