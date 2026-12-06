# In-game editor

[Documentation](README.md) · [User guide](USER_GUIDE.md) · [Redesigned interface](UI_REDESIGN.md)

The default interface uses Kara's top rail (**Camera**, **Follow**, **Bone
Picker**, **Look**, **Export**, and **Campaths** on the right), left-edge
slide-out drawers (**Scene** and, once a character is placed, **Rig**), and a
bottom dock (**Replay**, **Campaths**, **Anim**, and **Curves**).

In **Stage mode** (live Midtown or Hideout without a replay), replay-only
controls (**Follow** and the **Replay** dock tab) stay hidden and **Speed**
becomes **Timescale** for Stage playback, animation, cloth and weather.

The UI rework and saved layouts were contributed by
[@tbhtho](https://github.com/tbhtho). See the full [credits](../CREDITS.md) for
Dolly's contributors and supporting projects, including
[@paralin](https://github.com/paralin) for Linux/Proton discovery and
compatibility fixes.

## Show, hide and navigate

- **F8** shows or hides the entire editor. Path guides and framing guides can
  stay visible while the panels are hidden; path guides hide during playback.
- **Escape** closes open drawers first; the next press returns to flying. Text
  fields and popup dialogs keep Escape while active. Clicking empty viewport
  space closes drawers without releasing editor input.
- **F9** opens Deadlock's own replay controls. Starting **Play cinematic**
  hides the panels automatically; press **F8** to bring them back mid-shot.
- Drag the bottom dock by its empty background to reposition it; double-click
  that background to return it to the bottom edge.
- Layout preferences save automatically in your user profile with a backup,
  separately from shot files and the app folder. The classic overlay remains
  available by setting `DOLLY_OVERLAY_UI=classic` before launch.

## Capture and view cameras

In-game **Capture** keeps a playing replay running by default. Check **Pause
after capture** on the **Replay** dock to pause after each capture, Replace or
capture shortcut; Dolly remembers the choice across sessions.

- **Campaths** (top right) lists each saved camera's arrival time, aspect ratio
  and bank, with **Seek camera**, **Replace selected**, **Save Path**,
  **Delete**, **Clear All** and Undo/Redo. Click a row to select it; double-click
  to view it at the current paused moment.
- **Previous** and **Next** step through saved cameras at the current paused
  moment; **Seek here** on the **Campaths** dock seeks along the shot.
- **Play cinematic** prepares and starts the shot in one step. While a recording
  or Bone Picker / attachment preview is active, finish or cancel it before
  editing saved cameras.
- **Cinematography** (inside the **Camera** drawer) provides framing guides and
  aspect mattes, camera **Look At** (with world/local offsets), **Rack Focus**
  DOF targeting, and procedural **Camera Shake** (`Handheld`, `Breath`, `Walk`,
  `Impact`).
- Press **R** while paused with no scene object or bone transform active to
  level the live view back to the shot's normal aspect and zoom without editing
  any saved camera. The default **Stop / restore** shortcut is **Backspace**.

## Scene Builder, Weather and Plumes

Open the **Scene** pill on the left edge for three sub-tabs: **Weather**,
**Library** and **Scene**. Both Replay and Stage modes share the same Scene
Builder and save everything into the shot file.

### Weather
Controls global weather presets and intensity, classic particle emitters, and a
compact left-stacked accordion for **Wind** (direction, speed, gusts, hero
wakes), **Precipitation** (size, density), **Ground and haze** (coating, hero
tracks, wet puddles and ripples), **Sky and fog** (fog RGBA, start/end, stock
and custom skyboxes/HDRIs, yaw, exposure), and **Lens** (rain on the lens,
runoff and glass).

### Library
Browse and search Deadlock's stock VPK **Props** and **Heroes**, plus **Lights**
(`Point`, `Spot`, `Barn`, `Directional`, `Ortho`) and volumetric **Plumes** (up
to 16 GPU smoke, steam, mist or vapor emitters that work with Weather on or
off). Star items to keep them in favorites. Drag any tile into the viewport to
place it; **Placement options** switches between **Surface** (depth/ground
landing) and **Distance**, with optional **Snap grid (16 u)** and **Snap angle
(15°)**. Press **R** / **Shift+R** while dragging to spin yaw before dropping.

### Scene outliner and transforms
Select any placed hero, prop, light or plume from the outliner or by clicking in
the viewport:

- Toggle visibility, shadow casting and **Players** matte inclusion per item,
  rename or duplicate objects, parent props onto another object or character
  bone, or **Swap** a prop's VPK model while keeping its transform, attachments
  and Move keys.
- Use the 3D gizmo or Blender-style viewport keys **G** (move), **R** (rotate)
  and **S** (scale) with **X** / **Y** / **Z** axis locks, numeric typing and
  **F** to focus the camera on the selection.
- Light controls include color, intensity, radius, inner/outer cones, softness,
  **Ortho outer cone**, **Volumetric fog** and reflections-only lighting.

## Rigging, Posing and Clips

Once a hero is placed in the scene, the **Rig** pill appears directly below the
**Scene** pill on the left edge:

- **Bones & IK:** pick any bone on the skeleton to pose with FK sliders or
  **Limb IK** targets and pelvis height (with foot pinning). Press **R** to
  rotate a picked bone or **G** to move an IK target / pelvis directly in the
  viewport (with **X** / **Y** / **Z** locks), even while the Rig drawer is
  open.
- **Quick Poses, Hands & Face:** apply pose and hand presets, dial **Face**
  expression presets and morph sliders, toggle weapon/mesh **Bodygroups**, aim
  hero eyes/head with **Look At** toward any object or world point, and tune
  secondary **Cloth** physics.
- **Clips:** open **Browse clips** to search VPK animations with live 3D hover
  previews and add them to the timeline. **In place** (root motion), **Loop**
  and **Speed** edit the active timeline strip live; **+ Chain** inserts at the
  playhead when positioned in a gap or chains seamlessly onto the current strip.
  Selection markers, gizmos and **F** focus follow walking root-motion
  characters.

## Bottom timelines: Replay, Campaths, Anim and Curves

All four dock views share an NLE layout with a top time ruler, a blue vertical
playhead needle (drag the needle or ruler to scrub), and a bottom mini-map
zoom/scroll bar (wheel to zoom, right/middle-drag to pan, double-click to fit):

- **Replay** *(Replay mode)*: `mm:ss · tick` ruler, live `mm:ss / mm:ss` clock,
  clean vertical kill/death markers for the followed player (blue kills, red
  deaths — hover any line for details, click to seek), tick entry,
  **Resume/Pause**, **Pause after capture**, **Speed** and **FOV**.
- **Campaths**: seconds ruler with gold camera keyframe diamonds (**Alt+drag**
  to retime), **Seek here** and previous/next camera stepping.
- **Anim**: multi-track NLE sequencer for **Camera** cuts (add and rename
  multiple cameras such as `Cam A`, `Cam B`, place reusable cut strips, toggle
  **Camera Lock** and **Guides**), **Clip** strips (with speed control,
  `Seamless` loop badges and right-click **Add FX here...**, **Add FX track**
  and **+ Muzzle flash**), **Pose** keys, **Move** / **Light** keys and **Stage
  FX** cues. Supports **Space** play/stop, **Ctrl+C / V / D** copy/paste/duplicate
  and **Trails** / **Ghosts** / **Bones** viewport overlays.
- **Curves**: unified AE-style 2D Bezier Curve Editor (**Camera** | **Move** |
  **Face**) with one full-height graph, gold ease/Bezier handles (nearest-handle
  grab priority; scrub from the ruler or playhead needle only), **Auto / Flat /
  Linked / Broken** handles, **Alt** value snapping, **Show original** snapshot,
  **Fit all**, **Space** play/stop and **Shift+`` ` ``** fullscreen expand.

## Follow a player and Bone Picker

In Replay mode, open **Follow** to lock Deadlock's spectator camera to a hero
(pause and step through participants or click a name; **Fly camera** returns to
freecam). Open **Bone Picker** to attach a camera to any participant's eyes,
bone or weapon with clickable joint markers, **Hero overview** / **Attached
preview** tabs, framing offsets and 2-stage gimbal **Smooth** follow. Detach an
active bone preview before editing other saved cameras; **Export diagnostics**
remains available even while Bone Picker is open. See the [Bone Picker
guide](BONE_PICKER.md).

## Export and Stage mode

An authored camera-path take finishes automatically when the shot ends; a
free-camera recording stays open until **Finish recording** in the drawer
footer. Under **Export speed**, Export shows exact frame count and video length
(and estimated recording time once a fixed-step color take of that kind has
completed).

- Choose **Camera path / Bone camera** (with **Replay duration** for a single
  attached camera) or **Player POV** in Replay mode.
- In **Stage mode**, background match audio (souls, pickups, midboss timers,
  announcer/hero VO) is silenced while keeping Stage SFX, and **Export reference
  SFX** writes a synced WAV + cue sheet.
- Switching between Stage and Replay, changing Stage maps, or opening another
  `.dem` file with unsaved work prompts **Save & start fresh**, **Start fresh**
  or **Keep scene**. See [Video and ReShade](VIDEO_AND_RESHADE.md) and [Layer
  export](LAYER_EXPORT.md) for encoders, depth, players matte and audio details.

## Desktop controls

The desktop sidebar provides **Replay** (and **Stage** launch plus **Skip game
mods (vanilla assets)**), **Camera**, **Look**, **Scene**, **Export**,
**Controls** and **Settings**. **Scene** edits the same weather, plumes, props,
lights and rigs as the in-game drawer; **Controls** rebinds every action,
movement speed, look sensitivity and the ReShade shortcut with conflict
protection.
