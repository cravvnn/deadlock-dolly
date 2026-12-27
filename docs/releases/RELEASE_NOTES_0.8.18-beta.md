### Deadlock Dolly v0.8.18-beta

**0.8.18-beta**

- **Refreshed Panorama UI override pack for Deadlock build 6905.** *Before:* launching Replay or Stage mode in Native camera mode on Deadlock build 6905 stopped with `"Deadlock's shader loading UI could not be verified ... Changed stock resource: panorama/layout/hud_hideout.vxml_c, panorama/styles/hud_hideout.vcss_c"` because build 6905 added the holiday `Xmas2026ProgressToast` snippet and styles to `hud_hideout`. *After:* Dolly's Panorama `hud_hideout.xml` override preserves build 6905's stock layout with the new snippet, ships a recompiled `pak02_dir.vpk` pinned to build 6905's stock Panorama hashes, and Replay and Stage launch normally on build 6905.

- **Stock Panorama UI check in `tools/check_game_update.py`.** *Before:* `tools/check_game_update.py` audited DLL profiles, cvar unlocker pins, and native feature pins, but did not check `STOCK_UI_SHA256` or `pak02_dir.vpk` against Deadlock's installed `pak01_dir.vpk`. *After:* `tools/check_game_update.py` verifies the stock Panorama UI hashes and bundled `pak02_dir.vpk` on every game-update audit and reports stock UI drift as a release blocker.
