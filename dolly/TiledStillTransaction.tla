---- MODULE TiledStillTransaction ----
\* Zero-relaunch off-axis tiled 4K-16K still capture transaction
\* (dolly/tiled_still.py + dolly/screenshot.py + native optical_sampler).
\* Refines StillCleanupApi and CameraLeaseApi: pins exposure on metering frame
\* across all T tiles, freezes weather simulation, installs/clears off-axis
\* projection shear and culling CVARs on completion, cancel, ResizeBuffers,
\* or fault, cleans temp tile buffers, and publishes final stitched EXR/PNG
\* atomically only after all T tiles complete.
EXTENDS Naturals

CONSTANTS TileCount

VARIABLES
    txState,        \* "idle" | "metering" | "tiling" | "stitching" | "cleanup" | "done"
    tilesDone,      \* 0..TileCount
    exposurePinned, \* BOOLEAN
    offCenterOn,    \* BOOLEAN
    cvarsPatched,   \* BOOLEAN
    weatherFrozen,  \* BOOLEAN
    tempFiles,      \* BOOLEAN
    published,      \* BOOLEAN
    lease,          \* BOOLEAN
    writer,         \* "none" | "shot"
    restored,       \* BOOLEAN
    alive           \* BOOLEAN

vars == <<txState, tilesDone, exposurePinned, offCenterOn, cvarsPatched,
          weatherFrozen, tempFiles, published, lease, writer, restored, alive>>

CleanupPhase == IF txState = "done" THEN "done" ELSE "active"
StillAPI == INSTANCE StillCleanupApi WITH phase <- CleanupPhase
LeaseAPI == INSTANCE CameraLeaseApi WITH lease <- lease, writer <- writer,
                                         restored <- restored, alive <- alive
RefinesStillCleanup == StillAPI!Spec
RefinesCameraLease == LeaseAPI!Spec

TypeOK ==
    /\ txState \in {"idle", "metering", "tiling", "stitching", "cleanup", "done"}
    /\ tilesDone \in 0..TileCount
    /\ exposurePinned \in BOOLEAN
    /\ offCenterOn \in BOOLEAN
    /\ cvarsPatched \in BOOLEAN
    /\ weatherFrozen \in BOOLEAN
    /\ tempFiles \in BOOLEAN
    /\ published \in BOOLEAN
    /\ lease \in BOOLEAN
    /\ writer \in {"none", "shot"}
    /\ restored \in BOOLEAN
    /\ alive \in BOOLEAN

Init ==
    /\ txState = "idle"
    /\ tilesDone = 0
    /\ exposurePinned = FALSE
    /\ offCenterOn = FALSE
    /\ cvarsPatched = FALSE
    /\ weatherFrozen = FALSE
    /\ tempFiles = FALSE
    /\ published = FALSE
    /\ lease = FALSE
    /\ writer = "none"
    /\ restored = TRUE
    /\ alive = TRUE

BeginMetering ==
    /\ txState = "idle"
    /\ alive
    /\ txState' = "metering"
    /\ lease' = TRUE
    /\ writer' = "shot"
    /\ restored' = FALSE
    /\ cvarsPatched' = TRUE
    /\ weatherFrozen' = TRUE
    /\ UNCHANGED <<tilesDone, exposurePinned, offCenterOn, tempFiles, published, alive>>

PinExposureAndStartTiles ==
    /\ txState = "metering"
    /\ alive
    /\ txState' = "tiling"
    /\ exposurePinned' = TRUE
    /\ offCenterOn' = TRUE
    /\ tempFiles' = TRUE
    /\ UNCHANGED <<tilesDone, cvarsPatched, weatherFrozen, published, lease, writer, restored, alive>>

CaptureNextTile ==
    /\ txState = "tiling"
    /\ alive
    /\ tilesDone < TileCount
    /\ exposurePinned
    /\ offCenterOn
    /\ tilesDone' = tilesDone + 1
    /\ txState' = IF tilesDone + 1 = TileCount THEN "stitching" ELSE "tiling"
    /\ UNCHANGED <<exposurePinned, offCenterOn, cvarsPatched, weatherFrozen, tempFiles, published, lease, writer, restored, alive>>

StitchAndPublish ==
    /\ txState = "stitching"
    /\ alive
    /\ tilesDone = TileCount
    /\ published' = TRUE
    /\ offCenterOn' = FALSE
    /\ exposurePinned' = FALSE
    /\ cvarsPatched' = FALSE
    /\ weatherFrozen' = FALSE
    /\ tempFiles' = FALSE
    /\ writer' = "none"
    /\ restored' = TRUE
    /\ txState' = "cleanup"
    /\ UNCHANGED <<tilesDone, lease, alive>>

AbortOrResizeBuffers ==
    /\ txState \in {"metering", "tiling", "stitching"}
    /\ alive
    /\ offCenterOn' = FALSE
    /\ exposurePinned' = FALSE
    /\ cvarsPatched' = FALSE
    /\ weatherFrozen' = FALSE
    /\ tempFiles' = FALSE
    /\ writer' = "none"
    /\ restored' = TRUE
    /\ txState' = "cleanup"
    /\ UNCHANGED <<tilesDone, published, lease, alive>>

FinishCleanup ==
    /\ txState = "cleanup"
    /\ writer = "none"
    /\ restored
    /\ lease' = FALSE
    /\ txState' = "done"
    /\ UNCHANGED <<tilesDone, exposurePinned, offCenterOn, cvarsPatched, weatherFrozen, tempFiles, published, writer, restored, alive>>

Done ==
    /\ txState = "done"
    /\ UNCHANGED vars

Next ==
    \/ BeginMetering
    \/ PinExposureAndStartTiles
    \/ CaptureNextTile
    \/ StitchAndPublish
    \/ AbortOrResizeBuffers
    \/ FinishCleanup
    \/ Done

Spec == Init /\ [][Next]_vars

\* ---- Safety Invariants ----
ExposurePinnedAcrossAllTiles ==
    txState = "tiling" => (exposurePinned /\ offCenterOn /\ cvarsPatched /\ weatherFrozen)

NoStuckOffCenterProjection ==
    (~lease \/ txState = "done") =>
        (~offCenterOn /\ ~exposurePinned /\ ~cvarsPatched /\ ~weatherFrozen /\ restored)

AtomicStitchedPublish ==
    published => tilesDone = TileCount

CleanupReturns ==
    txState = "done" => (~tempFiles /\ ~lease /\ writer = "none")
====
