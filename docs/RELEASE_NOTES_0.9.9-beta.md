### Deadlock Dolly v0.9.9-beta

**0.9.9-beta**

- **Consistent Spacebar playback across overlay tabs.**  
  **Before:** Pressing Space in Anim started the replay without being able to pause it again, Curves Speed and Move/Face views ignored Space, and Replay / Campaths had no Space shortcut.  
  **After:** Space now cleanly plays and pauses the active tab's transport across Replay (with or without Campaths open), Curves (Camera, Move/Face, and Speed), and Anim (staying synced across worker handoffs and stopping active cinematics), while never stealing Space during Flight or typing.

- **Easier to read release notes with expandable details.**  
  **Before:** Release notes packed each title, Before, and After into a single dense paragraph with italic labels.  
  **After:** Each highlight now breaks cleanly onto separate lines with bold Before and After labels, supported natively by Dolly's updater alongside a collapsible technical changelog below.

- **Leaner source repository and recent-only Deadlock profiles.**  
  **Before:** Git history tracked 58 MB of compiled native binaries and 112 obsolete September to early-December Deadlock profiles.  
  **After:** Compiled Windows binaries are built cleanly by CI and shipped in GitHub Releases instead of source control, and native profiles now retain only recent Deadlock builds (`6899`–`6915`) and active sound baselines.

#### Full technical details

<details>
<summary>Click to expand full technical changelog</summary>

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
