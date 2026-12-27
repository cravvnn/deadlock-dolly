### Deadlock Dolly v0.9.15-beta

**0.9.15-beta**

- **Deadlock Build 6953 (`Dec 23 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 23 build `6953` grew `client.dll` (`SizeOfImage` `0x4658000` -> `0x4659000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6953` `client.dll` contracts, Follow anchors (`0x28df7d0`), gameplay effects hooks (`0x3510dd0`), Scene Sandbox light/shadow normalizers (`0x23A2F40`), confetti particle table (`0x18a5a20`), fog volume pins, and Steam depot provenance are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Rebuilt Bundled CVar Unlocker for Build 6953 `server.dll`.**
  **Before:** Deadlock build `6953` updated `server.dll` (`0x4c12000` -> `0x4c11000`, `CCitadelGameConfiguration` secondary vtable `0x2d19b28`), refusing the previous `6950` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6953` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942`/`6947`/`6950` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6950` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).

- **Hide Panorama Client Status Banners in Stage & Replay Captures.**
  **Before:** Deadlock's `CitadelClientStatus` overlays (such as the top-left `UPDATE AVAILABLE / DOWNLOAD ON STEAM` badge and GC/Steam/matchmaking notices) stayed visible in recordings even when `citadel_hud_visible` was `0`.
  **After:** Dolly's bundled Panorama UI override (`pak02_dir.vpk`) collapses all seven `CitadelClientStatus` banners during Stage and Replay sessions so captures stay clean even if Valve pushes a hotfix mid-render.

- **Raise `shot.json` Sidecar Audit Cap to 40 MiB for Long Captures.**
  **Before:** fixed-step takes longer than a few minutes produced `shot.json` sidecars larger than the old 1 MiB audit read cap, emitting a false missing-sidecar warning on valid long captures.
  **After:** `export_audit`, `movie_audio`, and `player_layer` share a 40 MiB sidecar cap matching the native 262,144-frame camera limit so hour-long 60 FPS captures audit cleanly.
