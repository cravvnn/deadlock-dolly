# Troubleshooting & Recovery

[Documentation](README.md) · [Getting started](GETTING_STARTED.md) · [Updating](UPDATING.md) · [Published build definitions](DEFINITIONS.md)

Most startup or compatibility issues are easy to fix once you know what Dolly is
checking. Start with the matching symptom below before reinstalling or editing
game files.

## Deadlock Updated & Native Mode Is Blocked

Native mode verifies reviewed builds of Deadlock's `client.dll`, `engine2.dll`,
`tier0.dll`, and bundled unlocker before loading:

1. Open **Settings → Troubleshooting & recovery → Startup controls → Check game
   build** to see which module changed.
2. Make sure automatic update checks are enabled (or click **Check for
   updates**). Many client-only Deadlock hotfixes are supported automatically
   through [published build definitions](DEFINITIONS.md) (`DOLLY_DEFINITIONS.json`
   beside `Dolly.exe`) without needing a new Dolly download.
3. If `server.dll` or a core layout changed, a new Dolly release is required —
   check [Releases](https://github.com/cravvnn/deadlock-dolly/releases).
4. **Console (legacy) fallback:** in **Launch setup**, you can switch camera
   driver to **Console (legacy)** and use the manual Startup controls
   (**Connect → Initialize unlocker → Load replay → Check camera support**). It
   does not provide the in-game panel, Stage Mode, or native recording, and still
   requires a compatible unlocker.

Never replace game DLLs or edit compatibility hashes to force an unreviewed
build to load.

## Interrupted Session & Recovering `gameinfo.gi`

Dolly temporarily mounts its editing plugin in `game/citadel/gameinfo.gi`, backs
up the exact original file to `logs/<session>/`, restores the original file as
soon as the unlocker initializes (including any read-only attribute), and
removes its temporary `game/citadel_dolly_*` folder when Deadlock exits.

If your PC crashed, Deadlock was force-killed, or a launch was interrupted:

1. Close Deadlock completely.
2. Open Dolly and click **File → Recover game configuration** (or run
   `Dolly.exe --recover` from a portable folder, or `Recover_Game_Config.bat` /
   `python -m dolly.launcher --recover` from a source checkout).
3. **Keep your `logs/` folder** until recovery finishes — it holds the original
   exact-byte backup and recovery journal.

If Steam or a mod manager edited `gameinfo.gi` after Dolly backed it up, Dolly
leaves your newer file untouched and reports the backup path so you can compare
them safely. Personal settings and saved shots are never deleted by recovery.

For an interrupted **app update** (where `_internal` is half-updated), see
[Recovering an interrupted update](UPDATING.md#recovering-an-interrupted-update).

## Conflicting HUD Mods & Uncompiled Panorama Files

If Deadlock closes within seconds of launching, or Dolly refuses to launch and
lists files under `game/citadel/panorama/` (such as
`game/citadel/panorama/layout/hud.xml`):

- Deadlock's `-dev` mode loads loose uncompiled Panorama files left behind by
  older HUD mods or manual edits, which crashes or breaks the editing UI.
- Move or rename the `game/citadel/panorama` folder (or remove the listed files
  from the offending mod folder), or run **Verify integrity of game files** in
  Steam, then launch Dolly again.
- You can also toggle **Skip game mods (vanilla assets)** in **Launch setup** to
  launch cleanly without mounted third-party addons.

## Common Windows & Startup Errors

- **WinError 740 / administrator permission:** Windows is requiring elevation
  for `deadlock.exe`. Open `deadlock.exe` → **Properties → Compatibility**
  (and **Change settings for all users**) and uncheck **Run this program as an
  administrator**. If your system requires admin privileges, close Dolly and
  right-click `Dolly.exe` → **Run as administrator**. Re-extracting the ZIP does
  not fix this.
- **Bad Image (`DollyNative.dll`) or WinError 4551 (Application Control):**
  Windows Smart App Control or a WDAC policy blocked the helper DLL. Right-click
  the downloaded ZIP, choose **Properties → Unblock**, and re-extract the full
  folder. If it persists, allow Dolly under **Windows Security → App & browser
  control → Smart App Control** (or your organization's Application Control
  policy).
- **Hideout startup pauses or asks to retry:** check Deadlock for a hero
  announcement or prompt, dismiss it inside the game, and click **Check startup
  again** in Dolly. After a Deadlock patch, shader preloading can take several
  minutes; Dolly waits while progress advances.
- **Development assertion popups:** Deadlock's `-dev` mode can occasionally
  raise an internal assertion window. Dolly automatically chooses Ignore for the
  process it launched and logs the message in the session output log so editing
  continues uninterrupted.
- **Windows N editions cannot record video:** install Microsoft's **Media
  Feature Pack** for Windows N. Camera editing works without it, while video
  encoding requires Windows media components.
- **Replay crashes while loading:** select the `.dem` in **Replay** and try
  **Try replay repair...** to create a separate repaired copy (your original
  file stays untouched).

## Diagnostics & Asking for Help

When reporting a bug in the
[Deadlock Editing Discord](https://discord.gg/deadlockediting) (**@Cravvnn**) or
on [GitHub Issues](https://github.com/cravvnn/deadlock-dolly/issues):

1. If an error dialog appears, click **Copy error details** beside **OK** — the
   first line names your Dolly version and the exact step that failed.
2. Click **Export diagnostics** in Dolly to create a diagnostic ZIP (logs from
   up to 8 recent sessions, capability checks, settings, and active shot
   metadata — never your `.dem` replay or game files).
3. If Dolly crashed and generated a crash ZIP, it is copied automatically to
   your Windows clipboard so you can paste it straight into Discord (or click
   **Copy Crash ZIP**).
4. If Dolly never opens at all, attach `logs/Dolly_startup.log` and
   `logs/Dolly.log`.

> **Privacy reminder:** review diagnostic ZIPs before posting publicly — they
> can contain local folder paths and replay file names.
