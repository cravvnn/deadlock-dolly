---- MODULE HdrTapLifecycle ----
EXTENDS Naturals

\* Formal contract for dolly_hdr_tap_win.cpp:
\* Pre-tonemap two-point DX11 HDR capture across Scene Draw, PS/CS SRV bind,
\* OMSetRenderTargets(AndUAVs), ClearRenderTargetView, Present, ResizeBuffers,
\* and DeviceRemoved.
\*
\* Guarantees:
\*   1. NoPostTonemapContamination: captured tap comes only from verified
\*      R16G16B16A16_FLOAT bound with the scene DSV, before clear or tonemap.
\*   2. SingleTapPerFrame: Tap A latches at most once per frame; Tap B latches
\*      at most once per frame from a verified RGBA16F post-TAA HDR target.
\*   3. NoDanglingTextureRef: ResizeBuffers and DeviceRemoved release every
\*      COM texture reference before returning.
\*   4. FailClosedOnMiss: HDR EXR publication requires a valid pre-tonemap
\*      HDR tap and verified finite >1.0 proof; SDR bytes are never substituted.
\*   5. PresentResizeMutualExclusion: Present never publishes while resizing.

VARIABLES armed, phase, rtFmt, sceneDsv, draws, cleared, tonemapped,
          tapACount, tapBCount, tapSource, hdrProof, published, comRefs

vars == <<armed, phase, rtFmt, sceneDsv, draws, cleared, tonemapped,
          tapACount, tapBCount, tapSource, hdrProof, published, comRefs>>

Phases == {"idle", "drawing", "tapped_a", "tapped_b", "presented", "resizing", "device_lost"}
Formats == {"none", "rgba16f", "rgba8"}
TapSources == {"none", "pre_tonemap_hdr", "post_clear", "sdr8"}
ProofStates == {"untested", "proven_hdr", "failed_proof"}
PublishStates == {"none", "hdr_exr", "sdr_fallback", "fail_closed"}

Init ==
    /\ armed = TRUE
    /\ phase = "idle"
    /\ rtFmt = "none"
    /\ sceneDsv = FALSE
    /\ draws = 0
    /\ cleared = FALSE
    /\ tonemapped = FALSE
    /\ tapACount = 0
    /\ tapBCount = 0
    /\ tapSource = "none"
    /\ hdrProof = "untested"
    /\ published = "none"
    /\ comRefs = 0

\* Scene draw binds RTV0 + scene DSV. Only R16G16B16A16_FLOAT with scene DSV latches.
SceneDrawHdr ==
    /\ armed
    /\ phase \in {"idle", "drawing"}
    /\ ~cleared /\ ~tonemapped
    /\ draws < 4
    /\ rtFmt' = "rgba16f"
    /\ sceneDsv' = TRUE
    /\ draws' = draws + 1
    /\ phase' = "drawing"
    /\ comRefs' = IF comRefs = 0 THEN 1 ELSE comRefs
    /\ UNCHANGED <<armed, cleared, tonemapped, tapACount, tapBCount, tapSource, hdrProof, published>>

\* Non-HDR (RGBA8) draw is ignored as a scene-linear candidate.
SceneDrawSdrIgnored ==
    /\ armed
    /\ phase = "idle"
    /\ rtFmt' = "rgba8"
    /\ UNCHANGED <<armed, phase, sceneDsv, draws, cleared, tonemapped,
                   tapACount, tapBCount, tapSource, hdrProof, published, comRefs>>

\* End of scene geometry pass: scene DSV is unbound before post-processing.
UnbindSceneDsv ==
    /\ phase = "drawing"
    /\ sceneDsv
    /\ sceneDsv' = FALSE
    /\ UNCHANGED <<armed, phase, rtFmt, draws, cleared, tonemapped,
                   tapACount, tapBCount, tapSource, hdrProof, published, comRefs>>

\* Tap Point A: first post-process SRV read (with scene DSV unbound) or pre-clear
\* of the verified RGBA16F scene color target. Latches once per frame.
TapPointA ==
    /\ armed
    /\ phase = "drawing"
    /\ rtFmt = "rgba16f"
    /\ ~sceneDsv
    /\ draws >= 1
    /\ ~cleared /\ ~tonemapped
    /\ tapACount = 0
    /\ tapACount' = 1
    /\ tapSource' = "pre_tonemap_hdr"
    /\ phase' = "tapped_a"
    /\ comRefs' = IF comRefs < 2 THEN 2 ELSE comRefs
    /\ UNCHANGED <<armed, rtFmt, sceneDsv, draws, cleared, tonemapped,
                   tapBCount, hdrProof, published>>

\* Tap Point B: post-TAA pre-tonemap RGBA16F target consumed before bloom/tonemap.
TapPointB ==
    /\ armed
    /\ phase = "tapped_a"
    /\ rtFmt = "rgba16f"
    /\ ~cleared /\ ~tonemapped
    /\ tapBCount = 0
    /\ tapBCount' = 1
    /\ tapSource' = "pre_tonemap_hdr"
    /\ phase' = "tapped_b"
    /\ comRefs' = IF comRefs < 3 THEN 3 ELSE comRefs
    /\ UNCHANGED <<armed, rtFmt, sceneDsv, draws, cleared, tonemapped,
                   tapACount, hdrProof, published>>

\* Engine clears or recycles scratch RGBA16F after tapping (or if tap missed).
ClearOrTonemap ==
    /\ phase \in {"drawing", "tapped_a", "tapped_b"}
    /\ cleared' = TRUE
    /\ tonemapped' = TRUE
    /\ UNCHANGED <<armed, phase, rtFmt, sceneDsv, draws, tapACount, tapBCount,
                   tapSource, hdrProof, published, comRefs>>

\* Runtime HDR proof checks finite pixels and >1.0 scene radiance before publishing.
VerifyHdrProofOk ==
    /\ phase \in {"tapped_a", "tapped_b"}
    /\ tapSource = "pre_tonemap_hdr"
    /\ hdrProof = "untested"
    /\ hdrProof' = "proven_hdr"
    /\ UNCHANGED <<armed, phase, rtFmt, sceneDsv, draws, cleared, tonemapped,
                   tapACount, tapBCount, tapSource, published, comRefs>>

VerifyHdrProofFail ==
    /\ phase \in {"tapped_a", "tapped_b"}
    /\ hdrProof = "untested"
    /\ hdrProof' = "failed_proof"
    /\ UNCHANGED <<armed, phase, rtFmt, sceneDsv, draws, cleared, tonemapped,
                   tapACount, tapBCount, tapSource, published, comRefs>>

\* Present publishes HDR EXR iff tap succeeded AND HDR proof passed; otherwise fail-closed.
PresentPublish ==
    /\ phase \in {"idle", "drawing", "tapped_a", "tapped_b"}
    /\ phase' = "presented"
    /\ published' = IF (tapSource = "pre_tonemap_hdr" /\ hdrProof = "proven_hdr")
                    THEN "hdr_exr"
                    ELSE "fail_closed"
    /\ UNCHANGED <<armed, rtFmt, sceneDsv, draws, cleared, tonemapped,
                   tapACount, tapBCount, tapSource, hdrProof, comRefs>>

\* Reset per-frame latches after Present for the next frame.
BeginNextFrame ==
    /\ phase = "presented"
    /\ phase' = "idle"
    /\ rtFmt' = "none"
    /\ sceneDsv' = FALSE
    /\ draws' = 0
    /\ cleared' = FALSE
    /\ tonemapped' = FALSE
    /\ tapACount' = 0
    /\ tapBCount' = 0
    /\ tapSource' = "none"
    /\ hdrProof' = "untested"
    /\ published' = "none"
    /\ UNCHANGED <<armed, comRefs>>

\* ResizeBuffers releases all COM refs before returning and clears in-flight taps.
StartResize ==
    /\ phase /= "resizing" /\ phase /= "device_lost"
    /\ phase' = "resizing"
    /\ comRefs' = 0
    /\ rtFmt' = "none"
    /\ sceneDsv' = FALSE
    /\ draws' = 0
    /\ cleared' = FALSE
    /\ tonemapped' = FALSE
    /\ tapACount' = 0
    /\ tapBCount' = 0
    /\ tapSource' = "none"
    /\ hdrProof' = "untested"
    /\ published' = "none"
    /\ UNCHANGED <<armed>>

FinishResize ==
    /\ phase = "resizing"
    /\ phase' = "idle"
    /\ UNCHANGED <<armed, rtFmt, sceneDsv, draws, cleared, tonemapped,
                   tapACount, tapBCount, tapSource, hdrProof, published, comRefs>>

\* DeviceRemoved releases all COM refs until device recreation.
DeviceLost ==
    /\ phase /= "device_lost"
    /\ phase' = "device_lost"
    /\ comRefs' = 0
    /\ rtFmt' = "none"
    /\ sceneDsv' = FALSE
    /\ draws' = 0
    /\ cleared' = FALSE
    /\ tonemapped' = FALSE
    /\ tapACount' = 0
    /\ tapBCount' = 0
    /\ tapSource' = "none"
    /\ hdrProof' = "untested"
    /\ published' = "none"
    /\ UNCHANGED <<armed>>

DeviceRecreate ==
    /\ phase = "device_lost"
    /\ phase' = "idle"
    /\ UNCHANGED <<armed, rtFmt, sceneDsv, draws, cleared, tonemapped,
                   tapACount, tapBCount, tapSource, hdrProof, published, comRefs>>

Next ==
    \/ SceneDrawHdr
    \/ SceneDrawSdrIgnored
    \/ UnbindSceneDsv
    \/ TapPointA
    \/ TapPointB
    \/ ClearOrTonemap
    \/ VerifyHdrProofOk
    \/ VerifyHdrProofFail
    \/ PresentPublish
    \/ BeginNextFrame
    \/ StartResize
    \/ FinishResize
    \/ DeviceLost
    \/ DeviceRecreate

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ armed \in BOOLEAN
    /\ phase \in Phases
    /\ rtFmt \in Formats
    /\ sceneDsv \in BOOLEAN
    /\ draws \in 0..4
    /\ cleared \in BOOLEAN
    /\ tonemapped \in BOOLEAN
    /\ tapACount \in 0..2
    /\ tapBCount \in 0..2
    /\ tapSource \in TapSources
    /\ hdrProof \in ProofStates
    /\ published \in PublishStates
    /\ comRefs \in 0..3

NoPostTonemapContamination ==
    tapSource /= "none" => tapSource = "pre_tonemap_hdr"

SingleTapPerFrame ==
    /\ tapACount <= 1
    /\ tapBCount <= 1

NoDanglingTextureRef ==
    phase \in {"resizing", "device_lost"} => comRefs = 0

FailClosedOnMiss ==
    /\ published /= "sdr_fallback"
    /\ (published = "hdr_exr" => (tapSource = "pre_tonemap_hdr" /\ hdrProof = "proven_hdr"))

PresentResizeMutualExclusion ==
    phase = "resizing" => published = "none"

====
