# UI Relay Handoff (`collab/kara-ui`)

- **Relay Rules:** Read `docs/collab/UI_RELAY.md` before editing.
- **TURN:** `ANDREW`
- **Last Handoff Commit:** `844185d9` (Andrew's build of the overlay spec on 0.8.21-beta)
- **Needs Native DLL Rebuild:** `no` (docs only this time; the steps below will need one)
- **Active Surfaces:** In-game Stage / Replay overlay (`native/src/dolly_rail_*`, `dolly_overlay_panel.hpp`, `dolly_ui_layout.cpp`, `dolly_studio_panel.cpp`)

---

## Done This Session (Kara)
- Reviewed the 6 screenshots in `docs/collab/screenshots/`: the Replay and Stage layouts match the spec.
- Answered both open questions (now in `KARA_OVERLAY_SPEC.md`):
  - **FX:** Kara: "fx drawer is scene mode drawer". FX is a Stage drawer on the left edge (Scene, Library, Weather, FX, Rig) and is no longer in Replay (section 1).
  - **Between edges:** Kara: "sidebars can be rearranged". Stage side buttons can also be dragged between the left and right edges (section 7).
- Tried the branch in-game: it could not open. Deadlock updated after 12-11, and the 0.8.21 DLL refused the game: "Native camera does not support this client.dll, engine2.dll build".
- Added `docs/collab/KARA_MOTION_GUIDE.md`: motion principles, Dolly motion tokens, and an audit of the current overlay animations with fixes.

## Verified / Not Yet Verified
- Docs only: no code changed this session. `SOURCE_FILES.txt` and `FORMAL_COVERAGE.json` untouched.
- Not seen by Kara yet: any motion (drawer open/close, mode switch, drag). She expects the animation still looks off and will judge it from the preview in step 2.

## Exact Next Step (Andrew, in this order)
Kara: "we focus on prototype, + notes to check, it would also help if he would provide screenshots". Focus on the prototype (step 2) and the check notes (step 7); every change comes with screenshots.

1. **Current game build.** Merge `origin/main` (0.8.23-beta) into `collab/kara-ui`, add support for today's Deadlock build if 0.8.23 doesn't cover it, and rebuild. A test merge shows conflicts only in `native/bin/win64/DollyNative.dll` and `native/build_info.json`.
2. **A prototype Kara can open without the game, with every handback from now on.** Kara reviews design and motion. In-game testing breaks whenever Deadlock updates, so a game-free preview is needed. Kara has stopped updating her own HTML prototype, so this preview is now the one prototype she reviews:
   - **The preview:** a standalone overlay preview: the real overlay code in a normal window with sample replay / stage data. Your WARP harness in `native/tests/kara_overlay_regressions.hpp` already renders the overlay without the game.
   - **What it must cover:** the whole current design. That means both layouts, every drawer (Settings and FX included), the mode switch both ways, dragging along and between edges, and the transport in Replay and Stage. She must be able to hover, click, drag and watch the motion, not only see stills.
   - **Design intent:** her HTML prototype (a private link; ask Kara) shows what she wants where this file and the spec leave something open.
   - **Where it goes:** attach the exe to PR #58 or commit it next to the DLL, your call. Say in this file how to open it.
   - **Recordings:** also attach short recordings of each motion change to the PR. The repo rules keep recordings out of commits.
3. **Motion.** Apply `docs/collab/KARA_MOTION_GUIDE.md`, starting with the H items in its audit (section 5). Show the result in the preview.
   - **Ask Kara first:** skip anything marked **ask Kara** (11 spots). Her answers come with the next handoff.
   - **Recordings:** include old-vs-new recordings of what changed (guide section 6).
4. **FX on the Stage left edge** (spec section 1). Default order: Scene, Library, Weather, FX, Rig. Pointers from Kara's Claude:
   - **Default order:** `rail_stage_left_` default in `dolly_overlay_panel.hpp`.
   - **Old saves:** `StageLeft=` in `dolly_ui_layout.cpp` accepts only exactly `{6, 10, 11, 7}`. Migrate old saves by inserting FX (8) after Weather (11).
   - **Width:** FX is a two-column card (`k::BeginColumns(30, 506)` in `draw_kara_drawer`, tab 8). Give it the wide side-drawer width the way Export gets one in `draw_stage_edge`.
   - **Quick Search:** "FX filter" (`dolly_studio_panel.cpp`, arg 13) sets `rail_selected_ = 8` in Replay. Make it open FX in Stage instead, like `open_rail_rig_drawer()`.
   - **Replay remnant:** remove the Replay-only FX top item (`dolly_rail_panel.cpp`, the "Hotkey-opened FX drawer" block).
   - **Helpers and tests:** update `rail_left_drawer_open()` / `rail_other_drawer_open()` and the Stage tests that assume 4 left buttons.
5. **Drag between edges in Stage** (spec section 7), with the fit (section 2) on both edges.
6. **Checkbox rim.**
   - **The problem:** in `02_replay_settings_open.png` the unchecked rim is about 1.3:1 against the card, and Kara's rule asks for at least 3:1 on control borders.
   - **Where to fix it:** every checkbox draws its rim in the shared `k::Checkbox` (`dolly_rail_kit.cpp`) with `theme::border_default`, so fix it there, not per drawer. Kara's side updates her Figma checkbox to match.
7. Hand back with `TURN: KARA` and:
   - **The prototype:** the preview from step 2.
   - **Screenshots:** a screenshot of every screen that changed, committed in `docs/collab/screenshots/` as last time. Kara reads these first.
   - **"Kara, please check" notes:** a short list here of each change, where to see it in the preview or screenshots, and what to look for.

## Files Touched & Notes for Next Agent
- `docs/collab/KARA_OVERLAY_SPEC.md` (FX in Stage; drag between edges)
- `docs/collab/KARA_MOTION_GUIDE.md` (new tracked file; keep it out of `SOURCE_FILES.txt` like the other collab docs, or add it at merge time)
- `docs/collab/HANDOFF_UI.md`

## Open Design Questions (Kara decides)
- The motion choices marked **ask Kara** in `KARA_MOTION_GUIDE.md`. Examples: close speed, drop overshoot, tooltip delay, the mode-switch order, and hover-only gray fills. Kara answers them next turn.
- FX next to Weather is a default; Kara can drag it.
