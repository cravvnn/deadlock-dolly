### Deadlock Dolly v0.9.16-beta

**0.9.16-beta**

- **Deadlock Build 6954 (`Dec 23 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 23 build `6954` updated `client.dll` (`SizeOfImage` `0x4659000`, `SourceRevision` `11367024`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6954` `client.dll` contracts, Follow anchors (`0x28df7b0`), gameplay effects hooks (`0x3510dd0`), Scene Sandbox light/shadow normalizers (`0x23A3090`), confetti particle table (`0x18a5b70`), fog volume pins, and Steam depot provenance are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Rebuilt Bundled CVar Unlocker for Build 6954 `server.dll`.**
  **Before:** Deadlock build `6954` updated `server.dll` (`0x4c11000` -> `0x4c12000`, `CCitadelGameConfiguration` secondary vtable `0x2d19bb8`), refusing the previous `6953` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6954` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942`/`6947`/`6950`/`6953` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6953` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).
