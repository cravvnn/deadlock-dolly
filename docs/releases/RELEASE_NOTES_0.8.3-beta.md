### Deadlock Dolly v0.8.3-beta

**0.8.3-beta**

- **Replay shots with Camera Shake or Look-At now start cleanly.** *Before:* starting replay playback or export with Camera Shake (such as Walk at higher intensity) or Look-At active failed right after effect settling with "The native camera did not match the settled shot start", because the startup check compared the shaken or aimed native view against the raw keyframe pose. *After:* the settled-start check applies the shot's Camera Shake and accounts for Look-At aiming, so shots start smoothly while still rejecting genuine camera drift.

- **Reliable 32-tick replay rate detection when packet indexing falls back.** *Before:* if a replay file's packet index could not be read (such as demos with a zero-tick file header), Dolly's fallback to `demo_info` never ran when `demo_goto` already reported the filename, leaving 32-tick replays on the default 64 ticks/second clock and playing/exporting camera paths at double speed. *After:* packet indexing accepts zero-tick file headers, `Check camera support` queries `demo_info` whenever the index cannot supply a rate, and the detected rate persists across replay reloads.
