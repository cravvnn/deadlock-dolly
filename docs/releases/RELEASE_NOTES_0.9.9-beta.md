### Deadlock Dolly v0.9.9-beta

**0.9.9-beta**

- **Accurate in-game match timer during Fast Replay.**  
  **Before:** Under Fast Replay, Deadlock's top-center HUD match clock counted Dolly session playback time instead of the actual match timer and ignored timeline scrubbing completely (for example, showing `1:19` after scrubbing 30 minutes into a match).  
  **After:** The in-game match timer now tracks the real scrubbed replay clock across forward and backward seeks, pauses, and end-of-replay holds while keeping Classic Replay and live gameplay unchanged.

- **Stage prop deselection and free orbit camera.**  
  **Before:** Once a prop was placed in Stage, clicking empty space, pressing Esc, or clicking the selected row in Scene objects left it selected, keeping its XYZ gizmo on screen and locking the middle-mouse orbit camera to that prop.  
  **After:** You can now deselect props cleanly by clicking empty viewport space, pressing Esc, clicking the selected row again in Scene objects, or clicking the new Deselect button, immediately hiding the gizmo and freeing the orbit camera.

- **Consistent Spacebar playback across overlay tabs.**  
  **Before:** Pressing Space in Anim started the replay without being able to pause it again, Curves Speed and Move/Face views ignored Space, and Replay / Campaths had no Space shortcut.  
  **After:** Space now cleanly plays and pauses the active tab's transport across Replay (with or without Campaths open), Curves (Camera, Move/Face, and Speed), and Anim (staying synced across worker handoffs and stopping active cinematics), while never stealing Space during Flight or typing.

- **Easier to read release notes and leaner repository.**  
  **Before:** Release notes packed each title, Before, and After into one dense paragraph with italic labels, while source control tracked 58 MB of compiled binaries and 112 obsolete Deadlock profiles.  
  **After:** Highlights now break cleanly onto separate lines with bold labels and a collapsible technical changelog below, compiled Windows binaries ship cleanly via GitHub Releases, and native profiles retain only recent Deadlock builds (`6899`–`6915`) and active sound baselines.

#### Full technical details

<details>
<summary>Click to expand full technical changelog</summary>

- **Fast Replay in-game match timer fix (`dolly_replay_clock.hpp`, `dolly_replay_stream.hpp`, `dolly_replay_stream_win.cpp`, `native_clock_drift_win.hpp`, `bridge_win.cpp`, `replay_clock_tests.cpp`, `ring.go`, `live.go`, `session.go`):**
  - Dynamically locates `C_CitadelGameRules::GetGameClockSeconds` in `client.dll` via `"game_clock"` -> `GetGameClockString` and `.pdata` bounds with fail-closed instruction verification (no hardcoded build RVAs).
  - Publishes a 16-slot seqlock-protected match-clock anchor ring at offset `1280` of the Fast Replay shared header (`DollyReplayServer` computes the exact match clock directly from `CCitadelGameRulesProxy`'s uncorrupted `m_eGameState`, `m_flGameStartTime`, `m_nTotalPausedTicks`, `m_bGamePaused`, and `m_nPauseStartTick` before writing records), making the HUD timer immune to `engine2.dll`'s `demo_resume` -> `ResetGamePausedTicks()` wipe on replays with mid-match pauses.
  - While Fast Replay is attached, `DollyNative.dll` evaluates `GetGameClockSeconds` from the server-published anchor ring at the executed `replay_tick` (with Street Brawl / dev CVar offsets preserved and a `MatchClockIdleCache` live fallback for older servers), freezing cleanly on pauses and `AtEnd` keepalives.
  - Added C++ regression tests in `native/tests/replay_clock_tests.cpp` (`parse_game_clock_seconds_layout`, `evaluate_fast_replay_match_clock`, `MatchClockIdleCache`) and Go tests in `ring_test.go` and `session_test.go` (`TestLayout`, `TestMatchClockAnchors`).
- **Stage prop deselection & orbit pivot fix (`dolly_overlay_panel.hpp`, `dolly_rail_drawers.cpp`, `dolly_sandbox_scene_ui.cpp`, `dolly_clip_popup.cpp`, `dolly_overlay_win.cpp`, `dolly_studio_panel.cpp`, `stage_ui_regressions.hpp`):**
  - Added a single `OverlayPanel::clear_sandbox_selection` helper shared across empty-viewport left-clicks (guarded against floating UI tools/View Cube, modals, and Rig-drawer character bone misses), `Esc` cascade (closes open drawers first, then deselects the selected prop, then closes the overlay), Scene objects list toggle-clicks, the new inspector `Deselect` button, the `...` menu `Deselect` entry, and Ctrl+K `Clear selection`.
  - Enabled mouse-wheel zoom while actively holding middle-mouse orbit even with no prop selected, and added C++ Stage regression coverage in `native/tests/stage_ui_regressions.hpp`.
- **Overlay Spacebar & Anim replay-sync pause fix (`dolly_anim_panel.cpp`, `dolly_curve_panel.cpp`, `dolly_rail_transport.cpp`, `dolly_overlay_panel.hpp`):**
  - Added a `2.5 s` busy-handoff grace window (`replay_sync_busy_until`) in `dolly_anim_panel.cpp` and gated `external_pause` on `!state.busy` so Python's `PlayPause` / loop-wrap `SeekReplayTick` worker handoff (`state.busy = true`) no longer aborts `anim_.replay_sync_playing` immediately after starting synced playback.
  - Enabled pausing a standalone already-running replay and stopping an active cinematic directly from the Anim Play/Pause button and Spacebar.
  - Unified overlay Spacebar gating in `OverlayPanel::poll_overlay_space` (claiming `ImGuiKey_Space` via `SetKeyOwner` before `IsKeyPressed` while yielding to text inputs, modifiers, Flight `Move up`, RMB look-through, Quick Search palette, and popups).
  - Wired Spacebar in Replay / Campaths (`dolly_rail_transport.cpp`, updating `##tr-play` tooltip and Shortcuts sheet to show `Space / P`), `Curves -> Move/Face` (`draw_curve_anim_workspace`), and `Curves -> Speed` (`draw_curve_speed_workspace`, also extracting and running `poll_curve_cinematic_prepare` so prepared cinematics start cleanly from Speed view).
  - Added C++ regression tests in `native/tests/anim_dock_regressions.hpp` covering Anim busy-handoff pause, standalone replay pause, active cinematic stop, Replay tab Space, Campaths drawer Space, Flight guard, and Curves Speed cinematic prepare/play/stop.
- **Release notes format & updater parser (`dolly/release_notes.py`, `docs/internal/UPDATING.md`, `tests/test_build_tooling.py`):**
  - Updated `dolly/release_notes.py` to accept both bold `**Before:**` / `**After:**` and legacy italic `*Before:*` / `*After:*` while preserving duplicate-tag rejection and stopping in-app highlight parsing at non-version headings (`#### Full technical details`).
  - Updated `docs/internal/UPDATING.md` publisher instructions and added `ReleaseNotesFormatTests` in `tests/test_build_tooling.py`.
- **Repository & profile cleanup (`c05f835e`, `68a64a10`):**
  - Pruned 112 historical `native/profiles/` JSON files prior to build `6899`, keeping builds `6899`–`6915`, matching `scenesystem` profiles (`6899`, `6905`), and the 4 active `soundsystem` baselines (`09-09`, `10-20-6801`, `11-05-6853`, `12-10-6905`).
  - Untracked and gitignored `/native/bin/win64/`, `/native/build_info.json`, and `/native/replay_index/{bin,obj}/` (keeping `third_party/cvar_unlocker/bin/win64/server.dll` tracked), routed `.NET` build intermediates to `build/replay_index/`, and ensured fresh-clone test isolation.

</details>
