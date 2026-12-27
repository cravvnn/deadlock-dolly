### Deadlock Dolly v0.9.29-beta

**0.9.29-beta**

- **Replay-Lift v2: Death Ragdolls, Full-Range NPCs & 1:1 Stock `.vpcf` FX + Tracers.**
  **Before:** lifting a replay span into Stage missed NPCs past entity index 512, dropped dying heroes when their ragdoll spawned, omitted replay ability particles and gunfire tracers, capped Stage FX at 32 cues, and failed to trigger from the in-game Lift to Stage button.
  **After:** Replay-Lift v2 captures hero death-to-ragdoll handoffs with full pitch/yaw/roll angles, discovers mid-span NPCs and ragdolls across the full entity range, lifts 1:1 stock Source 2 `.vpcf` ability effects and gunfire tracers pinned to Stage actor bones/muzzles with `CP0`–`CP3` keyframes, expands Stage FX capacity to 96 cues across the runtime and Anim timeline, and fixes in-game Lift to Stage dispatch and text wrapping.

- **Multi-Shot `.dlyfilm` Sequences & 4-Way In-Place Hot Switcher.**
  **Before:** editing a multi-shot montage across different replays or between Replay and Stage required closing and relaunching Deadlock for every shot.
  **After:** `.dlyfilm` sequences let you chain Replay and Stage shots and hot-switch across all four transitions (`Replay ↔ Replay`, `Stage ↔ Stage`, `Replay ↔ Stage`, `Stage ↔ Replay`) inside one Deadlock session without relaunching, with a collapsible **Film sequence** section in the in-game Export pill right above Render Queue.

- **Crash-Safe Multi-Shot Film Stitching & `.otio` / `.edl` Timeline Export.**
  **Before:** combining rendered shots into one edit or moving cuts and transitions into an external NLE had to be assembled manually outside Dolly.
  **After:** **Queue & stitch film** runs a crash-safe Render Queue DAG that renders each shot and stitches the final MP4 automatically (lossless stream copy for matching cuts, or normalized `xfade` / `acrossfade` with silent-track synthesis for dissolves, fades, wipes, and mixed audio), plus one-click OpenTimelineIO (`.otio`) and CMX 3600 (`.edl`) export.

- **Replay Weather Fix, Rack Focus Cinematic Playback Fix & Kara Desktop Export Polish.**
  **Before:** turning on Weather inside Deadlock replays (`map="start"`) failed to bake the map grid against `dl_midtown.vpk`, collapsing Weather hid its four sub-tab buttons, playing a cinematic with Citadel DOF + Rack Focus enabled without an explicit focus-distance track failed with `"Native effect count does not match the shot"`, and the desktop Film Sequence and Render Queue cards had mismatched button styling and extra right-hand whitespace.
  **After:** Replay weather resolves Deadlock's stock replay map aliases straight to `dl_midtown.vpk`, the four Weather sub-tabs (`Conditions`, `Sky and fog`, `Ground and lens`, `Particles`) stay pinned at the top of the Weather drawer, native playback accounts for Rack Focus's automatic focus-distance binding cleanly, and both desktop **Film Sequence** and **Render Queue** cards use matching full-width Kara rounded button bars.
