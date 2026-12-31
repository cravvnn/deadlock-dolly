### Deadlock Dolly v0.9.40-beta

**0.9.40-beta**

- **Faster Deadlock Update Support & Built-In Native ConVar Unlocking.**
  **Before:** most Deadlock hotfixes required rebuilding and shipping a new patched `server.dll` cvar unlocker and a new `Dolly.exe` release, and several native feature tables relied on hardcoded per-build addresses.
  **After:** Native mode now unlocks hidden and development ConVars directly inside `tier0.dll` and forwards straight to Deadlock's own `server.dll`, converts Confetti, Map Edit, Gameplay Effects, Scene Sandbox normalizers, and DX11 renderer diagnostics to runtime locators (restoring build `6965` queue diagnostics), and upgrades remote `definitions.json` to ABI 5 with additive runtime contracts and Steam depot entries so ordinary game hotfixes can be supported with a fast data update instead of a full rebuild.

- **Smoother Replay Lift, Longer Live Hero Takes & Clean 4-Way Session Switching.**
  **Before:** Replay Lift and Live Hero Take flushes ran on the main native bridge worker thread (pausing responsiveness), Live Takes silently stopped at 150 seconds while pre-allocating ~147 MB upfront, leftover capture IPC files could affect another launch, and switching worlds in-place could carry over stale map edits, weather, post-FX, or camera cuts.
  **After:** Replay Lift and Live Take pose solving now run on joinable background threads with live-PID-safe IPC handling, Live Takes allocate in smaller chunks up to 600 seconds and warn explicitly if the duration cap is reached, Replay Lift supports clean cancellation and exit detection, and switching between Replay, Stage, and maps clears all active wire overlays and camera cuts with fail-closed timeouts.

- **DX11 Resize Safety, Atomic Video Sidecars, Fast Replay Recovery & Demo Repair Fixes.**
  **Before:** resizing or Alt-Tabbing Deadlock could leak GPU pipeline references or mark a truncated recording as completed, sidecar write failures could leave orphaned MP4s behind, a Fast Replay server crash while playing could stall playback, per-PID movie-audio markers stayed in `%TEMP%` after exit, and demo repair skipped multi-snapshot delta checks or ignored corrupt protobuf packets.
  **After:** DX11 resize and device-reset share one complete GPU teardown with refcounted depth resources and cleanly stoppable custom-mesh workers, mid-take resizes and sidecar failures fail atomically without leaving orphaned recordings (while preserving finalized takes and foreign files), Fast Replay detaches cleanly on server death without trapping Deadlock, per-PID movie-audio markers and dead-session `gameinfo.gi` entries clean up cleanly on exit, and Go demo repair validates protobuf decoding and scans multi-FullPacket deltas.
