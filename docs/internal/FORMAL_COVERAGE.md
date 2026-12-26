# Formal accounting and remaining obligations

This review draft accounts for317implementation/tool units. All source exports
have explicit roles in FORMAL_COVERAGE.json. This is accounting, not full-file
semantic review or whole-program proof. Test-reference leads are navigation,
not execution coverage. No row has full formal signoff.

The draft has98bounded model scopes/116configurations, with323expected failing
mutants (the 2026-11-23 sweep added EditorEventQueue, BonePickerTransaction,
BridgeCommandAdmission, PickerGizmoSession and ReleasePublishOrder and extended
CloseFlow, 5 configurations and 25 mutants; the 2026-11-22 sweep added ConsoleReconnect and LaunchRecovery, 2
configurations and 5 mutants; 0.7.35 added CameraOnlyCapture/CravCapture; the 2026-11-13 native sweep
added 17 across VideoCompleteness, NativeSnapshotClose, MediaDetach,
StatusSnapshot, ReleaseJoin, BridgeClose and CameraOnlyCapture, and the DollyRoot
root composition added 2 configurations and 6 mutants; the 2026-11-14 GameExitClose
process model added 1 configuration and 5 mutants, and the second root
composition added 4 root mutants; CameraSessionModes added 2 configurations and 4
mutants; the capture-fault fix removed the root's known-gap mutant and added two
outside-the-gate mutants; GameinfoTransaction added 1 configuration and 6
mutants). The seven additions cover prepared recording, release/retry, worker
retirement, capture restoration, heartbeat mapping lifetime, shared native
snapshot residence and coherent status readback. SPECS.md states their bounds.
The main-view callback is no longer assumed serialized: on_view admits one
callback at a time, and NativeSnapshotClose checks two callback threads. Other
native models (DrawProof, CaptureFailure) still assume serialized immediate-context
callbacks. VideoCompleteness models x86-TSO store buffering for the encoder stop
handshake only. None of them prove the C++ memory model or game/GPU behavior. The camera worker model excludes
self-halt and arbitrary concurrent callers. These assumptions are open work.

The ledger distinguishes39modules without independent lifecycles,10generated
inputs,27offline tools,4entrypoints and1child job from120Python/UI and111native/
delegated partial/open owner records. These are dispositions, not pass rates.

L01camera/session still needs manual/hold/play, self-halt/reentrancy and native
publication composition. L02media still needs GPU/drain/device-removal and native
buffer lifetime. L03storage needs full caller-lock/crash composition. L04UI needs
complete queued/modal/timer interfaces. L01 adds CameraSessionModes (free flight, worker self-finish, halt races),
EditorEventQueue (the in-game action queue: busy retry, in-order ack, per-bridge
session), BonePickerTransaction and BridgeCommandAdmission (worker refusals never
fault an acknowledged camera). L04 adds PickerGizmoSession and other work during
the CloseFlow save question. L06 adds ReleasePublishOrder (release ZIP/checksum
order and crash leftovers).
L05process has GameExitClose (game exit
versus start_flight waits and close) and ConsoleReconnect (connect versus an
unwinding worker, failed-socket retirement), and still needs GUI
recovery/_op_lock and shutdown composition. L03 adds LaunchRecovery (an
in-progress launch versus another window's recovery under game_config_lock). L06tools retains actual generation/build/package evidence.
L07root end-to-end refinement has a bounded root, DollyRoot, composing
CameraLeaseApi (refined by ReleaseJoin), CameraRetirementApi (CameraSessionJoin),
RecorderApi (CameraOnlyCapture, VideoCompleteness), CaptureRestoreApi
(CaptureRestoreJoin) and MediaCloseApi (MediaFinalize) for seven promises;
storage, UI and the remaining components are not composed through interfaces,
so no whole-program proof exists.

The keeper checks implementation/export/model accounting and normalized owner
fingerprints. Source changes require semantic review of dispositions, caller
assumptions, models and tests before refreshing affected hashes. Never bulk-refresh
hashes as a substitute for this review. UTF8 optional BOM is stripped and CRLF
normalized to LF; checkout EOL differences do not change source identity.

The heartbeat fix adds synchronization, not an equivalent-state reduction.
An in-flight store may extend close beyond its timed join. Normal model deadlock
checks/terminal stuttering remain enabled. Fairness of returning abstract steps
does not prove real callback/I/O termination. Held/user/live obligations and
disabled Object Picker work remain separate from this accounting.

The 2026-12-24 Tier-1 sweep accounts for 630 implementation/tool units across
2,103 exported source files and adds 7 bounded models (111 total specs, 130
checked configs, 403 expected failing mutants): `StageLightMount`, `RenderQueue`
(with `RenderQueueApi`), `TiledStillTransaction`, `OpticalAccumulation`,
`CustomMapMount`, `GizmoDragOverride`, and `IkSpaceSwitchDag`. All 7 are
registered in `tools/check_tla.py` and linked to their semantic owners in
`FORMAL_COVERAGE.json`.
