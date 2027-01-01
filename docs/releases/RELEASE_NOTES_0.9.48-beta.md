### Deadlock Dolly v0.9.48-beta

**0.9.48-beta**

- **Standalone Overhead Health Bars & Player Names Toggle.**
  **Before:** the Scene appearance checkbox (*Hide floating health bars*) was inverted, did not control `citadel_unit_status_enabled` or player name visibility, and could not show floating health bars and player names independently of Valve's main HUD in Replay or Stage mode.
  **After:** replaced it with a positive **Overhead health bars & names** toggle in Look -> Scene appearance that shows or hides floating health bars and player names cleanly on their own (with zero Valve HUD when No HUD is active, or hidden under Spectator HUD), suppresses them automatically during non-Color auxiliary layer passes, and clears Stage photomode blocking when enabled.

- **Streamlined Player POV Workflow & Projectile Follow v3.**
  **Before:** shooting Player POV clips required manually pausing the replay, switching the export source away from camera paths, and juggling separate duration controls, while Projectile Follow used wall-clock timing, could lock onto other players' projectiles, and had no lateral framing angles or live telemetry.
  **After:** single-click Follow auto-switches the export source to Player POV when fewer than two camera keys exist, `Prepare POV` auto-pauses playing replays, added **Preview POV**, **Bake POV to Camera Path** (RDP curve bake), editable custom durations, inline In/Out/Clear take controls, and POV stills/Hero+plate exports; Projectile Follow v3 adds followed-hero owner filtering (fixing the `C_BasePlayerPawn` schema crash on Build `6968`), deterministic replay-time `dt`, **Behind / Side / Front** angles with lateral offset, live telemetry, and Target Lock.

- **Fixed Stage Live Map Prop Desync (Hideout Train & Movers).**
  **Before:** exporting Stage clips on maps with moving scene entities such as the Hideout train drifted out of sync with live preview because shutter sub-steps were not multiplied into `host_framerate`, speed curves did not sync `host_timescale`, and `func_mover` entities kept running during recording setup.
  **After:** Stage `Players` captures multiply step FPS by shutter sub-steps and retain shutter sampling on non-frozen takes, speed and curve playback journals and syncs `host_timescale`, and `func_mover` entities pause and resume cleanly across recording setup, stop, error, and disconnect paths.

- **Cinematography, Atmosphere, Hotkeys & ReShade Improvements.**
  **Before:** `EffectsBlack` / `EffectsWhite` matte plates lacked shutter motion blur, `All lights off` could dim metal surfaces and props instead of just emissive bulbs and signs, camera keys could not be jumped to directly with number keys, and ReShade depth/shader setup and hotkey conflicts had to be checked manually.
  **After:** enabled SDR shutter motion blur on `EffectsBlack` / `EffectsWhite` matte plates (preserving exact difference matting), narrowed `All lights off` to real lights and emissive windows/neon/lamp bulbs, added `1..0` / `Shift+1..0` direct camera key jumps, feathered snow overhang edges with crystal sparkle, added ReShade Reversed-Z Depth setup and shader-pack scanning, and added a same-scope conflict banner plus collapsible visual keyboard map on the Controls page.
