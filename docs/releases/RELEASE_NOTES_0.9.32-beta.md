### Deadlock Dolly v0.9.32-beta

**0.9.32-beta**

- **Loop-Free Track Path Default & In-Game Path Curve Selector.**
  **Before:** new shots defaulted to unclamped global `Spline` interpolation, which swung camera paths into wide loops through geometry whenever keyframe spacing or timing was uneven, and switching path curve modes required alt-tabbing to the desktop window.
  **After:** new shots default to loop-free **Track** interpolation (existing saved shots preserve their saved curve mode), and the in-game **Camera** drawer now exposes **Path curve** (`Track`, `Spline`, `Smooth`, `Linear`) synced bidirectionally with the desktop editor.

- **Pose-Only Replace Plus Dedicated Move-Time Replace (`Move here`).**
  **Before:** replacing a selected camera always kept its original timestamp, so scrubbing to a new replay moment or Anim playhead and replacing could not retime the keyframe.
  **After:** **Replace** remains pose-only for safe in-place reframing, while a new **Move here** / **Move & replace** action in the desktop Camera tab, in-game Campaths footer, and Anim timeline right-click menu updates both pose and timestamp (cleanly shifting `start_tick` and all shot keys/tracks when moving earlier than the shot start, syncing to the Stage Anim playhead, and refusing duplicate timestamps).

- **Follow / Player POV Recording Tick-Sync & Stage Playback Crash Fix.**
  **Before:** paused Player POV recordings could time out after 8 seconds when Fast Replay's stream tick was slightly ahead of the paused engine tick, and playing or recording a Stage camera path raised `AttributeError` from a stale Range DOF check left in `stage_mode.py`.
  **After:** `prepare_pov_recording` verifies both replay and rendered engine ticks before skipping seek so POV recordings converge immediately, and Stage playback/recording starts cleanly without the removed Range DOF call.

- **Modlock-Style README, Split Guides, Archived Release Notes & New Replay-to-Stage Demo GIF.**
  **Before:** `README.md` was 317 lines with outdated shortcuts (`Ctrl+Alt+K`), `docs/` held 239 release-note files alongside an 87 KB `USER_GUIDE.md`, packaged `Start_Here.txt` / `Portable_Start_Here.txt` and `SUPPORTED_CAMERA_CVARS.md` were out of date, and `assets/dolly-demo.gif` was a 14.4 MB pre-Kara replay-only loop.
  **After:** `README.md` is streamlined to a clean 143-line overview, `USER_GUIDE.md` is split into 6 focused guides (`GETTING_STARTED.md`, `REPLAY_MODE.md`, `STAGE_AND_RIGGING.md`, `IN_GAME_EDITOR.md`, `EXPORTING.md`, `TROUBLESHOOTING.md`), historical release notes are archived under `docs/releases/`, shipped guides and `SUPPORTED_CAMERA_CVARS.md` match current defaults (`K` Capture, Optical DOF, ReShade 6.x + Custom FX), and `assets/dolly-demo.gif` is a sharper 7.57 MB loop showcasing Kara Replay UI into a Dynamo Singularity orbit transitioning smoothly into Kara Stage Rig UI and a spotlight-lit Stage orbit.
