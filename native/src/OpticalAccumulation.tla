---- MODULE OpticalAccumulation ----
\* Native sub-frame optical DOF x shutter & HDR still accumulator
\* (dolly_video_win.cpp + dolly_linear_accum_dx11.cpp + dolly_optical_sampler.cpp).
\* Refines RecorderApi: guarantees exact N-sample accumulation weight sum,
\* Depth + camera.json pairing strictly on the unjittered sharp sub-frame,
\* bit-identical sample counts across Beauty HDR and Cryptomatte, and zero
\* partial-frame publication on cancel or fault.
EXTENDS Naturals

CONSTANTS SampleCount, SharpIdx

VARIABLES
    state,          \* "active" | "completed" | "cancelled" | "failed"
    accumSamples,   \* 0..SampleCount
    cryptoSamples,  \* 0..SampleCount
    weightSum,      \* 0..SampleCount (scaled by SampleCount; exact unit sum = SampleCount)
    depthPaired,    \* BOOLEAN
    depthWasSharp,  \* BOOLEAN
    published,      \* BOOLEAN
    kept            \* BOOLEAN

vars == <<state, accumSamples, cryptoSamples, weightSum, depthPaired, depthWasSharp, published, kept>>

API == INSTANCE RecorderApi WITH outcome <- state, kept <- kept
RefinesRecorder == API!Spec

TypeOK ==
    /\ state \in {"active", "completed", "cancelled", "failed"}
    /\ accumSamples \in 0..SampleCount
    /\ cryptoSamples \in 0..SampleCount
    /\ weightSum \in 0..SampleCount
    /\ depthPaired \in BOOLEAN
    /\ depthWasSharp \in BOOLEAN
    /\ published \in BOOLEAN
    /\ kept \in BOOLEAN

Init ==
    /\ state = "active"
    /\ accumSamples = 0
    /\ cryptoSamples = 0
    /\ weightSum = 0
    /\ depthPaired = FALSE
    /\ depthWasSharp = FALSE
    /\ published = FALSE
    /\ kept = FALSE

DepositSample ==
    /\ state = "active"
    /\ ~published
    /\ accumSamples < SampleCount
    /\ LET idx == accumSamples
           isSharp == (idx = SharpIdx)
       IN
       /\ accumSamples' = accumSamples + 1
       /\ cryptoSamples' = cryptoSamples + 1
       /\ weightSum' = weightSum + 1
       /\ depthPaired' = IF isSharp THEN TRUE ELSE depthPaired
       /\ depthWasSharp' = IF isSharp THEN TRUE ELSE depthWasSharp
       /\ UNCHANGED <<state, published, kept>>

ResolveAndPublish ==
    /\ state = "active"
    /\ ~published
    /\ accumSamples = SampleCount
    /\ cryptoSamples = SampleCount
    /\ weightSum = SampleCount
    /\ depthPaired
    /\ depthWasSharp
    /\ published' = TRUE
    /\ kept' = TRUE
    /\ UNCHANGED <<state, accumSamples, cryptoSamples, weightSum, depthPaired, depthWasSharp>>

FinishOk ==
    /\ state = "active"
    /\ published
    /\ state' = "completed"
    /\ UNCHANGED <<accumSamples, cryptoSamples, weightSum, depthPaired, depthWasSharp, published, kept>>

CancelOrFault ==
    /\ state = "active"
    /\ ~published
    /\ state' \in {"cancelled", "failed"}
    /\ accumSamples' = 0
    /\ cryptoSamples' = 0
    /\ weightSum' = 0
    /\ depthPaired' = FALSE
    /\ depthWasSharp' = FALSE
    /\ kept' = FALSE
    /\ UNCHANGED published

Done ==
    /\ state \in {"completed", "cancelled", "failed"}
    /\ UNCHANGED vars

Next == DepositSample \/ ResolveAndPublish \/ FinishOk \/ CancelOrFault \/ Done

Spec == Init /\ [][Next]_vars

\* ---- Safety Invariants ----
ExactSampleWeightSum ==
    published => (accumSamples = SampleCount /\ weightSum = SampleCount)

SharpSubframeMetadataPairing ==
    depthPaired => depthWasSharp

CryptoRankConsistency ==
    accumSamples = cryptoSamples

NoPartialFramePublished ==
    /\ (state \in {"cancelled", "failed"} => (~published /\ ~kept /\ accumSamples = 0))
    /\ (state = "completed" => (published /\ kept))
====
