# Getting Started

[Documentation](README.md) · [Replay mode](REPLAY_MODE.md) · [Stage & rigging](STAGE_AND_RIGGING.md) · [In-game editor](IN_GAME_EDITOR.md)

Deadlock Dolly connects its desktop window and in-game panels to the same
project file, letting you shoot inside local `.dem` replays (**Replay Mode**) or
direct scenes from scratch on live offline maps (**Stage Mode**).

> **Local replays and offline stages only — use at your own risk.** Dolly loads
> a local user-mode helper DLL into the Deadlock session it launches (it does
> not install a kernel driver). Keep `-insecure` in Deadlock's Steam launch
> options while using Dolly, and close your editing session before playing
> Deadlock normally.

## Install

1. Close Deadlock. If an older Dolly installation has a pending recovery, run
   **File → Recover game configuration** in that older copy first and keep its
   `logs/` folder until recovery completes.
2. Download the **Windows x64 ZIP** from
   [Releases](https://github.com/cravvnn/deadlock-dolly/releases) and extract
   the **entire folder** to a writable location. Keep `_internal` beside
   `Dolly.exe` — Python and the native helper are already bundled.
3. Open Steam, sign in, and make sure `-insecure` is in Deadlock's launch
   options. Native editing uses **DirectX 11**.

Running from source instead? See [Building](BUILDING.md) for Python 3.10+ and
Windows native build setup.

## First Launch

1. Open **Dolly.exe**.
2. In **Replay → Launch setup**, confirm that Dolly found your Deadlock
   executable (`game/bin/win64/deadlock.exe`). Steam libraries on other drives
   are detected automatically.
3. Pick how you want to start:
   - **Replay mode:** select a local, extracted `.dem` replay and click
     **Open replay in Dolly**. Dolly launches Deadlock with `-dev -insecure
     -console`, advances the hideout intro, waits for map and shader preload,
     loads your replay paused, and drops you into native free-cam flight.
   - **Stage mode (no replay needed):** switch **Launch setup** to **Stage**,
     pick **Hideout**, **Midtown**, or a custom map, and click **Open stage in
     Dolly**.
4. Fly around with **WASD** and mouse look, press **`K`** to capture your first
   camera, press **`F8`** to open Dolly's in-game panels, and press **`F5`** (or
   **`Space`** on timelines) to preview your shot.

Do not manually load a demo or click through menus while Dolly is running its
automatic startup sequence. After a Deadlock update, the game's first shader
preload can take a few minutes; Dolly waits as long as Deadlock reports real
progress. Use **Cancel startup** if you want to stop waiting without closing the
game.

Prefer a video walkthrough? Watch the
[Dolly tutorial](https://www.youtube.com/watch?v=6l0pWXf1sVo) by
[EsteemFPS](https://www.youtube.com/@EsteemFPS).

## Default Shortcuts

These are the defaults for new installations. Existing saved shortcuts in your
profile are preserved across updates; check **Controls** in the desktop sidebar
to view or change yours.

| Default shortcut | Action |
| --- | --- |
| **`K`** | Capture camera (lands at the Anim playhead in Stage mode) |
| **`Ctrl+Alt+K`** | Open Quick search palette |
| **`Ctrl+Alt+R`** | Replace selected camera (pose only) |
| **`F8`** | Show or hide Dolly's in-game panels (keeps Follow / POV & Game HUD active) |
| **`F9`** | **Play hero** in Stage mode, or **Easy Ease** selected key in Curves |
| **`F5`** / **`Space`** | Play or stop the camera shot / timeline |
| **`F4`** | Start or finish recording |
| **`Backspace`** | Stop and restore camera |
| **`G` / `R` / `S`** (+ **`X` / `Y` / `Z`**) | Move, rotate, or scale objects and bones with axis locks |
| **`Shift +` `` ` ``** | Expand or restore the Curve Editor fullscreen |
| **`Alt+G`** | Toggle framing guides |
| **`P`** | Pause or resume replay time |
| **`PageUp` / `PageDown`** | Previous / next saved camera at the current paused moment |
| **`,` / `.`** | Seek backward / forward one second |
| **`WASD`** / **`Space` / `Ctrl`** | Free-cam flight and vertical movement (`Shift` faster, `Alt` slower) |
| **`Q` / `E`** | Roll camera (`R` levels the live paused view when nothing is selected) |
| **`F10`** | Enter paused flight from a panel or held view |
| **`Ctrl+Z`** / **`Ctrl+Y`** | Undo / Redo shot edits |
| **`F7`** | Open/close game console (reserved) |
| **`F11`** | Open ReShade menu (when configured) |

During free-cam flight, Dolly owns keyboard movement and mouse look. Scroll the
mouse wheel while paused to zoom (`r_aspectratio`). Press **`F8`** to release
mouse look and interact with panels, or **`Escape`** to close open drawers and
return to flight.

## Customizing Controls

Open **Controls** in the desktop sidebar (with separate **Replay** and **Scene
Builder** tabs):

- Search by action name or shortcut, click a binding, press the new key or
  mouse side button (**Mouse 4** / **Mouse 5**) with any modifiers, and click
  **Save shortcut**.
- Conflicts name the existing action and leave both shortcuts unchanged.
- **Clear** unbinds an action; **Reset** restores its default; **Reset all
  shortcuts** restores all defaults after confirmation. **`F7`** stays reserved
  for the game console.
- Movement speed, mouse sensitivity, and your ReShade shortcut live on the same
  page and save automatically to `%APPDATA%/DeadlockDolly/settings.json` (which
  survives Dolly updates).

## Linux (Proton)

Run the Windows package inside Deadlock's own Proton prefix with the same Proton
version Deadlock uses so Dolly and Deadlock share one Wine server:

```sh
lib=~/.local/share/Steam/steamapps
export STEAM_COMPAT_DATA_PATH="$lib/compatdata/1422450"
export STEAM_COMPAT_CLIENT_INSTALL_PATH=~/.local/share/Steam
export SteamAppId=1422450 SteamGameId=1422450
"$lib/common/SteamLinuxRuntime_sniper/_v2-entry-point" --verb=waitforexitandrun -- \
  "$lib/common/Proton - Experimental/proton" waitforexitandrun /path/to/DeadlockDolly/Dolly.exe
```

Replace `Proton - Experimental` with the Proton version selected for Deadlock.
Dolly discovers Deadlock across Steam libraries, launches the editing session,
and restores `gameinfo.gi` automatically on exit.

## Where to Go Next

- Shoot inside match replays: [Replay mode](REPLAY_MODE.md)
- Build custom scenes and pose heroes: [Stage & rigging](STAGE_AND_RIGGING.md)
- Master panels, layouts, and Curves: [In-game editor](IN_GAME_EDITOR.md)
- Export video, EXR layers, stills, and 3D scenes: [Exporting](EXPORTING.md)
- Hit an error or game update? [Troubleshooting](TROUBLESHOOTING.md)
