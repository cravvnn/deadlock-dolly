---- MODULE PlayerCaptureRingCadence ----
EXTENDS Naturals
\* Bounded model of native/src/dolly_player_capture.cpp sequence ring,
\* authoredReplayTime cadence check, Present-thread slot-wait backpressure,
\* async SequenceWriter drain, and atomic terminal status publication.
\*
\* RingSize = 2 slots, Cap = 2 frames, MaxPhase = 3 monotonic replay phases.
VARIABLES slots, colorIndex, sealed, written, lastPhase, livePhase,
          presentPc, stall, cadenceLost, writerErr, stopFile, draining,
          watchdogExpired, terminal
vars == <<slots, colorIndex, sealed, written, lastPhase, livePhase,
          presentPc, stall, cadenceLost, writerErr, stopFile, draining,
          watchdogExpired, terminal>>

RingSize == 2
Cap == 3
MaxPhase == 4
Slots == 0..(RingSize - 1)
SlotStates == {"free", "prepared", "sealed_gpu", "writing"}

AnyPending == \E i \in Slots : slots[i] \in {"sealed_gpu", "writing"}

Init == /\ slots = [i \in Slots |-> "free"]
        /\ colorIndex = 0
        /\ sealed = 0
        /\ written = 0
        /\ lastPhase = 0
        /\ livePhase = 1
        /\ presentPc = "idle"
        /\ stall = FALSE
        /\ cadenceLost = FALSE
        /\ writerErr = FALSE
        /\ stopFile = FALSE
        /\ draining = FALSE
        /\ watchdogExpired = FALSE
        /\ terminal = "none"

\* Draw phase prepares the current free slot when livePhase strictly advances.
PrepareSlot ==
    /\ terminal = "none" /\ presentPc = "idle" /\ ~stall /\ ~draining
    /\ sealed < Cap
    /\ slots[colorIndex] = "free"
    /\ livePhase > lastPhase
    /\ slots' = [slots EXCEPT ![colorIndex] = "prepared"]
    /\ UNCHANGED <<colorIndex, sealed, written, lastPhase, livePhase, presentPc,
                   stall, cadenceLost, writerErr, stopFile, draining,
                   watchdogExpired, terminal>>

\* Present begins sealing the prepared slot.
PresentEnterSeal ==
    /\ terminal = "none" /\ presentPc = "idle" /\ ~stall
    /\ sealed < Cap
    /\ slots[colorIndex] = "prepared"
    /\ presentPc' = "sealing"
    /\ UNCHANGED <<slots, colorIndex, sealed, written, lastPhase, livePhase,
                   stall, cadenceLost, writerErr, stopFile, draining,
                   watchdogExpired, terminal>>

\* Present seals the prepared slot when livePhase strictly advances.
PresentSealOk ==
    /\ presentPc = "sealing"
    /\ livePhase > lastPhase
    /\ slots' = [slots EXCEPT ![colorIndex] = "sealed_gpu"]
    /\ sealed' = sealed + 1
    /\ lastPhase' = livePhase
    /\ livePhase' = IF livePhase < MaxPhase THEN livePhase + 1 ELSE livePhase
    /\ colorIndex' = (colorIndex + 1) % RingSize
    /\ presentPc' = IF (sealed + 1 < Cap /\ slots[(colorIndex + 1) % RingSize] # "free")
                    THEN "waiting_slot" ELSE "idle"
    /\ UNCHANGED <<written, stall, cadenceLost, writerErr, stopFile, draining,
                   watchdogExpired, terminal>>

\* Present detects non-advancing or inconsistent live clock -> cadenceLost + stall.
PresentSealCadenceFail ==
    /\ presentPc = "sealing"
    /\ ~cadenceLost
    /\ cadenceLost' = TRUE
    /\ stall' = TRUE
    /\ slots' = [slots EXCEPT ![colorIndex] = "free"]
    /\ presentPc' = "idle"
    /\ UNCHANGED <<colorIndex, sealed, written, lastPhase, livePhase, writerErr,
                   stopFile, draining, watchdogExpired, terminal>>

\* gpu_poll hands a sealed GPU slot to the async SequenceWriter (or retires it on stall).
GpuPollRetire(i) ==
    /\ slots[i] = "sealed_gpu"
    /\ IF stall
       THEN slots' = [slots EXCEPT ![i] = "free"]
       ELSE slots' = [slots EXCEPT ![i] = "writing"]
    /\ UNCHANGED <<colorIndex, sealed, written, lastPhase, livePhase, presentPc,
                   stall, cadenceLost, writerErr, stopFile, draining,
                   watchdogExpired, terminal>>

\* SequenceWriter drains a queued frame (incrementing written unless failed).
WriterComplete(i) ==
    /\ slots[i] = "writing"
    /\ slots' = [slots EXCEPT ![i] = "free"]
    /\ written' = IF ~writerErr /\ written < Cap THEN written + 1 ELSE written
    /\ UNCHANGED <<colorIndex, sealed, lastPhase, livePhase, presentPc, stall,
                   cadenceLost, writerErr, stopFile, draining, watchdogExpired,
                   terminal>>

\* SequenceWriter hits disk/write error -> writerErr + stall.
WriterFail(i) ==
    /\ slots[i] = "writing"
    /\ ~writerErr
    /\ slots' = [slots EXCEPT ![i] = "free"]
    /\ writerErr' = TRUE
    /\ stall' = TRUE
    /\ UNCHANGED <<colorIndex, sealed, written, lastPhase, livePhase, presentPc,
                   cadenceLost, stopFile, draining, watchdogExpired, terminal>>

\* External stop marker (dolly_owner_stop.txt) dropped by Python recorder.
DropStopFile ==
    /\ terminal = "none" /\ ~stopFile
    /\ stopFile' = TRUE
    /\ draining' = TRUE
    /\ UNCHANGED <<slots, colorIndex, sealed, written, lastPhase, livePhase,
                   presentPc, stall, cadenceLost, writerErr, watchdogExpired,
                   terminal>>

\* CaptureProgressWatchdog expires while Present waits on a busy slot.
WatchdogExpire ==
    /\ presentPc = "waiting_slot" /\ ~watchdogExpired
    /\ watchdogExpired' = TRUE
    /\ stall' = TRUE
    /\ UNCHANGED <<slots, colorIndex, sealed, written, lastPhase, livePhase,
                   presentPc, cadenceLost, writerErr, stopFile, draining,
                   terminal>>

\* Present exits the slot-wait loop once the target slot frees or capture stops.
PresentExitWait ==
    /\ presentPc = "waiting_slot"
    /\ (slots[colorIndex] = "free" \/ stall \/ draining \/ watchdogExpired)
    /\ presentPc' = "idle"
    /\ UNCHANGED <<slots, colorIndex, sealed, written, lastPhase, livePhase,
                   stall, cadenceLost, writerErr, stopFile, draining,
                   watchdogExpired, terminal>>

\* tick() publishes terminal status atomically once all in-flight slots drained.
TickPublishTerminal ==
    /\ terminal = "none"
    /\ presentPc = "idle"
    /\ ~AnyPending
    /\ (stopFile \/ sealed = Cap \/ stall \/ writerErr)
    /\ terminal' = IF (~stall /\ ~cadenceLost /\ ~writerErr /\ written = Cap /\ sealed = Cap)
                   THEN "complete" ELSE "failed"
    /\ UNCHANGED <<slots, colorIndex, sealed, written, lastPhase, livePhase,
                   presentPc, stall, cadenceLost, writerErr, stopFile, draining,
                   watchdogExpired>>

\* Present waits on a busy slot or idles once terminal.
WaitOrDone ==
    /\ (terminal # "none" \/ presentPc = "waiting_slot")
    /\ UNCHANGED vars

Next == \/ PrepareSlot \/ PresentEnterSeal \/ PresentSealOk \/ PresentSealCadenceFail
        \/ (\E i \in Slots : GpuPollRetire(i) \/ WriterComplete(i) \/ WriterFail(i))
        \/ DropStopFile \/ WatchdogExpire \/ PresentExitWait \/ TickPublishTerminal
        \/ WaitOrDone

Fairness ==
    /\ (\A i \in Slots : WF_vars(GpuPollRetire(i)) /\ WF_vars(WriterComplete(i)))
    /\ WF_vars(PresentSealOk)
    /\ WF_vars(PresentExitWait)
    /\ WF_vars(TickPublishTerminal)

Spec == Init /\ [][Next]_vars /\ Fairness

TypeOK ==
    /\ slots \in [Slots -> SlotStates]
    /\ colorIndex \in Slots
    /\ sealed \in 0..Cap
    /\ written \in 0..Cap
    /\ lastPhase \in 0..MaxPhase
    /\ livePhase \in 1..MaxPhase
    /\ presentPc \in {"idle", "sealing", "waiting_slot"}
    /\ stall \in BOOLEAN
    /\ cadenceLost \in BOOLEAN
    /\ writerErr \in BOOLEAN
    /\ stopFile \in BOOLEAN
    /\ draining \in BOOLEAN
    /\ watchdogExpired \in BOOLEAN
    /\ terminal \in {"none", "complete", "failed"}

NoBusySlotOverwrite ==
    presentPc = "sealing" => slots[colorIndex] \in {"free", "prepared"}

StrictMonotonicSealedPhase ==
    (~cadenceLost /\ sealed > 0) => lastPhase >= sealed

CompleteRequiresExactCap ==
    terminal = "complete" => (written = Cap /\ sealed = Cap /\ ~stall /\ ~cadenceLost /\ ~writerErr)

NoPresentWaitDeadlock ==
    [](presentPc = "waiting_slot" => <>(presentPc = "idle"))

CaptureTerminates ==
    []((stopFile \/ sealed = Cap \/ stall \/ writerErr) => <>(terminal \in {"complete", "failed"}))
====
