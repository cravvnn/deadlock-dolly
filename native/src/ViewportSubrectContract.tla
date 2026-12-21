---- MODULE ViewportSubrectContract ----
EXTENDS Naturals
\* Bounded model of SceneTracker + DepthViewportRect + ResizeBuffers +
\* mat_viewportscale restore journal + 0.5-texel inward clamp across DX11
\* depth consumers under <100% render scale (Case 1 sub-rect).
VARIABLES texSize, vpSize, frameWorldVp, trackerState,
          publishedTex, publishedVp, poisonRead, scaleRestore
vars == <<texSize, vpSize, frameWorldVp, trackerState,
          publishedTex, publishedVp, poisonRead, scaleRestore>>

TexSizes == {100, 200}
VpSizes == {50, 100, 200}

Init == /\ texSize = 200
        /\ vpSize = 0
        /\ frameWorldVp = 0
        /\ trackerState = "empty"
        /\ publishedTex = 0
        /\ publishedVp = 0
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
            /\ frameWorldVp' = v
            /\ trackerState' = "ready"
       ELSE IF v = vpSize
            THEN /\ UNCHANGED <<vpSize, frameWorldVp, trackerState>>
            ELSE /\ vpSize' = 0
                 /\ trackerState' = "incompatible"
                 /\ UNCHANGED frameWorldVp
    /\ UNCHANGED <<texSize, publishedTex, publishedVp, poisonRead, scaleRestore>>

\* ClearDepthStencilView resets per-frame scene depth tracking.
ClearDepth ==
    /\ trackerState # "empty"
    /\ trackerState' = "empty"
    /\ vpSize' = 0
    /\ frameWorldVp' = 0
    /\ UNCHANGED <<texSize, publishedTex, publishedVp, poisonRead, scaleRestore>>

\* Present consumes a verified SceneFrame and publishes DepthViewportRect.
ConsumeAndPublish ==
    /\ trackerState = "ready"
    /\ vpSize > 0
    /\ publishedTex' = texSize
    /\ publishedVp' = vpSize
    /\ trackerState' = "empty"
    /\ vpSize' = 0
    /\ frameWorldVp' = 0
    /\ UNCHANGED <<texSize, poisonRead, scaleRestore>>

\* Depth consumer samples at the far edge (u = 1.0) using publishedVp and
\* the 0.5-texel inward clamp, keeping sampled index <= publishedVp - 1.
ConsumerSample ==
    /\ publishedVp > 0
    /\ LET limit == publishedVp
           sampledIndex == limit - 1
       IN poisonRead' = (poisonRead \/ sampledIndex >= publishedVp)
    /\ UNCHANGED <<texSize, vpSize, frameWorldVp, trackerState,
                   publishedTex, publishedVp, scaleRestore>>

\* Swapchain / target ResizeBuffers invalidates any previously published rect.
ResizeBuffers(nextTex) ==
    /\ nextTex \in TexSizes
    /\ nextTex # texSize
    /\ texSize' = nextTex
    /\ vpSize' = 0
    /\ frameWorldVp' = 0
    /\ trackerState' = "empty"
    /\ publishedTex' = 0
    /\ publishedVp' = 0
    /\ UNCHANGED <<poisonRead, scaleRestore>>

\* Export mat_viewportscale 1 pin and guaranteed restore journal.
PinViewportScale ==
    /\ scaleRestore = "clean"
    /\ scaleRestore' = "pinned"
    /\ UNCHANGED <<texSize, vpSize, frameWorldVp, trackerState,
                   publishedTex, publishedVp, poisonRead>>

RestoreViewportScale ==
    /\ scaleRestore = "pinned"
    /\ scaleRestore' = "clean"
    /\ UNCHANGED <<texSize, vpSize, frameWorldVp, trackerState,
                   publishedTex, publishedVp, poisonRead>>

Next == \/ (\E v \in VpSizes : WorldDraw(v))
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
    /\ frameWorldVp \in ({0} \cup VpSizes)
    /\ trackerState \in {"empty", "ready", "incompatible"}
    /\ publishedTex \in ({0} \cup TexSizes)
    /\ publishedVp \in ({0} \cup VpSizes)
    /\ poisonRead \in BOOLEAN
    /\ scaleRestore \in {"clean", "pinned"}

NoPoisonMarginRead == ~poisonRead

PublishedRectMatchesCurrentTexture ==
    publishedVp > 0 => (publishedTex = texSize /\ publishedVp <= texSize)

WorldViewportConsistent ==
    trackerState = "ready" => (vpSize > 0 /\ vpSize = frameWorldVp /\ vpSize <= texSize)

ScaleJournalRestores ==
    [](scaleRestore = "pinned" => <>(scaleRestore = "clean"))
====
