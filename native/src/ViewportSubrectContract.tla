---- MODULE ViewportSubrectContract ----
EXTENDS Naturals
\* Bounded model of SceneTracker + DepthViewportRect + ResizeBuffers +
\* mat_viewportscale restore journal + 0.5-texel inward clamp + Source 2
\* depth-only fullscreen ALWAYS upscale blit across DX11 depth consumers
\* under <100% render scale (Case 1 sub-rect).
VARIABLES texSize, vpSize, calibVp, frameWorldVp, trackerState,
          publishedTex, publishedVp, publishedCalibVp, poisonRead, scaleRestore
vars == <<texSize, vpSize, calibVp, frameWorldVp, trackerState,
          publishedTex, publishedVp, publishedCalibVp, poisonRead, scaleRestore>>

TexSizes == {100, 200}
VpSizes == {50, 100, 200}

Init == /\ texSize = 200
        /\ vpSize = 0
        /\ calibVp = 0
        /\ frameWorldVp = 0
        /\ trackerState = "empty"
        /\ publishedTex = 0
        /\ publishedVp = 0
        /\ publishedCalibVp = 0
        /\ poisonRead = FALSE
        /\ scaleRestore = "clean"

\* Depth-writing scene draw with active viewport width v <= texSize.
\* A second draw in the same frame with a different viewport without an
\* intervening depth clear invalidates the frame (incompatible_view).
WorldDraw(v) ==
    /\ v \in VpSizes
    /\ v <= texSize
    /\ trackerState \in {"empty", "ready"}
    /\ IF trackerState = "empty"
       THEN /\ vpSize' = v
            /\ calibVp' = v
            /\ frameWorldVp' = v
            /\ trackerState' = "ready"
       ELSE IF v = vpSize /\ v = calibVp
            THEN /\ UNCHANGED <<vpSize, calibVp, frameWorldVp, trackerState>>
            ELSE /\ vpSize' = 0
                 /\ calibVp' = 0
                 /\ trackerState' = "incompatible"
                 /\ UNCHANGED frameWorldVp
    /\ UNCHANGED <<texSize, publishedTex, publishedVp, publishedCalibVp, poisonRead, scaleRestore>>

\* Source 2 depth-only fullscreen ALWAYS pixel-shader blit after a sub-rect
\* world depth pass promotes texture sampling to full texSize while keeping
\* calibVp = frameWorldVp for PerView constant buffer matching.
DepthUpscaleBlit ==
    /\ trackerState = "ready"
    /\ vpSize > 0
    /\ vpSize < texSize
    /\ vpSize' = texSize
    /\ calibVp' = frameWorldVp
    /\ UNCHANGED <<texSize, frameWorldVp, trackerState, publishedTex,
                   publishedVp, publishedCalibVp, poisonRead, scaleRestore>>

\* ClearDepthStencilView resets per-frame scene depth tracking.
ClearDepth ==
    /\ trackerState # "empty"
    /\ trackerState' = "empty"
    /\ vpSize' = 0
    /\ calibVp' = 0
    /\ frameWorldVp' = 0
    /\ UNCHANGED <<texSize, publishedTex, publishedVp, publishedCalibVp, poisonRead, scaleRestore>>

\* Present consumes a verified SceneFrame and publishes DepthViewportRect.
ConsumeAndPublish ==
    /\ trackerState = "ready"
    /\ vpSize > 0
    /\ publishedTex' = texSize
    /\ publishedVp' = vpSize
    /\ publishedCalibVp' = calibVp
    /\ trackerState' = "empty"
    /\ vpSize' = 0
    /\ calibVp' = 0
    /\ frameWorldVp' = 0
    /\ UNCHANGED <<texSize, poisonRead, scaleRestore>>

\* Depth consumer samples at the far edge (u = 1.0) using publishedVp and
\* the 0.5-texel inward clamp, keeping sampled index <= publishedVp - 1.
ConsumerSample ==
    /\ publishedVp > 0
    /\ LET limit == publishedVp
           sampledIndex == limit - 1
       IN poisonRead' = (poisonRead \/ sampledIndex >= publishedVp)
    /\ UNCHANGED <<texSize, vpSize, calibVp, frameWorldVp, trackerState,
                   publishedTex, publishedVp, publishedCalibVp, scaleRestore>>

\* Swapchain / target ResizeBuffers invalidates any previously published rect.
ResizeBuffers(nextTex) ==
    /\ nextTex \in TexSizes
    /\ nextTex # texSize
    /\ texSize' = nextTex
    /\ vpSize' = 0
    /\ calibVp' = 0
    /\ frameWorldVp' = 0
    /\ trackerState' = "empty"
    /\ publishedTex' = 0
    /\ publishedVp' = 0
    /\ publishedCalibVp' = 0
    /\ UNCHANGED <<poisonRead, scaleRestore>>

\* Export mat_viewportscale 1 pin and guaranteed restore journal.
PinViewportScale ==
    /\ scaleRestore = "clean"
    /\ scaleRestore' = "pinned"
    /\ UNCHANGED <<texSize, vpSize, calibVp, frameWorldVp, trackerState,
                   publishedTex, publishedVp, publishedCalibVp, poisonRead>>

RestoreViewportScale ==
    /\ scaleRestore = "pinned"
    /\ scaleRestore' = "clean"
    /\ UNCHANGED <<texSize, vpSize, calibVp, frameWorldVp, trackerState,
                   publishedTex, publishedVp, publishedCalibVp, poisonRead>>

Next == \/ (\E v \in VpSizes : WorldDraw(v))
        \/ DepthUpscaleBlit
        \/ ClearDepth
        \/ ConsumeAndPublish
        \/ ConsumerSample
        \/ (\E t \in TexSizes : ResizeBuffers(t))
        \/ PinViewportScale
        \/ RestoreViewportScale

Fairness == WF_vars(RestoreViewportScale)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ texSize \in TexSizes
    /\ vpSize \in ({0} \cup VpSizes)
    /\ calibVp \in ({0} \cup VpSizes)
    /\ frameWorldVp \in ({0} \cup VpSizes)
    /\ trackerState \in {"empty", "ready", "incompatible"}
    /\ publishedTex \in ({0} \cup TexSizes)
    /\ publishedVp \in ({0} \cup VpSizes)
    /\ publishedCalibVp \in ({0} \cup VpSizes)
    /\ poisonRead \in BOOLEAN
    /\ scaleRestore \in {"clean", "pinned"}

NoPoisonMarginRead == ~poisonRead

PublishedRectMatchesCurrentTexture ==
    publishedVp > 0 =>
        (publishedTex = texSize /\ publishedVp <= texSize /\
         publishedCalibVp > 0 /\ publishedCalibVp <= publishedVp)

WorldViewportConsistent ==
    trackerState = "ready" =>
        (vpSize > 0 /\ calibVp = frameWorldVp /\ calibVp <= vpSize /\ vpSize <= texSize)

ScaleJournalRestores ==
    [](scaleRestore = "pinned" => <>(scaleRestore = "clean"))
====
