# Deadlock Dolly Agent Instructions

Repository-local operational guide for `repos/dolly` and worktrees under
`C:\Users\Andrew\wt\dolly-*`. Follow these rules alongside the parent workspace
`AGENTS.md`.

## 1. Windows PowerShell 5.1 Shell Rules

This workspace runs **Windows PowerShell 5.1** (not bash, not PowerShell 7):

- Never chain commands with POSIX `&&` or `||`. Use `;` and check
  `$LASTEXITCODE` (or `$?`).
- Never use POSIX utilities or flags (`rm -rf`, `head -n`, `tail -n`,
  `export VAR=val`, `2>/dev/null`, `cat << 'EOF'`). Use PowerShell cmdlets
  (`Set-Location`, `Remove-Item -Recurse -Force`, `Get-Content -TotalCount`,
  `Get-Content -Tail`, `Select-Object -First`, `$env:VAR = '...'`, `$null`).
- For multi-line inline Python snippets, pipe a single-quoted here-string:
  `@' ... '@ | py -3.12 -`.

## 2. Python Environment and Targeted Tests

Always invoke `py -3.12` (or `.\.venv\Scripts\python.exe`) from the worktree
root with both the checkout root and `tests` on `PYTHONPATH`, plus UTF-8 I/O so
Windows cp1252 consoles never raise `UnicodeEncodeError`:

```powershell
Set-Location C:\Users\Andrew\wt\<worktree>
$env:PYTHONPATH = "$PWD;$PWD\tests"
$env:PYTHONIOENCODING = 'utf-8'
py -3.12 -m unittest discover -s tests -p "test_camera_session_contracts.py" -v
py -3.12 -m unittest discover -s tests -p "test_build_tooling.py" -v
```

Run targeted tests near your change locally; leave full matrices to CI.

## 3. Source Accounting and Formal Coverage Ledger

Every tracked source, doc, test, or tool file must appear in `SOURCE_FILES.txt`
in exact ASCII sorted order with zero duplicates and no non-source paths
(`logs`, `dist`, `build`, `.venv`, `*.exe`, `*.zip`, `*.dem`, `*.mp4`).

After adding or editing any code unit under `dolly/`, `native/`, or `tools/`:

1. Insert new paths into `SOURCE_FILES.txt` in exact sorted order.
2. Reconcile `docs/internal/FORMAL_COVERAGE.json` (`files[*].sha256`,
   `export_census`, and `models[*].owner_utf8_lf_sha256`) with:
   `py -3.12 tools/dolly_preflight.py --fix-coverage`
3. Run the unified preflight gate before committing:
   `py -3.12 tools/dolly_preflight.py --check-all`
4. Verify with `py -3.12 -m unittest discover -s tests -p "test_camera_session_contracts.py" -v`.

## 4. Native C++ Line Endings, Generated Files, and CMake/CTest

- **Pure CRLF on native C++**: Every owned C/C++ file in `native/include/`,
  `native/src/`, and `native/tests/` uses pure CRLF (`\r\n`). Never introduce
  bare LF or mixed line endings when editing native files. Python, Markdown,
  TLA+, and Go files use LF (`\n`).
- **Never hand-edit generated files**:
  - `dolly/_runtime_generated.py` and `native/include/dolly_runtime_generated.hpp`
    are owned by `py -3.12 tools/generate_compatibility.py --write` (verify with
    `--check`).
  - `native/src/dolly_ui_tokens_generated.hpp` and
    `native/src/dolly_rail_tokens_generated.hpp` are owned by
    `py -3.12 tools/generate_ui_tokens.py` (verify with `--check`).
- **CMake and CTest**:
  - `tools/build_native.py` defaults to `Visual Studio 17 2022` (`-A x64`,
    MSVC). Set `$env:DOLLY_CMAKE_GENERATOR = 'Ninja'` ONLY inside a Visual
    Studio Developer shell where `cl.exe` is on `PATH`.
  - Under MSVC multi-config builds, always pass `-C Release` to `ctest`:
    `ctest --test-dir build/native-msvc -C Release --output-on-failure --no-tests=error`.

## 5. Compiled Binaries and Replay Helper Paths

`native/bin/win64/` and `native/build_info.json` are **gitignored** build
outputs compiled from source — never commit them, and never assume they already
exist in a fresh worktree.

Exact first-party binary paths under `native/bin/win64/`:

- `native/bin/win64/DollyNative.dll` and `native/bin/win64/DollyGameAudio.exe`:
  built by `py -3.12 tools/build_native.py`
- `native/bin/win64/DollyReplayTracks.exe`: built by
  `py -3.12 tools/build_replay_tracks.py`
- `native/bin/win64/DollyReplayIndex.exe`: built by
  `py -3.12 tools/build_replay_index.py`
- `native/bin/win64/DollyReplayServer.exe`: built by
  `py -3.12 tools/build_replay_server.py`

To build the native bridge and all replay helpers together and keep
`native/build_info.json` SHA-256 digests synchronized, run
`py -3.12 tools/build_native.py --all`.

## 6. Gameinfo, Unlocker Integrity, and Live Deadlock Exclusivity

- `assets/editing/gameinfo.gi`, `assets/editing/cfg-manifest.json`, and
  `assets/editing/cfg/*` are exact-byte hash-pinned in
  `assets/editing/profile.json` (`.gitattributes` preserves their exact bytes).
- `third_party/cvar_unlocker/bin/win64/server.dll` is hash-pinned in
  `third_party/cvar_unlocker/THIRD_PARTY.json`.
- **Single-instance exclusivity**: Never launch a second `deadlock.exe` (or
  `citadel.exe`) while one is running, and respect the Windows named mutex
  `Local\DeadlockDollyGameConfig` that serializes config cleaners. Check both
  with `py -3.12 tools/dolly_preflight.py --check-locks`.
- If an interrupted session leaves a pending recovery journal under
  `logs/*/session.json` (`config_state != "restored"`), close Deadlock and run
  `Recover_Game_Config.bat` or `py -3.12 -m dolly.launcher --recover` before
  starting a new session.

## 7. TLA+ Model Checks and Parallel Build Discipline

- `tools/tla/node_modules/` is gitignored and absent in fresh worktrees. Before
  running `tools/check_tla.py`, check whether the primary checkout
  (`C:\Users\Andrew\deadlock\repos\dolly\tools\tla\node_modules`) already has
  `tla-ts` installed, or bootstrap locally with
  `npm ci --prefix tools/tla --ignore-scripts`.
- Set parallelism env vars to prevent multi-minute serial stalls:
  - `$env:DOLLY_TLA_JOBS = '4'` for `py -3.12 tools/check_tla.py`
  - `$env:DOLLY_BUILD_JOBS = '4'` and `$env:DOLLY_TEST_JOBS = '4'` for
    `py -3.12 tools/build_native.py`
- **CI-first release packaging**: During a version bump or publishable release,
  skip local `tools/build_windows.py`. Push to `main`, dispatch
  `gh workflow run windows.yml --ref main`, inspect status with `gh run view`
  (never `gh run watch`), and stage the verified CI output with
  `py -3.12 tools/stage_ci_release.py --commit <sha> --run <run_id>`.

## 8. Release Bump and Notes Checklist

Keep these version sources synchronized on every release bump:

1. `dolly/__init__.py` (`__version__`)
2. `README.md` (`Current source: <version>`)
3. `docs/CHANGELOG.md` (top `### Deadlock Dolly v<version>` section)
4. `docs/RELEASE_NOTES_<version>.md` (exact publish body)
5. Local `native/build_info.json` (`"version"`) only when rebuilt locally (it is
   gitignored and regenerated on CI).

Always validate before committing:

```powershell
py -3.12 tools/check_release_notes.py
py -3.12 tools/release_status.py
```

## 9. Commit Hygiene

- Commit with `git commit -s` (`Cravvnn <Cravvnn@gmail.com>`).
- Use an all-lowercase `topic: summary` subject (`<= 72` chars) and wrap body
  lines to `<= 72` columns.
- Zero dashes (no em dash, en dash, double dash, or hyphenated dash clauses) in
  commit messages.
- Zero AI attribution and never add `Co-authored-by:` trailers.
- Never pass `--no-verify`.
- Validate the draft message before committing with
  `py -3.12 tools/dolly_preflight.py --check-commit-msg <msg_file>`.

## 10. Preflight Quick Reference

Run `py -3.12 tools/dolly_preflight.py` (supports `--json` for machine output):

| Flag | Purpose |
| --- | --- |
| `--check-all` | Run source accounting, coverage, CRLF, gameinfo/unlocker, stale binaries, locks, and release-version checks |
| `--fix-coverage` | Reconcile `docs/internal/FORMAL_COVERAGE.json` against `SOURCE_FILES.txt` |
| `--check-crlf` / `--fix-crlf` | Enforce or repair pure CRLF on owned C/C++ files in `native/include/`, `native/src/`, `native/tests/` |
| `--check-gameinfo` | Verify `assets/editing/gameinfo.gi`, `cfg-manifest.json`, `cfg/*`, and bundled unlocker `server.dll` SHA-256 |
| `--check-stale-bins` | Detect stale/orphan `native/bin/win64/` binaries or misplaced first-party EXEs/DLLs |
| `--check-locks` | Detect running `deadlock.exe`/`citadel.exe`, `Local\DeadlockDollyGameConfig` mutex contention, or pending `logs/*/session.json` |
| `--check-release-version` | Verify version sync across `dolly/__init__.py`, `README.md`, `CHANGELOG.md`, `RELEASE_NOTES_<ver>.md` (add `--latest-tag vX.Y.Z` on bumps) |
| `--locate-tla-ts` | Find local or sibling-worktree `tools/tla/node_modules/tla-ts` |
| `--check-commit-msg <file>` | Validate commit subject, 72-col wrap, dashes, AI attribution, and `Signed-off-by:` |
| `--check-ps51 "<cmd>"` | Quote-aware check for POSIX syntax that fails in Windows PowerShell 5.1 |
