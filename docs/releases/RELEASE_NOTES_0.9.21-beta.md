### Deadlock Dolly v0.9.21-beta

**0.9.21-beta**

- **Deadlock Build 6960 (`Dec 24 2026`) Support & Rebuilt Bundled CVar Unlocker.**
  **Before:** Deadlock's December 24 build `6960` (`SourceRevision` `11368011`, Steam `BuildID` `27661533`) updated `client.dll`, `server.dll` (`CCitadelGameConfiguration` secondary vtable `0x2d1ec10`), and Steam depots `1422451`/`1422452`/`1422456`, blocking editing launches and rejecting the previous `6959` unlocker binary.
  **After:** all reviewed build `6960` `client.dll` contracts, Follow anchors (`0x28e3810`), gameplay effects, Scene Sandbox normalizers, confetti tables, fog volumes, and Steam depot provenance (`60/64` reviewed depots) are synced alongside a rebuilt static-CRT bundled cvar unlocker (`server.dll`).

- **Shifted `C_BasePlayerPawn` Virtual Slot (`0xad8` -> `0xae0`) & Live Build 6960 Verification.**
  **Before:** build `6960` inserted a virtual method at `+0x730` on `C_BasePlayerPawn` / `C_CitadelObserverPawn`, shifting Follow's `PLAYER_DATA_PREDICATE_SLOT` by `+8` bytes (`0xad8` to `0xae0`) and invalidating the previous Follow anchor spans.
  **After:** `PLAYER_DATA_PREDICATE_SLOT` (`0xae0`) and the affected Follow anchor spans are updated against the build `6960` binary, while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI are live-verified across Fast Replay, Game Follow, and Stage Midtown.
