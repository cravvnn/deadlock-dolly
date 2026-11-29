## Summary

<!-- Briefly explain what this PR changes and why. Link any related issue (e.g., Fixes #123). -->

## Area

- [ ] Desktop editor / Python (`dolly/`)
- [ ] Native x64 bridge / overlay / shaders (`native/`)
- [ ] Replay helpers (`native/replay_index/`, `native/replay_tracks/`)
- [ ] Build, packaging, CI, or formal models (`tools/`, `packaging/`, `.github/`)
- [ ] Documentation (`docs/`, `README.md`)

## Verification

<!-- Distinguish offline/simulated tests from observations in a live offline Deadlock replay. -->

- [ ] Headless Python regression suite: `python -m unittest discover -s tests -q`
- [ ] Formal models & mutants (if touching modeled logic or tracked source): `python tools/check_tla.py --json`
- [ ] Native C++ build & CTest (if touching `native/`): `python tools/build_native.py`
- [ ] C++ formatting check (if touching owned `native/` files): `python tools/format_cpp.py --check`
- [ ] Live Deadlock replay check *(optional — describe replay state & Deadlock build below if tested)*

**Test notes / live replay observations:**

<!-- Note exact commands run and whether behavior was verified only offline or also in-game. -->

## Checklist

- [ ] Changes remain strictly scoped to offline Deadlock replay playback (`-insecure`) and keep journaled `gameinfo.gi` recovery intact.
- [ ] No game DLLs, personal replays, diagnostic exports, recovery journals, credentials, or build outputs are included.
- [ ] `SOURCE_FILES.txt` and `docs/internal/FORMAL_COVERAGE.json` are updated if adding, removing, or modifying covered files.
- [ ] Pinned third-party provenance (`third_party/`, `native/vendor/`, `tools/fetch_ffmpeg.py`) was not altered silently; any upstream code or license notices are identified.
- [ ] Formatting changes are kept separate from behavior changes where practical.

## Credits (optional)

<!-- Preferred handle/name and short description for CREDITS.md / CONTRIBUTING.md if this is your first contribution. -->
