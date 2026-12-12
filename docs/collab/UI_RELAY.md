# Deadlock Dolly — UI Collaboration & Agent Relay Guide

This repository (`cravvnn/deadlock-dolly`) is **public**. Never commit secrets, tokens, private messages, local paths, logs, replays (`.dem`), recordings (`.mp4`), or personal settings.

## Shared UI Relay Protocol (`collab/kara-ui`)

Kara (`ux-kara`) and Andrew (`cravvnn`) share the `collab/kara-ui` branch to hand UI work back and forth between Claude Code and Andrew's agents (Claude / Gemini Neon) when hitting usage limits or handing off builds.

### 1. Starting a session (always do this first)
1. Check you are on `collab/kara-ui`:
   ```powershell
   git fetch origin
   git checkout collab/kara-ui
   git pull origin collab/kara-ui
   ```
2. Read `docs/collab/HANDOFF_UI.md`.
   - Check the **`TURN:`** header (`KARA` | `ANDREW` | `READY_TO_MERGE`).
   - If `TURN` belongs to the other person, **stop and ask your user** before editing so two sessions never overwrite each other.
   - **If `HANDOFF_UI.md` has a `What's New From Main` / `Tell Kara First` section, summarize those new features to your user first before starting work** so designs and Figma specs stay aligned with the latest Deadlock Dolly build.
3. If `origin/main` is ahead of `collab/kara-ui`, sync with a merge commit (never rebase):
   ```powershell
   git merge origin/main
   ```
   - If merging `origin/main` hits a conflict outside pure UI styling, **abort (`git merge --abort`) and hand off to Andrew** instead of guessing or overwriting core logic.

### 2. Ending a session / hitting usage limits
1. Run quick verification on what you touched (see Verification below).
2. Commit your changes in a clean, descriptive commit on `collab/kara-ui`.
   - Do **not** edit `SOURCE_FILES.txt` or `docs/internal/FORMAL_COVERAGE.json` from Kara's sessions (keeps merges with `main` conflict-free; Andrew's agent reconciles both right before merging a checkpoint to `main`).
   - Note any newly added tracked files in `docs/collab/HANDOFF_UI.md` so Andrew adds them to `SOURCE_FILES.txt` and `FORMAL_COVERAGE.json` at merge time.
3. Update `docs/collab/HANDOFF_UI.md`:
   - Flip **`TURN:`** to `ANDREW` (when Kara hands off) or `KARA` (when Andrew hands back), or `READY_TO_MERGE` when a checkpoint is ready for Andrew to review and merge to `main`.
   - Record the commit SHA, `Needs Native DLL Rebuild: yes/no`, what was done, what was verified vs. not verified, and the exact next step.
4. Commit the updated `docs/collab/HANDOFF_UI.md` (or include it in the handoff commit) and push:
   ```powershell
   git push origin collab/kara-ui
   ```

### 3. Hard Git & Safety Rules
- **Never** push to `main`, `release/*`, `feat/*`, `fix/*`, or any branch outside `collab/kara-*` (GitHub rulesets enforce this for non-admins).
- **Never** `git rebase` or `git push --force` on `collab/kara-ui`. Shared branch history is append-only.
- **Never** commit `native/bin/win64/DollyNative.dll` or `native/build_info.json` from Kara's machine — even if you compile locally to test in Deadlock, keep those binary files unstaged (`git checkout -- native/bin/win64/DollyNative.dll native/build_info.json`). Andrew's agents own the official native DLL build and overlay smoke verification right before merging to `main`.

## UI Scope Map

### Primary UI files (Kara & UI relay scope)
- **Desktop app (Python / Tk):**
  - `dolly/gui.py`, `dolly/gui_layout.py`, `dolly/gui_theme.py`, `dolly/ui_theme.py`
  - `dolly/ui/*.py` (pages, cards, controls, chrome, styles, sidebar, widgets)
  - `dolly/*_ui.py` (`collab_ui.py`, `face_capture_ui.py`, `graphics_profiles_ui.py`, `screenshot_ui.py`, `update_ui.py`)
  - `assets/ui/*` (sprites, icons, backdrops, `assets/ui/manifest.json`)
- **In-game Stage & Replay overlay (C++ / ImGui):**
  - `native/src/dolly_studio_kit.hpp`, `native/src/dolly_studio_panel.cpp`
  - `native/src/dolly_rail_kit.{hpp,cpp}`, `native/src/dolly_rail_panel.cpp`, `native/src/dolly_rail_theme.hpp`
  - `native/src/dolly_overlay_panel.{hpp,cpp}`, `native/src/dolly_overlay_assets.{hpp,cpp,rc.in}`
  - `native/src/dolly_*_ui.cpp`, `native/src/dolly_*_panel.cpp`, `native/src/dolly_ui_layout.cpp`, `native/src/dolly_ui_storage.{hpp,cpp}`
- **Shared design tokens:**
  - Regenerate token headers with `python tools/generate_ui_tokens.py` when shared tokens change.

### Off-limits without Andrew's explicit note in `HANDOFF_UI.md`
- `native/bin/win64/*`, `native/build_info.json`, `native/profiles/*`
- Core engine hooks, memory offsets, capture/export pipelines, and replay parsers
- Formal specs (`*.tla`, `*.cfg`, `*.mutants.json`, `docs/internal/FORMAL_COVERAGE.*`)
- Versioning & release tooling (`dolly/__init__.py`, `docs/RELEASE_NOTES_*.md`, `packaging/`, `.github/`)

## Verification

Before handing off, run what is available on your machine and report exact pass/fail status in `docs/collab/HANDOFF_UI.md`:
- **Python regression tests:**
  ```powershell
  python -m unittest discover -s tests -q
  ```
  *(Note: `test_camera_session_contracts.py` pins SHA-256 hashes of `.py`/`.cpp`/`.hpp` files in `docs/internal/FORMAL_COVERAGE.json`. After editing code files, that single ledger test is expected to fail until Andrew's agent reconciles `FORMAL_COVERAGE.json` before merging to `main` — mention it in `HANDOFF_UI.md` and make sure all other tests pass.)*
- **Desktop app visual smoke:** `Launch_Dolly.bat` (or `python -m dolly`)
- **Native C++ overlay changes:** Set `Needs Native DLL Rebuild: yes` in `docs/collab/HANDOFF_UI.md` so Andrew's side compiles `DollyNative.dll`, runs native overlay tests, and verifies in-game before merging to `main`.
