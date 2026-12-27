### Deadlock Dolly v0.9.4-beta

**0.9.4-beta**

- **Default `F4` Record & `Ctrl+Alt+Backspace` Clear-Cameras Shortcuts.** *Before:* starting/stopping recording and clearing all cameras had no default hotkeys. *After:* `Start / stop recording` defaults to `F4` and `Clear all cameras` defaults to `Ctrl+Alt+Backspace` (rebindable in **Controls → Camera**, migrated cleanly into existing settings without overwriting conflicting user bindings, clearing immediately from Panel or Flight with `Ctrl+Z` undo).

- **Dynamic Live Keybind Labels Across Tooltips, Menus & Shortcuts.** *Before:* timeline hover tooltips, ruler context menus, drawer tooltips (`Drop to ground`, `Player POV`, `Record video`, `Clear all`), and the Shortcuts & Anatomy modal displayed hardcoded default keys even after rebinding. *After:* every in-game shortcut label reads live configured bindings from native snapshots and updates immediately when rebound (omitting the shortcut suffix or showing `Unbound` when cleared).

- **Seamless Follow Panel Handoff, Player Switching & Timeline Scrub.** *Before:* clicking `Apply follow` in the Follow drawer handed input to `game_ui` so unpausing popped up Deadlock's regular F9 demo UI, and switching players from the bottom rail or scrubbing the Replay timeline while following timed out on PlayerView confirmation (`m_iObserverMode = 2` vs `citadel_spectator_mode = 3`) or closed Dolly's panel. *After:* clicking `Apply follow`, switching players, or scrubbing the Replay timeline keeps Dolly's panel open with `FOLLOW_AIM` active and zero F9 demo UI flash on unpause, and Campaths `Clear all` drops its trailing ellipsis.

- **Clean Scene Appearance Defaults ON at Startup.** *Before:* `Hide Citadel glow`, `Hide floating health bars`, and `Near player opacity fix` started unchecked every Replay and Stage session. *After:* all three Scene appearance toggles start enabled automatically on Replay and Stage startup while snapshotting exact original ConVars so unchecking or disconnecting restores cleanly.
