### Deadlock Dolly v0.9.39-beta

**0.9.39-beta**

- **Reliable Project Saving, Auto-Save Recovery & Full Stage / Environment Persistence.**
  **Before:** saving a project could fail on OneDrive-redirected Documents folders, Controlled Folder Access, missing parent directories, or active FX solo filters; environment-only saves were blocked when no cameras existed; and reopening a Stage scene dropped its map, mode, exposure pin, map-event pause, or Replay HUD state.
  **After:** Dolly now resolves Windows Documents via `SHGetKnownFolderPath` with an automatic `%LOCALAPPDATA%\DeadlockDolly` fallback, creates missing folders cleanly, strips transient solo filters, saves environment-only setups with zero cameras (surfacing the save dialog above Deadlock), keeps rolling 20-second crash-safe auto-saves with **File > Recover last autosave…**, and persists and live-applies Stage map, mode, exposure pin, map-event pause, and Replay HUD visibility across sessions.

- **Replay Capture Overwrite Prompt & Direct Timeline Camera Chip Editing.**
  **Before:** pressing `K` (**Capture**) on a Replay tick that already had a camera overwrote that camera silently with no confirmation, and retiming or acting on a Replay camera chip required switching to the **Campaths** drawer.
  **After:** pressing `K` on an occupied Replay tick now opens a Kara in-game confirmation card (**Replace Camera NN** / **Cancel**, with desktop confirmation too), and Replay timeline camera chips now support horizontal drag-to-retime (including before the shot start tick) plus a right-click menu (**View camera**, **Replace with current view**, **Replace & move here**, **Delete camera**).

- **Custom-Map Stage Launch, Scene Sandbox Crash Protection & Build `6938–6965` Support.**
  **Before:** launching Stage mode on a custom map raised an argument error, rapid Scene Sandbox edits or map teardowns could race against world destruction, Replay-only disconnects could skip clearing native configs on reconnect, stock depot provenance was one update away from its 64-entry cap, and recent Deadlock `tier0.dll` builds missed the `0x210020` setter entry.
  **After:** custom-map Stage launches forward `custom_map` cleanly, Scene Sandbox synchronizes world teardown with SEH guards and verified layout gating, Replay disconnects always reset native state cleanly, the provenance cap is raised to 256 depots, and recent `tier0.dll` builds register the `0x210020` setter.
