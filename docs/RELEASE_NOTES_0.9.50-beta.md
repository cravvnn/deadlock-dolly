### Deadlock Dolly v0.9.50-beta

**0.9.50-beta**

- **Deadlock Build 6969 Support (January 1, 2027 Patch).**
  **Before:** Deadlock Build `6969` (`VersionDate Jan 01 2027 15:20:04`, `Steam buildid 27844057`) shipped new Steam depot manifests (`1422451`, `1422452`, `1422456`) and an updated `server.dll`, leaving `stock-provenance.json` and `definitions.json` stale for installs without cached Steam manifests.
  **After:** added Build `6969`'s reviewed Steam depot triple to `assets/editing/stock-provenance.json`, `assets/editing/profile.json`, and `definitions.json`, and verified that all 11 reviewed client, engine, renderer, audio, Panorama, particle, mesh, resource, and filesystem modules plus `pak01_dir.vpk` and `gameinfo.gi` match Build `6968` byte-for-byte.

- **Full Offline & Live Verification On Deadlock Build 6969.**
  **Before:** Build `6969` had not yet been checked end-to-end across compiled native feature surfaces or live Replay and Stage sessions.
  **After:** verified all 22/22 compiled feature surfaces via `tools/check_game_update.py --require-compiled` and live-tested Replay (`12/12` hero roster, bottom player selector, standalone overhead health bars & names, 256-bone Bone Camera & Bone Picker, Follow/POV/Projectile Follow v3) and in-place Stage (`dl_hideout` train `func_mover` sync and Stage overhead bars) on Build `6969`.
