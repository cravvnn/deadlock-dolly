# Stage Mode & Rigging

[Documentation](README.md) · [Getting started](GETTING_STARTED.md) · [In-game editor](IN_GAME_EDITOR.md) · [Exporting](EXPORTING.md)

**Stage Mode** launches straight into a live offline Deadlock map with no `.dem`
replay needed. Spawn heroes, props, custom 3D models, 3D text, and lights, pose
and animate full character rigs, direct dynamic weather and FX, and collaborate
live with friends.

## Launching a Stage & Choosing Maps

1. On the desktop **Launch setup** panel, switch to **Stage** and pick a map:
   - **Hideout** or **Midtown** (stock Deadlock maps)
   - **Custom Maps:** browse any local community `.vpk` map file. Dolly mounts
     it cleanly for your editing session and unmounts/restores everything on
     exit.
2. Optional **Pause map events** silences ambient match sounds (souls, pickups,
   midboss timers, announcer/hero VO) while keeping your Stage FX audio audible.
3. Click **Open stage in Dolly**. Replay-only panels stay hidden, and **Speed**
   becomes **Timescale** for Stage playback, animation, cloth, and weather.

Switching between Stage and Replay, changing maps, or opening another replay
with unsaved work prompts **Save & start fresh**, **Start fresh**, or **Keep
scene** — or use a [`.dlyfilm` sequence](EXPORTING.md#multi-shot-dlyfilm-sequences--stitching)
to hot-switch without relaunching Deadlock.

## Building Your Scene

Open the **Scene** pill on the left edge (or the desktop **Scene** tab) to build
and manage everything in your shot:

### Game Heroes, Props & Plumes
- **Library** lets you search Deadlock's heroes and props with GPU-rendered 3D
  preview thumbnails and star favorites.
- Drag any tile into the viewport to place it. **Placement options** switches
  between **Surface** (ground/depth landing) and **Distance**, with optional
  **Snap grid (16 u)** and **Snap angle (15°)**. Press **`R`** / **`Shift+R`**
  while dragging to spin yaw before dropping.
- Add up to 16 GPU volumetric **Plumes** (smoke, steam, mist, vapor) that render
  and drift even with Weather turned off.

### Custom 3D Meshes (`.glb` / `.obj`) & Extruded 3D Text
- **Custom tab** (in-game **Library** and desktop **Scene**): import external
  **`.glb`** and **`.obj`** 3D meshes with non-blocking preview thumbnails, real
  scene depth occlusion, and hardware MSAA anti-aliasing. Customize shading with
  **Lit NPR**, **Lit PBR**, or **Unlit / Emissive** glow, plus tint, roughness,
  metallic, and smooth ink outlines.
- **+ 3D Text**: generate beveled, extruded 3D typography from installed Windows
  fonts (`Segoe UI`, `Arial`, `Impact`, `Georgia`, `Consolas`, `Bahnschrift`,
  `Times New Roman`, `Verdana`) with full viewport placement, depth occlusion,
  and MSAA edges.

### Viewport Transforms & Outliner
- Select any hero, prop, custom mesh, 3D text, light, or plume in the viewport
  or **Scene** outliner.
- Move, rotate, and scale with the 3D gizmo or Blender-style viewport keys:
  **`G`** (move), **`R`** (rotate), **`S`** (scale) + **`X` / `Y` / `Z`** axis
  locks and numeric typing. Press **`F`** to focus the camera on the selection.
- Switch World/Local space, parent props or lights onto any object or character
  bone, **Swap** a prop's model without losing transforms or keyframes, and
  toggle visibility, shadows, or **Players** matte inclusion per item.

## Lighting & Atmosphere

### Dynamic Lights & Hero-Only Isolation
Spawn **Spot**, **Omni** (Point), **Directional**, and **Barn** (and **Ortho**)
lights from **Library → Lights**:

- Dial color, intensity, range/radius, inner and outer cones, physically blended
  softness, **Cast shadows**, **Soft reflection**, and **Volumetric fog**.
- **Hero-Only isolation lights:** toggle **Hero-only isolation** on any light to
  illuminate all heroes — or a single chosen target hero — with zero spill onto
  walls or background geometry.
- **Parented light mounts:** attach lights to hero bones or props with socket
  presets and aim targets (works in both Stage and Replay).
- Animate light color, intensity, and position directly on the **Anim** timeline.

### Weather & Lens Rain
Open **Weather** to control global presets and intensity across four sub-tabs
(**Conditions**, **Sky and fog**, **Ground and lens**, **Particles**): wind
direction/gusts/hero wakes, rain and snow, ground wetness/puddles/coating,
volumetric fog RGBA, stock and custom skyboxes/HDRIs with yaw and exposure, and
GPU **Lens Rain** water droplets.

## Hero Rigging, Posing, Face & Cloth

Once a hero is placed, the **Rig** pill appears below **Scene** on the left edge:

- **Viewport FK Bones:** pick any bone directly in the viewport (`Bones` overlay
  defaults on) and press **`R`** (+ **`X` / `Y` / `Z`**) to rotate it even
  while the Rig drawer is open. Mirror poses left/right cleanly.
- **Limb IK with Poles & Space Switching:** grab hand and foot **Limb IK**
  diamonds with foot pinning and pelvis height, aim knees and elbows with
  interactive **pole-vector handles**, switch per-limb spaces (**`World`**,
  **`Pelvis`**, **`Chest`**, **`Parent`**), and bake back to FK whenever needed.
- **14-Pin Face Posing & Expressions:** pose face-rigged heroes directly on the
  character with **14-pin on-face viewport gizmos** (with sticky Mirror and
  Poses controls), or dial expression presets and sliders (Blink, Smile, Brows,
  Tilt, Squint, Sneer, Pucker, Jaw, Strength) and **Look at camera / target**.
- **Quick Poses, Hands, Appearance & Pose Library:** apply one-click Quick Poses
  and Hand presets, toggle weapon/accessory **Bodygroups**, attach props to
  hands or bones, and save reusable custom presets in the **Pose Library**.
- **Live Secondary Cloth Physics:** simulate coats, hair, capes, and tails with
  body-collider push-out, weather wind coupling, freeze-drape, and seamless
  loop-wrap settling so looping animations never whip cloth.

## Animation Clips, Anim Timeline & Stage FX

### Game Animation Clips
Open **Browse clips** in **Rig** to search hero and shared animations with live
3D hover previews and compatibility badges (`Ok`, `Retarget`, `Additive`):

- Adjust **In place** (root motion), **Loop**, and **Speed** live on the active
  timeline strip.
- Use **Freeze to pose** to capture any frame of a clip as an editable FK pose.
- Click **`+ Chain`** to append clips seamlessly with automatic `0.15 s`
  crossfade blends (or insert at the playhead in a gap).

### Multi-Track `Anim` Timeline & Stage FX
Sequence your entire scene on the bottom **Anim** dock:

- **Tracks:** **Camera** cuts (`Cam A`, `Cam B`, ...), **Clips**, **Pose** keys,
  **Move** keys, **Light** keyframes, and up to **96 Stage FX cues** (up to 7
  stacked FX lanes per target, including muzzle flashes and lifted ability FX).
- **Editing:** multi-select, **`Ctrl+C` / `Ctrl+V` / `Ctrl+D`** copy/paste and
  duplicate (auto `0.15 s` crossfades on clips and lane stacking on FX),
  **`Home` / `End`** navigation, **Auto-Key**, **`Space`** play/stop, **`Cam` /
  `Free`** preview lock (`C`), and **`Trails` / `Ghosts` / `Bones`** viewport
  blocking overlays.
- **Stage Reference SFX:** click **Export reference SFX** to write a synced WAV
  and cue sheet of your Stage FX timing for video editing.

## Stage Collab

Direct a Stage scene live with friends using **Stage Collab**:

- Host or join a collaborative Stage session so multiple editors can place
  props, adjust lights, pose heroes, and block cameras together in real time.
- Edits coalesce smoothly over the network with heartbeat protection and safe
  Undo rebasing so nobody overwrites a collaborator's move mid-drag.
