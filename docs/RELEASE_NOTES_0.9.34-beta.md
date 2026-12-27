### Deadlock Dolly v0.9.34-beta

**0.9.34-beta**

- **Preserve Full HUD / Camera-Mode HUD Preset During Player POV Recording.**
  **Before:** starting a **Player POV** recording dropped the project's `HUD follows camera mode` preset (such as `POV → Full HUD` or `Spectator HUD`) and unconditionally hid the in-game HUD the moment **Record POV** was pressed.
  **After:** **Player POV** recordings now inherit the active `HUD follows camera mode` preset and apply it on Color takes (keeping **Full HUD** or **Spectator HUD** visible throughout the recording), while auxiliary export plates (`world`, `players`, `effects`, `sky`, `depth`) still stay cleanly hidden so mattes never bake HUD elements.

- **Restored README Icon Badges & Instant Latest-Release Badge.**
  **Before:** `README.md` used plain header links, repeated headline text in the subheader, and relied on a dynamic GitHub API Shields.io badge that frequently stalled or failed to load.
  **After:** `README.md` restores the icon badge buttons (`Download`, `Guides`, `Discord`, `Sponsor`, `Report an issue`), switches the release badge to an instant static CDN badge, and tightens the intro copy for cleaner reading.
