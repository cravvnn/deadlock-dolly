# UI Relay Handoff (`collab/kara-ui`)

- **Relay Rules:** Read `docs/collab/UI_RELAY.md` before editing.
- **TURN:** `KARA`
- **Last Handoff Commit:** `844185d9` (Andrew's build of the overlay spec on 0.8.21-beta)
- **Needs Native DLL Rebuild:** `no` (docs only this time; the steps below will need one)
- **Active Surfaces:** In-game Stage / Replay overlay (`native/src/dolly_rail_*`, `dolly_overlay_panel.hpp`, `dolly_ui_layout.cpp`)

---

## Note (Kara, 12-12)
- Handed back too early by mistake: Kara keeps working on this list herself and hands back with notes before her limit. Andrew: nothing to do until `TURN: ANDREW` again.
- Reviewed Andrew's 6 screenshots in `docs/collab/screenshots/`: the Replay and Stage layouts match the spec.
- Answered the FX question. Kara: "fx drawer is scene mode drawer". `KARA_OVERLAY_SPEC.md` section 1 now has FX on the Stage left edge: Scene, Library, Weather, FX, Rig. FX is not in Replay. The spot next to Weather is a default picked by Kara's Claude; Kara can drag it elsewhere.

## Verified / Not Yet Verified
- Docs only: no code changed this session. `SOURCE_FILES.txt` and `FORMAL_COVERAGE.json` untouched.
- Screenshots only, so not yet seen: the side drawers' opening motion, the Stage / Camera buttons during a mode switch, and dragging.
- Not tested in-game by Kara yet (see step 1).

## Exact Next Step
1. Andrew: merge `origin/main` (0.8.23-beta, Deadlock builds 6912 / 6913) into `collab/kara-ui`. A test merge shows conflicts only in `native/bin/win64/DollyNative.dll` and `native/build_info.json`, so rebuild those after merging. Kara needs this to test in-game on the current game build.
2. Add the FX drawer to the Stage left edge (spec section 1): order Scene, Library, Weather, FX, Rig. It slides out sideways like the other side drawers and is draggable with them. Check the "keep them visible" fit (spec section 2) with 5 buttons on that edge.
3. Settings drawer checkboxes, a finding from Kara's Claude: in `02_replay_settings_open.png` the checkbox border is `#29292d` on the `#0f1012` card, about 1.3:1. Kara's rule asks for at least 3:1 on control borders, so give them the same visible rim as checkboxes elsewhere in the overlay.
4. If you can, add a short screen recording (or frame strip) of a side drawer opening and closing, a mode switch both ways, and a drag reorder in Stage. Kara reviews motion from that.
5. Hand back with `TURN: KARA`.

## Files Touched & Notes for Next Agent
- `docs/collab/KARA_OVERLAY_SPEC.md` (FX moved to the Stage left edge)
- `docs/collab/HANDOFF_UI.md`

## Open Design Questions (Kara decides)
- Section 7: may a Stage side button be dragged to the other edge? Kara hasn't answered yet; keep same-edge only until she does.
