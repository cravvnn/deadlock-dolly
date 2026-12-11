# UI Relay Handoff (`collab/kara-ui`)

- **Relay Rules:** Read `docs/collab/UI_RELAY.md` before editing.
- **TURN:** `KARA`
- **Last Handoff Commit:** `b71628d2 (built Kara's overlay spec on origin/main 0.8.21-beta)`
- **Needs Native DLL Rebuild:** `no` (rebuilt `native/bin/win64/DollyNative.dll` and updated `native/build_info.json` on this branch)
- **Active Surfaces:** In-game Stage / Replay overlay (`native/src/dolly_rail_panel.cpp`, `dolly_rail_design.hpp`, `dolly_rail_drawers.cpp`, `dolly_rail_icons.{h,cpp}`, `dolly_overlay_panel.hpp`, `dolly_ui_layout.cpp`)

---

## Done This Session (Andrew)
Merged `origin/main` (`0.8.21-beta`, build 6911 + Posed/Bind & Root rig controls) into `collab/kara-ui`, and built all 7 sections of `docs/collab/KARA_OVERLAY_SPEC.md` in the real C++ in-game overlay:
1. **Replay & Stage two-layout system (Sections 1 & 3):**
   - **Replay layout:** Top-left = `Camera, Follow, Bone, Look, Campaths` (Campaths moved left); Top-right = `Stage` (action button), `Settings` (drawer), `Export` (drawer). Bottom transport dock stays.
   - **Stage layout:** Left edge (stacked from ~y 390, 65 px tiles, 5 px gaps, sideways drawers) = `Scene, Library, Weather, Rig`; Right edge (top to bottom) = `Camera` (action button back to Replay), `Settings`, `Export`. Top edge stays open sky; transport dock stays.
   - Mode switching closes open drawers first, slides leaving buttons past their edge, swaps mode, and slides arriving buttons in from their edge on critically-damped springs (zero overshoot).
2. **Mode button parity (Section 4):**
   - Added 23Ã—23 stroke icons (`Stage`, `SceneCube`, `Library`, `Weather`, `Settings`) in `dolly_rail_icons.{h,cpp}`, matching the exact `23Ã—23` frame and `1.4Ã—scale` stroke of the existing rail icons.
   - `Stage` (Replay) and `Camera` (Stage) render through the exact same button pipeline as every sibling button (identical size, hover peek, alignment, and transitions; zero gray hover fill or blue hover indicator).
3. **Settings drawer (Section 5):**
   - Added `tab 9` (`Settings`) in `dolly_rail_drawers.cpp` using Kara's drawer style (20 px padding, no footer): section `"Viewport gizmos"` with `3D gizmos & rings` (50â€“200%), `Bone dots & IK` (50â€“200%), `Constant screen-space size`, `Shape rig bone controls`, and quiet `Reset defaults` enabled only when modified. Changes apply live and persist.
4. **Keep side buttons visible (Section 2):**
   - Side band spans `y = 84` to `22 px` above docked transport; opening a side drawer lifts the edge group (never above `y = 84`) and caps drawer height to `band_height - (N - 1) * 70 px` with internal scroll when taller. Short windows fall back to sliding overflowing sibling buttons past the edge until closed.
5. **Smooth zero-overshoot springs (Section 6):**
   - Added exact analytical critically-damped `Spring` (`zeta = 1.0`, strict zero-overshoot velocity clamp, framerate-independent, zero-backtrack reversal).
   - Off-screen measurement before opening eliminates first-frame jumps; group lift and sibling push-down derive directly from the opening drawer's single spring so slide, lift, and push move in exact lockstep with zero fight; closing mirrors opening.
   - Side handle strip widened to 52 px so icons sit with balanced breathing room on both left and right edges.
6. **Drag-to-reorder + persistence (Section 7):**
   - Added 1:1 drag-to-reorder (no carrier, no shadow, contact-and-push sibling springs, click-vs-drag threshold, Escape to cancel, brisk throw) on **both** Stage vertical edges (same-edge reorder) and Replay top rail (allows leftâ†”right move).
   - Persists per-mode order (`ReplayLeft`, `ReplayRight`, `StageLeft`, `StageRight`) in `[DollyUI][RailLayout]` inside `ui-layout.ini` across mode switches and restarts; Section 2 fit holds after any reorder.

## Review Screenshots (1920Ã—1080 WARP DX11)
All 6 rendered screenshots are committed in `docs/collab/screenshots/`:
- `docs/collab/screenshots/01_replay_layout.png` â€” Replay top rail (`Camera, Follow, Bone, Look, Campaths` | `Stage, Settings, Export`)
- `docs/collab/screenshots/02_replay_settings_open.png` â€” Replay with `Settings` drawer open (`Viewport gizmos`)
- `docs/collab/screenshots/03_stage_layout.png` â€” Stage layout (`Scene, Library, Weather, Rig` left | `Camera, Settings, Export` right)
- `docs/collab/screenshots/04_stage_scene_open.png` â€” Stage with `Scene` open sideways (siblings lifted & kept visible)
- `docs/collab/screenshots/05_stage_settings_open.png` â€” Stage with `Settings` open sideways from right edge (`Camera` & `Export` visible)
- `docs/collab/screenshots/06_stage_reordered_library_open.png` â€” Stage after dragging `Library` above `Scene`, opened sideways

## Verified / Not Yet Verified
- `overlay_smoke.exe` (WARP DX11 lifetime, PiP, Object Picker, layout storage): **PASS**
- `overlay_smoke.exe --collab-check` (Stage Collab): **PASS**
- `overlay_smoke.exe --kara-check` (`native/tests/kara_overlay_regressions.hpp`, sections 1â€“7): **PASS**
- Python checks (`SOURCE_FILES.txt`, `FORMAL_COVERAGE.json`, `test_camera_session_contracts.py`, `test_build_tooling.py`, `test_replay_tracks.py`): **PASS**
- Legacy pre-12-11 assertions in `native/tests/rail_regressions.hpp` (which still assume Campaths-on-right and Scene/Rig pills in Replay) will be migrated once Kara signs off on this layout before merging PR #58 to `main`.
- Live in-game Deadlock test: not run yet (WARP DX11 verified; `DollyNative.dll` is built and ready to test).

## Exact Next Step
1. Kara: review the 6 screenshots in `docs/collab/screenshots/` (and/or test in-game with the updated `DollyNative.dll`).
2. Share any visual/motion tweaks, decide on the Section 7 open question below, or start the next UI pass, then hand back with `TURN: ANDREW` (or `TURN: READY_TO_MERGE` when ready for Andrew to migrate legacy rail tests and merge to `main`).

## Open Design Questions (Kara decides)
- **Section 7:** Should Stage side buttons also be allowed to drag from left edge â†” right edge (like Replay's top rail), or stay locked to their own edge?
- **FX drawer in Replay:** Currently Replay's top rail shows only the 5+3 buttons in your spec (no extra FX button); FX Filter remains reachable via hotkey/Quick Search. Confirm if that's what you want, or if FX should live somewhere else.
