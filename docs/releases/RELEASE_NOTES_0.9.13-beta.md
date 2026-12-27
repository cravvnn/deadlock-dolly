### Deadlock Dolly v0.9.13-beta

**0.9.13-beta**

- **Deadlock Build 6947 (`Dec 22 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 22 build `6947` grew `client.dll` (`SizeOfImage` `0x4654000` -> `0x4655000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6947` `client.dll` contracts, Follow anchors (`0x28dc9c0`), gameplay effects hooks (`0x350ddf0`), Scene Sandbox light/shadow normalizers (`0x23A1520`), confetti particle table (`0x18a4000`), and fog volume pins are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, and `soundsystem.dll` keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Updated Stock Editing Config & Steam Depot Provenance for Build 6947.**
  **Before:** Build `6947` updated Deadlock's stock `steam_input_manifest.vdf` (adding `Item5` Steam Input bindings) alongside new Steam depot manifests, triggering Dolly's stock config integrity check on launch.
  **After:** `assets/editing/cfg/steam_input_manifest.vdf`, `cfg-manifest.json`, `stock-provenance.json`, and `profile.json` are synced to build `6947` so editing sessions verify cleanly while keeping stock `gameinfo.gi`, video defaults, and Panorama UI intact.

- **Rebuilt Bundled CVar Unlocker for Build 6947 `server.dll`.**
  **Before:** Deadlock build `6947` shifted `server.dll` (`0x4c0c000`, `CCitadelGameConfiguration` secondary vtable `0x2d15248`), refusing the previous `6942` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6947` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6942` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).
