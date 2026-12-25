### Deadlock Dolly v0.9.23-beta

**0.9.23-beta**

- **Deadlock Build 6965 (`Dec 25 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 25 build `6965` (`SourceRevision` `11368517`, Steam `BuildID` `27678042`) updated `client.dll` (`SizeOfImage` `0x4663000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6965` `client.dll` contracts, Follow anchors (`0x28e47c0`, retaining `PLAYER_DATA_PREDICATE_SLOT` `0xae0`), gameplay effects hooks (`0x3518400`), Scene Sandbox light/shadow normalizers (`0x23A7D10`), confetti particle table (`0x18aa630`), and fog volume pins are relocated and live-verified across Fast Replay, Game Follow, and Stage Midtown.

- **Rebuilt Bundled CVar Unlocker & Synced Build 6965 Steam Depot Provenance.**
  **Before:** build `6965` updated `server.dll` (`SizeOfImage` `0x4c1e000`, `CCitadelGameConfiguration` secondary vtable `0x2d1fcb8`) and Steam depot manifests (`1422451`, `1422452`, `1422456`), rejecting the previous `6962` unlocker binary and failing Dolly's stock configuration provenance check on launch.
  **After:** the bundled static-CRT cvar unlocker (`server.dll`) is rebuilt covering build `6965` and `assets/editing/stock-provenance.json` (`63/64` reviewed depots) plus `assets/editing/profile.json` are synced, while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and exact `gameinfo.gi` restoration.
