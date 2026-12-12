### Deadlock Dolly v0.8.22-beta

**0.8.22-beta**

- **Support for Deadlock build 6912 (Dec 11 2026 hotfix).** *Before:* launching Replay or Stage mode after Deadlock's build 6912 update stopped with an unsupported game build message because `client.dll`, `engine2.dll`, and `server.dll` changed. *After:* Dolly updates its client and engine profiles, replay-stream and movie-audio tables, runtime contracts, gameplay-effects filter, particle table, Scene Builder light/shadow pins, cvar unlocker (`server.dll`), and stock provenance for build 6912 (live-verified on build 6912 Stage Midtown) while preserving support for earlier reviewed builds.

- **Fix intermittent hideout startup crash (`WinError 10054`).** *Before:* running `cvar_unhide` during hideout startup walked ConVar indices past the end of `tier0.dll`'s `CCvar` linked list; whenever the trailing slot held `0xffffffff` instead of zero, Deadlock crashed with an access violation and dropped the console connection (`[WinError 10054]`). *After:* Dolly's `ICvar` adapter bounds-checks `GetConVarData` against the reviewed `CCvar` list layout, skips freed slots cleanly, and rejects non-pointer sentinels so hideout startup completes reliably.

- **Direct VPK stand-idle poses & rig attachment fixes.** *Before:* built-in stand-idle pose presets could drift from current Deadlock hero animations, and `baba`'s offhand prop attached to `hand_R` instead of the nearest hand. *After:* all 56 hero and NPC stand-idle presets are sampled directly from Deadlock's `pak01_dir.vpk` animations, `baba`'s offhand attachment resolves cleanly to `hand_L`, and face expressions use consistent default eye ranges with VPK-audited jaw limits.
