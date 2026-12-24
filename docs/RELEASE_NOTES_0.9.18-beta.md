### Deadlock Dolly v0.9.18-beta

**0.9.18-beta**

- **Deadlock Build 6957 (`Dec 24 2026`) Steam Depot Provenance Support.**
  **Before:** Deadlock's December 24 build `6957` (`SourceRevision` `11367257`, `BuildID` `27653490`) rotated content depot `1422456` to manifest `5950701031500009465`, blocking Dolly launch on installs whose Steam `depotcache` does not retain the new manifest alongside the game library.
  **After:** `assets/editing/stock-provenance.json` (`58/64` reviewed depots) and `assets/editing/profile.json` pin build `6957`'s depot manifest (`1422456_5950701031500009465`) directly so editing sessions admit cleanly via `reviewed_installed_depots` across all Steam library layouts.

- **Verified Unchanged Build 6957 Binaries, Unlocker, Configs & Panorama UI.**
  **Before:** build `6957` bumped `steam.inf` and four `pak01` VPK chunks without an explicit build `6957` verification record.
  **After:** `client.dll`, `server.dll` (and bundled static-CRT cvar unlocker), `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs (`gameinfo.gi`, `cfg/`), `video_defaults_0..3.txt`, and Panorama UI are confirmed byte-identical to build `6956` and live-verified across Stage Midtown and Fast Replay with exact `gameinfo.gi` restoration.
