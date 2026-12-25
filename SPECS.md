# Maintained model coverage

Run `python tools/check_tla.py --json` for the current checked configuration
and expected-mutant inventory. Counts describe finite contracts, not whole-program
coverage; this document records the owners and limits rather than a stale tally.

The worker/file-output, resource-boundary and reviewed failure-handling
supplements are described at the end of this inventory.
The experimental `crav_export.build_crav` and vendored `crav_contract` are pure
functions and need no lifecycle model. `crav_export.export_crav` validates and
encodes before delegating all file publication to `camera_export.write_script`,
covered by the adjacent ExportCleanup model. No new lock, worker, retry, capture
session or game operation is introduced by those pure builders.
The new `crav_capture.capture_to_crav` worker delegates native/timing ownership
to the existing `VideoExport` and `Controller`. Adjacent CravCapture.tla models
commit admission after complete capture, equal replay SHA, successful restoration,
current session ownership and cancellation checks. Each controller mutation and
owner recheck share its existing RLock. The GUI adds an Event cancellation input
to this same worker, not a second capture worker. pin_replay is a bounded read-only
hash/metadata pass with before/after file fences; owner tests exercise file mutation
and cancellation. It has no persistent cache, publication or independent lifecycle.
native/src/CameraOnlyCapture.tla models the dedicated no-video branch of
video::capture/finish_camera_only: close admission, wait admitted callbacks, then
read the reserved trace and refuse a short/failed/cancelled take. The worker takes
one cancel decision after quiesce_producers; raw-trace publication and the
terminal state both follow it (OutcomeAgrees), so a cancel after that point
completes consistently instead of reporting cancelled beside a published trace.
Python's own cancel check still refuses final .crav success. The callback's
increment/ready test and the worker's barrier are seq_cst; that store/load race
is modeled in VideoCompleteness, so Enter stays atomic here. Native C++/WARP tests qualify the real worker/file boundary separately.
The models are bounded safety projections; no whole-program, game/render or
universal crash-durability claim. The simplification decision is to reuse one
existing Session/VideoExport owner instead of adding a parallel recorder lifecycle;
no state-count reduction claim is made against the unimplemented alternative.
The publisher inherits that owner's no-overwrite, flush and cleanup semantics;
there is no claim of universal crash durability or whole-program verification.

The worker/file-output and resource-boundary supplements are described at the
end of this inventory.

This inventory covers the models currently maintained beside their source. It
does not claim whole-program coverage. Models run locally via
`python tools/check_tla.py` and before native compilation in the Windows builder.
Node 20 or newer and `npm ci --prefix tools/tla --ignore-scripts` are required
for this development check. No hosted checker or workflow is needed.

| Component and callers | Spec | Contract and bounds |
| --- | --- | --- |
| `session_cleanup.remove_overlay`; Session.close, recover_pending, recover_orphans, detached waiter | [CleanupMarker.tla](dolly/CleanupMarker.tla), [OwnershipApi.tla](dolly/OwnershipApi.tla) | One validated unmounted overlay, one late plain user file, final-directory failure and staged marker repair. Successful compensation restores retry evidence. Crash/repair failure are unresolved terminal outcomes; no universal crash-recovery or hostile namespace-race claim. Actual cleanup/recovery regression preserves late user bytes. |
| `update_worker.rollback`; called by `install` on failure and `_apply_plan` during recovery | [UpdateRollback.tla](dolly/UpdateRollback.tla), [RollbackApi.tla](dolly/RollbackApi.tla) | Three sorted owned files: replacement, addition, removal; each interrupted install prefix; up to two process restarts during rollback. Restore all original contents before acknowledgement and pending-marker removal. Backups stay immutable. |
| `update_worker.replace_file`; used by installation and rollback | [AtomicCopy.tla](dolly/AtomicCopy.tla), [FileOpsApi.tla](dolly/FileOpsApi.tla) | Single-file temporary copy/flush/replace and process interruption. Preserve the source and publish original bytes. Temporary leftovers after abrupt exit or denied cleanup are allowed; normal failures attempt cleanup without masking the primary exception (owning test). |
| `release_files.release_set`; `build_windows` release output | [ReleasePublishOrder](tools/ReleasePublishOrder.tla), [API](tools/ReleasePublishOrderApi.tla) | Windows ZIP, source ZIP, then SHA256SUMS.txt; one run with a crash at any step (leaving .partial files) or a normal failure (bad source list, failed ZIP test) that removes its .partial. os.replace assumed atomic; contents abstracted to none/old/new/partial. SHA256SUMS.txt, when present, names exactly the final-name ZIPs; no final-name ZIP is partial; a completed run publishes both new ZIPs and matching sums; a normal failure leaves no .partial; the checksum file moves only old -> absent -> new. Disk faults, power loss, concurrent writers and ZIP bytes are not modeled. 23 states. |
| `release_launcher.main` ordinary startup, concurrent `_apply_plan`/`install` | [LauncherHandoff.tla](dolly/LauncherHandoff.tla), [RecoveryResourcesApi.tla](dolly/RecoveryResourcesApi.tla) | One writer admitted before startup or attempting admission while startup owns the shared install lock; one old staged workspace, one file, one optional writer exit, one editor handoff. Pending check, cleanup and handoff share ownership. Target-side staging and commit are separate, allowing delayed executable replacement. |
| `cleanup_workspaces`, `_workspace_finished`; sole production caller `release_launcher.main` | [WorkspaceCleanup.tla](dolly/WorkspaceCleanup.tla) | Lower projection of the caller-held lock around eligibility and removal. Backup unlink and directory removal are separate actions. Preserve recovery resources and unfinished journals; PENDING prevents cleanup. This helper does not reacquire the caller's lock. |
| Input validation, reviewed-build admission, manifest verification and explicit update consent | Core Python contracts P1, P13 and P15 in [TESTING.md](docs/internal/TESTING.md); outside these implementation models | Tests exercise validated files and simulated network/process boundaries. Models still assume correct hashes and OS lock semantics; source tests do not qualify a published game profile or packaged Windows update. |
| Game-process admission and session recovery | Core Python contracts P2 and P3 in [TESTING.md](docs/internal/TESTING.md) | A simulated process snapshot exercises launch refusal and recovery ordering. Actual Windows process visibility/identity, kernel locks and recovery-worker parent waiting require platform qualification; they are not established by the 15 headless contracts. |
| Other stateful Dolly components | Not covered by the maintained model set yet | No inference about camera/game compatibility, GPU capture, encoding, UI state or whole-program correctness. |

The implementation model instances the per-file interface and checks refinement
of the caller's recovery interface. The lower copy implementation checks that
same per-file contract separately. Default configurations keep deadlock checking
enabled with named terminal actions. Recovery liveness assumes returning file
operations and finitely many process interruptions, not an end to persistent I/O
failures.

Actual journal entries include the manifest and every owned file. The bounded
model uses three representative file roles and abstracts exact filenames/bytes.
Source comments map actions to operations; the updater tests exercise real
manifest restoration, exact bytes, user-file preservation and interrupted retry.
The already-restored skip is retained for I/O efficiency; with immutable backups
it is not a correctness guard whose removal must break the model.

No proof is made about machine power loss, filesystem directory durability,
concurrent external writers, corrupted backups or every interruption inside an
OS call. Atomic target replacement after ordinary process interruption is an
explicit primitive assumption. Copying originals costs payload I/O and retains
their disk allocation until cleanup. The caller's smaller state graph does not
remove the shared copy helper's internal states.

Ordinary startup now creates `.dolly-update.lock` and keeps it through the pending
check, workspace cleanup and asynchronous process handoff. Busy or unwritable
locks defer startup with a diagnostic and return code 1. Health-check bypasses
remain outside this lock because updater smoke checks intentionally run during
an update. Read-only installation startup therefore changes. Recovery workers
wait for their launcher parent before acquiring the install lock.

The cleanup models start with one eligible old staged workspace; retention age,
all malformed legacy/result metadata combinations, multiple workspaces/writers,
download liveness and arbitrary external writers are outside their bounds.
CleanupReturns assumes returning file operations and weak fairness for started
operations. The interface maps needed to pending AND committed change, resources
to workspace AND backup. It is a scoped refinement, not a whole-program model.
Maintained two-process fake-install regressions exercise both ownership
orderings, delayed first commit, process exit and exact-byte rollback. Those
regressions run in test_update_handoff_process.py alongside the core
contracts; neither set establishes packaged Dolly or kernel image-lock behavior.
The former unlocked design fails the recovery contract, so its partial search
is not a state-reduction baseline. Platform qualification must still check the
real process handoff when updater or bootstrap ownership changes.

Each adjacent `.mutants.json` names deliberately broken rules. Parse/evaluation
errors and stale replacements do not count as valid mutant kills. When modifying
modeled behavior, update the implementation spec, interface mapping, mutants and
owning tests together. The checker cannot automatically extract Python semantics
or detect every model/code mismatch.

## Owned replay, reconstructed-audio setup and scratch-status publication

`PublishReplay.tla` beside replay_repair.py covers repair_replay after its
source scan/patch preparation. Empty/partial/full copy, flush/fsync/close,
source identity/size check, packet verification, no-overwrite publication and
best-effort owned-stage cleanup are separate steps. Windows rename consumes
the stage; the link config covers POSIX's remaining private alias. Another
owner may create the final before publication. Publication never exposes an
incomplete final, and cleanup never deletes a foreign final. Source/packet
parsing and record transforms remain owner tests; hostile private namespace
replacement, native POSIX certification and power-loss durability are excluded.
Crash stages can remain and consume replay-sized disk space; POSIX needs a
same-filesystem hard link. Six deliberately broken invariants guard this model.

`HelperWorkspace.tla` beside source2viewer.py covers two cache-missing setup
attempts with distinct workspace owners. Allocation, verified download,
extraction, existing per-file installation, CLI confirmation, notices, marker
and artifact cleanup are separate. The noFaults config isolates independent
progress; the default also includes returning I/O faults and operation-boundary
process exits. A locked private archive can remain, without masking a completed
installation. Four mutants protect private ownership, cleanup results, cache
confirmation and marker publication. Individual DLL moves/download internals
are abstracted: final cache publication remains shared/per-file and is not a
fully atomic or serialized installation. The clip_audio adapter still trusts
explicit external overrides and reuses the existing verified cache policy.

`ScratchStatus.tla` beside player_scratch.py covers two status writes to one
valid owned take: read, ownership validation, exclusive private open, partial/
full JSON dump, close, replacement and cleanup. Sequential retry and concurrent
variants run with/without new I/O faults and process exits; a prior orphan is
always allowed. A separate collision config checks that an unsuccessful open
does not authorize cleanup. Five mutants guard fresh progress, complete JSON,
ownership validation and cleanup results/ownership. Five configs exhaust only
these finite bounds. GUI captured/cancelled/encode_failed and cleanup's completed
values are abstracted as distinct payloads; their whole workflows are not proved.
The actual cleanup adapter preserves finished output and unexpected old files.
This writer does not fsync or lock its read/modify/replace transaction: no
power-loss, status ordering or concurrent field-merge guarantee is introduced.
Private leftovers remain; the random basename has a longer fixed length.

All three implementation models are specialized to the production design;
historical baseline comparisons stay in private analysis. Explicit terminal
Done stutters; weak fairness assumes returning operations, not an eventual end
to permanent I/O failure. Minimal API refinements check completion shape;
invariants hold the publication/ownership obligations. They are scoped models,
not equivalence, whole-program coverage, live/native or performance proofs.
Counts can increase as previously blocked retries/peers become available.
Real file/process/Windows-lock qualification supplements the maintained owning
regressions. Changes to these modeled paths must update source, specs and tests
together. The existing held legacy-graphics proposal is outside this change.

## Settings save results and update-manifest shape validation

SaveResult.tla beside settings.py models the outer validated-payload save:
temporary create/write/flush/fsync/close, delegated invalid-settings backup,
atomic replacement and final best-effort unlink. Cleanup OSError preserves the
body's success/primary exception; unexpected programming errors remain visible.
One immutable original and one new payload, returning I/O/failures/process exits
are bounded. Backup internals remain BackupPublish's contract. GUI scheduling,
external writers, power loss and directory durability are outside this model.
Four mutants protect cleanup, exception scope, content and sync. The supported
contract is strengthened, not an equivalence/state-reduction claim.

ManifestScan.tla beside updater.py models two sorted staged workspaces and the
read_manifest error boundary. Bad decoded root/version/digest types now raise
the existing validation ValueError, allowing a later matching workspace to be
selected. Schemas must be integers1/2; bool/float encodings are rejected. Four
mutants protect type rejection, continued scan and first matching selection.
Its API checks completion shape; invariants own the stronger selection rules.
Marker reads, JSON parser internals/resource exhaustion, arbitrary concurrent
mutations and filesystem namespace races are outside the scan. Workspace reuse
does not replace verify_payload or install-time checksum/consent/lock checks.

Both default configs select the guarded production contract. Completion assumes
returning operations and weak fairness; terminal Done intentionally stutters.
Core contracts P14 and P15 supplement the specs with real temporary-file and
malformed-workspace checks. Historical Windows-lock regressions remain in Git
history and require platform qualification when their ownership code changes.
No whole-program, live/game, native POSIX or power-loss certification follows.
Current settings schema and graphics recovery are unchanged.

## Participant Follow selection

`FollowLens.tla` beside `follow_camera.py` models `FollowTransaction.apply` and
`restore`: a saved descriptor, two updates, one write/readback or restoration
failure, ownership loss, retry, and disable/restore/enable ordering. Normal FOV90
and unsupported150 exercise the neutral aimed-lens admission boundary. One
opaque offset represents the independent position fields, and a standing/crouching
pivot pair checks the stance write and exact restoration. The pivot scalar
projects the three XYZ fields; external ConVar edits between operations are
excluded. Its six mutants
protect neutral zoom, the first snapshot, pending restoration, reviewed ranges,
write ownership, and matching stance pivots. Core contract P12 checks a neutral aimed lens, concrete
rig restoration, target identity and F9 handoff. The retired detailed Python
suite covered additional callbacks, ranges and descriptor fields; those checks
are not all retained. This projection does not certify the game or all camera state.

FollowSelection.tla beside controller.py models only the selected-player handoff:
paused unchanged/advanced ticks, transient observer mode4, camera readiness,
cancellation and identity loss. Existing seek, monitor and game primitives are
abstracted; this is not whole-program or live proof. Default214states/6guard
mutants checked by tools/check_tla.py and before native release compilation.
The code avoids redundant reconstruction, retains actual drift restoration and
strict rig admission. No state-count reduction claim against a failing baseline.
Other Dolly stateful components remain outside this scoped model.

The live-observed build6849 intro transition lasts7.5 replay seconds. The controller
waits cancellably for readiness while temporarily resuming its owned replay, then
pauses and restores the chosen tick before admitting the rig. It does not change
playback speed. The160s wall bound accommodates7.5s at supported minimum0.05x
plus10s margin. Model time is abstracted to settle/abort. P12 simulates a stock
blend advancing the selected tick and checks restoration before rig admission;
it does not reproduce the full160s bound. The older virtual-time and bounded
live six-switch evidence are historical, not current-suite qualification.

## Playback identity query during Players backpressure

PlaybackIdentity.tla models the _run_native console-timeout decision with zero
or one prior unpaced miss and a report appearing after query admission. It keeps
progressing owned capture alive and retains the ordinary failure budget for
invalid reports. The existing pacing predicate abstracts request, PID, session,
replay, freshness and progress validation; real file tests own those checks.
Native replay identity, cancellation, clock checks, GPU behavior and wall time
remain outside this model. This is a scoped race repair, with no state reduction
or whole-program claim. The original pre-query-only decision is a failing mutant;
the complementary mutant proves unverified waits cannot bypass the miss budget.

Normal `capture` progress now satisfies the same predicate as GPU/storage/drain
progress. The third mutant restores the previous stage exclusion. Idle and
complete reports remain untrusted. This adds no state holder or timeout; the
simplification is one shared progress decision for the active capture stages.

## Configuration file mode publication

AtomicMode.tla and AtomicModeApi.tla beside file_ops.py model its shared atomic
writer, including optional modes, absent/writable/read-only targets, temporary
write/flush/fsync/close, staged mode, Windows destination retry, returning failures,
finally cleanup and process exit. Both fault-enabled and no-fault configurations
run in the common gate, with six load-bearing mutants. New bytes are published
with the requested read-only mode; a preparation failure leaves the target alone.
The baseline comparison is private research: this hardening removes one visible
intermediate combination but does not reduce the complete internal state graph.

Callers and assumptions are mapped in the module comment. Returning OS calls and
weak fairness establish bounded completion; no-fault runs also require success.
No power-loss/directory durability, external writer/namespace race, POSIX ACL or
fdopen-failure guarantee is made. Finally's exists/stat query and its caught OSError now join the full writer
model; body success and the primary failure survive all modeled cleanup OSErrors. The existing old-target
writable-on-failed-retry gap and abandoned temporary files after crash remain.
Updater replace_file has a different implementation and AtomicCopy model; user
preference saves retain their own backup/conflict policy. No game or whole-program
correctness follows from these checks.


## Cleanup results and invalid-settings backups

CleanupResult.tla beside file_ops.py checks the finally tail after body success
or failure, including returning stat/chmod/unlink calls. Its guarded config and
four mutants preserve the body result under OSError while leaving unexpected
programming exceptions visible. AtomicMode includes stat failures in the complete
writer; the tail count is not an additive whole-writer reduction.

BackupPublish.tla beside settings.py checks explicit saves over invalid settings:
the entire original is copied privately, flushed, fsynced and closed before a
non-overwriting .invalid publication. Windows uses rename; POSIX uses hard links
and therefore requires filesystem support. Both platform configurations include
unavailable publication, collision, cleanup failures and process exits. Four
mutants protect completion, sync and prior backup preservation. The original
settings are not replaced when publication fails. Existing partial backups are
retained; interrupted .invalid.tmp stages may remain. Normal valid-settings saves
do not use the publication primitive. Schema11 and read-only behavior are unchanged.

The model starts after the new settings payload is prepared and assumes an
immutable invalid original. GUI/editor save scheduling, external writers,
power-loss/directory durability and native POSIX filesystem behavior are outside
the qualification. Two copy chunks abstract arbitrary bytes. P14 checks complete
invalid-original backups, collision and failure preservation. Oversized-original
and private-process exit regressions remain historical checks outside the 15.
Return uses weak fairness of returning I/O calls.
These are scoped hardening contracts, not whole-program or game verification.
The independent outer save_settings payload cleanup remains unchanged.

## Failed Players export recovery

PlayersRecovery.tla beside gui.py/video_export.py models the GUI's failed-export
entry to the recorder, native session/replay ownership and request checks, terminal
acknowledgement, and the identity recheck before reservation release/restoration.
A busy console cannot prevent the owned file stop request. Console identity is
still required after acknowledgement before runtime restoration. Normal encoder
stops retain the outer console guard. Eight mutants protect these boundaries.
All combinations of identity, marker, console and acknowledgement are enumerated,
including owner/request changes during waiting. Native GPU/drain internals, audio,
OS scheduling/storage stalls and entire-program correctness remain outside scope.
The simplification removes a redundant pre-stop console dependency; it does not
remove the recorder's native or post-stop guards or introduce another state holder.

## Bounded Players post-stop console recovery

PlayersRestoreRetry.tla beside video_export.py models _wait_player_restore_context,
called only by stop after the owned capture acknowledges shutdown. Three read
attempts use existing console query timeouts, with 0.1 seconds between timeouts.
Every attempt checks native session/replay identity and pinned capture request
before querying. Only ConsoleTimeout retries; other failures refuse immediately.
The capture reservation, cancel intent, raw data and restoration originals remain
until successful verification. Mutating restoration keeps its own fresh guards.

The model enumerates success on attempts 1..3, persistent timeout, and identity or
request loss between attempts. Five mutants protect ownership, request, response,
budget and transient recovery. Its 81 states extend behavior; no state reduction or
whole-program/GPU/OS-hang claim. PlayersRecovery abstracts this helper as its
consoleReady result. Core contract P6 checks native drain and post-response
ownership through the real controller and recorder with simulated game/bridge
boundaries. GUI failed-export orchestration is outside the 15 and requires a
targeted packaged UI check when changed.


## Worker results, streamed PNG stages and first-use presets

CleanupWorker.tla beside player_encode.py starts after job/process cleanup
returns. Two owned MOV paths, immutable body outcome, ordered deletion and
returning OSError check result preservation and attempted cleanup of both files.
Two mutants guard those rules. Minimal API refinement checks completion shape.
ProcessJob failures and TemporaryDirectory cleanup remain outside this scope;
locked leftovers may remain. No live encoder/GUI or process-crash proof.

PngStage.tla beside screenshot.py covers two same-output Windows PNG attempts,
exclusive private stages and open-handle identities. Stream and whole-buffer
Close are abstractions, not atomic implementations of individual PNG chunks.
Windows publication refuses open handles; full and noFaults configs separate
returning I/O faults from healthy progress; collision stress protects unowned
files. Three mutants guard progress, result and cleanup ownership. Actual
independent PNG decoding and hero-still adapter checks complement this model.
POSIX behavior, hostile private namespace replacement, process crash/power loss,
whole GUI orchestration and multi-image bundle atomicity are not proved.

PresetPublish.tla beside reshade_setup.py covers one first-use preset after
source read, existing/competing target, preflight separate from allocation,
write/close/no-overwrite publication, cleanup and one interruption/retry.
Windows rename and POSIX link alias configs differ; separate collision stress
checks cleanup authority. Five mutants guard incomplete exposure, overwrite,
close-before-publication and cleanup results/ownership. Source bytes, optional
preset selection and outer prepare_config are abstracted, with real adapters
checking first/repeated use. Existing files, even old incomplete ones, are
never automatically repaired. No multi-preset/config transaction is promised.
Hard-link capability is required on the POSIX branch; native POSIX, ReShade
rendering and power-loss durability are not certified.

These maintained models select production behavior only; obsolete comparison
designs remain private. Weak fairness assumes returning started operations;
named terminal Done stutters. Minimal completion-shape interfaces do not prove
whole-program equivalence. Distinct/generated counts are scoped, non-additive
and not performance metrics. Stronger retry/ownership behavior can add states.
No fsync/sweeper/new permanent recovery flags are introduced by these patches.

## Definitions reads, paused-memory episodes and launch-handle restoration

`definitions.load` needs no new lifecycle model: its local open/read/decode is
one returning call with no persistent state. It reads at most the existing
512KiB limit plus one overflow byte, so a valid JSON prefix with excess trailing
whitespace still fails. The compact real-file regression checks returned-byte
budget and boundary acceptance. Existing lazy cache/adoption state is unchanged
and is not claimed modeled here. The cap avoids oversized payload allocation;
requesting the buffer costs about 512KiB even for tiny files in the measured
Python fixture. This is not a universal memory/performance improvement.

MemoryWatch.tla beside memory_watch.py models serialized
PausedMemoryWatch.observe calls. `_check_paused_memory` consumes the optional
warning; MemoryWatchApi.tla specifies episode reset and at-most-one warning.
The implementation checks episode identity before the warned early return,
then throttles and samples only an unwarned episode. The model checks no
post-warning reads, episode identity, API refinement and bounded progress;
two mutants protect the latch and reset order. Default thresholds are 2GiB,
three samples and three seconds. Six calls over at most 18 seconds remain
within the 60-second window; two known PID/tick episode identities plus invalid,
unreadable or 0/1/2GiB samples are enumerated. Unknown ticks and window expiry
are actual private code probes, not modeled. badRead is verification history,
not a new production flag. The model does not cover concurrent callbacks,
clock/sample exceptions, real process counters or GUI rendering. The compact
regression checks exact warning text, quiescence and all four reset/rearm paths.

RestoreHandles.tla beside game_logging.py models gui_stdio, called by spawn
from launcher.launch. ExitStack registers both saved-flag callbacks before any
mutation; reverse registration preserves the original restore order. Two
distinct handles, all four initial flag combinations, setup/body errors and
every subset of returning restore failures are enumerated. Both callbacks are
attempted, restorable flags regain their saved values, and errors propagate.
Two mutants protect continuation and saved flags. RestoreHandlesApi.tla checks
only completion shape; flag/error obligations stay in the implementation model.
Exceptions can mask body errors as before; with two restore failures the last
callback error may now supersede the first. The compact Windows regression uses
real owned handles and injected restore denial, checks parent startup options
and original stderr flags. It skips on non-Windows. Python child probes in
private qualification do not establish engine stdout/DLSS behavior; CRT startup
normalizes that child's stdout. No live/native-engine behavior is certified.
The model excludes pre-mutation get/open failures, private stdin context teardown,
lock contention and child inheritance. No new lock or startup policy is added.

Both maintained models select production behavior only. Weak fairness assumes
returning calls; terminal Done stutters and deadlock checking stays enabled.
Private matched comparison evidence shows memory-watch 14,850 -> 9,174 states;
the production model also has 9,174. Stdio 268 -> 296 states adds safe cleanup
continuation rather than reducing reachable states. These bounded counts are
non-additive and do not prove whole-program equivalence or performance. No
baseline/paired-trace implementation branches are shipped in maintained specs.

## Failed admissions and camera-export cleanup

SocketSetup.tla beside console.py covers ConsoleClient.connect factory return,
TCP_NODELAY, timeout and release of provisional cleanup responsibility. An
ExitStack callback closes failed setup sockets and is discarded on success;
actual client publication/reader startup follows outside this model. One socket
and returning successful close are bounded. Two mutants protect failure cleanup
and successful transfer. Concurrent operations, close failure recovery and real
network behavior are excluded. Close errors can supersede setup errors. The
compact regression uses real unconnected sockets with simulated factory/reader.
Controller.connect cannot close a socket that has not yet been published.

Admission.tla beside ui/operations.py covers OperationQueue.submit after its
closed/blocked/busy guards pass. DollyApp._submit writes the busy label through
started(label). Reserve before notification to reject one synchronous nested
submission; release the reservation if notification raises. Two mutants protect
reset and reentrant exclusion. Queue.put stays outside the catch: ambiguous
publication failure, worker/event draining, concurrent submission, shutdown and
arbitrary UI callback-side-effect compensation are excluded. The compact test
checks original exceptions, nested rejection and a real worker retry/shutdown.

ExportCleanup.tla beside camera_export.py covers write_script, called by
export_jsx/export_usda. After owned temporary creation it abstracts body errors,
an existing user destination, complete no-overwrite publication and cleanup.
Windows consumes the stage; the link config keeps a private alias until cleanup.
Only cleanup OSError is suppressed; leftovers may consume disk and programmer
errors propagate. Two mutants protect original errors and post-link success.
No creation/mode/fsync/no-overwrite policy changes. The compact test uses real
files/hard links and checks original user bytes; private Windows lock probes and
actual exporter adapters supplement it. Windows hard links are not native POSIX
qualification. AE/USD application import, hostile namespace changes, crashes,
power loss/directory durability and indefinitely blocking operations are excluded.

Adjacent Api modules check completion shape only; safety rules remain in each
implementation model. These are production-only bounded contracts, not whole
console/GUI/program refinement. Weak fairness assumes returning calls, terminal
Done stutters, and deadlock checking remains enabled. Counts are non-additive:
SocketSetup7, Admission9, ExportCleanup15/16 states. No reduction is claimed;
these additive scopes/guards provide defensive failure handling.

## Reviewed admission, cleanup and snapshot boundaries

`LayerAdmission.tla` beside ui/layer_pipeline.py models four advance branches and
two request identities with one possible refusal then acceptance. The GUI passes
_submit, backed by OperationQueue.submit. Keep the old pre-submit field clearing
that accepted workers can observe; restore pending intent only on explicit False.
The compact test inspects state at real Queue.put and retries an actual rejection.
Thrown/ambiguous submissions, synchronous completion reentry, audit side effects,
worker execution and shutdown are outside this finite UI-serialized model.

`ReaderStart.tla` beside replay_events.py covers ReplayEventReader.snapshot;
editor_publication.configure consumes the result. Thread.start refusal produces
failed status, cached for the same file identity as other read failures. New file
identity can start again. `UpdateStart.tla` beside update_ui.py covers check and
download thread admission: failed start clears running and reports deferred
status; explicit retry keeps consent/safe-restart/request-ID guards. Completion
means accepted work settled, not that a release was downloaded or installed.
Both models assume a returning start refusal accepted no worker and returning
inner work. Identity replacement, event protocol and retries are actual-method
regressions, not full async/controller refinement. No helper/network execution
or OS thread-failure frequency is certified.

`ScratchCreate.tla` beside player_scratch.py starts after fresh directory creation
and marker/manifest failure, before raw capture admission by player_layer.begin_capture.
Two known files, optional foreign content and three ordered cleanup attempts
check original-error preservation, attempt-all and unknown-file preservation.
Only cleanup OSError is suppressed; leftovers may remain. Unknown files still
block rmdir; no sweeper or recursive cleanup is introduced. `ReshadeResult.tla`
beside reshade_setup.py covers _write_config from prepare_config: private stage,
write/close/replace and unlink. Preserve the body result across cleanup OSError;
mode/fsync/replacement policy is unchanged. Both models exclude hostile namespace
replacement, process crash/power-loss durability and indefinitely blocking calls.
Private actual Windows locks complement compact injected-error/file assertions.

`HistoryShare.tla` beside shot_history.py models the reset snapshot's immutable
identity, mutable caller, one later record/eviction and four bounded operations
over three content values. Reset reuses the initial private project snapshot for
_saved, with a strong reference surviving entry eviction. It is not a saved index.
Select changes ShotState metadata, record replaces entries, move returns deepcopy;
caller search and regression checks protect that ownership. mark_saved still
copies the written snapshot and resets its merge barrier. The default spec omits
the obsolete independent-save-copy slot. Future in-place mutation of private
snapshot projects needs model/code reconciliation. GUI/session/revision identity,
arbitrary Project behavior and complete history semantics are not proved here.

Each of these six production-only specs has two invariant mutants and an adjacent
Api module checking completion shape only. Their safety rules stay local; there
is no whole-program refinement claim. Weak fairness assumes returning actions;
terminal Done stutters with deadlock checking enabled. Baselines remain private.
The bounded graphs do not establish state-count reduction. History avoids one
real reset deepcopy; measured Python fixture allocation is not application RSS.

Four touched one-call boundaries need no new lifecycle model: camera_bundle
_number/parse_bundle reject overflow as CameraBundleError and require an integer
version; depth_exr.read_distances directly validates the single supported FLOAT Z
descriptor, terminator and sampling1 rather than iterating unsupported channel
shapes; crash_dumps validates declared stream extents before interpreting fields
while allowing valid external name RVAs; export_audit turns file-access OSError
into findings and ok=False while preserving programming errors. Independent binary
fixtures, valid outputs and intentional negatives own these contracts. The EXR
reader was additionally checked against a standalone actual C++ depth writer.
No valid-file format, game renderer, native POSIX or AE/USD application import
qualification follows from these parser/diagnostic tests. The GUI already caught
audit exceptions; structured audit findings primarily help CLI/support automation.

## Scene appearance checkboxes

`controller.near_player_opacity_fix` and `_restore_near_player_opacity`, called by
`editor_dispatch` and disconnect, use [SceneOpacity.tla](dolly/SceneOpacity.tla):
two fade values, enable success/failure, partial restoration, readback failure,
and two restore attempts. Originals survive failed restoration. Does not model
actual console timeouts, crash persistence or game rendering. The existing
Look rollback retains failed enable cleanup; no new game-read loop is added.
Glow flips Dolly's remembered hide choice; health-bar hiding snapshots even
already-hidden values, so a Hide click cannot enable externally hidden bars.
The other two checkboxes project controller choices through the final
reserved config byte; editor_view, wire and native draw functions own no new
persistent state. Actual-method tests cover both health-bar backends and wire
bytes; native tests cover decoding, dispatch, keyboard and playback guards.
Simplification: reuse the exact saved opacity dictionary as enabled state,
with no extra flag or UI draft cache. No prior state machine was removed.

## Next ten reviewed boundaries

| Component | Model | Scope |
| --- | --- | --- |
| `dolly/native_bridge.py`: NativeBridge.close | [BridgeClose.tla](dolly/BridgeClose.tla) | Local returning-operation safety and completion, with three guard mutants. `_close_media` and the forced diagnostic sample share one try, so a media fault skips the sample (FaultSkipsSample); release, heartbeat stop and unmap still run. See module comments for callers/bounds/exclusions. |
| `dolly/media_transport.py`: MediaTransport._ensure_media | [MediaAdmission.tla](dolly/MediaAdmission.tla) | Local returning-operation safety and completion, with two guard mutants; see module comments for callers/bounds/exclusions. |
| `dolly/editor_session.py`: poll | [AttachObservation.tla](dolly/AttachObservation.tla) | Local returning-operation safety and completion, with two guard mutants; see module comments for callers/bounds/exclusions. |
| `dolly/screenshot.py`: cleanup | [StillCleanup.tla](dolly/StillCleanup.tla) | Local returning-operation safety and completion, with two guard mutants; see module comments for callers/bounds/exclusions. |
| `dolly/player_layer.py`: cleanup_capture | [ScratchCompletion.tla](dolly/ScratchCompletion.tla) | Local returning-operation safety and completion, with two guard mutants; see module comments for callers/bounds/exclusions. |
| `dolly/ui/tween.py`: WheelScroller._time | [ScrollCommand.tla](dolly/ui/ScrollCommand.tla) | Local returning-operation safety and completion, with two guard mutants; see module comments for callers/bounds/exclusions. |

No state-reduction or whole-program refinement claim. Six private paired
models were specialized to production behavior, keeping baseline branches
private. Completion APIs describe only a returning local operation. Settings
numeric validation, mod entry classification, free-shot attach compilation and
selected-frame parsing are single-call computations; their caller state is
unchanged, with owner regressions instead of new lifecycle models.


## Third sweep: one-call numeric, parser and lookup boundaries

These changes introduce no state across calls, retries, ownership transitions
or concurrent protocols. Existing lifecycle models remain unchanged:

| Component | Changed scope | Why no new lifecycle model |
| --- | --- | --- |
| `screenshot.write_hero_stills` | Validate alpha and visible RGB before conversion | Pixel predicates within one conversion; PNG publication/cleanup ownership is unchanged. This does not make two PNG writes transactional. |
| `camera_bundle._close` | Reject nonfinite comparison intermediates | One finite-number predicate used by existing projection/view validation. |
| `video_export.resolve_ffmpeg`, `bundled_ffmpeg_path` | Contain filesystem inspection errors | One optional lookup; preserves fallback and changes no recorder state. |
| `native_effects.compile_attach` | Monotone cursor over validated sorted keys | Cursor lives only during one stable-project compile; independently decoded intervals and bounded work, not cross-call state or game FPS. |
| `depth_normals.reconstruct_normals` | Validate tolerance/pass options | Offline numeric predicates before reconstruction; no iteration cap or new cache. |
| `depth_exr.read_distances` | Reject header/table-aliasing scanline offsets | Bounds checking in the existing limited single-channel EXR parser. |

`test_numeric_boundaries.py` covers these contracts with real output bytes and
numeric results, an explicit linear-work budget, and controlled I/O refusals.
The six original implementations fail their corresponding regressions. No
state-count reduction, whole-program proof or live renderer qualification is
claimed by these tests. Existing models still run in the release gate.

## Capture-helper and bitmap boundaries

| Owner and caller | Maintained contract | Bounds and exclusions |
| --- | --- | --- |
| CaptureHotkey.start/stop; DollyApp._change_capture_listener | [HotkeyStart](dolly/HotkeyStart.tla), [API](dolly/HotkeyStartApi.tla) | Two serialized enable attempts; refused worker retirement, accepted-worker ownership through ready timeout and returning join. Input/focus, nonstandard post-start exceptions, worker hangs and concurrent callers excluded. |
| MovieWave.finish; ClipAudioCapture._finish_movie | [MovieEnvironment](dolly/MovieEnvironment.tla), [API](dolly/MovieEnvironmentApi.tla) | Two mapped-take conversions, either may fail. Compose existing runtime environment entry/restoration; assume returning context/process operations. Global import races, actual FFmpeg and PCM correctness excluded. |
| Win32Backend._surface; update via ScrollFade._want | [FadeSurface](dolly/ui/FadeSurface.tla), [API](dolly/ui/FadeSurfaceApi.tla) | One provisional DC/bitmap and checked selection before admission; returning successful deletion assumed. Crash/cleanup interruption, dict-update MemoryError and concurrent callers excluded. |

Default configs check local safety and refinement of a minimal completion-shape
interface. Terminal states deliberately have deadlock checking disabled; no
deadlock-freedom, real-I/O liveness, whole-program or state-reduction claim.
Seven model mutants remove specific refusal, environment or cleanup protections.

`test_capture_boundaries.py` adds seven owner regressions. Projection pixels,
matching VPK duplicate rejection, optional helper file lookup and fade clipping/
copy size are single-call predicates/computations with independent expected
outputs; they add no lifecycle state and need no additional lifecycle models.
Tests retain accepted shortcut workers and actual movie alignment/source cleanup
while simulating API refusals and external process results. Real Windows GDI
resource accounting, DLL-directory restoration and larger pixel-grid probes are
separate platform qualification evidence, not implied by portable source tests.

## Audio extraction and export preparation

These tool specs sit beside their implementation and join the normal model gate:

| Owner and caller | Spec / interface | Scope |
| --- | --- | --- |
| export_captured_audio._convert_asset; export via ClipAudioCapture.finish/_finish_movie | [AssetEnvironment](tools/AssetEnvironment.tla), [API](tools/AssetEnvironmentApi.tla) | Two returning child calls, either may refuse; compose existing runtime context restoration. External executable behavior, global imports and OS loader semantics excluded. |
| export_captured_audio.export; ClipAudioCapture finish paths | [AssetFailure](tools/AssetFailure.tla), [API](tools/AssetFailureApi.tla) | Two distinct assets; first conversion may fail and cleanup may refuse. Keep the primary error, continue attempts and preserve explicit partial reporting. No end-to-end reconstruction success inferred. |
| filter_captured_audio_window.filter_window; ClipAudioCapture.finish | [WindowCreate](tools/WindowCreate.tla), [API](tools/WindowCreateApi.tla) | Writer check/parse/open/write and a peer creating the output before atomic exclusive open. Failed writes may leave an owned partial. No complete publication, replacement-after-open, symlink or crash durability proof. |

Default configs check bounded safety and a minimal completion-shape refinement.
Terminal deadlock checking is disabled; returning operations and stated OS
primitives are assumed. No real-I/O liveness, whole-program or state-reduction
claim follows. Six mutants exercise the three new contracts.

Streamed CSV parsing, bounded WAV digesting, numerical stereo fitting, shared
encoder lookup and lazy arrival lookup are one-call computations with no new
cross-call state. They have actual-owner/output and allocation-budget tests,
not new lifecycle models. CSV rows remain materialized; marker searches remain
linear; a digest read bound is not a file-identity or disk-I/O guarantee.

Fitting rejects nonfinite reference samples and the source stereo channels it
consumes; extra source channels retain the previous ignored/truncated policy.
Zero-energy channels use zero gain. Entirely silent reference correlation/energy
metrics remain undefined under existing reporting; finite zero output alone
is not evidence of acoustic fidelity. Malformed/missing-asset end-to-end policy
is unchanged. Portable tests simulate child/permission boundaries; real Windows
lock/DLL-directory, owned-peer-process and larger comparisons are separate proof.

## Reviewed publication, snapshot and startup owners

| Owner and caller | Maintained model | Bounds and exclusions |
| --- | --- | --- |
| Controller._write_diagnostics_archive; export_diagnostics | [ArchiveCreate](dolly/ArchiveCreate.tla), [API](dolly/ArchiveCreateApi.tla) | One chosen ZIP and one peer creating it before exclusive open. Preserve the peer; a failed archive write may leave an owned partial. No ZIP transaction, crash or hostile path substitution claim. |
| Project.save; GUI Save/Save As | [SaveCleanup](dolly/SaveCleanup.tla), [API](dolly/SaveCleanupApi.tla) | One private stage, returning body success/error and ordinary unlink refusal. Preserve the primary result. Actual tests keep unexpected programming errors visible. The payload/write/replace body is abstract; no durability or external-writer proof. |
| ShotHistory.mark_saved; GUI after successful save | [SavedSnapshot](dolly/SavedSnapshot.tla), [API](dolly/SavedSnapshotApi.tla) | Four calls, three contents, immutable fresh snapshots and a mutable caller. Share only equal history content; unmatched saves remain detached. HistoryShare covers reset separately. Full undo/redo/merge/revision behavior stays in actual method checks. |
| ExportTimingMixin.suspend_export_timing/resume_export_timing; Controller.play | [TimingSwitch](dolly/TimingSwitch.tla), [API](dolly/TimingSwitchApi.tla) | Two transitions; commands may be applied or ignored; returning coherent host/wait reads. Publish the local flag only after both match. Retry and clear restoration are actual-owner tests. No concurrent cvar writer, game pacing or live readback qualification. |
| preload.game_file; preload/replay-camera/Follow monitors | [GameFileCache](dolly/GameFileCache.tla), [API](dolly/GameFileCacheApi.tla) | One cached generation, one read, two replacements retaining size/mtime, budget1 and representative sizes1/2. Distinct full path metadata identifies generations; hashes identify consumed bytes. Multi-entry accounting/warm hits are actual tests. No read-memory cap, hostile metadata forgery, identity reuse, parallel callers or module-load lock. |
| SequenceWriter.open; native arm_capture noexcept | [WriterAdmission](native/include/WriterAdmission.tla), [API](native/include/WriterAdmissionApi.tla) | Existing writer, two worker-start attempts, stream/handle admission, system_error refusal, returning successful close and retry. Native generated-header fault tests keep the real ownership and I/O code. No unrelated allocation failure, GPU, concurrent open/finish or weak-memory proof. push/push_blocking read opened_/closing_ unlocked; CaptureDrainOwnership orders this (pushes run only in admitted callbacks, begin_finish only after finish_close). Native player_scratch tests race a pinned push_blocking against the real gate close. Used without that gate, the class could accept a frame after closing. |

The six production-only specs run via `tools/check_tla.py`; the native header's
configuration is explicitly included. Ten invariant mutants protect their
preservation/verification/alias/admission/cache guards. Each model retains a
local completion-shape API and a returning-step fairness assumption; terminal
Done stutters. This is not complete caller refinement or real-I/O termination.
Baseline comparisons and deliberately broken source experiments remain private.

Recovery-journal JSON and KeyValues recursion conversion change one-call error
boundaries, with no new lifecycle state or parser depth policy. Their maintained
owner regressions check independent restoration and discovery continuation.
No extra standalone lifecycle spec is justified for those conversions.

The snapshot simplification removes one redundant deep copy on matching saves;
unmatched saves retain the copy. No application-wide state-count, memory or FPS
improvement is inferred. The other changes strengthen failure handling rather
than claim equivalence to their failing predecessors. Actual build/source tests
do not establish live game timing, native rendering or packaged-release behavior.

## Reviewed completion boundaries

| Owner and caller | Spec / interface | Scope |
| --- | --- | --- |
| ReplayEventReader._read, worker from snapshot; editor_publication.configure | [ReaderTerminal](dolly/ReaderTerminal.tla), [API](dolly/ReaderTerminalApi.tla) | One current identity; success, ValueError or RecursionError; decode and terminal publication are separate. ReaderStart continues to cover admission. Helper I/O, replacement identity, arbitrary exceptions and crashes are excluded; real-parser owner tests cover valid/malformed bytes and stale-result rejection. |
| MediaTransport._finish_media_and_unmap; NativeBridge.close via _close_media | [MediaFinalize](dolly/MediaFinalize.tla), [API](dolly/MediaFinalizeApi.tla), [MediaCloseApi](dolly/MediaCloseApi.tla) | Active or pending video plus source audio and ReShade; independent stop refusals. Snapshot pending intent before audio changes command identity, attempt remaining cleanup before unmap. BridgeClose still covers outer teardown. Status read and mapping close succeed; real acknowledgements, wait duration, heartbeat fallback, GPU and process crashes are excluded. |

Both production-only configs check safety, weakly fair returning-operation
completion and a minimal completion-shape refinement. Terminal Done stutters;
deadlock checking stays enabled. Four invariant mutants restore missed terminal
publication, lost pending intent or skipped independent cleanup. This is neither
whole-program refinement nor a measured state reduction. Private baseline
comparisons remain in analysis. Three compact owner tests preserve the code
witnesses without restoring a broad retired test matrix.

graphics_profiles.load_library only converts a one-call bounded JSON parse error
into the existing LaunchError boundary; it needs no additional lifecycle model.
Tests preserve exact malformed bytes and normal selection. No default reset,
GUI startup, live media finalization or packaged-output qualification is inferred.

## Video completeness

`native/src/VideoCompleteness.tla` models the final producer-quiescence, late GPU loss, fixed-step timeout and publication boundary in `dolly_video_win.cpp`. Four mode combinations, one pending frame and one cancellation; three guard mutants. FFmpeg and fixed-step takes cannot publish successfully after counted loss; fixed-step queue timeout stops instead of dropping. Ordinary real-time Media Foundation retains timestamped partial capture semantics. Does not establish game-clock accuracy, GPU pixels, throughput or whole-program correctness. Simplification keeps one shared terminal check across both writers, with no new runtime state.

Stop handshake and cancel decision (2026-11-12): one looping producer meets the encoder's `quiesce_producers` barrier. An explicit store-buffer entry stands for the encoder's `ready=false` store, so a release/acquire handshake can let a producer see `ready` after the encoder observed no producers and publish a frame past the drain and `gpu_pending` exchange (NoUncountedFrame). All four handshake operations are now seq_cst; every barrier, including the post-catch one, is kept. Finalization takes one cancel snapshot (`decide_cancel`, which applies a deferred stop once) after the final barrier; termination, drop accounting, the incomplete-take check, depth finish/discard, colour delete, sidecars and state follow it (OutcomeAgrees). Since 2026-11-22 the colour file is written under `<stem>.partial<ext>` and renamed to its final name, without replacing anything, only after a completed decision; a game crash mid-take therefore never leaves a cut-short file under the final name, and a rename refused because the final name appeared meanwhile keeps the `.partial` file and reports a failure, so a final-name output still exists only for a completed take. A cancel after the decision completes the take; the previous re-reads could report cancelled while keeping the MP4, or delete colour while keeping depth (reproduced privately on one injected schedule). Seven mutants, 552 states with a larger scope than the earlier 72-state model, so the counts are not comparable. The store-buffer abstraction covers x86-TSO store-to-load reordering only, not the C++ memory model. Capture failures (2026-11-14): capture now reads the backbuffer only inside the producer gate, after the ready check, so a GetBuffer loss or resolution/swapchain change is counted before the decision or not observed at all once admission has closed; startup configuration (before any output exists) stays outside the gate. CaptureFault models it; a mutant enabling it outside the gate breaks OutcomeAgrees. Before the fix, a late backbuffer loss left a kept MP4 reported as failed and destroyed a complete camera-only trace; `video_late_fault_smoke` reproduces both through a generated test copy that calls `capture()` with a lost swapchain right after each worker's decision, and passes with the fix.

## Startup refusal and configuration compensation

| Owner and callers | Spec / API | Scope |
| --- | --- | --- |
| ConsoleClient.connect; Controller.connect | [ConsoleStart](dolly/ConsoleStart.tla), [API](dolly/ConsoleStartApi.tla) | One connected socket, refused Thread.start and clear-before-close. No accepted worker, concurrent close or socket-close failure; actual socket/reader retry stays in owner tests. |
| Controller.play_pov; finish_pov_recording via _halt, plus play native/console startup | [PlaybackStart](dolly/PlaybackStart.tla), [API](dolly/PlaybackStartApi.tla) | POV refused worker must retire before join/release; normal release returns. Actual owner tests cover all three startup sites and accepted retry. Readiness, renderer, restoration failures and concurrent callers excluded. |
| file_ops._atomic_write; launcher, editing-session and graphics-profile writes | [ConfigMode](dolly/ConfigMode.tla), [API](dolly/ConfigModeApi.tla) | Initial Windows permission refusal, retry success/failure and compensating-chmod refusal. Fixed destination identity, completed temporary bytes and returning calls assumed; preserve primary error even when original mode cannot be restored. No namespace race, ACL, crash or directory-durability guarantee. |

Production-only configs check finite safety, weakly fair returning completion
and minimal completion-shape refinement, with terminal stuttering and deadlock
checking enabled. Six invariant mutants remove the named protections. These
are not whole-caller refinement, real-I/O liveness or measured state reductions.
Private before comparisons remain outside the maintained models.

export_audit._audit_decoded and _load change only one-call reporting/parsing:
invalid color counts become findings; actual reads stay bounded and recursion
becomes unreadable input. No new lifecycle model is needed. The five compact
owner tests check exact files, cleanup/retry and independently known metadata.
No actual decoder, packaged GUI, native DLL, recording or game proof is inferred.

## Player draw proof retirement

`native/src/DrawProof.tla` models two proof slots and four draws joining GPU verification/poll return with redirect completion before event/slot reuse. Three mutants remove each completion requirement. Failure remains pinned for outer cleanup; there is no renderer liveness or whole-program refinement claim. The explicit mismatch predicate is defensive redundancy: successful verification and redirect imply no mismatch in this projection. Native actual-owner/WARP tests exercise real event retention, snapshot comparison and reuse; image pixels and game coverage remain separate. No ownership-state reduction is claimed; the change shortens successful proof lifetime while preserving the image.

### Players failure drain and reporting

`native/src/CaptureFailure.tla` covers one failed prepared image, image/proof
readbacks, an admitted callback and writer flush. Returning GPU work retires
failure without demanding a successful write; callbacks and readbacks still
prevent normal close. Five removed-guard mutants fail. The no-progress watchdog
is outside this finite returning-work model. `dolly/PlayerFailure.tla` covers owned
telemetry, prompt failure, retained request/reservation without acknowledgement,
and failure after cleanup (three mutants). PlayersRecovery/PlayersRestoreRetry
retain identity/restoration obligations. GUI uses its existing recovery worker.
Simplification: reuse normal drain and recovery instead of a forced-close path;
no second lifecycle or state-count reduction/whole-program liveness claim.

Live failure follow-up: terminal pacing publication bypasses the 250ms progress throttle, because no later tick republishes after capture closes. The actual-owner test verifies a real pacing file transitions from progress/error0 to terminal/error1 immediately; the old throttle fails it. CaptureFailure models terminal visibility with an additional required-publication mutant.

## Reviewed runtime ownership and metadata

CameraOwnership beside shot_commands models isolation of a returned mutable key; MediaDetach beside dolly_media_win models audio retirement after existing video grace; EncoderUnwind beside player_layer models refused monitor admission and locked-partial cleanup preserving the primary failure. Each has a minimal active/done caller API, production safety config and load-bearing mutants. These bounded contracts allow terminal stuttering and retain deadlock checks. They assume returning cleanup; no real-I/O liveness, whole-program refinement, GPU/output quality or state-count reduction is claimed. Parent ProcessJob fallback remains separate.

MediaDetach was rewritten on 2026-11-12 to follow `media_worker_tick` as it runs: `video_active()` is re-read every tick, reconnect during grace resets the grace clock, an ended take detaches at once, the unnamed-session exit skips grace, the bridge catch path cleans up, and `video::stop(false)` is only a request finalized by `video::shutdown`'s join. Time is abstracted to unset/fresh/old (270 states, previously 8 with a frozen video flag). Eight mutants. The catch path's audio stop and the expiry `disconnected_since` reset are defensive: removing either survives, so they are not counted as guards. Native media_disconnect tests drive the real tick with reconnect, mid-grace completion, finalizing-after-expiry, unnamed and catch-path cases. No encoder liveness, heartbeat timing or weak-memory claim.

reference_frame_count, definitions.decode and VideoExport._audit_take change synchronous parsing/exception boundaries; actual reader/launcher/finalizer probes cover them without inventing lifecycle state. The Players reader now accepts current per-frame audio metadata up to40MiB with an actual bounded UTF8 read. The optional audit's independent1MiB limit remains unchanged.

## Scope reconciliation after the reviewed runtime batches

AtomicMode owns per-file staging/publication and ordinary cleanup safety;
ConfigMode separately covers failed read-only retry compensation. AtomicMode's
failed-path permission states do not by themselves prove original-mode restoration.
CleanupResult's modeled finally block is unchanged by that body compensation.
SocketSetup ends at provisional socket transfer; ConsoleStart covers subsequent
reader-start refusal. PlayersRecovery preserves request identity/ack-before-restore;
PlayerFailure separately covers terminal result/error/request retention, with
CaptureFailure owning the native drain. A later edit to a shared source file is
not by itself semantic model drift, and these bounded slices are not a composed
whole-program proof.

## Capture completion and layer/queue composition

| Component and callers | Spec | Contract and bounds |
| --- | --- | --- |
| MovieWave.cancel via ClipAudioCapture.cancel and GUI stop/discard/recovery | [MovieCancel](dolly/MovieCancel.tla), [API](dolly/MovieCancelApi.tla) | One pinned controller/root, one WAV, lost acknowledgement then one acknowledged retry, peer B and repeated cancel. Keep unconfirmed files and retire global-stop authority after acknowledgement. Returning console/cleanup assumed. Not whole-GUI recovery, active-generation proof, real PCM or I/O liveness. |
| DollyApp._advance_layer_pipeline -> LayerPipeline.advance -> DollyApp._submit -> OperationQueue.submit | [LayerQueueAdmission](dolly/ui/LayerQueueAdmission.tla), [API](dolly/ui/LayerQueueAdmissionApi.tla) | Four branch kinds, two request identities, explicit refusal, pre-enqueue notification failure, accepted or ambiguous publication and one retry. UI serialized; busy=false confirms no admission. Keep intent only after confirmed refusal, never replay accepted/uncertain work. Direct callback mutation, close races, audit side effects, worker output and I/O liveness excluded. |

LayerAdmission retains its explicit-False contract; Admission retains the queue's
pre-enqueue reservation/reentrancy contract. LayerQueueAdmission checks the missing
caller/queue failure boundary, including conservative ambiguous publication. It is
a bounded composition projection, not a complete formal composition of the GUI.
Both new production specs check a minimal active/done interface and safety mutants;
the interface does not claim complete caller behavior. Terminal stuttering and
deadlock checks remain. Matched private baseline/candidate comparisons show no
reachable-state reduction (MovieCancel six states; LayerQueueAdmission 160).
Rollback is centralized without adding persistent runtime flags.

No independent lifecycle model is added for _movie_sample_windows' actual binary
read bound/typed recursion containment, VideoExport._encode_depth_preview's optional
result lookup, or DollyApp._finish_player_capture's two error-reporting writes:
these are synchronous validation/exception boundaries. Their enclosing lifecycles
remain covered only by existing partial scopes. test_capture_completion exercises
the actual owners with known sample intervals, retained WAV/peer bytes, successful
and failed optional completion, strict scratch admission, preserved primary error/
cancel outcome and real queue worker retries. It does not establish game/encoder
or full application correctness. All new files enter the explicit source manifest.


## Audio work retirement and reused voice-window evidence

| Component / callers | Spec | Contract and bounds |
| --- | --- | --- |
| ClipAudioCapture._cleanup_work via finish/_finish_movie/cancel, GUI stop worker | [AudioWorkRetirement](dolly/AudioWorkRetirement.tla), [API](dolly/AudioWorkRetirementApi.tla) | Three paths, primary completion/stop failure already established, locked/unlocked owned temporary work, returning cleanup. Preserve primary outcome; retain and log denied cleanup. Does not prove mux/stop authority, GUI retry, namespace races, crash durability or I/O liveness. |
| filter_window via ClipAudioCapture.finish before export_captured_audio.export | [VoiceWindowReuse](tools/VoiceWindowReuse.tla), [API](tools/VoiceWindowReuseApi.tla) | One reused (slot,id), two complete nonoverlapping lifetimes, ordered integer endpoints 0..6, reference window (2,4). Select if any lifetime overlaps; exclude keys with no overlap. Missing/orphan stops, equal timestamps, multiple keys and publication are outside this model. Owner tests retain conservative incomplete observations and original row order. |

Both production models check a minimal active/done interface and safety mutants.
Terminal stuttering and deadlock checks remain; neither is a full-caller or
whole-program refinement. Private matched baseline/candidate graphs have identical
counts (12 /105 distinct states respectively); no state-count reduction claimed.
Audio cleanup is centralized without new persistent flags. Voice filtering replaces
independent last-start/last-stop snapshots with active starts and monotone selection.
All rows for selected keys remain, preserving downstream pairing/partial evidence.

panorama_assets.list_vpk_entries's preload-only resource admission is a stateless
validation fix; no lifecycle model is useful. The actual CRC reader and DOF presence
adapter are tested over an owned synthetic VPK, without claiming compiled material
validity or installed-game/GPU proof. test_audio_inventory adds three owning contracts;
all new files enter the source manifest and formal gate. Native/package and real
audio/encoder qualification remain separate from these source tests.

## Recorder uncertainty and updater cleanup

| Owner and callers | Adjacent scope | Contract and bounds |
| --- | --- | --- |
| VideoExport.stop finally; GUI _stop_video_recording and other owner Stop calls | [VideoStopOwnership](dolly/VideoStopOwnership.tla), [API](dolly/VideoStopOwnershipApi.tla) | One admitted ordinary take, recording/finalizing, command error/deadline, optional POV, terminal retry. Keep timing/scale/POV until terminal. Cached active status is coherent; transport uncertainty is separately projected below. Players, start admission, concurrent owner replacement and full GUI recovery are excluded. |
| VideoExport.status; polling/start/stop callers | [RecorderReadUncertainty](dolly/RecorderReadUncertainty.tla), [API](dolly/RecorderReadUncertaintyApi.tla) | One cached active take, invalid status packet, process observation alive/unknown/exited, later valid terminal and restoration. Unknown observation retains reservation and runtime settings; known exit remains failed. No actual engine/GPU/process-identity proof. |
| update_worker._workspace_finished via cleanup_workspaces, release_launcher.main | [WorkspaceEligibility](dolly/WorkspaceEligibility.tla), [API](dolly/WorkspaceEligibilityApi.tla) | One existing journal/backup, five journal observations, pending and keep booleans; only complete/rolled_back authorizes journal-based cleanup. WorkspaceCleanup keeps the writer-lock interleaving contract. This scope assumes the caller holds that lock and metadata stays stable. No-journal result/age policy, dishonest terminal record, external writer and path attacks excluded. |

These three production-only models check safety and a minimal call-completion
projection with terminal stuttering and deadlock checks enabled. They do not add
whole-program refinement or temporal I/O liveness. The recorder observation and
cleanup specs share an interpretation of native activity and settings ownership;
they are bounded separate projections, not a mechanically composed GUI theorem.
The private before/after comparisons had identical state counts (32 Stop,15 read,
100 eligibility); these fixes remove unsafe transitions, not a measured state
space reduction. Private baseline specs remain research artifacts, not exports.

ManifestScan now also represents recursive manifest JSON as a typed ValueError
that staged_payload skips, preserving later valid cache discovery. The actual
8MiB+1 binary read budget/UTF8 conversion is a synchronous reader contract, checked
by test_recorder_updater; it introduces no separate lifecycle state. Existing
schema, owned-path, approved-version/digest and payload verification remain.

update_worker.atomic_json and replace_file now contain OSError only from final
owned temporary unlink. A real Win32 deny-delete lock plus controlled fsync fault
checks primary exception identity and exact old target bytes; ordinary writes
still flush/fsync/replace and leave no temporary. No additional state model is
needed for this synchronous exception boundary. AtomicCopy's successful-copy/crash
projection remains unchanged and explicitly excludes these diagnostic faults.
No machine power-loss or persistent-failure durability proof follows from fsync.

test_recorder_updater adds five owning contracts with controlled GUI submit/native
packets, actual decoder/transport, actual filesystem and installation byte locks.
Existing child-process update/recovery/handoff checks now import integrated source.
They simulate packaged process identity/editor launch; native/package/output and
previous-release updater qualification remain separate release obligations.


## Shot snapshots, definitions publication and take-audit evidence

| Owner and callers | Adjacent scope | Contract and bounds |
| --- | --- | --- |
| Project.load_versioned/from_dict and DollyApp.open; Project.load retains the Project-only API | [ProjectOpenSnapshot](dolly/ProjectOpenSnapshot.tla), [API](dolly/ProjectOpenSnapshotApi.tla) | One strict bounded accepted file, current/legacy source version and one replacement before the migration notice. Notice uses the accepted snapshot; no second read. Parsing during concurrent writes, modal admission and full GUI/history lifetime excluded. |
| definitions.current/adopt/reset; launcher game_pins and UpdateUI background refresh | [DefinitionsFirstRead](dolly/DefinitionsFirstRead.tla), [API](dolly/DefinitionsFirstReadApi.tla) | One first cache read and one concurrent lookup, refresh or withdrawal. Local read/decode/publication and adopt share the real Python lock; no provisional empty lookup or stale read overwrites newer adoption. One old/new/empty document. Reset races, multiple refreshes, failures and mutable returned dictionaries excluded; sequential reset/empty-adoption/fallback are owner tests. |

Production definitions state has no _ACTIVE_LOADED flag: None means not loaded,
EMPTY means a known empty/withdrawn document. The model removes that former
bookkeeping variable too. The private unsafe baseline had36states and candidate17
under the same bounded actors; hardening excludes unsafe observations, so this is
not behavioral equivalence or a whole-program state-reduction percentage. The
production scope keeps17states. Shot snapshot stays10states while deleting the
duplicate file read/parse. Both scopes check safety and minimal call-completion API
projection, allow explicit terminal stutter and retain deadlock checks. They do not
prove returning I/O, temporal liveness or mechanical whole-program composition.
Definitions refresh fetch/decode happens outside the lock; only bounded local cache
load and in-memory publication serialize. Atomic disk cache ordering across multiple
refreshes, compatibility/profile validity and native forwarding remain other owners.

camera_bundle.load_bundle is a synchronous immutable-data reader, not a retained
lifecycle owner. Actual byte admission replaces stat-only bounds; recursion is
normalized into CameraBundleError so export_audit can report and continue. No new
state model is needed: actual bounded-reader, malformed-byte, caller/CLI and later-
layer probes preserve the validation/error contract. Camera schema and completeness
checks remain unchanged. The permanent fixture checks the real128MiB+1 request and
scales the boundary payload to4KiB; separate matching-runtime discovery exercised
the actual128MiB+1 growing stream. No unbounded-RSS or snapshot-during-write proof.

export_audit._audit_sidecar is likewise a synchronous validation result with no
retained owner/retry state: success now requires a nonempty video declaration and
an existing nonempty referenced file. This is presence evidence, not media decoding,
frame count, timing, color or native-output certification. Missing/invalid/blank/
missing-file/empty-file and positive cases use unchanged owned bytes. OSError stays
a finding; unexpected programming errors remain visible. Decoded-audit and camera
completeness remain independent checks. No new lifecycle model is warranted.

test_shot_definitions_audit adds four owner contracts and preserves all existing
tests. The existing reviewed-runtime definitions fixture only stops saving/restoring
the deleted private flag; all its assertions remain. The new concurrency cases use
actual threads, bounded cache decoder and refresh disk writes with controlled fetch;
GUI cases use actual loader/history/guard with controlled picker/UI callbacks.
These source checks do not qualify network, packaged GUI, game compatibility or
render/encoder output. New files enter the explicit export list and formal gate.

## Inspection and optional metadata boundaries

ManifestScan now includes recursive verified.json completion-marker decoding,
rather than starting after that read. updater.staged_payload, called by
download_update, reads at most64KiB+1 and skips oversized/recursive markers.
Approved identity, first matching workspace, miss and completion/API properties
remain; a sixth mutant removes marker-recursion containment. The finite scope
has two workspaces,298distinctstates and assumes returning validation calls with
weakly fair scan progress. It does not prove real-I/O liveness, payload integrity,
crash recovery or safety against concurrent namespace replacement. Byte limits
are actual-reader contracts, not lifecycle state. Failing mutant prefixes do not
establish a reachable-state reduction.

The other changes have no new persistent lifecycle or ownership protocol:

| Owner/callers | Direct contract and reason no additional lifecycle model |
| --- | --- |
| mod_policy.classify_mount/split_mounts; launcher mount preparation | Hard inspection failures propagate through the existing synchronous scan; the complete VPK tree is validated before mixed-content allowance. Non-asset `replays` folders are ignored without inspecting their targets or treating them as skin evidence. Valid mixed skin/UI packs and explicit override remain. This does not recursively verify every asset or eliminate filesystem races. |
| crash_dumps.analyse; Controller crash suffix/diagnostics | Actual64MiB+1 read cap precedes decoding. No state persists between calls; real growth-after-stat and literal default-read probes own the proof. |
| bootstrap.launch_gui/main; source batch launcher | After Popen succeeds, only the informational PID log write is best effort. Pre-admission errors and existing child/handle lifetime remain. A real harmless child fixture validates this return/error boundary; actual GUI and packaged launcher are separate. |
| ui.art._verified_manifest/load; GUI/sidebar | Existing256KiB cap applies to the actual read and recursive JSON becomes a validation error. Existing None/flat-colour fallback and root cache retain their meaning; no new fallback state. File verification/image rendering remain independent. |

test_metadata_boundaries adds five owner regressions, with real VPK metadata,
owned junctions/files and a real harmless child inheriting the startup log.
Original-code negatives establish that each regression detects its intended
failure. Art tests construct no Tk images/windows; the bootstrap GUI request is
captured and substituted. Native engine, output, full GUI, abrupt death, power
loss and whole-program composition remain outside this source proof.

## Popup selection and synchronous authoring/audit boundaries

`ui/PopupSelection.tla` sits beside `ui/dropdown_popup.py`. Its Open state is
the values/row snapshot in Popup.__init__; Refresh abstracts changes from
DollyApp._attach_roster_changed or disablement before Popup._choose. Choose
checks the captured list and enabled state synchronously before applying the
row. Two rows, four distinct live lists (original/reordered/replaced/empty),
and enabled/disabled controls retain wrong-row and disabled-admission failures.
The cget/instate/current boundary has no event-loop wait; this does not model
arbitrary reentrant application traces, identical-label ABA or changes after
the queued selection event. Other combobox users share the admission guard;
their application callbacks, focus/grab, pixels and widget destruction are not
modeled. The two mutants remove each recheck and violate VisibleChoice or
EnabledChoice. PopupSelectionApi checks a minimal returning-call refinement;
weakly fair returning handlers are assumed, not real GUI/I/O liveness.
Intentional Done stuttering remains enabled, with normal deadlock checking.
The finite graph has 34 reachable states; adding guards is hardening, with no
state-space reduction or full-program equivalence claim.

The remaining changes are synchronous transforms without a new interleaving
protocol. `Project.retime`, called by the replay-rate resolution UI, scales
source_blend with key times, validates temporary keys/tracks before publication
and preserves the existing ten-second native limit. Attach smoothing uses
rendered dt and stays unchanged. `shot_commands.delete_camera`, called by the
desktop/native delete adapters, evaluates original cvars at the new start before
rebasing effect tracks. General smooth tracks preserve the cut value, not all
later derivatives after earlier keys are removed. `export_audit.audit_take`,
called by the offline CLI, VideoExport finishing and layered GUI completion,
compares known positive color/depth frame counts across available metadata and
decoded evidence. It reads/reports only; completed recording status and frame
counts remain intact. Missing historical optional evidence stays optional,
and World/Players counts are outside the paired color/depth comparison.

`test_authoring_audit_boundaries` owns four compact regressions: actual Tk plus
roster refresh, scalar/vector cut values, retimed native attach packet durations
and atomic rejection, and read-only paired audits through the real finishing
caller. Before-code negatives establish each test detects the reported defect.
Codec/frame order, actual C++ arrival weights and relevant native test targets
are separate preflight evidence; native/package/live qualification remains with
those boundaries. No numeric-transform toy model or whole-program claim is used.

The native Follow anchor session predicate also admits validated game-owned POV
Hold, Play and HoldCurrent commands. This changes no command transitions, stored
state, ownership protocol or frame math; no independent lifecycle model is added
for the stateless mode/flag/path predicate. The actual native session regression
checks every admitted POV mode and lease, replay/seeking, inactive Follow, worker
fault, override, manual/path and camera-writing exclusions. Existing exact
caller/target/cvar gates and private descriptor-copy limits remain unchanged.
These source checks do not certify game frames; bounded POV exports qualify
that separately. No whole-program or state-reduction claim follows.


## Camera, capture and bridge ownership joins

FORMAL_COVERAGE.md/JSON in docs/internal account for all309implementation/tool
units with explicit partial/open obligations. Draft80scopes/94configs do not
constitute a whole-program tree or proof. A named owner may have unmodeled paths.

PreparedShot/PreparedShotApi join Controller's single-use prepared session/replay/
tick/paused identity with ordinary recorder readiness. Identity is fixed under
the operation lock. Players marker admission, later failure and real clocks/I/O
are excluded. ReleaseJoin follows NativeBridge release/wait through source-mapped
native effect restoration and controller lease retirement. It covers old faults,
current refusal and one retry; callback timing/memory ordering are excluded.
Release accepts only Stopped, the state that follows effect restoration. The
model adds an environment Probe carrying this release's ack without restoration
(unreachable while native never clears gCommand); it times out with the lease
retained, and accepting it breaks NoUnrestoredWriter.

CameraSessionJoin refines CameraRetirementApi's quiet-old-worker and release-
evidence contract. _halt's timed join can refuse; a later caller cannot retire
that worker early. Two generations/one retry/fixed process presence are bounded.
It excludes self-halt, native_hold/manual transitions and arbitrary caller races.
CaptureRestoreJoin refines CaptureRestoreApi: native capture acknowledgement,
same session/replay/request and console readiness precede capture retirement.
Three returning console attempts may refuse and retain originals. Context is
fixed after final validation; GPU drain and late replacement races are excluded.

HeartbeatUnmap covers an already-admitted beat outlasting close's timed join.
The independent heartbeat lifetime mutex excludes store/unmap overlap without
queuing behind the command lock. Close may wait beyond its timed join for an
in-flight store; no real-time lock-return guarantee is proved. This is hardening,
not equivalence or reachable-state reduction. NativeSnapshotClose beside bridge
models shared command snapshots and resident native mapping/hook across desktop
close. The engine's SetUpView threading is not established, so the model runs
two callback threads for the verified main view. After the caller/vtable filter
a gMainViewBusy CAS (acquire; release on exit) admits one callback to the
function statics, gEffects, gRenderAttach and command acknowledgement; an
overlapping main view is skipped and counted internally (gMainViewOverlaps, not
exported). ExclusiveStatics and NoWriteAfterSuccessfulRelease hold and
ReleaseAcknowledged is required under weak fairness. Without admission,
ExclusiveStatics breaks, and with that rule waived a stale camera write lands
after Release is acknowledged. bridge_smoke reproduces that interleaving through
the real on_view by pausing a synthetic engine accessor. Non-main views and the
thread_local reentry guard stay before the filter; the experimental prop probe
(prop_runtime::tick) runs only on the admitted main view, as its header requires,
and bridge_smoke shows a non-main or overlapping view leaves its request queued. Engine
threading, sequence wrap, C++ memory-model legality and hook unload are not proved.

StatusSnapshot checks correlated command/state fields under one odd/body/even
native write. Stable/even observations reject torn status; a single read may be
refused. status() raises NativeStatusBusy after its bounded rereads and _wait
polls again until its deadline, so with writer and reader fairness a finished
publication is accepted unless the deadline fires (AcceptsBeforeDeadline). Other
status errors still end the wait and are not modeled. No weak-memory legality, multiple-writer ordering or byte/
clock-duration guarantee is claimed. Existing real native/platform tests remain
necessary at their boundaries. Normal deadlock checks and intentional terminal
stuttering are retained. Abstract fairness assumes returning operations.

test_camera_session_contracts binds admission, acknowledgement, retirement and
capture restoration to actual Python owners using simulated game/bridge and
owned files. test_bridge_lifetime adds an owned real-mmap/thread teardown race,
heartbeat progress while the command lock is held, and torn-status command wait.
Native callback fields/engine layouts/pixels are not exercised by those Python
keepers. Integration evidence and remaining limits must accompany source/model
changes; hashes detect drift, not semantic synchronization.

CameraSessionJoin-success additionally requires a successful live-process join
and acknowledgement environment and checks eventual new-generation completion.
It prevents safety-only verification from silently excluding that required
success path; general refusal/retry remains in the default configuration.

## Game exit during native flight waits (GameExitClose)

`dolly/GameExitClose.tla` is the first L05 process model. NativeBridge.start_flight
holds `_operations` while it waits for editor input and then for the Armed
acknowledgment, each up to 8 s. The dolly-game-exit watcher and a user quit both
reach Session.close and then NativeBridge.close, which needs `_operations`.
Before 2026-11-14 neither wait looked at the process, so close after a game exit
could sit up to 16 s behind the flight. launch() now binds the bridge with the
process's poll(), and both waits check it after each status read: an
acknowledgment already visible still wins, otherwise the wait raises on its next
poll and start_flight unwinds. ExitLatency (no timeout poll after the exit),
CloseOnce, NoFlightAfterClose, ExitCloses and QuitCloses hold for N = 3 polls;
five mutants (either wait ignoring the exit, a flight on a closed bridge, a
repeated close body, a watcher that drops its close) fail. One poll is an atomic
read/check/sleep, so the real cost of an exit is at most one poll interval.
Controller._op_lock, GUI recovery, Session.close's configuration restore and its
double-run idempotence, and console reconnect are not modeled.

## Game install transaction (GameinfoTransaction)

`dolly/GameinfoTransaction.tla` covers Dolly's gameinfo.gi and overlay across
processes. Launch backs up the original, writes Dolly's base gameinfo (only
mod mounts carried; the user's ConVars and other edits never reach the
session) and creates the overlay. The game reads the file once while loading.
The original goes back after the unlocker initializes or as Dolly closes; the
overlay stays while the game runs. Cleanup (restore, then overlay removal)
runs in Dolly's exit watcher, in the detached helper, and, since 2026-11-14,
when Dolly opens again (recover_at_startup, skipped while any Deadlock runs).
The helper now starts with the game instead of only when Dolly closes. It
holds the game's and Dolly's process handles and acts once the game has
exited and that Dolly is gone, so a Dolly that crashes or is killed (even
before the unlocker initialized) is cleaned up at game exit without waiting
for the next open; while Dolly is alive its own watcher cleans up and the
helper stands by. A lost helper (failed start, kill, power loss) is covered
by recovery when Dolly opens. An
outside change (mod manager, Steam verify) becomes a conflict that is never
overwritten; Dolly now asks the user to put the original back or keep the
current file (refused if it still mounts Dolly's overlay) instead of blocking
every launch. Invariants NeverOverwriteEdit, RunningGameKeepsPlugin,
NoDanglingMount, RestoredStandalone; properties ExitCleansUp (no reopen
needed while the helper survives) and ReopenCleansUp. Seven mutants: an
overwriting restore, a helper or recovery that cleans while a game runs, no
helper started with the game, a helper that ignores a crashed Dolly, no
recovery on reopen, keeping a file that still mounts the overlay. A
real-process test (test_p05) drives the helper against a stand-in Dolly and
game. One session; atomic steps, so the two-cleaner race the helper avoids by
deferring to a live Dolly is not modeled; PID reuse and file-system failures
are not modeled.

Mods (2026-11-14): Deadlock's own pak01 stores audio under `sounds/` and
character animation under `animgraphs/`; both are now content roots, so
sound-only and animation mods load. Particle, post-processing, shader and
non-model material packs stay out. A user `autoexec.cfg` in the game folder is
shadowed by Dolly's overlay copy, which comes first in the search order.

Mod managers (checked against their sources, 2026-11-14): Grimoire mounts
`citadel/grimoire`, `citadel/addons`, overflow `citadel/addonsN` and
`citadel/deadworks_addons/vpks`; Deadlock Mod Manager mounts
`citadel/addons[N][/<profile>]` and keeps the Deadworks launcher's
`citadel/deadworks_mods`. All are carried, as is any other mod folder below
`citadel/` (Hyperline, hand-made folders) that passes the same content check.
A folder of unpacked compiled files directly below a mount (for example
`postprocessing/*.vpost_c`) is treated as the asset folder it is and refused
like its packed form, not looked into as a mod-manager container. Only packs at a mount root are
inspected, since the game loads nothing else there: Grimoire's
`citadel/addons/.disabled` and DMM's other profile folders no longer affect
the decision.

Boundaries (2026-11-14, tested in tests/test_recovery_updater_boundaries.py, not modeled): the game writes
`session-files/cache_<id>.soc` and an empty `cvar_unlocker/save` into every session folder, which kept
each folder forever; both are now removed as session output. An unfinished session stays recoverable
after the Dolly folder is moved or renamed. The exit watcher starts before the helper and a log failure
cannot skip it. A non-UTF-8 gameinfo.gi is a clear launch error. An unusable unfinished-update record
no longer blocks every start when the installed files verify. Failed downloads remove their workspace.
Settings that could not be read are copied aside before a save replaces them. A close-time failure still
asks about unsaved work, and background results follow the one-dialog rule.

## Closing Dolly (CloseFlow)

`dolly/CloseFlow.tla` follows DollyApp._on_close, _finish_close and
_close_after_failure, with the update restart as a second entry. Invariant
NoSilentLoss: Dolly never exits over an unsaved shot the user did not agree to
discard. Properties CloseEnds (once agreed, Dolly exits even if every close
fails) and CloseSettles. Four mutants: closing after a failed Stop without
asking (the 0.7.41 fix), retrying a failing close forever (fixed 2026-11-14:
a pending gameinfo conflict made controller.close fail on every attempt and
Dolly looped), an update restart that does not ask, and a close that skips
an unasked question.

2026-11-23: While the save question is open the poll keeps running and can start
one other operation (the closed-game cleanup), which may fail. Only the close's
own steps (CLOSE_STEPS) finish a close after a failure; other failures report as
usual. A close submit refused because that work is running waits for it
(_retry_close), and controller.close never runs beside it. Invariants:
CancelNeverDestroys, AtMostOneDiscardPrompt, DestroyImpliesCloseRanOrFailed,
CloseRunsAlone. Bounds: one other operation per behavior; Stop and close
outcomes fixed per behavior; 596 states.

UpdateRollback (2026-11-14) adds path kinds: configs fileToDir and dirToFile
cover a release that turns a file into a folder or back. install and rollback
now remove before they write and prune emptied folders; mutants cover
name-order rollback, write-before-remove install and a missing prune.
LauncherHandoff adds the unusable-record branch: HalfInstalledKeepsRecord and
OpensOverIntactInstall, with two mutants.

## Game HUD ownership (HudOwnership)

`dolly/HudOwnership.tla` follows the three journals that hold the user's HUD cvars (playback restore,
replay HUD, game UI) through Play, pause/resume during a shot, shot finish, POV, Follow and Stop, with one
console failure per run. NoDollyOriginal (no journal saves Dolly's own values as the original),
UserRecoverable, StopSettles, RetryKeepsJournal, StopJoinsWorker and FollowFailureHonest. Five mutants
reproduce the bugs fixed with it: resume during a shot journaling the hidden HUD, the HUD shown in a
hidden shot, a POV retry reporting success, a failed Follow hiding the UI, and Stop blocked by a HUD failure.

## Two cleaners (GameinfoCleaners) and one dialog at a time (DialogRule)

`dolly/GameinfoCleaners.tla` splits restore_record into its reads and writes and runs the old session's
helper against another Dolly window's launch (recover_pending, backup, mount). Without a shared lock the
helper could read the next session's gameinfo.gi and record a false outside change; a test reproduced it in
the real code. Every cleaner now holds `session_recovery.game_config_lock`, a per-user named mutex, across
restore and overlay removal. Invariants NoFalseConflict and BackupIsOriginal, property Settles; mutants for
a missing lock and for a restore that does not re-read the journal (needed when the folder is kept).

`dolly/DialogRule.tla` covers the one-dialog flag across _error, _background_dialog, the save-graphics offer
and the gameinfo conflict choice, with the nested event loop of a modal. AtMostOne, FlagHonest,
NoneAfterClose, RetriesShow; four mutants. Click-opened dialogs are outside it (the input grab).

DollyRoot now composes `GameinfoInstallApi`, which GameinfoTransaction refines
(GameinfoTransaction-api.cfg): PluginWhileRunning, NoDanglingMount and GameFilesSettle (after the game
exits the user's file returns and the folder goes whether Dolly is open, closing or closed). Two mutants:
cleanup only from Dolly's window, and a folder never removed after exit.

## Root composition (DollyRoot)

`dolly/DollyRoot.tla` is the first root model. It composes two component
interfaces, never implementation specs: `dolly/CameraLeaseApi.tla` (controller
lease, native camera writer, effect restoration, game process) and
`tools/tla/modules/RecorderApi.tla` (terminal recording state and kept files;
shared because its users span `dolly/` and `native/src/`). ReleaseJoin refines
CameraLeaseApi (`RefinesLease`) and CameraOnlyCapture refines RecorderApi
(`RefinesRecorder`); private negatives showed each refinement fails when its
implementation drops the lease after failed restoration or re-reads cancel.

Checked promises: no camera writer after a reported release, and a new shot only
after the previous lease is retired; unrestored effects always have an owner
while the game runs (a lease ends without restoration only for a dead process);
a terminal recording state agrees with the kept files; close returns, then the
camera is released by the acknowledged Release or the native heartbeat-expiry
fault (which restores effects and retries every frame), and media detach stops an
active take. The late capture-thread fault that RecorderApi used to name as an
exception was fixed on 2026-11-14 (capture failures run inside the producer
gate), so RecorderApi has no exception and its "known gap" mutant was removed.
Five mutants remove the root's own guards (new-shot admission, heartbeat stop on
close, expiry release, detach stop, restoration retry).

DollyRoot-success.cfg fixes a live game and returning restoration and requires
every shot's lease to retire unless the app closes first; it fails if the
controller's retirement is not fair or the game may exit. Assumptions: a live
game keeps rendering main views, restoration eventually succeeds, takes are
finite; the game may exit and the user may close at any time. Two shot
generations and one take. This root covers the camera-lease and recorder
interfaces only; storage, UI, Players, screenshots and update flows are not yet
composed through interfaces, and nothing here proves engine threading, the C++
memory model, GPU output or real timing.

Second composition (2026-11-14). Three more interfaces join the root, each with a
refinement from its implementation spec and a private negative showing that
refinement can fail:
- `dolly/CameraRetirementApi.tla`, refined by CameraSessionJoin, now admits a
  new generation (Begin) after retirement. Root promise QuietWhenRetired: a lease
  retires only after the playback worker is quiet, because Release is published
  only after the join, including dead-session recovery. JoinMayHang lets a worker
  never stop; then the lease is kept and only heartbeat expiry after close
  releases the camera. Negative: CameraSessionJoin releasing after a refused join.
- `dolly/CaptureRestoreApi.tla`, refined by CaptureRestoreJoin. Root promise
  CaptureAfterOutcome: a Players capture's reserved context is restored only
  after the recorder's terminal state (the validated readback) and a verified
  console; a refused console keeps the originals. The success profile requires
  the context to be restored. Negative: restoring before the readback.
- `dolly/MediaCloseApi.tla` (new), refined by MediaFinalize (`RefinesClose`).
  Root promise StopBeforeUnmap: close asks the encoder to stop before unmap.
  Negative: MediaFinalize losing the pending video intent.
VideoCompleteness now also refines RecorderApi (`RefinesRecorder`: terminal
state from the single decision, kept = colour file); re-reading cancel fails it.
Four new root mutants: Release before the worker joined, dead-session recovery
without the join, capture restore before readback, unmap without a stop.
Still not composed: MediaDetach (its abstract stop already sits behind
RecordingSettles), GameExitClose (latency, not a root promise), storage
and UI. CameraSessionJoin's manual/hold/play and self-finish exclusions are now
covered separately by CameraSessionModes (below).

## Camera modes and worker self-finish (CameraSessionModes)

`dolly/CameraSessionModes.tla` covers what CameraSessionJoin excluded: free
flight (manual camera, no worker), a played shot whose `_run_native` worker
finishes by itself, and Stop or Pause racing that finish. On natural completion
with resume_free_camera the worker re-arms free flight through start_flight
(only while `_native_active`); otherwise it holds or hands off. `_halt` sets the
stop event and joins for up to 10 s; a timeout raises before `self._thread` is
cleared, so a retry joins the same worker. Stop then releases; Pause/flight hold
holds, except that a manual camera whose native path already stopped is
released. The native path may stop by itself while the lease is kept.
WriterOwned (no writer without the lease), StopRetires (a returned Stop leaves
no lease, writer or live worker), HoldFreezes, QuietWhenRetired and WorkerQuiets
hold, and HaltReturns under fairness; the success profile (no join timeout)
requires every Stop to complete. It refines CameraRetirementApi, whose Begin now
allows free flight without a worker. Four mutants: release without the join,
forgetting the worker after a join timeout, ending the lease before the native
release, a worker that ignores the stop event. Private negatives show the
refinement and the success property can fail. The re-arm's `_native_active`
check is not exercised (no reachable state has a finishing worker without the
lease). Release acknowledgement/refusal stays with ReleaseJoin; two operations.

Session.close (2026-11-14): a second close was already a per-step no-op (the
journal's restored state returns early, overlays are per session and
marker-checked, restore is hash-checked). Concurrent closes from the exit
watcher and dead-session recovery now hold `_restore_lock` across restoration,
the journal read and overlay removal, serializing them with record_exit.

## Console reconnect (ConsoleReconnect)

`dolly/ConsoleReconnect.tla` with [API](dolly/ConsoleReconnectApi.tla) is the
second L05 process model. Controller.connect runs under `_op_lock` while a
playback worker (`Controller._thread`) may still be unwinding. connect calls
stop(): `_halt` joins the worker for 10 s, then runs the restores. Before
2026-11-22 connect swallowed every stop failure while the console was down,
including the join timeout, and installed a new ConsoleClient; the worker's
`_finish_playback` then sent demo_pause and the HUD/playback restores through the
new connection without `_op_lock`. connect now re-raises while the worker is
alive and swallows only restore failures. ConsoleClient retires a socket on a
send or read failure only while that socket is still current: `_socket` is
cleared, the socket is shut down and the reader exits; a failure after close()
keeps "connection closed". Bounds: one connect call, one worker (running,
finishing, done), one old and one new client, at most one failure per socket;
the join timeout, a restore failure, the port check, the open and the ready
echo are each nondeterministic. TypeOK, OneOpen, FailedClean, RefusedUntouched,
WorkerQuiet (console = new implies worker done), Retired and CloseReason hold,
with Returns, WorkerEnds and completion-shape refinement (64 states, depth 9).
Three mutants fail: swallowing the failure while the worker is alive, not
retiring a failed socket, and a send failure overwriting a close. Not modeled:
stop_game_follow, native editor setup, `_capture_game_build`, the request/echo
protocol, reconnect from start_editing's polling loop, multiple workers and
concurrent connect callers (serialized by `_op_lock`). Socket and reader
behaviour stays with owner tests (`ConsoleSocketRetirement`, `Reconnect`).

## Launch versus another window's recovery (LaunchRecovery)

`dolly/LaunchRecovery.tla` runs one Dolly window launching session N (lock,
marked overlay, journal prepared, patched gameinfo, journal mounted, spawn,
release) against another window's recover_pending/recover_orphans (one game
check, then lock, re-check, restore_record and remove_overlay). Before
2026-11-22 launch prepared, deployed and patched without `game_config_lock`,
so a second window could mark the launching session restored and delete its
overlay. launch now holds the lock from recover_pending until Popen returns
(the named mutex is re-entrant on its thread, and it is released before the
pid write so the exit watcher's `_restore_lock` order is kept); recovery
re-checks the running game inside the lock, and recover_orphans removes overlays
only inside it. Bounds: one launcher, one recoverer, one session, no outside
edits, and N's game never exits. OverlayPresentAtSpawn, RestoredNotPatched
(journal restored implies gameinfo is not N's patched file) and
RunningGameUntouched hold, with Terminates (30 states). Two mutants fail: an
unlocked launch (RestoredNotPatched) and no in-lock game re-check
(RunningGameUntouched). The session marker is now written atomically and crashed
`.dolly-write-*.tmp` files in the overlay root and `cvar_unlocker/cfg` are
removable; a crash during the marker write itself still leaves an unmarked
overlay, the same as the existing crash-before-marker case.

## In-game action queue (EditorEventQueue)

`dolly/EditorEventQueue.tla` is an L01 model of editor_session.poll draining the
native editor action queue on Tk's thread. Each tick reads the controller's
current bridge, rebinds the editor to it (configure), and takes the head event
in sequence order. The head is accepted (applied, then acknowledged), refused
with a message (app._error, then acknowledged), deferred (dispatch returned
False and the event stays queued) or hits a torn native read: NativeStatusBusy
from a handler's reread, or NativeEditorStatusBusy from the status block. A torn
read leaves the event queued for the next tick. Handlers raise busy before they
change anything. Before 2026-11-23 a busy reread was caught as a generic error,
shown as a modal and acknowledged, so the action was lost. The controller can
replace the bridge at any time, and a replaced game's queue goes with it.
AckInOrder, AckedHandled (every acknowledged action was applied once or refused,
never silently dropped), Unacked, AppliedOnce, NoCrossSession (an action from
bridge A is never applied in bridge B's session), Handled (while its bridge
stays current, every queued action is eventually acknowledged) and Refines
(EditorEventQueueApi: each step acknowledges the next action of one bridge) hold
for B = 2 bridges, N = 2 actions per bridge, K = 1 busy read and 1 deferral.
Five mutants fail: busy acknowledges, apply in the session from before the
bridge change, accepted but left queued, poll stops dispatching, acknowledgement
skips ahead. Not modeled: handler internals, curve preview offers,
dropped_events, save_shot during busy, and worker operations submitted by
handlers.

## Bone Picker transaction (BonePickerTransaction)

BonePickerTransaction (`dolly/BonePickerTransaction.tla`, MaxSeq = 4) models the
desktop Bone Picker transaction in L01: open/ready/publish/close against an
active or lost editor, with Connect refused while the picker context is set.
Safety `RequestIsFirstPublish`: the stored request equals the first picker=True
attach sequence that native latches, even when the publication in `ready()` is
skipped. Liveness `PickerEndsWhenLost`: a lost editor always leads to a closed
picker. `LostReconnects`: a lost editor is eventually reconnected. Three mutants
are caught: a lost editor keeps the picker open, the request is read after a
skipped publication, and a republication replaces the stored request. Native
rejection of a republished session and game exit are out of scope.

## Bridge command admission (BridgeCommandAdmission)

`native/src/BridgeCommandAdmission.tla` models how the bridge worker admits
editor control snapshots (`read_control`/`validate_control`/`admit_control`)
against one main-view callback (`on_view`). The bound is one worker, one view
and MaxWrites=3 editor publications, each either a new command (valid or
refused, codes 31–33) or a flags-only refresh under the editor's current command
id (valid or refused). The seqlock is treated as an atomic snapshot. Invariants:
TypeOK, RejectedNeverFaultsAcked, RejectionNotReparsed,
FlagsRefreshKeepsIdentity. Liveness: Settles (once the editor stops, a valid
last snapshot is admitted and acknowledged), under weak fairness of Worker and
View. Payload contents, attach resolution, editor exit (30) and worker
exceptions (99) are not modelled. Mutants: refusal sets gWorkerError; refusal
not remembered; acknowledged unchanged command re-read; refresh skips header
checks; refusal keyed by command only.

## Object Picker gizmo session (PickerGizmoSession)

`native/src/PickerGizmoSession.tla`, beside dolly_object_picker_ui.cpp, models
the Object Picker gizmo drag. ObjectTransform carries only an index, so a commit
must target the grabbed object within the picker session the drag began in. Draw
is one drawn picker frame: a gap (Close) starts a new session and drops the
drag, a drag whose object changed (undo/delete/load) is dropped, and mouse-up
commits once. Object identity abstracts the shape+transform comparison. Bounds:
2 slots, 3 clicks, 1 list edit, 1 close. Invariants: CommitTargetsGrabbed,
CommitInSession. Liveness: DragCommits. Mutants: no session reset, no target
check, no commit. Excludes ImGui hit testing, gizmo math, the editor queue and
Python.

## Tier-1 models (StageLightMount, RenderQueue, TiledStillTransaction, OpticalAccumulation, CustomMapMount, GizmoDragOverride, IkSpaceSwitchDag)

The Tier-1 sweep adds 7 bounded models (7 configs, 37 expected failing mutants):

- `dolly/StageLightMount.tla`: Stage/Replay light mounts (`dolly/light_mount_wire.py`,
  `native/src/dolly_light_mount.cpp`). Bounds: 2 actors, 1 light. Invariants:
  `NoSelfTarget`, `DeletedTargetCleared`, `IsolationSuppressesEngineAndShadows`,
  `TypeSwitchPreservesKeys`. 5 mutants killed.
- `dolly/RenderQueue.tla` (refines `dolly/RenderQueueApi.tla`): WAL-journaled batch
  render queue (`dolly/render_queue.py`). Bounds: 2 shots + 1 stitch, max retries.
  Invariants: `RecorderOwnedByActiveJob`, `SingleActiveJob`, `StitchRespectsDeps`,
  `CrashRecoverySafe`, `IdleClean`, `AttemptsBounded`. 7 mutants killed.
- `dolly/TiledStillTransaction.tla`: zero-relaunch MxN tiled still transaction
  (`dolly/tiled_still.py`). Invariants: `ExposurePinnedAcrossAllTiles`,
  `NoStuckOffCenterProjection`, `AtomicStitchedPublish`, `CleanupReturns`. 6 mutants
  killed.
- `native/src/OpticalAccumulation.tla`: N-sample HDR linear optical still
  accumulation (`native/src/dolly_media_win.cpp`). Invariants:
  `ExactSampleWeightSum`, `SharpSubframeMetadataPairing`, `NoPartialFramePublished`,
  `CryptoRankConsistency`. 5 mutants killed.
- `dolly/CustomMapMount.tla`: read-only custom `.vpk` map staging and session
  cleanup (`dolly/custom_maps.py`, `dolly/launcher.py`, `dolly/session_cleanup.py`).
  Invariants: `ContiguousPakChain`, `ModPolicyScreened`, `CleanupWhitelistComplete`,
  `NeverMutatesSourceVpk`, `GameinfoByteIdentical`. 5 mutants killed.
- `dolly/GizmoDragOverride.tla`: 14-pin 3D viewport facial gizmo live drag override
  (`native/src/dolly_rig_face_pins.cpp`, `native/src/dolly_sandbox_scene_ui.cpp`).
  Invariants: `OverrideClearedOnExit`, `OneActionPerGesture`, `OverrideNotSticky`,
  `NoGhostPin`. 4 mutants killed.
- `dolly/IkSpaceSwitchDag.tla`: unified IK-space and Stage constraint DAG
  (`dolly/stage_constraints.py`, `dolly/collab_session.py`, `native/src/dolly_rig_ik.cpp`).
  Invariants: `AcyclicGraph`, `EvalOrderValid`, `DeletedTargetFallback`,
  `ZeroPopSwitch`. 5 mutants killed.
