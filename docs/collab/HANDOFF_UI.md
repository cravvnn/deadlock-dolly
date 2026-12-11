# UI Relay Handoff (`collab/kara-ui`)

- **Relay Rules:** Read `docs/collab/UI_RELAY.md` before editing.
- **TURN:** `KARA`
- **Last Handoff Commit:** `base: dde0b4d8 (0.8.20-beta)`
- **Needs Native DLL Rebuild:** `no`
- **Active Surfaces:** Desktop app (`dolly/gui*.py`, `dolly/ui/*.py`, `assets/ui/*`) & In-game Stage / Replay overlay (`native/src/dolly_studio_*`, `dolly_*_ui.cpp`)

---

## Done This Session
- Initialized the shared `collab/kara-ui` UI relay branch from `origin/main` (`dde0b4d8`).
- Added `docs/collab/UI_RELAY.md` with shared UI scope, git safety rules, and relay instructions.
- Left `SOURCE_FILES.txt` and `docs/internal/FORMAL_COVERAGE.json` untouched so collaboration handoff docs stay out of release Source ZIPs and avoid merge conflicts with `main`.

## Verified / Not Yet Verified
- `SOURCE_FILES.txt` validation: verified at branch creation.
- Native DLL build: not needed yet.

## Exact Next Step
1. Kara: start your first UI task on `collab/kara-ui`.
2. When you hit your Claude limit or reach a checkpoint, commit your changes, update this file (`TURN: ANDREW` or `TURN: READY_TO_MERGE`), and push `collab/kara-ui`.

## Files Touched & Notes for Next Agent
- `docs/collab/HANDOFF_UI.md`
- `docs/collab/UI_RELAY.md`

## Open Design Questions
- None yet.
