### Deadlock Dolly v0.9.17-beta

**0.9.17-beta**

- **Deadlock Build 6956 (`Dec 24 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 24 build `6956` updated `client.dll` (`SizeOfImage` `0x4659000`, `SourceRevision` `11367165`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6956` `client.dll` contracts, Follow anchors (`0x28df7b0`), gameplay effects hooks (`0x3510ce0`), Scene Sandbox light/shadow normalizers (`0x23A3710`), confetti particle table (`0x18a5ef0`), and fog volume pins are relocated and live-verified across Stage Midtown and Fast Replay.

- **Synced Build 6956 Steam Depot Provenance & Verified Unchanged Unlocker/Engine Pairing.**
  **Before:** Deadlock build `6956` updated Steam depot manifests (`1422451`, `1422452`, `1422456`), failing Dolly's stock configuration provenance check on launch.
  **After:** `assets/editing/stock-provenance.json` and `assets/editing/profile.json` are synced to build `6956` while unchanged `server.dll` (bundled static-CRT cvar unlocker), `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks, `pcm-sample-map-v1` movie-audio pairing, and exact `gameinfo.gi` restoration across Stage Midtown and Fast Replay.
