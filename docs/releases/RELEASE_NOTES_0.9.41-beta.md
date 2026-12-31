### Deadlock Dolly v0.9.41-beta

**0.9.41-beta**

- **Synchronized POV HUD Animations & Real-Time FFmpeg Recording.**
  **Before:** fixed-step POV exports stepped Deadlock's game clock by `host_framerate` while Panorama HUD animations still ran on wall-clock time (making HUD pulses and flashes speed up 3x to 20x in the exported video), and non-fixed-step FFmpeg recordings discarded the entire MP4 if even a single source frame dropped.
  **After:** Dolly now locks `panorama.dll` and `panoramauiclient.dll` to the active `host_framerate` during fixed-step exports so HUD elements animate at true video cadence, and real-time (non-fixed-step) FFmpeg color exports hold the previous frame across brief game hitches to preserve exact duration and complete cleanly instead of discarding the clip.

- **Working `Ally-green / Enemy-red HUD` in Replays.**
  **Before:** Deadlock's spectator replay controller always reports team `1`, causing the game's HUD, minimap, killfeed, and healthbar color checks to stay locked on Spectator Amber/Sapphire even with **Ally-green / Enemy-red HUD** enabled.
  **After:** **Ally-green / Enemy-red HUD** now switches replay HUD healthbars, in-world enemy markers, killfeed, and minimap team rings and enemy ziplines cleanly to POV Ally-Green / Enemy-Red relative to the observed hero without disturbing spectator controls or health-HUD handoff, and restores automatically on disable or exit.

- **ReShade 6.9.1 Shader Priority, Clean Logs & One-Click `Open ReShade log`.**
  **Before:** Dolly's bundled shaders appeared ahead of user `Custom` and added FX folders in `ReShade.ini` (allowing older bundled headers to shadow newer ReShade 6.9.1 packs), older ReShade 6.x runtimes logged a false API-version error on startup, and `ReShade.log` was hidden in `%APPDATA%` without appearing in Dolly's log or Diagnostics ZIP.
  **After:** `Custom` and added FX folders now take precedence over bundled shaders (including migrating existing `ReShade.ini` files), Dolly probes the runtime's matching ReShade 6.x API first for clean logs, **Settings > ReShade** adds an **Open ReShade log** button and automatically surfaces failing `.fx` shader names and compiler errors in Settings and the Activity Log, and **Export diagnostics** automatically bundles `ReShade.log` and `ReShade.ini`.
