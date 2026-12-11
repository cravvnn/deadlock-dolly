# UI Relay Handoff (`collab/kara-ui`)

- **Relay Rules:** Read `docs/collab/UI_RELAY.md` before editing.
- **TURN:** `ANDREW`
- **Last Handoff Commit:** `e581f5b7` (Kara's overlay spec), on base `dde0b4d8` (0.8.20-beta)
- **Needs Native DLL Rebuild:** `no` (docs only this time; the work below will need one)
- **Active Surfaces:** In-game Stage / Replay overlay (`native/src/dolly_rail_*`, `dolly_studio_*`, `dolly_*_ui.cpp`)

---

## Done This Session (Kara)
- Kara's overlay design is in `docs/collab/KARA_OVERLAY_SPEC.md`. It covers the new Replay / Stage layout (12-11) and the 5 fixes she found when testing it on 12-12 (sections 2–7). She built and tested it in her HTML prototype (a private claude.ai artifact; Kara can share the link).
- Kara hit her Claude limit before the 12-12 fixes were built in the prototype, so no code changed on this branch.

## Verified / Not Yet Verified
- Docs only: no code changed, no tests needed. `SOURCE_FILES.txt` and `FORMAL_COVERAGE.json` untouched.
- Not built in the real overlay yet: everything in the spec.

## Exact Next Step
1. Andrew: build `docs/collab/KARA_OVERLAY_SPEC.md` in the in-game overlay, in this order:
   - section 1 (Replay / Stage layout) with section 3 (Camera, Settings, Export on Stage's right edge);
   - section 4 (Stage / Camera mode buttons look and move like the other buttons);
   - section 5 (Settings drawer: the Viewport gizmos content);
   - section 2 (an open side drawer keeps the other side buttons visible);
   - section 6 (smooth side drawer opening, springs, no overshoot);
   - section 7 (drag to reorder side buttons in Stage).
2. Hand back with `TURN: KARA`. Include screenshots or a test build of what changed, so Kara's Claude can review it and keep designing on top of it.

## Files Touched & Notes for Next Agent
- `docs/collab/KARA_OVERLAY_SPEC.md` (new tracked file; keep it out of `SOURCE_FILES.txt` like the other collab docs, or add it at merge time)
- `docs/collab/HANDOFF_UI.md`

## Open Design Questions (Kara decides)
- Section 7: may a side button move to the other edge, as the top rail allows a side change? Until she says, keep it to reordering along one edge.
