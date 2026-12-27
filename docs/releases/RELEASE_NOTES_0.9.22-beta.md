### Deadlock Dolly v0.9.22-beta

**0.9.22-beta**

- **Deadlock Builds 6961 & 6962 (`Dec 25 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 25 updates (`6961` / `SourceRevision` `11368259` and `6962` / `SourceRevision` `11368286`) updated `client.dll` (`SizeOfImage` `0x4662000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6961` and `6962` `client.dll` contracts, Follow anchors (`0x28e37e0`, retaining `PLAYER_DATA_PREDICATE_SLOT` `0xae0`), gameplay effects hooks (`0x3517380`), Scene Sandbox light/shadow normalizers (`0x23A7C70`), confetti particle table (`0x18aa4a0`), and fog volume pins are relocated and live-verified across Fast Replay, Game Follow, and Stage Midtown.

- **Rebuilt Bundled CVar Unlocker & Synced Build 6961/6962 Steam Depot Provenance.**
  **Before:** builds `6961` and `6962` updated `server.dll` (`CCitadelGameConfiguration` secondary vtable `0x2d1ebf0` / `0x2d1ec10`) and Steam depot manifests (`1422451`, `1422452`, `1422456`), rejecting the previous `6960` unlocker binary and failing Dolly's stock configuration provenance check on launch.
  **After:** the bundled static-CRT cvar unlocker (`server.dll`) is rebuilt covering both builds `6961` and `6962` and `assets/editing/stock-provenance.json` (`62/64` reviewed depots) plus `assets/editing/profile.json` are synced, while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and exact `gameinfo.gi` restoration.
