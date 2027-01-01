### Deadlock Dolly v0.9.49-beta

**0.9.49-beta**

- **Stopped Stock Deadlock HUD From Popping Up On Bone Camera / Bone Picker Attach.**
  **Before:** attaching to a hero with Bone Picker or `Attach here` mapped live HUD presets to `POV` (`Full HUD`, turning on `citadel_hud_visible 1`, viewmodels, and own-health HUD), causing Valve's entire replay UI to pop back onto screen every time you detached and reattached.
  **After:** Bone Camera / Bone Picker attach preview now maps to the `Follow` camera kind (defaulting to `No HUD`, matching shot playback and export), verified live across repeated attach, detach, and reattach cycles on Deadlock Build `6968`.

- **Scoped Live `POV` HUD Presets Strictly To Active Player POV.**
  **Before:** `_active_live_hud_kind` classified `Bone Camera` preview and any free or `Hero chase` view as `POV` whenever Export -> Source happened to be set to `Player POV`, allowing HUD preset updates outside Player POV to reveal the full game HUD unexpectedly.
  **After:** live HUD preset resolution now treats `Bone Camera` preview and `Hero chase` as `Follow` and free camera as `Free`, reserving `POV` HUD presets exclusively for active `Player POV` follow or playback/recording.
