# Deadlock Dolly — user guide

[Documentation](README.md)

Dolly connects its desktop editor and in-game panel to the same camera project.
Capture views, edit their position, rotation and framing, then play or export
the shot. Paired depth/EXR takes include per-frame camera metadata; normal
reconstruction remains internal groundwork, not an export option.
The [in-game editor guide](UI_REWORK.md) covers curve editing, player selection
and saved layouts, building on the UI rework contributed by
[@tbhtho](https://github.com/tbhtho).

[@paralin](https://github.com/paralin) contributed
Linux/Proton discovery and compatibility fixes. See the full
[credits](../CREDITS.md) for contributors, libraries and project references.

Native camera playback, Game Follow, Bone Picker, real-time game audio,
fixed-step silent exports and optional ReShade are available. Players/Depth
exports retain their documented alpha limitations. See the current
[compatibility notes](../README.md#compatibility); a Deadlock update can require
a matching Dolly update.

[Video and ReShade setup](VIDEO_AND_RESHADE.md) covers output settings, F11,
runtime extraction and current limits. For Dolly, **do not run the ReShade
installer or install it into Deadlock**: open the setup EXE as an archive in
7-Zip, extract **ReShade64.dll**, and select it in **Settings → ReShade**.
[Export the camera](VIDEO_AND_RESHADE.md#export-the-camera)
covers After Effects and USD camera exports. See the [guide index](README.md) for related
workflows and the [changelog](CHANGELOG.md) for release history.

## Start here

1. Close Deadlock. If an older Dolly has pending recovery, use its **File →
   Recover game configuration** before replacing it. Keep old logs and shots;
   never discard a pending gameinfo backup.
2. Extract the **whole Windows ZIP** into a fresh writable folder. Keep
   `Dolly.exe` and `_internal` together. The portable package includes Python.
   Source users need Python 3.10+ with Tcl/Tk and a built native helper; see
   [BUILDING.md](BUILDING.md). The current native helper uses ABI 4; keep it with
   the matching editor files from the same build.
3. Open Steam and sign in. Dolly adds `-dev -insecure` directly to the process it
   launches; Steam's saved launch options stay untouched. Native sessions use
   **DirectX 11**. Dolly keeps normal-play configs aside by using stock defaults
   and a separate session settings folder; its own saved Controls remain in use.
4. Open **Dolly.exe**. In **Replay → Launch setup**, choose `game/bin/win64/deadlock.exe` and a
   local, decompressed `.dem`. Older `citadel.exe` installations and Steam
   libraries on another drive are accepted; do not rename game files.
5. Alternatively, open **Replay**, refresh the replay list and select
   a file. It lists local `.dem` files; it does not download or decompress demos.
   Review **Controls** before launch if you want a mouse-button capture key.
6. Click **Open replay in Dolly**. Dolly connects to the game process it launched,
   waits for rendered pre-replay scene and unlocker-registration evidence,
   executes `cvar_unhide` once, and requires both completion summaries.
7. Dolly skips the early-development notice inside its own session and
   automatically advances the verified hideout **Press any key to Start** intro.
   Hero announcements and other prompts remain available; dismiss those in
   Deadlock. Dolly waits for
   verified map and shader preload completion, then automatically loads the
   selected demo, checks its identity
   and camera support, pauses it, closes the console explicitly and enables
   native flight. Startup progress appears in Replay. Do not load a demo manually
   while waiting for this sequence.
   If your HUD is hidden, Dolly temporarily shows it so the intro can advance,
   then restores your HUD setting before loading the replay.
   A Deadlock update rebuilds the game's shader cache, so the first hideout load
   afterwards can spend minutes preloading. Dolly keeps verifying for as long as
   Deadlock reports real progress, and only stops on a preload that has gone
   quiet. If it does stop, it offers to load the replay anyway, and the manual
   **Connect → Initialize unlocker → Load replay** order skips that check
   entirely.
8. Frame a view with WASD and mouse look, then capture it with **Ctrl+Alt+K**.
   With the default **Replay timing**, advance the replay before framing and
   capturing the next view. **F8** opens the in-game Dolly panel.

**Cancel startup** stops the automatic sequence; it does not kill Deadlock.
The launched process remains open. Close it before launching another session.

If a locally recorded replay crashes while loading, select it in **Replay**
and choose **Try replay repair...**. Dolly can make a separate copy when it
recognizes a specific incomplete resource-loading pattern in the recording.
The original is kept, and an existing output is never overwritten. This is
experimental: a completed copy still needs to be tested in Deadlock and may
not fix other replay problems or every seek position.

**WinError 740 / administrator permission:** Windows is requiring elevation for
`deadlock.exe`. Open that executable's **Properties → Compatibility**, including
**Change settings for all users**, and disable **Run this program as an
administrator** if it was enabled unnecessarily. If your computer requires that
permission, close Dolly and use **Run as administrator** on `Dolly.exe`, then retry.
Re-extracting the ZIP does not resolve this Windows permission requirement.
A timeout, failed unlocker confirmation, or unverified preload does not
automatically load the demo. If the hideout intro never starts, Dolly asks you
to check the game for a hero announcement or another prompt. Dismiss that screen and
choose **Check startup again** to repeat the normal checks in the same session.
The game stays open and the selected replay remains unloaded until they pass.
Preload verification supports reviewed game builds; after a game update, Dolly
may need an update before automatic startup can proceed.

Dolly starts with its reviewed editing `gameinfo.gi`, so competitive presets do
not carry their framing and rendering overrides into the editing session. Your
original file is backed up byte-for-byte and restored on disk after unlocker
initialization, while the game keeps its loaded settings. Exit and failed-launch
recovery use the same backup. Newer external changes are left untouched for manual
recovery. The editing configuration is checked against the installed game build;
if it no longer matches after a game update, update Dolly before launching.
This does not reset separate autoexec files or saved video settings.

**Settings → Troubleshooting & recovery → Startup controls…** retains manual Launch hideout, Connect, Initialize
unlocker, Load replay and Check camera support. Use the manual initialization
only when the hideout has finished loading. Manual **Load replay** bypasses the
automatic preload check; wait for the game's preload to finish yourself.
**Check camera support** does not rerun the unlocker
inside a demo. Netconsole remains the default; VConsole is a troubleshooting
alternative selected before a new launch.

The launcher keeps `-dev -insecure -console` and refuses to launch or connect
unless it started the game process itself. **Launch options…** accepts
restricted additional display options such as `-windowed -w 1280 -h 720`.
Replay/map commands, `-secure`, Vulkan and managed game/console arguments cannot
override the editing configuration. Close this editing session before opening
Deadlock normally.

The native helper runs inside the game's user-mode process; it is **not a
kernel driver**. Native launch checks reviewed `client.dll`, `engine2.dll` and
`tier0.dll` fingerprints. Unknown updates are blocked. See
[the maintainer compatibility reference](internal/GAME_UPDATES.md); do not replace game DLLs or edit fingerprints
to force compatibility. Choosing **Console (legacy)** and **Play replay** opens
the manual Startup controls: wait for the hideout, then use **Connect → Initialize
unlocker → Load replay → Check camera support**. This uses console camera controls
without native flight, the in-game panel, native recording or layers. Its separate
configuration and server-unlocker checks must still pass; a client-only update
does not itself disable the manual route, but every patch is not guaranteed.

### Linux (Proton)

Run the Windows package inside Deadlock's own Proton prefix with the same
Proton version Deadlock uses. Dolly reads the game's process, memory and console
through Windows APIs, so it and the game must share one Wine server; a separate
prefix, such as a non-Steam shortcut's, cannot see the game. From a terminal in
your desktop session, with `lib` set to the Steam library that holds Deadlock:

```sh
lib=~/.local/share/Steam/steamapps
export STEAM_COMPAT_DATA_PATH="$lib/compatdata/1422450"
export STEAM_COMPAT_CLIENT_INSTALL_PATH=~/.local/share/Steam
export SteamAppId=1422450 SteamGameId=1422450
"$lib/common/SteamLinuxRuntime_sniper/_v2-entry-point" --verb=waitforexitandrun -- \
  "$lib/common/Proton - Experimental/proton" waitforexitandrun /path/to/DeadlockDolly/Dolly.exe
```

Replace `Proton - Experimental` with the Proton version selected for Deadlock.
Dolly finds the game in any Steam library, launches it and restores
`gameinfo.gi` as on Windows.

## In-game input and default keys

| Shortcut | Action |
| --- | --- |
| Ctrl+Alt+K | Capture camera; starts an empty shot or appends a view |
| Ctrl+Alt+R | Replace selected camera |
| P | Pause/resume replay time |
| F5 | Play the authored camera shot from its start |
| Backspace | Stop and restore |
| PageUp / PageDown | Previous / next camera at the current paused moment |
| Comma / Period | Seek backward / forward one second |
| F7 | Open/close console, reserved |
| F8 | Dolly in-game panel |
| Ctrl+Z | Undo a shot edit while the Dolly panel is open |
| Ctrl+Y / Ctrl+Shift+Z | Redo a shot edit while the Dolly panel is open |
| F9 | Original game replay UI / hero selection |
| F10 | Paused flight |
| WASD | Move relative to the camera |
| Space / Ctrl | Rise / descend in world height |
| Mouse or arrow keys | Look |
| Shift / Alt | Faster / slower movement |
| Q / E | Roll the camera |
| R | Level the live paused view and restore normal framing |
| Alt+G | Toggle the framing guide |
| F11 | ReShade menu, when configured |

These are the defaults for new preferences. Existing saved shortcuts can differ;
check **Controls** for the bindings in your installation. F7 is reserved.

During **flight**, Dolly owns movement and mouse look. **F8** releases mouse
look for clicking its panel. The panel provides capture/replace, saved-camera
selection, replay/path playback and movement-speed controls. Change movement speed and sensitivity from desktop
**Controls**; the in-game speed control updates the same saved setting.

**F7** gives the console input ownership before the open command is dispatched,
so typing cannot create keys or move the camera. F7 or Escape closes it and
returns to the previous UI; F8 closes it and opens the Dolly panel. **F9** returns the camera and mouse to Deadlock's
original replay UI for selecting a hero. Return through F8 for the panel or F9
for flight; Dolly seeds from the currently displayed view rather than a stale
camera from before hero selection.

Changing focus clears native held inputs and accumulated mouse movement.
Release controls after returning from another window before pressing again.
If a UI transition fails, inspect the status/diagnostics and use the game UI
recovery path instead of repeatedly issuing camera actions.

## Customize bindings

Open **Controls** in the desktop sidebar. Search by action or shortcut, click its shortcut button,
and press a key or mouse button with any modifiers. Review the result and choose **Save shortcut**.
Conflicts name the other action and leave both shortcuts unchanged. **Clear** unbinds one action;
**Reset** restores its default. **Reset all shortcuts** restores the defaults after confirmation.
Escape cancels recording; **Use Escape as the shortcut** lets you assign Escape itself
(hold any modifiers when clicking it). Movement actions also accept a modifier key by itself.
Mouse 4 and Mouse 5 are captured while this window has focus. F7 stays reserved for the console.
Mouse software that translates a side button to a keyboard key should use that resulting key in Dolly.

Bindings, movement speed and sensitivity are saved in
`%APPDATA%/DeadlockDolly/settings.json`. No manual configuration editing is
needed. Existing capture preferences are migrated. If an old capture binding
conflicts with a newly introduced default, Dolly keeps the capture choice and
asks you to reassign the conflicting action. Invalid settings are reported and
preserved until you explicitly save replacement preferences.

The native editor handles input inside the launched game while its editor
mode is active. It suspends editor shortcuts for console typing and ordinary
game interaction. The external capture/keyboard listener remains only for the
legacy Console workflow; it is disabled during native editing.

The **In-game capture** switch is on **Replay** beside **Open replay in Dolly**;
the same switch is also on the Camera toolbar. Set its shortcut in **Controls**.
The desktop's Camera and Look pages are always available.

## Switch and move cameras while paused

After **Open replay in Dolly**, native flight starts from the rendered camera pose.
It updates position and mouse/keyboard rotation in the main-view callback
using elapsed real time. It does not move the game spectator with repeated
`spec_goto`, and entering flight does not perform the legacy adjacent-tick
height calibration. Moving the camera does not advance the paused demo.

Capture stores the view sampled with the native capture event. The camera can
continue flying after a capture without entering coordinates. Choose a saved
camera in the panel, or use PageUp/PageDown, to apply its position, rotation,
aspect and supported DOF at the **current replay moment**. This does not seek
to that key's arrival time. F10 continues flight from the displayed view.

While flying a paused camera, scroll up to zoom in and down to zoom out.
This changes `r_aspectratio`, the **Framing Curve** on the desktop Camera tab,
between 0.5 and 4. It immediately updates the selected camera's framing without
changing its position or arrival time. Before the first camera is captured,
scrolling changes the live framing that the next capture will save. The wheel
scrolls menus normally while a panel or ReShade has input focus.

Press **R** to level the paused camera you are composing with and return it to
the shot's normal aspect and zoom, for example after banking the view with Q or
E. Level view is a live reset only: no saved camera, project value or Undo step
changes, and previewing a camera again shows that camera's own framing.

The in-game **Look** tab contains the depth-of-field controls.

**Toggle floating health bars** hides unit bars using the game's panel scales.
Press it again to restore their exact previous sizes. The choice stays active
across shot playback; disconnecting restores the saved values. The tilted hero
health/ability panel is controlled by **Show game HUD during replay**, which retains its camera-mode
safeguards. Health-bar glow remains a separate **Toggle Citadel glow** setting.
After capturing a camera, **Enable DOF** turns on both native switches and
initializes **Focus ranges** like the desktop **+ Range DOF** button. Existing
range edits are preserved when switching off and back on. The four controls
are grouped into Near and Far columns; **Ground tilt** remains below them.
Drag and release to apply. Every rail slider, number field and Scene gizmo shares
the same keys: hold Ctrl for fine adjustment, Shift to move faster, or Alt to snap
to clean steps (Scene gizmos snap 16 u, 15 degrees and 0.25x scale). Changing a key
mid-drag never makes the value jump. Click a slider's value, or click a number
field without dragging, to type an exact value; Esc cancels and right-click
resets. Numeric bounds are unchanged.
Range edits add/replace a key at the desktop playhead, and the range track and
its key list stay selected in desktop Look. Preview holds the current camera
and replay tick. Stop / restore retains the existing restoration behavior.

In-game capture also works while replay time advances. It keeps the replay
running by default; enable **Pause after capture** beside **Resume/Pause** on
the in-game timeline to pause after capturing or replacing a view. The setting
is remembered between sessions. The in-game keybind saves the pose and tick
sampled with its input event; desktop Capture waits for a paused rendered view
and saves that frame's tick. Small delivery delays do not change the keybind
capture's authored timestamp.

P controls replay time. If replay time advances while manual flight is active,
the current manual camera is held; pause again to continue paused editing.
P during a normal authored native shot pauses/resumes replay time without
restarting the path. Use F5 to restart the authored shot. Stop a frozen preview
before trying to resume replay time. Comma/Period uses the project's ticks per
second; check that value in **More → Coordinates / timing…** before timing work.

The in-game **Stop / restore** action keeps your selected replay speed while
editing, so you can continue positioning cameras in slow motion. The desktop
Stop action restores a changed replay speed to normal; leaving the editing
session also restores Dolly's override.

Some replays initially expose tick 0 but can only seek back to tick 1. When
the game confirms that boundary, Play shot starts at tick 1 with the matching
camera/effect phase (1/64 second for a shot starting at zero at 64 ticks/sec).
The saved cameras and arrival times stay intact.

**Console legacy movement:** the older paused-camera dialog remains available
when launching the Console driver. It uses a bounded camera calibration and
may briefly seek to an adjacent tick and return, then verifies XYZ movement.
Release movement keys during preparation. It uses external keyboard input and
arrow-key look, not native mouse look. Stop that legacy flight before typing
in the game console. The native input behavior above does not apply to it.

### Select, delete and restore saved cameras

The in-game **Campaths** panel lists each saved camera with its arrival time,
aspect and bank. Click a row to select it for editing without moving the live
camera. Double-click the row, or use **Previous / Forward**, to visit a view at
the current paused replay moment. This does not seek to the camera's recorded
replay time. For longer lists, the arrows beneath the table browse its pages.

To visit a saved camera at its recorded replay time, select its row and press
**Seek camera** on the bottom **Replay** timeline. Dolly pauses at that part of
the replay and applies the saved view. The replay slider and tick field continue
to seek while retaining the current camera. If the completed replay omits the
requested tick, these controls and relative replay seeks choose a recorded tick
in the requested direction and report the actual position.

**Delete** removes the selected camera immediately. **Undo** restores
it, including its player/bone attachment and framing; **Redo** repeats the
deletion. The desktop **Edit** menu and in-game buttons use the same shot edit
history. Ctrl+Z undoes; Ctrl+Y or Ctrl+Shift+Z redoes. Typing in a text field
keeps that field's normal editing shortcuts.

History covers authored shot data, including camera edits, timing and effect
tracks. It does not rewind the game, replay controls, Follow settings or exports.
Pause playback, finish recording and detach an active bone preview before
deleting cameras or using shot Undo/Redo. Saving keeps history; opening or
starting another project clears it. History is limited to recent edits and is
not saved across app restarts. A new edit after Undo replaces the redo branch.

### Edit a view between saved cameras

Choose **Campaths** on the bottom in-game timeline. Drag the **Shot** timeline
(or Ctrl+click its slider to type seconds), then press **Seek here**. Dolly
pauses the replay at that part of the shot and applies its position, rotation
and framing. Moving the slider alone does not seek. Hold **Alt** and drag a
camera mark to change that view's arrival time; a plain drag always scrubs.
Pause shot playback first.
A replay can reconstruct only recorded packet times; Dolly reports the actual
shot time if it has to use the following packet.

Use **Fly camera** to adjust the resulting view. With **Replay timing** selected
on the desktop, **Capture camera here** (or your capture binding) inserts the
new camera at that replay moment. An existing camera at the same time must be
replaced instead. With **Timed shot**, capture uses the configured spacing.
Desktop **Playback options → Seek replay** uses the same seek behavior.

Replay playback and camera editing use the bottom timeline in-game. Timeline
marks show saved camera times and match the path-guide camera data. Choose a
step size of **1, 2, 5, 10 or 25 ticks**, then press **Back** or **Forward** to
inspect an animation while keeping the current camera fixed. The panel stays
open and shows the actual replay tick. Some recordings omit intermediate ticks;
Dolly chooses the nearest recorded tick in the requested direction and reports
the actual movement. **Seek here** in Campaths follows the shot camera; tick
steps hold your current view. When following a participant selected on the Replay timeline,
replay seeks and tick steps resolve that player's current hero and keep following.
Use **Fly camera** to return to a fixed view. Detach an active player-camera
preview before fixed-camera tick stepping. Desktop replay library and launch
controls remain under Replay.

To replace the current camera path without leaving the game, choose **Reset
camera path** in the Camera card, then **Reset here**. Dolly captures the current
view as the first camera and updates the shot's replay start tick. Lens and
depth-of-field tracks are kept. **Cancel** keeps the existing path. Stop shot
playback before resetting.

## Make a first shot

1. **Replay timing** is selected by default on Camera. Camera arrival times
   follow the replay moments at which each view is captured.
2. Frame the first view and use Ctrl+Alt+K or **Start path here**. Dolly records
   the first camera at time zero and sets the shot's replay start tick.
3. Advance the replay, move to another position and capture again. Edit a
   selected camera's arrival time to retime an existing key. **Timed shot**
   remains available for several views at one paused tick; its spacing starts
   at three seconds and can be changed for future captures.
4. Leave **Frozen preview** off and **Hide HUD** on. F5 or **Play shot** seeks
   to the shot start, applies the starting camera/lens/DOF, then plays the demo
   and path together. Release movement keys while it prepares the shot.
5. Select a camera and use **Replace selected** to recapture its view at the
   same authored time. Edit aspect, bank and arrival time on Camera; use
   **Preview** to apply a changed saved view. Curve drags can update paused
   path guides without moving your composing camera.
6. Save from the desktop File menu or in-game **Save Path**. Projects remain
   editable JSON files.

**Replay timing** assigns keys from their actual replay ticks: capture a view,
advance the demo, and capture the next. Capturing twice at the same tick cannot
create distinct arrival times; advance, replace the key, or use Timed shot.
Replays are recorded at different rates (32 and 64 ticks/second are both
current), so Dolly reads the open replay's own duration metadata and uses that
rate: a new shot adopts it automatically, and a saved shot that disagrees is
offered a one-step retime when it is checked or opened. **Retime to replay**
under More → Coordinates / timing… re-offers that repair at any time;
a capture that would mix two clocks is refused with the same advice, and
playback of a mismatched shot warns in the status line. **Ticks / second**
stays manually editable. Normal playback and relative seek require a readable
current replay tick.

At 0.1 speed, a four-second shot takes about forty real seconds. Smooth spline
geometry does not guarantee constant speed; spacing and arrival times determine
speed through each section. Frozen preview deliberately moves along the whole
path while its scene stays paused.

Native capture reads rendered position, height, bank and framing. Console
capture reads `spec_pos`, which has no roll field, and retains Dolly's last
bank value. Existing shots need no guessed height adjustment. Native saved-view
preview and flight avoid legacy spectator calibration; the authored Play shot
startup retains its existing verified positioning/seek sequence.

Rotation still uses Euler angle curves. `shortest` crosses yaw/roll wrap
boundaries by the shorter route; `unwrapped` permits an intentional 0 → 360
turn. Choose the rotation mode in **More → Coordinates / timing…**.

The F8 panel's **Show path guides** displays numbered camera positions,
facing directions and the spline in the game during paused flight. The selected
view is gold. Guides show through walls and hide during playback, game UI,
console use and loss of focus. Camera glyphs indicate orientation and aspect;
they are not live previews or exact lens frustums. Large paths draw a reduced
set of markers and always include the selected view. The desktop XY overview
remains available.

Position, rotation and framing curves are editable on both desktop and the
in-game timeline. Recording supports game-only audio and the reconstructed-audio
workflow in both real-time and fixed-step exports. The first reconstructed
export installs its verified helper automatically. Fixed-step audio is recorded
by the engine's frame-locked WAV and keeps the selected slow-motion speed. See
[Video and ReShade](VIDEO_AND_RESHADE.md) and [layer export](LAYER_EXPORT.md)
for the output controls and restrictions.

## Framing and rotation curves

Use **CAMERA CURVES** on the desktop **Camera** page, or **Curves** on the
in-game timeline. Both show the same editor: the top row picks **Camera**,
**Move** or **Face** and its group (**Position** X/Y/Z, **Rotation**
Pitch/Yaw/Roll and **Framing** Aspect Ratio for the camera), with
**Normalize** to overlay the group's other channels on their own range. The
second row holds the channel pills, the selected key ("Cam A | Key 2 of 4 |
1.85 s"), the **Ease** bar and the value field, above one full-height graph.
**Move** and **Face** edit the keys of the object selected on the **Scene**
page (Face needs a character): drag a key for its value and time, use the gold
handles or the Ease bar, and each change is one Undo step.

Select a camera point, then drag it vertically or enter its value. Arrival
times stay unchanged. In-game, **Alt** aligns a dragged value with a nearby
value on the preceding or following camera. **Right-click** cancels an
unfinished adjustment. On desktop, Enter applies a typed value and Escape cancels it.
Each completed gesture uses the normal shot Undo history. Pause playback and
finish recording before editing; attached cameras use their attachment offsets
instead of these free-camera curves.

**Position** edits the saved XYZ coordinates. In **Smooth** path interpolation,
the selected key shows gold left (arrival) and right (departure) handles; a
handle snaps to **Linear** (straight at the neighbour) near it. **Ease** sets
**Linear** (slopes aimed at the neighbours) or **Easy Ease** (automatic smooth
tangents, also **F9**); **Step** holds Move and Face keys only. Handles change
movement, not key times; Linear and Spline preserve them but do not apply them.
See [saved handles](UI_REWORK.md#saved-arrival-and-departure-handles) for the
save-format limits.

**Rotation** writes an override for the selected channel without replacing the
captured camera angles. The dotted reference shows those captured angles;
**Reset** removes overrides for that channel. With the desktop graph focused,
Up/Down nudges a rotation by 1 degree and Shift+Up/Down by 10.

**Framing** edits aspect ratio from **0.5–4.0**, with a reference line for the
shot's **Normal** ratio. These are Dolly's editing limits, not verified native
cvar bounds or FOV degrees. Console uses `r_aspectratio`; Native applies framing
to each main view. Up/Down changes desktop framing by 0.01, or 0.1 with Shift.
The inspector also accepts an exact **Aspect ratio** through **Update camera**.

**Path curve** chooses Smooth, Spline or Linear camera movement. The separate
**Framing** selector chooses Smooth, Linear or Step framing interpolation.
Spatial smoothness does not guarantee constant speed: camera spacing and
arrival times still matter.

The mouse wheel zooms time and right-drag pans. The value range stays put
while you edit, so a key never jumps under the pointer; **Fit**, or a
double-click on empty graph space or the time ruler, fits the whole shot again.

With Native path guides enabled in a paused replay, dragging a free-camera key
or Position handle previews the path and camera markers in the game. Release
to keep the edit or right-click to restore the saved path. Use **Preview** to
apply a saved view, **Seek camera / Seek here** for replay positioning, and
**Play shot / Play cinematic** to check the moving camera.

**Normal** starts at 16:9 (about 1.77778).
Choose 16:10, 21:9 or 4:3, or type a custom ratio/decimal and press Enter for a different standard.
Use **Reset** to set the selected camera's framing to Normal. Changing Normal
changes the reference value; it does not replace every existing framing key.

Native capture stores the rendered positive aspect ratio and lens together,
so a camera captured from a customized spectator view keeps its framing when
the replay restarts for playback. Captured lenses require project format 9 or
newer and a matching native backend; older Dolly versions cannot open them.
Existing shots without captured lenses retain their earlier behavior. If old
and new cameras are mixed, old cameras use the standard lens baseline; recapture
an old camera if it originally used a custom lens.

Console capture
retains an explicit positive `r_aspectratio` value. If the game reports
its automatic value **0**, Dolly resolves it from the launched game's largest
visible client area on Windows, falling back to the shot's Normal value when
that area cannot be read. The client area does not detect internal letterboxing
or a custom render viewport: set Normal appropriately if that applies. Diagnostics
record the raw value, resolved ratio and source. Zero is never interpolated as a
framing key. **Stop / restore** returns the original cvar value exactly, including
0 for automatic mode. Pause and the end of a shot keep the current framing.

**Opening an older shot:** version-1 projects retain their camera coordinates,
angles, arrival times, replay settings and other cvar tracks. Their old FOV
numbers are retained as inactive file metadata. Framing starts at 16:9 for all
migrated cameras because the old FOV settings have no verified aspect-ratio
conversion. Rebuild only the framing curve; the camera path needs no recapture.
Saving uses the format required by the shot's features; an older Dolly release
may not be able to open it. Custom tracks or
fixed values that target an old FOV control or `r_aspectratio` must be removed;
Dolly reports the conflict so that only the framing curve controls this setting.

## Program icon

Dolly uses its supplied film-reel artwork for the window and Windows taskbar
icon. Artwork terms are separate from the source-code license; see
[assets](../assets/README.md). Missing icon files are logged without preventing
startup. The portable launcher opens the editor without a Python console window.

## Editor layout

**Replay** combines replay selection, one-click startup and shot file actions.
**Export** contains destination, output passes, capture quality and recording.
**Controls** contains shortcuts, camera sensitivity and movement speed.
**Settings** contains saved paths, ReShade and troubleshooting.

**Settings → Replay Graphics Profiles** keeps Dolly-only graphics: quality,
upscaler/DLSS, resolution and window settings. Dolly applies the selected
profile to its own session settings when it starts a replay; your normal
Deadlock settings are never changed. Change graphics in the game during a Dolly
session and, when the game closes, Dolly offers to save them to the selected
profile (or as a new one). Display launch options still win for one launch.

**Settings → NVIDIA DLSS**, directly below Replay Graphics Profiles, has an optional
**Enable NVIDIA DLSS support** switch. It applies to the next launch. On a compatible
NVIDIA GPU, choose NVIDIA DLSS and the scaling mode in the game's Video settings;
that selection affects both the preview and recorded Color video. It starts off.
Turn it off before launching again to restore standard game output capture when
diagnosing a startup issue. With it on, Dolly retains game stderr, an engine console
file, received console text and native-hook diagnostics, but cannot guarantee output
written only to stdout before engine logging starts. Export diagnostics includes the
new logs and preserves their startup and latest output if they need to be shortened.

**Camera** keeps the saved-camera list, Position/Rotation/Framing curves,
selected-camera controls and XY path overview.
Look contains DOF and numeric camera-variable tracks. Coordinate entry and
advanced timing remain in **More → Coordinates / timing…**. Playback options
hold preview, seek, update rate and renderer relief; Console smoothing appears
when using that backend. The desktop shot timeline and **Stop / restore** are
shown on Camera and Look.

The in-game main panel has **Camera**, **Follow**, **Bone Picker**, **Look** and
**Export** tabs. Saved views and **Save Path** are in the separate **Campaths**
panel. The bottom timeline switches between **Replay**, **Campaths** and
**Curves**, including shared curve editing. Open existing projects from the
desktop File menu. Both surfaces share the same shot and Undo history;
**Stop / restore** stays in the main panel footer. See the
[in-game editor guide](UI_REWORK.md) for layout controls.

### Attach a camera to a player

In the desktop Camera inspector, choose **Attach to player**, select the hero
and choose **Eyes**, **Weapon** or **Bone Picker...**. The picker lists names
from that player's live model. An existing Bone attachment also exposes its
name on desktop. Use **Apply to camera** to save the source and offsets, or
**Apply to all** for every view in the shot. The in-scene picker requires a
connected Native replay with validated attachment data.

In-game, choose the player and point in the **BONE PICKER** tab. Enter
**Fly camera**, frame your view, then use **Snap** to calculate offsets that
reproduce it and keep that framing relative to the selected point as it moves.
**Attach here** previews the source; moving while attached edits
its offsets, with flight movement following the displayed camera direction.
**Detach** ends live preview. **Hide this hero** suppresses the
identified body draws during preview and playback. Export follows the saved
sources and offsets, including edits made in preview.

From a paused **FOLLOW** view, opening **Bone Picker** or choosing **Attach here**
transfers camera control automatically. You do not need **Restore rig** first.
**Snap** still requires **Fly camera**, because it calculates offsets from your
current free-camera view.
Detach an attached preview before snapping. Existing attached cameras retain
their original behavior until you snap them again.

For Bone or Weapon, **Lock vertical aim** in the framing card follows the
point and the player's yaw without tilting with their pitch and roll. It is off
for existing cameras and saved with each camera. Detach, change the setting,
then Snap again to keep your current view. The desktop Camera inspector has the
same option; apply it before snapping. It does not eliminate every animation or
camera jitter.

Attachment uses replay character models; it does not create first-person arms.
For a head camera, open **Bone Picker...**, choose **head**, then **Use this bone**.
For a hand camera, choose **hand_R** or **hand_L**. Bone names belong to the
selected hero; use the picker rather than copying a name from another hero.
The in-game list is bounded; desktop also accepts a typed name.

Bone position follows the animated joint. Camera orientation follows the
player's aim, with your rotation offsets applied; it does not use the bone's
own twisting axes. Move the camera back with offsets if the hero's body
obstructs the view. **Hide this hero** does not suppress every rendering pass.

Attachment remains experimental. Motion and visibility vary with the hero,
animation, cosmetic, bone and game update; a working target does not establish
support for every model. Unsupported or incomplete skeletons are refused;
use **Eyes** as the fallback. See [Bone Picker](BONE_PICKER.md) for selection,
preview, clearance and recording limits.

If a target disappears or its model changes, Dolly stops the attachment.
Use **Detach** to restore free-camera control, select a present hero, then
retry **Attach here**. Saved camera keys are preserved when detaching.

Set **Blend in** under **Rotation & transition** to ease between
camera sources. Start with **0.5 seconds**: the blend ends at the selected
view's time and cannot begin before the previous view. **0** keeps a cut.
The setting works when arriving at either an attached or free camera; existing
shots keep their cuts. Position and shortest-turn angles ease in and out, while
the authored lens curve continues independently. Try a short preview to check
clearance from walls and character models. Saved source blends need a compatible
Dolly version; older releases may not open them.

**Fixed-step export** is enabled by default. It lets rendering and encoding take
longer so the shot can retain every frame. If its capture queue times out, Dolly
stops instead of skipping ahead. A fixed-step take, or an FFmpeg take in real-time
mode, is rejected if frames were lost; it is not reported as a successful saved
video. Keep fixed-step enabled for shot exports. If capture still fails, reduce
the output FPS or rendering load and retry.

The color video is always recorded first. **Depth master** is paired with that
color take; ticking World, Players or Effects adds extra takes. When the color
take finishes (at the end of the shot, or when you press **Finish recording**),
Dolly records each ticked layer in turn, playing
the shot again for each one. The passes land in subfolders of the take, and you
do not need to press anything between takes. Press **Finish recording** only to
end the color take early; the queued passes still follow. **Discard recording**
drops the current take instead. Layer takes require **Fixed-step export** and
stay silent; the Color take can carry game or reconstructed audio. See
[layer export](LAYER_EXPORT.md) and [video settings](VIDEO_AND_RESHADE.md).

A paired depth take also writes **camera.json** beside its frames: the exact
per-frame camera the take was rendered with, ready for a compositor or a 3D
scene. The stored conventions are documented in
[camera bundles](CAMERA_BUNDLE.md), and the take's audit report checks the camera
file against the take (run `python -m dolly.export_audit <take folder>` for the
same check on its own). The float **EXR sequence** option is only selectable once
**Depth master** is ticked, in both the desktop and the in-game panel.

**Frozen preview** is off by default. It moves along shot seconds through the
currently paused scene rather than resuming or seeking to the shot's start.
Choose the scene first. Capture timing determines authored key timestamps;
frozen preview determines whether replay time advances during playback.

### Game Follow and Player POV

Game Follow uses Deadlock's spectator camera rather than a saved bone
attachment. Pause the replay, open **Follow**, choose a player and use
**Preview Follow** or **Apply Follow**. Distance, shoulder and height adjust
that rig; right-click a slider to restore its default. **Restore rig** resets
the camera settings while keeping the selected hero. **Fly camera** returns to
a fixed native view. Follow is disabled while a bone preview owns the camera
or when the installed build lacks its reviewed support.

For a recording of that spectator view, choose **Player POV** under Export's
**Source**. Select a hero through Game Follow or **F9**, pause at the segment's
start, then use **F8** to return to Export. Set **Replay seconds** on desktop
or **Replay duration** in-game and press **Record POV**. Dolly hides the replay
HUD and finishes at the end of that segment; the saved camera path is unchanged.
Use **Camera path / Bone camera** in-game (**Camera path** on desktop) when you
want the authored path or bone attachment instead. See
[Video and ReShade](VIDEO_AND_RESHADE.md) for encoder, audio and layer settings.

## Depth of field and other camera variables

The in-game **Look** tab separates the two depth-of-field systems. **Native
Depth of Field** is Dolly's own engine override (the focus ranges and ground
tilt), and **Citadel Depth of Field** is the game's built-in effect. The
Citadel card has an **Enable DOF** switch plus **Sensor size** and **Focus
distance** sliders; both sliders author the shot at the playhead and apply it
live, so they save to the shot's effect tracks and play back through the native
effect binder.
The desktop **Camera** page carries the same Citadel card, with the sliders
applying through the paused-camera preview. Sensor size uses 0.5–3 inches and
focus distance uses 0–10000 inches on a logarithmic scale.

Right-click an in-game DOF value to restore Dolly's default for that value.
Enabling either DOF mode switches off the other. Citadel uses an aperture of
0.5 inches when no aperture value or curve is authored; the game's default of
zero produces no lens blur. An explicitly authored aperture remains unchanged.
While Citadel is active, Dolly suppresses the Native range override at runtime
and preserves its saved values and curves for switching back.

If Native DOF shows the magenta/black checkerboard, the engine is showing its
error material. Use **File > Check Native DOF support**: it checks the directory
entries for the game's precompiled DOF shader and materials. If they are missing
or unreadable, verify the game files in Steam. Present entries do not prove that
the payloads, shader permutations or rendered result are correct. If the check
reports `ready` and the checkerboard persists, use **File > Export diagnostics**
and include the ZIP with your report. The console history can help identify the
failed shader request. The shipped shader can run without a compiler; this
check does not require downloading a DLL.

On **Look**, use **+ Citadel DOF** as a starting point. The preset
enables the native Citadel DOF controls and creates focus and aperture tracks.
Select each track and edit its time/value keys. Increase the preset's aperture
only as much as the shot needs; the effect must be checked at your game settings.

| Control | Meaning | Reference range |
| --- | --- | --- |
| `r_citadel_depthoffield_enable` | Enable Citadel DOF | 0 or 1 |
| `r_depth_of_field` | Enable depth-of-field rendering | 0 or 1 |
| `r_citadel_depthoffield_focus_distance` | Focus distance in inches | 0–10000 |
| `r_citadel_depthoffield_aperture_diameter` | Aperture diameter in inches | 0–3 |
| `r_citadel_depthoffield_sensor_size` | Sensor size in inches | 0.5–3 |
| `r_citadel_depthoffield_mode` | Normal / near only / far only | 0 / 1 / 2 |
| `r_citadel_depthoffield_debug` | DOF debug view | 0 or 1 |

Use **Step** interpolation for toggles and mode values. Use Linear or Smooth for
continuous focus/aperture changes. **Fixed values…** opens a separate dialog on
**Look**. These values are applied for the shot; a track with the
same name overrides the fixed value while the shot runs.

**Debug View** on the desktop **Look** page and in the in-game **Look** drawer
switches the running replay into a live rendering inspection mode (**Normal**,
**Albedo**, **Normals**, **Roughness**, **Lighting complexity**,
**Fullbright**, **Wireframe**, **Objects**, **Materials**,
**Detail levels (LOD)**, **Visibility grid** or **Particle overlays**). Both
dropdowns stay in sync and each switch clears the previous mode before applying
the next. The selected view stays active during playback and export so you can
render a clip in that mode, but it is never saved in shots or `settings.json`,
is disabled when no replay is running or an export is active, and resets to
**Normal** whenever a session ends or restarts. **Visibility grid** and
**Particle overlays** make the game and exports very slow; Dolly pauses them
while seeking and warming up a shot, then turns them back on once the camera is
in position.

**Weather quality** on the desktop **Scene** page and in the in-game **Scene**
drawer (**Standard** / **High**) controls live preview detail for falling sand,
falling rain, ground splashes, ripples and puddle reflections. Shots default to
**Standard** so live preview stays light; **High** enables the full look live.
Fixed-step video exports always render at maximum quality regardless of the
live switch.

Custom tracks accept numeric camera cvars, including `citadel_camera_*`, `cam_*`,
`r_citadel_depthoffield_*`, `r_dof_*` and several HUD/lens controls. These are cvar
names, not arbitrary console command lines. Being accepted by the editor does
not mean the cvar exists or works in your current game. Dolly first queries its
current numeric value and stops with a diagnostic if it cannot read it.

To animate or fix `citadel_hud_visible` yourself, turn **Hide HUD**
off; Dolly rejects combining that automatic option with a project value or track
for the same cvar.

The supplied unlocker removes hidden/development/defensive flags. It does not
remove cheat flags. Start with the native Citadel DOF family above; generic
`r_dof_override*` controls may remain unavailable.

Leave a track's **Restore value** blank to restore the value read before the
shot. Filling it in deliberately overrides that restoration value.

With Native playback, supported DOF curves use the camera's frame phase and
native typed setters with readback. **Updates / s** affects editor monitoring
only. See [native DOF support](internal/NATIVE_EFFECTS.md) for the exact controls and
restoration behavior. Other camera cvars require Console mode.

## Plumes, lights and model swaps

The Scene drawer's **Lights** tab has a **Plume** tile beside the lights, and
the drawer's top row a **+ Plume** button with a count (up to 16 plumes per
scene). A plume is a column of smoke, steam, mist or embers that the weather
pass draws in the air. It renders even with Weather set to Off, and it is
listed in the outliner with a **Plume** badge. Select it to edit it:

- **Smoke**, **Steam**, **Mist** and **Ember** set the colour, density, jet
  speed and cone in one Undo step. Fine-tune from there.
- **Colour** (with R / G / B), **Density** (0..4), **Radius** (32..2048
  units) and **Jet speed** (0..2000 u/s) shape the plume. **Cone** spreads the
  jet from 5 to 89.5 degrees. **Omni** fills a sphere instead of a jet.
- **Aim & direction** sets the jet's pitch and yaw. The viewport also draws
  the plume's origin ring, jet arrow and cone, and the gizmo moves and turns
  it like a light.
- **Transform & layers** has the position, the Visible toggle and key
  diamonds. **+ Key Move** keys a plume's place, density and colour like a
  light's.

Light inspector additions:

- **Volumetric fog** (spot, omni and barn lights) makes the light shine into
  the weather pass's fog, so its beam shows in the air.
- An ortho light's **Outer cone** sets the width of its parallel beam.
- A barn light can turn on **Independent X / Y softness** to feather its
  horizontal and vertical edges separately (**Soft X**, **Soft Y**).
- **Luminaire** (0.1..10x) scales the size of the light's glowing source, so
  its highlights and shadows get softer or sharper.

On the desktop **Scene** page, the Add light row has a **Plume** button and
the light controls have a **Fog** checkbox beside **Shadows**.

**Swap…** beside a prop's model path opens the Library in swap mode
(**Swap Prop Model**). Click a prop there to swap the model in place: the
position, rotation, scale and keys stay the same. **Cancel** or **Escape**
leaves without swapping. Characters and props held in a hand cannot be
swapped.

In the camera drawer's look-at section, the **Offset** fields (X / Y / Z,
within 1000 units) move the point the camera aims at away from the target,
for example to frame above a head. **Reset** sets them back to zero.

## Pose a placed character

The Scene drawer's **Library** has a **Characters** category with the hero and
NPC bodies from your own Deadlock install. Dolly never ships game models; the
list and every skeleton come from your local `pak01_dir.vpk`. Drag a character
into the replay like any other prop, then select it on the **Scene** page.

A placed character's inspector on the **Scene** page shows **Character · Rig**
once its skeleton is live, and one calm **Pose** row: its state (**Idle**,
**Bind** or **Posed**) and an **Open Rig** button.

While the scene holds at least one character, a second **Rig** pill (a small
posed figure) sits right below the Weather / Scene pill on the left edge. The
two are centred together; with no character only the Weather / Scene pill
shows. **Open Rig** or a click on the pill opens the **Rig** drawer. It
replaces the Scene drawer and any top drawer, just as those replace each
other.

The Rig drawer:

- The character's name and bone count, or a **Character** selector when the
  scene holds several. Opening the drawer selects a character if a prop or
  light was selected.
- **Idle** and **Bind** pick the base the edits start from. Most heroes and NPCs
  have an idle pose: the first frame of their own stand-idle animation, so the
  arms hang naturally instead of the T-like bind pose. A character whose model
  has no bundled idle pose shows only **Bind**. **Reset** clears the quick pose,
  the limb IK, the hands, face and extras and every bone override but keeps
  the base.
- **Pose** and **Clips** switch the page below. The header (character, base
  pose, Reset and these two tabs) stays at the top while a long page scrolls
  under it; a thin line under the header shows once the page has scrolled.
  While a clip plays, the header names it (for example **Melee Quick 1**)
  instead of **Idle**, **Bind** or **Posed**.
- **Show bones** draws a dot on each bone of the region (the main joints for
  **All**) in the replay view. It turns on each time the Rig drawer opens; when
  it is on, the Scene page also shows the dots. Hover a dot to see the bone's
  name and click it to pick that bone. Its tooltip lists the viewport gestures
  (drag a bone ring to rotate, middle mouse to orbit).
- Under **Show bones** the Pose page has up to seven sections: **Quick pose**,
  **Limb IK**, **Hands**, **Face**, **Extras**, **Appearance** and **Selected
  bone**. Only one
  is open at a time (opening one closes the others), and each closed section
  shows a short dim summary such as **3 posed**, **2 limbs**, **L Point, R
  Fist** or **Looking**. A section the character has no bones for is not
  shown. The page opens on **Selected bone**, and picking a bone in the
  viewport opens it again.
- **Selected bone** picks a region (All, Head, Torso, L Arm, R Arm, L Leg, R
  Leg, Other) and a bone, then sets its **Pitch**, **Yaw** and **Roll**. A bone
  override applies on top of the quick pose. **Reset bone** removes one bone's
  override.
- **Quick pose** has three groups, closed until you open them: **Head &
  spine** (head pitch and yaw, spine bend and twist), **Arms** (raise and
  swing each arm, bend each elbow) and **Legs** (stride each leg, bend each
  knee). Only one group is open at a time: opening one closes the others. Each
  slider acts on the right bones of every hero skeleton.
- **Limb IK**, **Hands**, **Face**, **Extras** and **Appearance** are
  described below.

Characters follow their model's own bone rules, as in the game: the forearm
and upper-arm twist bones turn with the hand and arm, so a turned wrist keeps
its shape, and the neck and other helper bones follow their drivers. This
holds in Idle and Bind, under the quick pose and the bone rings, and while a
clip plays. A bone driven this way says so under **Selected bone**; a turn
you give it adds on top of what it follows. **All** lists one body's main
bones; a two-part character (Baba and the pigeon, the Midboss's upper and
lower body) keeps its other parts in their regions.

### Limb IK: pin hands and feet

**Limb IK** (right under Quick pose) lets you place a hand or a foot and have
the arm or leg bend to reach it, instead of turning each joint. It works on
every hero with arm and leg bones (the Midboss has arms only).

- **L Arm**, **R Arm**, **L Leg** and **R Leg** turn a limb on and select it.
  The limb starts exactly where it already is, so nothing jumps; a small dot
  marks every limb that is on. A diamond handle appears at that hand or
  ankle in the replay view.
- Drag a **diamond** to move its target: the hand or foot follows live and
  the elbow or knee bends naturally. On the selected limb, drag one of the
  **X**, **Y** or **Z** arms to move along that axis only. Ctrl drags fine,
  Shift fast and Alt in 1-unit steps; Esc cancels the drag. Clicking a diamond
  selects its limb and opens this section.
- **X**, **Y** and **Z** type or drag the target in the character's own space
  (X forward, Y left, Z up). Right-click a field to put that axis back where
  the pose holds the limb.
- **Elbow roll** / **Knee roll** (+/-120 degrees) swings the elbow or knee
  around the line from the shoulder or hip to the target.
- **Snap to pose** moves the target back to where the pose holds the limb.
  **Off** stops driving the limb and keeps its current pose (it becomes bone
  turns you can edit under **Selected bone**).
- **Pin feet** locks both ankles where they stand. **Pelvis height** (-40..40
  units) lowers or lifts the hips; with Pin feet on, the knees bend into a
  crouch while the feet stay planted and flat.
- The section's **Reset** turns every limb off and puts the pelvis back.

The hands and feet keep their own angle while their limbs reach, so a pinned
foot stays flat and a held weapon keeps its aim. Limb IK solves after the
quick pose, a playing clip and bone turns, and before the model's bone rules
and the cloth. **Freeze to pose** keeps it; the header **Reset** clears it.
A whole drag, a pill click, Pin feet and Off are each one Undo step.

### Hands, face and extras

Dolly finds each character's fingers, eyes, eyelids, jaw, brows, lip corners
and hero extras by bone name, so the same controls work on every hero that
has those bones. Each section has its own **Reset**; the header's **Reset**
clears them all. Every slider keeps the Rig drawer's usual keys: right-click
resets it, a click on the value types one, and Ctrl / Shift / Alt drag fine,
fast or in steps. A slider drag is one Undo step, and so is a preset, a
toggle or a Reset.

- **Hands**: **Left** / **Right** choose the hand. **Relax**, **Fist**,
  **Grip**, **Point** and **Open** set the whole hand's shape (Point keeps the
  index finger straight); the fingers always curl toward the palm on either
  hand. **Curl** (-30..100%), **Spread** (-30..100%) and **Thumb** (-50..100%)
  then fine-tune it; negative values bend the fingers back or close the
  spread.
- **Face**: **Look at camera** makes the eyes follow the viewport camera as it
  moves, within natural limits (35 degrees to the side, 25 up or down), and
  eases them back to rest when the camera goes behind the head. **Head
  follow** (0..60%, with Look at camera on) turns the head and neck part of
  the way too. **Eye yaw** (+/-40 degrees) and **Eye pitch** (+/-30 degrees)
  aim the eyes by hand, or offset the look. With Look at camera on,
  **Target** picks what the eyes follow: the **Viewport camera** (the
  default), another placed object (a character's head, or a prop), or a
  **World point** with X / Y / Z fields and a **From camera** button that drops
  the point where the viewport camera is. If the target object is deleted,
  the eyes go back to following the camera. **Blink** closes the eyelids,
  **Smile** lifts (or, negative, lowers) the mouth corners, **Brows** raise or
  furrow the brows and **Jaw** opens the mouth. A hero shows only the
  controls its face has bones for.
- **Extras** shows what the hero has: **Krill** on Mo & Krill (head yaw and
  pitch, arms, body bend), **Wings** on Ivy (flap, fold) and **Tail** on the
  heroes with a tail (curl, sway). With more than one kind, a dim caption
  names each group.

Hands, face and extras layer on the Idle or Bind base, a quick pose and a
playing clip; bone overrides, the model's bone rules and the cloth apply
after them. **Freeze to pose** keeps them.

### Appearance: bodygroups and hero props

**Appearance** (above Selected bone) shows up on a hero whose model has
bodygroups or that has hero props to hold. Its closed summary reads
**Custom** when the bodygroups differ from the model default and counts the
props it holds.

- **Bodygroups** shows or hides parts of the hero's model, for example
  Bebop's hook hand or the guns on his arm. A part with one piece is a
  checkbox; a part with two or three choices is a row of pills (one is always
  picked); a part with more choices is a dropdown. **Reset** goes back to the
  model default. On a game build Dolly has not reviewed, the toggles are
  greyed and the model keeps its default look.
- **Hero props** lists the props made for that hero (Bebop's **Hook Hand**,
  Billy's **Nail** and **Chain** and so on). One click puts the prop on
  the hero's hand, head, chest or pelvis; a lit pill means the hero holds it,
  and a second click removes it. The prop follows the hero through every
  pose, Limb IK, clip and the cloth.

A held prop is a normal scene object: select it in the scene list or the
viewport to move it with the gizmo, hide it, change its shadows or delete it.
Its **Offset X / Y / Z** and angles are kept relative to the bone it rides
on, so it stays in the hand as the arm moves. Deleting the hero deletes its
props with it, and a duplicated prop rides on the same bone. Each bodygroup
pick, Reset and prop click is one Undo step, and the project saves the
bodygroups only when they differ from the model default.

### Play animation clips

The **Clips** page lists the character's own animations from your Deadlock
install (Abrams has 238). Dolly reads them from `pak01_dir.vpk` on demand and
ships none.

- **Search** matches every word you type, in any order ("melee quick" finds
  Melee Quick 1, 2 and their up / down variants). **Category** narrows the
  list to Favorites, Idle, Move, Combat, Ability, Melee, Hideout / UI or
  Other; each choice shows how many clips it holds for the current search.
- **All heroes & shared** (off by default) adds every other hero's clips and
  the shared animations, tagged with their owner ("Melee Hit · Haze"). They
  play on this character by bone name.
- Each row shows the clip's name, its length in seconds and **LOOP** or
  **ADD** (a layer clip, played as its full-body version). Click the star at
  the left of a row to favorite it; favorites are kept in
  `clip_favorites.txt` next to the prop favorites.
- **Hover** a row for a moment, or walk the list with **Up** / **Down**, to
  preview it live on the character in the replay. Moving the pointer off the
  list returns to the pose you had. A preview never changes your project.
- **Click** a row (or press **Enter** on the keyboard row) to play it. That is
  one Undo step. Speed, Loop and In place carry over from the clip that was
  playing.

Under the list:

- **Time** scrubs the clip. The character follows the slider while you drag
  (Ctrl fine, Shift fast, Alt steps one frame); the release holds that frame,
  paused. A run of scrubs is one Undo step.
- **Play** / **Pause** holds or resumes the clip. While the replay plays, a
  clip keeps pace with the footage; while it is paused, clips play in real
  time.
- **Loop** repeats the clip; off, it stops on its last frame.
- **In place** keeps the character on its spot: a run or walk plays without
  travelling, while the height and the body's sway stay. Turn it off to let a
  clip move the character.
- **Speed** plays from 0.25x to 2x; right-click resets it to 1x. A speed drag
  is one Undo step.
- **Freeze to pose** turns the frame on screen into bone overrides (the 64
  that move most) on the Idle or Bind base and stops the clip, as one Undo
  step. You can then fine-tune it on the **Pose** page. Overrides are
  rotations, so a clip's crouch or hip bob does not carry over. Twist and
  helper bones take no override of their own; they follow the frozen pose
  again.
- **Clear** stops the clip.

A character keeps its weapon and book in hand while it plays its own clips'
weapon motion, and in another hero's or a shared clip the weapon stays in its
hand.

### Browse clips

**Browse clips** (next to **All heroes & shared** on the Clips page) opens a
larger floating window for the same clips, placed beside the character so it
stays in view. Drag its title bar to move it and its lower-right corner to
resize it. Hover the **(i)** beside **X** for its keys. **X**, **Close** or **Esc** closes it; it also closes with the Rig
drawer, when the character is deleted, when the session ends and when F8 hides
the editor. Its preview never changes your project.

- **Left:** **This hero** or **All heroes & shared**, **Favorites** (the gold
  stars, shared with the Clips page), the categories (All, Idle, Move, Combat,
  Melee, Ability, Hideout / UI, Other) and a **Status** filter. Every choice
  shows how many clips it holds for the current search and filters.
- **Middle:** the search (every word, any order; **x** clears it), the number
  of matching clips and the list. Each row has its star, name, owner (with All
  heroes & shared), status and length. The status is one word:
  - **OK**: the character's own clip.
  - **RETARGET**: another hero's or a shared clip, played by bone name.
  - **ADDITIVE**: a layer clip with no full-body version. (Current Deadlock builds ship
    every layer clip with a full-body version, so none show up today.)
  - **STATIC**: a single frame (a pose).
- **Hover** a row to preview it, live on the character in the replay and on
  the stick figure on the right; moving off the list shows the selected or
  playing clip again. **Click** selects a row; **Up** / **Down** walk the list
  and **Enter** (or a double-click) applies.
- **Right:** a stick figure of the character playing the clip (left side blue,
  right side gold, centre white; face, cloth and helper bones are left out).
  Drag it to turn around the figure, use the wheel to zoom and double-click to
  reset the view. Under it: the clip's name, status, owner, frames and length,
  how many of the character's bones the clip moves (for example "118 / 121
  bones"; hover it for the clip's path), **Time**, **Play** / **Pause**,
  **Loop**, **In place** and **Speed**.
- **Apply** plays the selected clip on the character with those settings, as
  one Undo step. **Freeze to pose** turns the shown frame into bone
  overrides, like the Clips page's button.

### Cloth, hair and chains

The **Cloth** page (the third tab, after **Pose** and **Clips**) makes a
character's coat, hair, scarves, ties and chains swing on their own: they
hang with gravity, follow the character's motion and blow in the shot's
weather wind (a light breeze when the weather is off). It works in Idle, Bind,
a hand pose and any clip. A bone you turn by hand keeps your pose. Hover the
**(i)** for what this character drapes; Abrams' coat and chains move, Haze has
only her forearm ties. A character with nothing to drape says so.

A coat drapes over the body instead of passing through it. Dolly reads the
body shapes the character's model gives its cloth (around the hips, thighs and
shins) and, for a model without them, uses simple ones around the pelvis,
thighs and shins. A stride, a lunge or a **Pin feet** crouch lifts the front
panels over the thigh and the back hem over a kicked-back calf. The idle hang
stays where the game shows it.

- **Simulate cloth** (on by default) turns it on or off for this character.
- **Freeze drape** holds the drape exactly as it is, for a still shot or a
  render.
- **Reset** puts the settings back to their defaults and lets the drape settle
  from rest.
- **Stiffness** (how firmly the pieces return to their shape), **Damping**
  (how quickly they calm down), **Gravity** and **Wind** (0 to 2x). Right-click
  a slider to reset it. A drag is one Undo step.

The settings are saved with the project; Reset pose and Freeze to pose keep
them.

The drawer always ends 22 px above the docked timeline bar. Dragging the bar
up by its empty background never shrinks the drawer; double-click the bar's
background to dock it again.

### Rotate a bone in the viewport

With the Rig drawer open, the picked bone has three rotate rings around it:
**Pitch** (coral), **Yaw** (mint) and **Roll** (blue). They keep about the same
size on screen at any distance. A ring brightens under the pointer and a small
label names it with the bone's current angle. Drag a ring to turn the bone.
The character, its held weapons and its ground shadow follow the drag every
frame. While you drag, the drawers fade so the character stays in view, and a
label reads the live angle.

- **Ctrl** turns at 0.2× for fine work, **Shift** at 2.5×, and **Alt** snaps
  to 15° steps. Pressing or releasing a key mid-drag never makes the bone
  jump.
- Releasing the mouse makes the turn one Undo step. **Esc** during a drag puts
  the bone back and records nothing.
- In the Rig drawer a click goes first to the drawers, then to a ring, then
  to a bone dot, then to another object's marker. The Move, Rotate and Scale
  handles stay with the Scene page, where they still win over a dot under
  them.

### Orbit the camera (F8)

In the paused F8 camera, hold the **middle mouse button** and drag to orbit
around the selected character's torso, or around the selected prop or light.
With nothing selected the camera orbits a point 160 u ahead. Left and right
turn all the way round; up and down stop at 82° above or below. The view stays
on the pivot. Hold **Shift** while you drag to pan instead. The pivot moves
with the view.

With an object selected or the Rig drawer open, the mouse wheel dollies toward
or away from the pivot, between 24 u and 2048 u. Hold **Ctrl** for 0.25× steps
or **Shift** for 2.5× steps. The wheel is left alone over the drawers or a
popup, while a held Move gizmo uses it to push or pull, and during a Library
tile drag. WASD flight and **Capture camera** work from the orbited view,
which stays where you leave it.

A raised arm or a wide stride stays visible near the edges of the screen: the
character's culling box grows to cover its posed limbs.

The sliders use the same keys as every rail slider: hold **Ctrl** for fine
steps, **Shift** for fast steps and **Alt** to snap to 15°. Click a value to
type it, and right-click a slider to set it back to 0. Every pose edit is one
Undo step and is saved with the shot. Changing a character's model clears its
pose. **Cast shadows** uses the same switch as every other prop, and toggling it
keeps the character posable.

On supported Deadlock builds, a placed prop or character with **Cast shadows** on
also gets the game's own ground shadow, the one heroes have. It starts at the
object's base and follows moves, rotation, scale, gizmo drags and pose edits.
Stand the object on the ground. An object floating above the street gets no
ground shadow rather than one detached from it. The game's sun is almost
overhead, so a box shows a thin contact shadow while a posed character shows a
full silhouette. **Visible** off hides both the object and its shadow. On other
game builds this shadow is off, and everything else works as before.

A pose with no keys is a still: the character holds it for the whole shot. To
change it over time, key it on the **Anim** timeline (below). The scene can
hold 512 posed controls and bones in total, and one character up to 64 bone
overrides.

### Animate the scene (Anim timeline)

The bottom bar has four modes: **Replay**, **Campaths**, **Curves** and
**Anim**. **Anim** opens a timeline for the placed scene in shot seconds
(10 s by default, 1 to 300 s). Click the time readout to type a time; type
`t / d` (for example `2.5 / 12`) to also set the length. Drag the bar's top edge
to make it taller.

- **+ Add Clip** places the selected character's clip at the playhead. A
  character with no clip opens **Browse clips** first. Drag a clip bar to move
  it, or drag its left or right edge to trim it. Trim handles appear on the
  clip under the pointer or the selected one. Overlap two clips on one
  character to crossfade between them: the overlap shows as one tinted band
  with a soft X (the outgoing clip fading out, the incoming one fading in).
  Hover the band to see the crossfade length.
- **+ Chain** builds a sequence in one click. In **Browse clips** (beside
  **Apply**) or under the **Clips** page's list, it adds the clip after the
  character's last clip on the timeline with a short crossfade, as one Undo
  step. Browse clips stays open, so you can click **Run**, **+ Chain**,
  **Melee**, **+ Chain**, **Idle**, **+ Chain** in a row and watch the chain
  grow; the button's tooltip shows how many clips are in the chain. The
  first + Chain on a character that is already playing a clip turns that
  clip into the first strip at 0 s, so the chain starts from what you see.
  The timeline grows to fit the chain. The crossfade is the toolbar's
  **Blend** (0.15 s by default, 0 to 1 s), and never more than 40 % of either
  clip.
- With **In place** off, a chain travels: each clip starts where the one
  before it is, carrying its ground position and turn, so **Run** into
  **Melee** into **Run** keeps moving forward instead of snapping back. With
  **In place** on, clips stay on the spot as before. After the last clip, the
  character holds its final frame; in a gap between clips it holds the
  earlier clip's last frame.
- **+ Key Pose** keys the selected character's whole pose at the playhead:
  quick controls, hands, face and extras, limb IK and the pelvis, and bone
  overrides. Between keys the pose blends smoothly, and bones turn the short
  way.
- **+ Key Move** keys a character's, prop's or light's position, rotation
  and scale at the playhead. For a light it also keys brightness and color.
  Rotations turn the short way round.

Click a diamond to select it and jump to its time. Drag it to retime it.
Right-click it to choose **Smooth**, **Linear** or **Step** easing, or to
delete it. Right-click a clip bar for **Toggle In place**, **Toggle Loop**,
**Duplicate after** (chains another copy after the character's last clip)
and **Delete**. The same menu has a **Speed** slider (0.25x to 2x; **1.0x**
resets it), and a drag is one Undo step. A clip that loops seamlessly shows a
gold infinity sign on its bar, a **Seamless** row in that menu and a badge in
**Browse clips**. Click the camera selector pill and choose **Rename** to
name the edited camera (up to 23 characters; **Enter** saves, **Escape** cancels). A
rename is one Undo step and is saved with the shot. **Delete** in the toolbar removes the selection. Drag the ruler or
any empty lane to scrub. The scene follows the pointer without adding an Undo
step. The mouse wheel scrolls the lanes; over the ruler, or with **Ctrl**, it
zooms the time. Hold **Alt** while dragging to skip the 0.01 s snap.

Once an object has keys, editing it with the gizmo, the Rig drawer or the
Scene drawer keys it again at the playhead, so the edit lands on the timeline.
Every add, delete, easing change and finished drag is one Undo step and is
saved with the shot. Deleting a placed object removes its tracks.

While a campath plays or a capture runs, the timeline follows the shot clock.
A replay that is playing also moves it. While everything is paused, **Play**
runs the timeline on its own and **Loop** repeats it. **Escape** stops the
timeline's own playback and any scrub.

## Playback behavior

- Smooth, Spline or Linear camera paths (choose **Path curve** in the Camera
  header or the Coordinates / timing dialog); Linear, Smooth or Step cvar
  tracks. A smooth spatial spline does not automatically give constant travel
  speed. The distance between views and their arrival times determine how fast
  each section moves.
- **Play shot** starts from zero, seeks the shot's starting replay tick, applies
  the initial camera and fixed/animated cvars, verifies the camera position,
  then resumes. The replay and path
  use the same speed. At **0.1×**, a four-second shot takes about **40 real
  seconds**; at **1×**, it takes about four.
- **Native playback** publishes the complete shot before the replay resumes.
  The helper evaluates position, rotation and aspect for each main rendered
  view using the game's time. The Console smoothing filter is disabled for
  this driver. Native manual flight and saved-view capture share the native
  camera, retaining the existing project format.
- **Console playback** timing follows acknowledged replay ticks. New integer ticks
  adjust the clock gradually rather than snapping the camera's fractional
  position. Position, rotation, aspect and cvar curves share that clock. Its
  underlying estimate can briefly lag a tick, leads by at most one tick, and holds at that
  cap when observations stop. Optional smoothing adds the delay described below.
  Completion waits for both the replay and camera
  to arrive, then explicitly applies the final key. A small final clock lag gets
  a bounded finishing period instead of an immediate jump to the endpoint.
- Legacy positioning startup checks require approximately one-to-one XYZ movement and a verified
  return. During Console movement, occasional position readbacks check for persistent
  divergence from recent commands. A large sustained mismatch stops movement;
  it does not train a new correction from unreliable paused-camera responses.
  Diagnostics retain separate startup measurements and bounded frame traces.
- Replay file metadata establishes which demo is open. Its `playback_ticks`
  field is the total length, never the current position. Dolly queries bare
  `demo_goto` for the live tick; it supplies no seek arguments for that query.
  Timed capture and frozen playback also work when only metadata is readable.
- With **Hide HUD** enabled, Dolly sends
  `citadel_hud_visible 0` before resuming, then `citadel_hud_visible 1` at the
  end of the path or on Pause, Stop, or a playback error. If supported, it also
  sets `citadel_hide_replay_hud 1` during playback and restores that control's
  previous value afterward. Restoration requires a working game connection.
- If supported, Dolly temporarily sets `engine_no_focus_sleep 0` during playback
  and restores its previous value afterward. This avoids that source of extra
  delay while the editor has focus.
- **Pause** holds the current camera and lens/DOF values and pauses the replay,
  while restoring the HUD and the temporary playback controls above. At the end
  of a path the final view also remains in place with the replay paused.
- **Native camera handoff:** completed camera/DOF can remain held. Play shot and
  Stop release the old override before any new seek. They do not require you
  to cycle heroes to restart. Native flight can seed from the displayed held
  view. Returning to the original game UI explicitly releases native ownership;
  the game's underlying spectator may be in a different place.
- **Stop / restore** restores the captured cvar baseline, including the exact
  original `r_aspectratio`, and leaves replay time paused. The desktop action
  returns a changed replay speed to **1×**; the in-game action keeps the current
  editing speed. Leaving the session restores that override. Native ownership
  returns through the normal game-camera handoff, so the underlying spectator
  view can differ. Previous replay speed is not queried.
- Playback speed is 0.05×–4× and applies immediately through the replay's demo
  timescale, whether the replay is playing or paused, as well as to the next
  Play shot. F8 shares **Playback speed** with the desktop. Slow motion is the
  recommended way to review heavy-effect shots. **Updates / s** still requires
  a stopped shot; choices are 30/60/120. It controls camera commands with
  Console and editor monitoring with Native. Neither setting changes the game's
  render or recording frame rate.
- On supported Windows versions, frame pacing uses a dedicated high-resolution
  waitable timer. An unavailable timer falls back to normal event waits and is
  reported in diagnostics. No system-wide timer setting is changed.

Native input/render integration and built-in recording require reviewed game
builds. Console mode uses external recording software. Historical maintainer
checks are recorded in [Stage 1](internal/STAGE1_TESTING.md) and
[Stage 2](internal/STAGE2_TESTING.md); they are not current compatibility promises.

## Experimental playback smoothing

**These settings apply only to Console playback.** Native disables and ignores
the filter. For Console, choose **Smoothing** under Shot playback before pressing **Play shot**. It
averages the shared playback time over a short real-time window, then evaluates
position, rotation, aspect and camera-variable tracks together at that time.
The authored path geometry stays intact; Step cvar tracks still change
discretely. This applies to normal path playback and Frozen preview, not manual
paused-camera flight, saved-view previews or capture.

| Mode | Real-time filter window | Added camera delay during steady movement |
| --- | --- | --- |
| Off | 0 ms | 0 ms |
| Light | 80 ms | About 40 ms |
| Balanced | 160 ms | About 80 ms |
| Strong | 280 ms | About 140 ms |

**Balanced** is the initial Console smoothing choice. It remains for this
editor session and is not saved in settings or project files. Changing it
during a shot affects the next Play shot. **Off** disables this time filter.

Stronger settings spread small timing changes over a longer window, at the
cost of more camera delay relative to the replay action. The values above are
real-time delays, including at 0.1 replay speed. At the end, Dolly lets the
filtered camera finish before restoring the HUD; it does not snap the filter
to the last key. A discrete Step track remains discrete, with its timing
following the same delayed camera clock.

Compare modes with the same shot and replay speed before choosing one. More
filtering trades timing variation for camera delay; it cannot replace missed
console updates or smooth frames inside Deadlock's renderer. See the
[historical validation record](internal/VALIDATION.md) for past experiments,
not a guarantee for your current game build or shot.

## How the unlocker is loaded and recovered

Dolly bundles a locally built cvar unlocker based on v0.5.2 that fixes its own
command cleanup on game exit, and checks its pinned SHA-256 before launching.
Its patches and provenance are in `third_party/cvar_unlocker/`. It never
replaces the real game `server.dll`.

For the upstream SearchPaths loading method, Dolly makes a temporary edit to
the existing `game/citadel/gameinfo.gi`. It first writes an exact original backup
and recovery journal to `logs/<session>/`, then atomically adds a unique plugin
mount. The normal Citadel game directory is retained so an alternate game name
does not introduce replay game-directory mismatch errors. A read-only
`gameinfo.gi` (for example after Steam file verification or a modding guide) is
supported: Dolly clears only that attribute for the atomic swap and restores the
original bytes with the read-only attribute afterward.

The original file is restored after automatic or manual hideout initialization
confirms unlocker activation, when the game exits while Dolly is open, or when Dolly closes.
The already loaded unlocker remains in that running development process.
Launch failure also triggers recovery. Before the next launch, unfinished
transactions are checked and recovered while Deadlock is closed.

After an interrupted launch or forced shutdown, close Deadlock and run
**Recover_Game_Config.bat** from the same extracted folder before starting the
game normally. Keep that folder and its logs until recovery succeeds. Recovery
will preserve a newer Steam/user edit instead of replacing it; an error will
identify the backup to compare. Existing standard `citadel/cvar_unlocker`
mounts are temporarily replaced in the session and restored with the original
file. Steam launch settings and pre-existing mod files are not changed.

## If something fails

When an error dialog appears, press **Copy error details** beside **OK** and
paste that text with your question; the first line names your Dolly version and
the failed step. Use **Export diagnostics** in Dolly and send the resulting ZIP
with a short
description of the failed step. It includes the active shot and playback
settings, measured playback update rates, console responses, capability results
and launch logs, including local file paths. Preview diagnostics include the
complete requested frame, its aspect ratio, and the action's result or error.
Camera-position checks include requested positions, readbacks and measured
corrections. This helps distinguish a timing
choice in the shot from console throughput or a stalled replay clock. Failed
launch attempts also record your selected executable/replay paths and the error, even if startup
failed before a game session existed. Diagnostics retain bounded raw console
history and logs from up to eight recent sessions, so a successful retry does
not hide a preceding crashed launch. Session journals retain exit code/time.
If Deadlock closes within seconds of a Dolly launch, development mode may have
loaded an uncompiled Panorama file left in the game folder (for example
`game/citadel/panorama/layout/hud.xml` from a HUD mod or an older build). Dolly
refuses that launch and lists the files. Move or rename the
`game/citadel/panorama` folder, or validate Deadlock's files in Steam, then retry.
If Deadlock's development build shows one of its own assertion windows, Dolly
chooses the ignore action for the game process it launched so the session
continues; the assertion text remains in that session's game output log and the
dismissal is recorded in its launch log.
Native runs also retain sampled original/applied view poses, callback counts,
native timing and handoff checks. These are diagnostic samples, not a complete
record of every rendered frame. The export does not include the replay itself
or game assets. The support check verifies commands and native readiness, not visual
camera effects: mention separately whether position, rotation, aspect-ratio framing or DOF failed.

For a legacy/authored-start positioning check failure, make sure the replay is in roaming/freecam,
release all movement keys, and retry the selected camera's Preview once. Wait for the
check to finish before moving the camera. If it still fails, export diagnostics;
do not manually adjust every key's height. A fixed or unstable position response
cannot be corrected reliably with a guessed height offset.

If initialization returns empty console output, stay in the hideout and retry
once. If it persists, export diagnostics there. An empty response is an unknown
result, not proof that the DLL is absent; different logging channels and delayed
engine output need to be checked against the raw history. Dolly does not skip
initialization or automatically load the replay after a failed confirmation.

If the editor never opens, send `logs/Dolly_startup.log`. The batch launcher keeps
the error visible. Runtime details are also in `logs/Dolly.log`.

If Windows shows a **Bad Image** dialog for `DollyNative.dll`, or the log reports
**WinError 4551: An Application Control policy has blocked this file**, Windows
Smart App Control or a WDAC policy blocked the unsigned helper. Right-click the
release ZIP, choose **Properties > Unblock** before extracting, and extract the
complete package again. If it persists, allow Dolly in **Windows Security > App &
browser control > Smart App Control** (or your organization's Application Control
policy), or use a machine where Application Control is not enforced. Dolly cannot
bypass that Windows policy.

If the game launch changes or breaks after a Deadlock update, the pinned unlocker
may need a compatible release. Dolly will not silently replace it with a new
binary. Run recovery as described above if a configuration edit remains pending.

## Package and development

- `dolly/`: complete Python editor, controller, path engine, launcher and console source.
- `tests/`: automated path, transport, controller and launcher/recovery checks.
- `native/`: native camera source, exact-build profile, C++ tests and vendored dependency.
- `docs/internal/NATIVE_CAMERA.md`: maintainer notes on native driver internals.
- `examples/demo_shot.dolly.json`: a **synthetic** example of file structure.
  Its coordinates are not a verified location in your replay; capture your own.
- `docs/internal/CONSOLE_RESEARCH.md`: historical maintainer research and source evidence.
- `docs/internal/VALIDATION.md`: historical validation, not a current-release guarantee.
- `third_party/`: official unlocker binary, provenance and third-party licenses.

See [Contributing](../CONTRIBUTING.md) and [Building](BUILDING.md) for source
setup and checks, and [Updating](UPDATING.md) for installed-app updates.

HLAE is the workflow reference, not a transplanted binary hook. Its CS2 view
offsets and the supplied CS2 animation offsets have not been treated as Deadlock
offsets. Source references: [HLAE](https://github.com/advancedfx/advancedfx),
[cvar unlocker](https://github.com/Artemon121/cvar-unhide-s2-citadel), and
[extracted Deadlock command data](https://github.com/SteamDatabase/GameTracking-Deadlock).
