### Deadlock Dolly v0.9.47-beta

**0.9.47-beta**

- **Full Native Compiled Build 6968 Support (Hero Roster, Portraits, Follow & Bone Picker).**
  **Before:** upgrading from `0.9.45-beta` or `0.9.46-beta` left an older cached `DOLLY_DEFINITIONS.json` beside `Dolly.exe` that shadowed the newer bundled definitions, while compiled native headers still targeted Build `6965`, leaving `Bone camera -> Target` stuck on `Free path`, bottom timeline player icons missing, and timeline player clicks unable to move the camera to the selected hero.
  **After:** Build `6968` is now compiled natively across every compatibility profile, generated header, Follow anchor, attach runtime, and manifest pin (zero reliance on remote definitions), and `definitions.py` now prefers a newer bundled `_internal/definitions.json` over stale or obsolete-ABI cached files while preventing stale CDN startup refreshes from downgrading active definitions.

- **Fixed Stage Bone Camera Append, Stage F-Focus & Bone Camera Status Clarity.**
  **Before:** clicking `Append bone camera` in Stage mode and pressing `F` to focus on a placed Stage object were dropped by native action validation, desktop `Bone Picker...` with an empty shot did not open the picker after starting an attached view, failed startup schema queries never retried, and an empty replay hero roster silently showed only `Free path`.
  **After:** admitted Stage Bone Camera (`ApplyCameraRig` ops 10/11) and `SceneSandboxFocusCamera` pose payloads in native validation, added automatic retries for startup attach schema queries, wired desktop `open_bone_picker=True` and offset keys cleanly, and added clear in-drawer status notices in `Bone camera` whenever schema fields are loading or no heroes are present at the current tick.

- **Strict Compiled Release Verification & Preload Compatibility Guard.**
  **Before:** `Check game compatibility` did not recognize ABI 5 `automatic preload` coverage, and `tools/check_game_update.py` could pass solely via `definitions.json` without alerting when compiled native profiles lagged behind the installed Deadlock build.
  **After:** `compatibility.py` now recognizes ABI 5 preload profiles, and `tools/check_game_update.py --require-compiled` enforces full compiled profile, generated header, and PE span verification before every release.
