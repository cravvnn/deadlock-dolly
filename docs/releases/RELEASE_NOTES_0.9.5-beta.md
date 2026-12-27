### Deadlock Dolly v0.9.5-beta

**0.9.5-beta**

- **Deadlock Build 6915 (`Dec 19 2026`) Support Across Camera, Replay Stream, Follow & Effects.** *Before:* Deadlock's December 19 build `6915` updated `client.dll`, `engine2.dll`, and `server.dll`, blocking Native Camera, Fast Replay streaming, Follow target tracking, gameplay effects, confetti particles, and Scene Sandbox light/shadow pins. *After:* all reviewed `client.dll` (`0x447e000`) and `engine2.dll` (`0x907000`) contracts, Follow anchors, replay stream vtables/proofs, movie-audio clock hooks (`host_framerate` `0x8b5fa8`), gameplay-effects hooks, Scene Sandbox light/shadow normalizers, confetti particle table, and Steam depot provenance are relocated and verified for build `6915`.

- **Rebuilt Bundled CVar Unlocker for Build 6915 `server.dll`.** *Before:* Deadlock build `6915` shifted `server.dll` (`0x49f4000`) and its `CCitadelGameConfiguration` secondary vtable (`0x2be8be0`, slots `0x9c3c44` / `0x9c3c50` / `0x9c8580`), refusing the previous `6912` unlocker binary. *After:* the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6915` `server.dll` + `tier0.dll` (`1,424` pair/table checks and predecessor-mutant rejection), keeping `DollySafeGetConVarData` slot-43 bounds checking and clean `gameinfo.gi` restoration intact.
