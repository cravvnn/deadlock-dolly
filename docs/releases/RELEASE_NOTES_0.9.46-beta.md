### Deadlock Dolly v0.9.46-beta

**0.9.46-beta**

- **Working Follow Panel & Timeline Player Teleport on Deadlock Build 6968.**
  **Before:** on Build `6968`, the in-game Follow panel showed `Follow unavailable for this game build.` and clicking players on the Replay timeline could not follow or teleport to them because Follow availability and player-focus helpers still checked Build `6965` pins instead of active build definitions.
  **After:** Follow availability, Follow panel hero selection (Player POV and Hero chase), and timeline click-to-follow / player teleport now read directly from active ABI 5 build definitions on Build `6968` and future updates.

- **Fixed Build 6968 Native Hero Roster & Bone Attach Runtime.**
  **Before:** the Build `6968` definition placed `attach_runtime.initializer` `0x30` bytes ahead of its checked instruction sequence, preventing native attach discovery from populating live replay heroes for Follow, Bone Picker, and POV attach.
  **After:** corrected the Build `6968` attach initializer RVA (`0x225f2f0`) with backwards-compatible fallback for cached `0.9.45` definitions, verified live across all 12 replay heroes in Replay mode and Scene Sandbox in Stage mode.

- **Complete Cross-Subsystem Patch Verification for Deadlock Updates.**
  **Before:** offline game-update checks did not validate raw `client.dll` PE byte-proofs, team-color AOBs, or Panorama clock imports, allowing offset drift in secondary subsystems to slip past patch checks.
  **After:** expanded `tools/analyze_update.py` and `tools/check_game_update.py` with real-PE byte-proof checks (`attach_runtime`, `minimap`, and `follow_anchor` CALL targets), team-color AOB verification, Panorama clock import checks, and shifted future-build regression tests covering Follow and player teleport.
