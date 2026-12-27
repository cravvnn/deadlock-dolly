### Deadlock Dolly v0.9.14-beta

**0.9.14-beta**

- **Deadlock Build 6950 (`Dec 23 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 23 build `6950` grew `client.dll` (`SizeOfImage` `0x4655000` -> `0x4658000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6950` `client.dll` contracts, Follow anchors (`0x28de7c0`), gameplay effects hooks (`0x350fe10`), Scene Sandbox light/shadow normalizers (`0x23A2AE0`), confetti particle table (`0x18a55c0`), fog volume pins, and Steam depot provenance are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Rebuilt Bundled CVar Unlocker for Build 6950 `server.dll`.**
  **Before:** Deadlock build `6950` grew `server.dll` (`0x4c0c000` -> `0x4c12000`, `CCitadelGameConfiguration` secondary vtable `0x2d18b08`), refusing the previous `6947` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6950` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942`/`6947` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6947` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).
