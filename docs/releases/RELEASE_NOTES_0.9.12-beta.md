### Deadlock Dolly v0.9.12-beta

**0.9.12-beta**

- **Deadlock Build 6942 (`Dec 22 2026`) Support Across Camera, Replay Stream, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 22 build `6942` updated `client.dll`, `engine2.dll`, `soundsystem.dll`, and `server.dll`, blocking Native Camera, Fast Replay streaming, Follow target tracking, gameplay effects, confetti particles, and Scene Sandbox light/shadow pins.
  **After:** all reviewed `client.dll` (`0x4654000`) and `engine2.dll` (`0x907000`) contracts, Follow anchors, replay stream vtables/proofs, gameplay effects hooks, Scene Sandbox light/shadow normalizers (`0x23A0D30`), confetti particle table (`0x18a38b0`), fog volume pins, and Steam depot provenance are relocated and live-verified on build `6942`.

- **Updated Sound Capture & Movie-Audio Support for Build 6942 `soundsystem.dll`.**
  **Before:** Build `6942` updated `soundsystem.dll` (`SizeOfImage` grew from `0x6c0000` to `0x6c1000`, relocating `vmix_start`, `event_name`, and the voice table from `0x658f80` to `0x658fc0`), preventing exact sound-capture matching and fixed-step movie-audio pairing.
  **After:** all five audio hooks and five voice-table references (`0x658fc0`) are re-verified in `soundsystem-2026-12-22-6942.json`, paired with build `6942` `engine2.dll` in `bridge_win.cpp`, tested against the real `soundsystem.dll` image, and live-verified (`pcm-sample-map-v1`) in Stage Midtown and Fast Replay.

- **Rebuilt Bundled CVar Unlocker for Build 6942 `server.dll`.**
  **Before:** Deadlock build `6942` shifted `server.dll` (`0x4c0c000`, `CCitadelGameConfiguration` secondary vtable `0x2d15288`), refusing the previous `6940` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6942` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).
