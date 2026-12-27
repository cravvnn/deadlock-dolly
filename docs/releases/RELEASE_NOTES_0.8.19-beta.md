### Deadlock Dolly v0.8.19-beta

**0.8.19-beta**

- **Support for Deadlock build 6909 (Dec 10 2026 hotfix).** *Before:* launching Replay or Stage mode after Deadlock's build 6909 update stopped with an unsupported game build message because `client.dll` and `server.dll` changed. *After:* Dolly updates its client profile, runtime contracts, gameplay-effects filter, particle table, Scene Builder light/shadow pins, cvar unlocker (`server.dll`), and stock provenance for build 6909 (live-verified on build 6909 Stage Midtown) while preserving support for earlier reviewed builds.

- **Classic map (no snow) launch option for Replay and Stage.** *Before:* in-progress edits and renders on the winter update had no built-in way to turn off seasonal snow or recover the pre-winter map look without manually running console commands or editing game files. *After:* Launch Setup adds a **Classic map (no snow)** toggle that immediately disables falling snow and snow footsteps (`r_citadel_snow 0`, `citadel_snow_footstep_material_enable 0`) and swaps the winter skybox back to classic dusk inside Dolly's session-only overlay (restored cleanly on exit), plus an optional one-time **Full map** cache of pre-winter build 6899 `dl_midtown.vpk` and `dl_hideout.vpk` (via Steam QR sign-in with pinned DepotDownloader) that hardlinks cleanly on Deadlock's own drive without modifying your Steam install.

- **Renamed the primary sidebar tab to Home.** *Before:* the first navigation tab in the desktop UI was labeled **Replay** even though it houses both Replay and Stage launch setups. *After:* the sidebar tab is now **Home** with a matching outline house icon, and the page title switches cleanly between **Replay & Shots** and **Stage & Shots**.
