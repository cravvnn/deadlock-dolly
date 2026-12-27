# In-Game Editor & Interface

[Documentation](README.md) · [Getting started](GETTING_STARTED.md) · [Replay mode](REPLAY_MODE.md) · [Stage & rigging](STAGE_AND_RIGGING.md)

Deadlock Dolly uses Kara's unified interface across both the desktop window and
the in-game overlay. Both edit the same live shot across Replay Mode and Stage
Mode.

The 0.9.0+ UI/UX redesign was designed by
[@ux-kara](https://github.com/ux-kara), building on the in-game UI rework and
saved layouts contributed by [@tbhtho](https://github.com/tbhtho). See
[CREDITS.md](../CREDITS.md) for all contributors.

## Desktop Sidebar

- **Replay / Launch Setup:** choose Deadlock and a `.dem` replay (or switch to
  **Stage mode** on Hideout, Midtown, or a custom map), filter replays, toggle
  **Skip game mods (vanilla assets)**, or run **Try replay repair...**. Shot
  files live in the **File** menu; **Stop / restore** and startup cancellation
  sit in the footer.
- **Camera:** camera list, **Path curve** (`Track`, `Spline`, `Smooth`,
  `Linear`), **Replace selected** vs **Move & replace**, unified **Curves**,
  cinematography (**Framing guides**, **Look At**, **Rack Focus**, **Camera
  Shake**), and **Attach Camera**.
- **Look:** **Citadel DOF**, **Optical DOF (HDR)** with live **Hero / Target
  Focus Tracking**, **Color & film**, **Lens & grain**, effect tracks, debug
  views, and scene appearance.
- **Scene:** **Weather**, volumetric **Plumes**, **Library** (game heroes/props
  plus **Custom `.glb`/`.obj`** and **3D Text**), **Lights**, and **Rigs** — the
  exact same live state as the in-game drawers.
- **Export:** **Camera source**, output container (`MP4`, `MOV`, `MKV`),
  encoders, fixed-step timing, HDR/Depth/Cryptomatte EXR & isolated layers,
  audio/Stage SFX, **Film Sequence (`.dlyfilm`)**, **Render Queue**, stills,
  **Blender (`.blend`)**, and **After Effects / USD** cameras.
- **Controls & Settings:** shortcut rebinding (**Replay** and **Scene Builder**
  tabs), replay graphics profiles, recovery, ReShade 6.x + Custom FX folder,
  updates, and Discord Rich Presence.

## In-Game Rail, Drawers & Dock

### Show, hide, and navigate
- **`F8`** shows or hides all Dolly panels. Path guides and framing guides can
  stay visible while panels are hidden; path guides hide automatically during
  playback.
- **`Escape`** closes open drawers first, then returns to free-cam flight (text
  fields and popups keep Escape while active). Clicking empty viewport space
  closes drawers without leaving editor mode.
- **`F9`** switches to Deadlock's replay UI / True POV (or applies **Easy Ease**
  to selected keys inside **Curves**).
- **`Ctrl+Alt+K`** opens the **Quick search palette** to jump straight to scene
  actions and assets.
- **Always-reachable Stop / restore:** stays visible in the **Camera** drawer
  during playback, recording, and Bone Attach preview (`Backspace` by default).

### Top rail & left drawers
- **Top rail:** **Camera**, **Follow** *(Replay only)*, **Bone Picker**,
  **Weather**, **Look**, and **Export** open one top drawer at a time;
  **Campaths** on the right stays open alongside them.
- **Left-edge slide-outs:** **Scene** (**Weather**, **Library**, **Scene**
  outliner/inspector) and, once a hero is placed, **Rig** (FK bones, Limb IK,
  14-pin Face, Quick Poses, Hands, Bodygroups, Look At, Cloth, Clips). Opening a
  left drawer closes any open top drawer, and vice versa.
- In **Stage mode**, replay-only controls (**Follow** and the **Replay** dock
  tab) hide automatically and **Speed** becomes **Timescale**.

### Customizing & Saving Layouts
Every Replay and Stage drawer supports flexible workspace customization, with
**separate persisted layouts** saved automatically for Replay and Stage:

- **Drag sections:** grab the hover drag grip on any section card to reorder it
  within a drawer, drop it into an open column, or hover over a closed rail pill
  for `500 ms` to spring it open and move the card there.
- **Pop-out floating cards:** drag a section outside its drawer (or use its
  right-click menu) to float it anywhere on screen.
- **Collapse & auto-shrink columns:** click a section header to collapse it, or
  right-click to move/hide sections; emptying one column automatically shrinks a
  2-column drawer to 1 compact column.
- **Resize & float the bottom dock:** drag the top edge of the timeline vertically
  to resize it; drag empty dock background to float the dock, and double-click
  empty background to snap it back to the bottom edge.
- Saved layouts live in your user profile with a checked backup, separately from
  shot files and the app folder, so they survive updates cleanly.

## Bottom NLE Dock

All four bottom dock tabs share a common NLE ruler, a blue vertical playhead
needle (drag the needle or ruler to scrub), and a bottom mini-map zoom/scroll
bar (scroll wheel to zoom, right/middle-drag to pan, double-click to fit). If
scrubbing is locked during playback, recording, or Bone Attach preview, hovering
the ruler explains the active lock and your **Stop / restore** shortcut.

| Tab | What it edits |
| --- | --- |
| **Replay** *(Replay mode)* | `mm:ss · tick` ruler, live clock, clickable kill/death markers (blue kills, red deaths), tick entry, **Resume/Pause**, **Pause after capture**, **Speed**, **FOV**, loop, and bookmarks. |
| **Campaths** | Seconds ruler with gold camera keyframe diamonds (**Alt+drag** to retime), **Seek here**, previous/next camera stepping, and two-row **Replace** / **Move here** footer. |
| **Anim** | Multi-track NLE sequencer for **Camera** cuts, **Clips** (speed, `Seamless` badges, right-click FX), **Pose**, **Move**, **Light**, and **Stage FX** lanes with **`Space`** play/stop, **`Ctrl+C/V/D`**, Auto-Key, `Cam`/`Free` lock, and `Trails`/`Ghosts`/`Bones` overlays. |
| **Curves** | Unified After Effects-style 2D Bezier Curve Editor for **Camera**, **Move**, and **Face** channels. |

## Curve Editor (`Curves`)

Switch to **Curves** on the bottom dock to sculpt motion on one full-height
canvas across **Camera**, **Move**, and **Face** channels:

- **2D Bezier handles:** drag gold ease/Bezier handles (`-0.5` to `1.5`
  overshoot) with nearest-handle grab priority; press **`F9`** to **Easy Ease**
  selected keys, or pick **Linear**, **Easy Ease**, **Step**, **Auto**,
  **Flat**, **Linked**, or **Broken** handles.
- **Precision controls:** **Ctrl+click** a numeric value to type directly, hold
  **`Alt`** while dragging to snap to a neighbor's value, right-click to cancel
  an active drag, and use **Normalize** overlay when comparing channels with
  different scales.
- **Compare & navigate:** toggle **Show original** to pin a faded reference
  snapshot, click **Fit all** to frame every key, press **`Space`** to
  play/stop, and press **`Shift +` `` ` ``** to expand the Curve Editor
  fullscreen (and again to restore).

## Typography & Classic Fallback

Page titles use Oracle Medium when available from your local game cache (Dolly
never distributes game fonts), paired with bundled Inter for body text and
controls. The legacy classic overlay remains available by setting
`DOLLY_OVERLAY_UI=classic` before launching Dolly.
