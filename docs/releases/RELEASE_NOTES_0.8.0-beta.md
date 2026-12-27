### Deadlock Dolly v0.8.0-beta

**0.8.0-beta**

- **Live Scene Builder & Stage Mode without a replay.** *Before:* creating Deadlock cinematics required opening a recorded `.dem` replay and working strictly with whatever happened in that match. *After:* launch directly into live Midtown or Hideout stages, spawn and place any hero, prop, or dynamic light from the VPK catalog with 3D gizmos and Blender-style `G` / `R` / `S` viewport transforms, and direct custom shots from scratch.

- **Full Hero Rigging, Posing, IK, Expressions, Cloth & VPK Clip Chaining.** *Before:* heroes could not be posed, animated, or customized beyond replay playback. *After:* pose any hero with FK bone controls, Limb IK with foot pinning, Quick Poses, Hand presets, Face expression sliders, bodygroup toggles, live secondary cloth physics, and a searchable VPK animation clip browser with live 3D hover preview and automatic crossfade chaining.

- **NLE Animation Timeline, Multi-Camera Cuts & After Effects-Style Curve Editor.** *Before:* only a single replay camera path could be keyframed, with basic value curves and no animation tracks. *After:* sequence clips, poses, moves, light keyframes, Stage FX cues, and reusable multi-camera cut strips on a multi-track NLE timeline with `Ctrl+C`/`V`/`D` clipboard, `Trails` / `Ghosts` / `Bones` overlays, and a fullscreen-expandable (`Shift+` `` ` ``) 2D Bezier Curve Editor for Camera, Move, and Face channels.

- **Cinema Cameras, Real-Time Atmosphere, Lens Rain & Faster Playback.** *Before:* shots lacked built-in camera rigging tools, live atmosphere/lens effects, and seamless stage playback. *After:* use Framing Guides, Look At tracking, rack-focus DOF targets, procedural Camera Shake, real-time fog/atmosphere and GPU Lens Rain, Stage SFX audio export, zero-skip Stage looping playback with `Space`, faster Replay seek settle, and ReShade `Home` key isolation.

#### Everything Added in v0.8.0-beta

##### Stage Mode & Scene Builder
- **Standalone Stage Mode:** launch directly onto live Deadlock stages (Midtown & Hideout) with no `.dem` replay file required, with an optional **Pause map events** toggle to silence passive match noise while staging.
- **VPK Asset Browser with Live 3D Thumbnails:** browse heroes, props, and world models straight out of Deadlock's VPK archives with GPU-rendered 3D preview thumbnails, search, and category filters.
- **Scene Outliner & Direct Manipulation:** spawn, select, rename, focus, duplicate, and delete characters, props, and lights directly in the in-game left-edge **Scene** drawer or by clicking in the viewport.
- **3D Gizmos & Blender-Style Viewport Controls:** translate, rotate, and scale with interactive 3D viewport gizmos or modal **`G` / `R` / `S`** hotkeys with **`X` / `Y` / `Z`** axis locks (all independently rebindable under **Controls -> Scene Builder** without colliding with Replay keys).
- **World / Local Transforms & Full Undo/Redo:** switch transform spaces, inspect exact numeric coordinates, and undo/redo every scene, rig, and animation edit cleanly with full project save/load (`.json` / `.dolly`).

##### Real-Time Scene Lighting
- **Four Light Types:** spawn and direct **Spot**, **Omni**, **Directional**, and **Barn** lights directly inside Deadlock's live renderer.
- **Accurate Color & Softness:** vivid sRGB-to-linear color rendering, HSV color picker, intensity, range, inner/outer cone angles, and physically blended softness/hemisphere luminaire controls.
- **Animated Lights & Player Layer Support:** keyframe light position, rotation, color, intensity, and softness on the Animation Timeline, with optional **Players** render-layer inclusion for compositing exports.

##### Character Rigging, Posing & Appearance
- **FK Bone Posing & Viewport Bone Dots:** click and rotate individual hero bones right in the viewport (`Bones` defaults on so rigs are immediately interactive), with middle-mouse orbit, pan, and zoom.
- **Limb IK & Foot Pinning:** grab hand/foot IK diamonds with axis arms, pin feet to the ground, adjust pelvis height, mirror poses left/right, and bake cleanly back to FK.
- **Quick Poses, Hands, Face & Pose Library:** sculpt expressions with facial morph and detail sliders (Blink, Smile, Brows, Tilt, Squint, Sneer, Pucker, Jaw, Strength), apply one-click Hand presets and Quick Poses, aim eyes/head with **Look at camera**, and save/reuse custom presets in the **Pose Library**.
- **Appearance & Prop Attachments:** toggle character bodygroups and hero weapons/accessories, and attach props directly onto character bones or hands so held objects follow animations automatically.

##### VPK Animation Clips & Live Cloth Physics
- **Searchable VPK Clip Browser:** filter every hero and shared clip by scope, favorites, category, and compatibility badge (`Ok`, `Retarget`, `Additive`) with live 3D hover preview directly on the character and an optional 3D stick-figure preview.
- **`+ Chain` Clip Sequencing & Freeze to Pose:** `+ Chain` (primary action) appends clips onto the Anim timeline with automatic **`0.15 s` crossfade blends**, alongside live playback speed, In Place, Loop, and **Freeze to pose** baking.
- **Secondary Cloth Physics:** live coat, hair, cape, and tail simulation with body-shape collision push-out, wind coupling from weather, freeze-drape option, and automatic loop-wrap settling so looping animations never whip or shake cloth.

##### NLE Animation Timeline (`Anim` Dock)
- **Multi-Track Sequencer:** author **Clip strips**, **Pose keys**, **Move keys**, **Stage FX cues** (up to 7 stacked FX lanes per target), and **Camera Cut strips** on one unified NLE timeline with vertical scrolling, wheel zoom, right-drag pan, and `Home` / `End` jump navigation.
- **Clipboard & Automatic Blending:** multi-select keys, clips, cuts, or FX cues and use **`Ctrl+C` / `Ctrl+V` / `Ctrl+D`** — duplicating a clip automatically creates a `0.15 s` **`X` crossfade band**, and duplicating an FX cue stacks cleanly onto the next FX lane (`FX 2`, etc.).
- **3D Blocking Overlays & Preview Controls:** toggle **`Trails`** (3D speed-colored motion paths), **`Ghosts`** (onion-skin previous/next pose ghosts), **`Bones`**, **`Guides`**, **`Auto`** (Auto-Key), and **`Cam` / `Free`** live camera lock (`C`).
- **Stage-Focused Dock & Help Popovers:** Stage mode opens straight into **`Anim` | `Curves`** (Replay mode keeps **`Replay` | `Campaths` | `Curves` | `Anim`**), with formatted **`?` / `i`** shortcut reference cards in both Anim and Curves.

##### After Effects-Style Curve Editor (`Curves` Dock)
- **Unified Camera, Move & Face Graphs:** edit Position, Rotation, Framing, Scale, Light Intensity/Softness, and Face channels with one consistent single-canvas graph, color-coded curves, and clickable key dots.
- **2D Bezier Ease & Overshoot Handles:** drag gold Bezier handles in 2D (`-0.5` to `1.5` overshoot) with clamped clickable handles at plot borders, `F9` Easy Ease, Linear / Easy Ease / Step / Custom presets, shared key ease across axes with flat-axis handle hiding, and **Normalize** (`0–100%`) multi-channel overlay.
- **Fullscreen Mode, Live Scrubbing & Unified Playback:** press **`Shift+` `` ` ``** (or click **`Expand`** / **`Restore`** / **`Esc`**) to expand Curves fullscreen like After Effects; click-and-drag the time ruler, playhead, or plot to scrub smoothly in both Stage and Replay; press **`Space`** or **`Play cinematic`** from Camera, Move, or Face to play and loop cleanly to the Anim loop distance with zero seek skip.

##### Cinema Tools, Atmosphere, Weather & Workflow Polish
- **Camera Rigging Tools:** Framing Guides (rule of thirds, golden ratio, crosshairs, safe frames), **Look At** target tracking with offset/weight, **DOF Focus Target** live rack-focusing, and procedural **Camera Shake** (preset, intensity, speed, seed).
- **Multi-Camera Cuts:** author multiple independent camera paths (`Cam A`, `Cam B`, ...) and cut between them with reusable timeline Cut strips.
- **Real-Time Atmosphere, Weather & Lens Rain:** DX11 volumetric fog/atmosphere controls, wind-driven weather effects, GPU **Lens Rain** water droplets on the camera lens, and Stage Reference SFX audio export.
- **Performance & Reliability:** Deadlock build **6897** support (including updated cvar unlocker and scene sandbox pins), Stage mode completely bypasses replay seek relief and double-stop seeks, ~35–40% faster Replay post-seek settle polling while preserving crash protection, and ReShade `Home` key isolation while editing in Dolly.
