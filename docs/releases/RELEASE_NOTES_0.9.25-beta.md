### Deadlock Dolly v0.9.25-beta

**0.9.25-beta**

- **Replay F9 / True POV Preserves Your Followed Hero & Toggles Cleanly.**
  **Before:** pressing F9 in Replay while already following a hero jumped onto the first hero in the roster (`players[0]`) instead of keeping your selected hero or returning to Free cam, because `_selected_follow_hero` was never saved on Follow selection.
  **After:** picking a hero in Follow remembers that hero for Replay F9 / True POV, pressing F9 while already following cleanly returns to Free cam, and re-entering True POV restores your remembered hero (falling back safely if the replay changed).

- **Export Follow-to-POV Guard Styled to Kara Standards.**
  **Before:** clicking **Record video** while actively following a hero in Replay silently tore down Follow and played any leftover Camera path or Bone Attach keyframes if **Camera source** was still on `Camera path`.
  **After:** when Follow is active and **Camera source** is still `Camera path`, **Export → Capture** surfaces a Kara notice right above **Record video** with a one-click **Switch to Player POV** button so you can record the live followed hero without digging into collapsed sections.

- **Always-Reachable Stop / Restore & Locked Timeline Scrubbing Hint.**
  **Before:** the **Stop / restore** button vanished once playback paused or during **Bone Attach preview**, and hovering a locked timeline ruler gave no explanation for why scrubbing was disabled.
  **After:** **Stop / restore** remains visible in the Camera drawer throughout playback, recording, and Bone Attach preview, and hovering a locked timeline ruler displays a clear Kara tooltip naming the active lock and your **Stop / restore** hotkey.
