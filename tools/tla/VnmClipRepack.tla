---- MODULE VnmClipRepack ----
EXTENDS Naturals
\* C8-1: Template-backed .vnmclip_c repacker and atomic VPK v2 commit model.
\* Verifies:
\*   1. DonorLockInvariant: exported frame count and duration stay strictly locked
\*      to the donor clip across validation, staging, and commit.
\*   2. VerifyBeforeCommitInvariant: atomic VPK commit can only publish a new
\*      live archive after round-trip verification confirms error bounds and
\*      donor event preservation.
\*   3. NoSkeletonExclusionInvariant: no .vnmskel_c / .vnmskel entry may ever
\*      appear in a staged or committed VPK archive.
\*   4. FailureRollbackInvariant: any validation failure, skeleton rejection,
\*      or I/O fault preserves the previous live VPK and cleans up temp files.

VARIABLES phase, donorFrames, donorDuration, exportedFrames, exportedDuration,
          hasVnmskelInput, stagedHasVnmskel, roundTripVerified,
          maxErrorOk, eventsPreserved, tempVpkExists,
          prevVpkVersion, liveVpkVersion

vars == <<phase, donorFrames, donorDuration, exportedFrames, exportedDuration,
          hasVnmskelInput, stagedHasVnmskel, roundTripVerified,
          maxErrorOk, eventsPreserved, tempVpkExists,
          prevVpkVersion, liveVpkVersion>>

Init ==
    /\ phase = "idle"
    /\ donorFrames \in {30, 60}
    /\ donorDuration \in {1, 2}
    /\ exportedFrames = 0
    /\ exportedDuration = 0
    /\ hasVnmskelInput \in BOOLEAN
    /\ stagedHasVnmskel = FALSE
    /\ roundTripVerified = FALSE
    /\ maxErrorOk \in BOOLEAN
    /\ eventsPreserved \in BOOLEAN
    /\ tempVpkExists = FALSE
    /\ prevVpkVersion = 1
    /\ liveVpkVersion = 1

BeginRepack ==
    /\ phase = "idle"
    /\ exportedFrames' = donorFrames
    /\ exportedDuration' = donorDuration
    /\ roundTripVerified' = FALSE
    /\ phase' = "repacking"
    /\ UNCHANGED <<donorFrames, donorDuration, hasVnmskelInput, stagedHasVnmskel,
                   maxErrorOk, eventsPreserved, tempVpkExists,
                   prevVpkVersion, liveVpkVersion>>

FinishEncode ==
    /\ phase = "repacking"
    /\ phase' = "validating"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, stagedHasVnmskel, roundTripVerified,
                   maxErrorOk, eventsPreserved, tempVpkExists,
                   prevVpkVersion, liveVpkVersion>>

PassRoundTripVerify ==
    /\ phase = "validating"
    /\ maxErrorOk
    /\ eventsPreserved
    /\ exportedFrames = donorFrames
    /\ exportedDuration = donorDuration
    /\ roundTripVerified' = TRUE
    /\ phase' = "staging"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, stagedHasVnmskel, maxErrorOk, eventsPreserved,
                   tempVpkExists, prevVpkVersion, liveVpkVersion>>

FailRoundTripVerify ==
    /\ phase = "validating"
    /\ (~maxErrorOk \/ ~eventsPreserved)
    /\ phase' = "aborted"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, stagedHasVnmskel, roundTripVerified,
                   maxErrorOk, eventsPreserved, tempVpkExists,
                   prevVpkVersion, liveVpkVersion>>

RejectSkeletonInStage ==
    /\ phase = "staging"
    /\ hasVnmskelInput
    /\ stagedHasVnmskel' = FALSE
    /\ tempVpkExists' = FALSE
    /\ phase' = "aborted"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, roundTripVerified, maxErrorOk, eventsPreserved,
                   prevVpkVersion, liveVpkVersion>>

StageVpk ==
    /\ phase = "staging"
    /\ roundTripVerified
    /\ ~hasVnmskelInput
    /\ stagedHasVnmskel' = FALSE
    /\ tempVpkExists' = TRUE
    /\ phase' = "staged"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, roundTripVerified, maxErrorOk, eventsPreserved,
                   prevVpkVersion, liveVpkVersion>>

CommitVpk ==
    /\ phase = "staged"
    /\ roundTripVerified
    /\ tempVpkExists
    /\ ~stagedHasVnmskel
    /\ liveVpkVersion' = prevVpkVersion + 1
    /\ tempVpkExists' = FALSE
    /\ phase' = "committed"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, stagedHasVnmskel, roundTripVerified,
                   maxErrorOk, eventsPreserved, prevVpkVersion>>

CommitIoFault ==
    /\ phase = "staged"
    /\ tempVpkExists
    /\ phase' = "rolling_back"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, stagedHasVnmskel, roundTripVerified,
                   maxErrorOk, eventsPreserved, tempVpkExists,
                   prevVpkVersion, liveVpkVersion>>

FinishRollback ==
    /\ phase = "rolling_back"
    /\ tempVpkExists' = FALSE
    /\ phase' = "aborted"
    /\ UNCHANGED <<donorFrames, donorDuration, exportedFrames, exportedDuration,
                   hasVnmskelInput, stagedHasVnmskel, roundTripVerified,
                   maxErrorOk, eventsPreserved, prevVpkVersion, liveVpkVersion>>

Done ==
    /\ phase \in {"committed", "aborted"}
    /\ UNCHANGED vars

Next ==
    \/ BeginRepack
    \/ FinishEncode
    \/ PassRoundTripVerify
    \/ FailRoundTripVerify
    \/ RejectSkeletonInStage
    \/ StageVpk
    \/ CommitVpk
    \/ CommitIoFault
    \/ FinishRollback
    \/ Done

Spec == Init /\ [][Next]_vars

\* Invariants -----------------------------------------------------------------

DonorLockInvariant ==
    (phase \in {"validating", "staging", "staged", "committed"})
    => (exportedFrames = donorFrames /\ exportedDuration = donorDuration)

VerifyBeforeCommitInvariant ==
    (phase = "committed" \/ liveVpkVersion # prevVpkVersion)
    => (roundTripVerified /\ maxErrorOk /\ eventsPreserved)

NoSkeletonExclusionInvariant ==
    (phase \in {"staged", "committed"})
    => (~stagedHasVnmskel /\ ~hasVnmskelInput)

FailureRollbackInvariant ==
    (phase = "aborted")
    => (liveVpkVersion = prevVpkVersion /\ ~tempVpkExists)
====
