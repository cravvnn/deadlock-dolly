---- MODULE RenderQueueApi ----
\* Caller-visible crash-safe render queue contract: single active job,
\* durable WAL before execution, no auto-resume after crash.
VARIABLES qState, activeJob
vars == <<qState, activeJob>>

Init == qState = "idle" /\ activeJob = 0

Step ==
    \/ (qState = "idle" /\ qState' = "running" /\ activeJob' \in {1, 2})
    \/ (qState = "running" /\ qState' \in {"idle", "paused", "paused_after_crash", "completed"} /\ activeJob' = 0)
    \/ (qState = "running" /\ qState' = "running" /\ activeJob' \in {1, 2})
    \/ (qState \in {"paused", "paused_after_crash"} /\ qState' \in {"idle", "running"} /\ activeJob' \in {0, 1, 2})

Spec == Init /\ [][Step]_vars
====
