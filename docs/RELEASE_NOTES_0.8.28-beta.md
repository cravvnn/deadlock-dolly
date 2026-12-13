### Deadlock Dolly v0.8.28-beta

**0.8.28-beta**

- **Camera Collision Guard, Near Clip, 3D Spline Drag, Modifiers & Multi-Cam Attach Cuts.** *Before:* close-up cameras could clip through hero heads or map walls during flight and playback, spline nodes could only be nudged via numeric fields, and blended multi-cam cuts could not carry per-camera attach targets. *After:* `Camera -> Guides` adds a two-zone torso/head Collision Guard across Flight, Playback, and PiP, a single `Near clip override` slider, direct 3D viewport spline node dragging (`G`/`R`), non-destructive `Handheld` + `Horizon lock` modifiers, and role-bound Attach-Camera paths inside Multi-Cam Cuts (`DLYCUT02`).

- **Inline `Look -> Shaders` Curves, Depth-Occluded God Rays, Viewfinder & Crisp Weather Particles.** *Before:* ReShade uniform values could not be keyframed over a shot, Post-FX lacked volumetric sun shafts and viewfinder focus/clipping aids, and snow flakes showed dark mid-streak bands and hollow bokeh blur while rain darkened bright snow surfaces. *After:* an inline `Look -> Shaders` tab keyframes live ReShade uniforms with playhead-aware key diamonds, `Look -> Post-FX` adds export-safe God Rays alongside non-recorded Focus Peaking & Zebras, and snow/sand/rain shaders render sharp silhouettes with snow-albedo reflection damping.

- **Pose Library v2 & External `.bvh` / `.glb` Mocap Retargeter.** *Before:* saved poses applied full-body overrides with plain text lists and no hero tags, and external Mixamo or Rokoko motion capture could not be imported onto Stage heroes. *After:* Pose Library v2 adds hero tags, partial layer masks (`Full`, `Upper`, `Hands`, `Face`), and cached 96×96 viewport thumbnails, while the offline `.bvh` / `.glb` importer retargets Mixamo, Rokoko, Rigify, and VRM animations onto Deadlock hero skeletons with optional floor foot-lock IK.

- **Desktop `Tools` Tab, Parallel Replay Catalog, Render History & Headless CLI.** *Before:* workflow utilities cluttered the `File` menu, searching highlights across replays meant opening `.dem` files one by one, and batch rendering or recalling past export settings required manual setup. *After:* Dolly adds a segmented `Tools` tab (`Replay Catalog` | `Stage Workflows` | `Render History`) with a multi-core background SQLite `Moment Finder`, 20-take `Render History` with 1-click `Recall Settings`, a trimmed `File` menu, and a headless `--no-ui dolly-render` CLI.

#### Everything Added in v0.8.28-beta

##### Camera Guard, Clip, 3D Spline Editing & Multi-Cam Cuts
- **Two-Zone Camera Collision Guard:** keeps cameras out of map walls, floors, and hero geometry across Free-Camera WASD flight, Shot Playback, and Anim Camera Lock / PiP using separate torso and tight head capsules plus near-clip margin clearance.
- **Single Near Clip Override:** toggle `Near clip override` and dial `Near clip` cleanly inside `Camera -> Guides` for tight close-ups without exposing unnecessary far-clip clutter.
- **Direct 3D Spline Node Dragging (`G` / `R`):** grab and reposition authored camera path nodes directly in the 3D viewport with toggleable guard control.
- **Non-Destructive Camera Modifier Stack:** layer `Handheld` and `Horizon lock` mix sliders cleanly inside `Camera -> Guides` without altering underlying keyframes.
- **Attach-Camera Paths Inside Blended Multi-Cam Cuts (`DLYCUT02`):** bind per-camera role attach targets evaluated in world space before `CameraCut` blend easing and exported cleanly into `.camera-track.json`.

##### Look Shaders, Post-FX, Viewfinder & Weather Particle Fidelity
- **Inline `Look -> Shaders` Tab (ReShade Uniform Curves):** browse live auto-enumerated ReShade uniforms with clean catalog checkboxes, scrub flat slider curves, add/remove single keys with playhead-aware key diamonds (`◇` / `◆`), and step with `Prev key` / `Next key`.
- **Depth-Occluded Crepuscular God Rays:** fast half-resolution radial light shafts (`Intensity`, `Decay`, `Warmth`) driven by the verified depth SRV in `Look -> Post-FX`, compatible with fixed-step video export.
- **Live Focus Peaking & Zebra Viewfinder Overlay:** non-recorded DX11 post-overlay shader highlighting the active focus distance band and clipped highlights in the live viewfinder without polluting recorded frames.
- **Snow, Blizzard, Sandstorm & Rain-on-Snow Fidelity Fixes:** removed cosine mid-streak banding, always-on 18 px DoF halo/hollow bokeh circles, and High-quality snow graying; added a high-albedo snow-ground sheen damper so rain puddles stay glossy on dark asphalt without muddying white snow.

##### Pose Library v2 & External Mocap Retargeting
- **Hero Thumbnail & Partial-Mask Pose Library v2:** upgraded `poses.json` (format 2) with hero tags, partial layer masks (`Full`, `Upper`, `Hands`, `Face`), a `+ Save current pose` workflow, and 96×96 PNG viewport thumbnails cached per pose.
- **External `.bvh` / `.glb` / Mixamo Mocap Retargeter:** pure-stdlib skeletal importer mapping Mixamo, Rokoko, Rigify, and VRM joints onto Deadlock bone hashes with user JSON overrides, rest-pose quaternion delta transfer, and optional IK floor foot-lock pass straight onto the Stage Anim timeline.

##### Desktop `Tools` Tab, Replay Catalog, Render History & Headless CLI
- **Segmented Desktop `Tools` Tab & Trimmed `File` Menu:** consolidates non-file workflows into `Tools` (`Replay Catalog` | `Stage Workflows` | `Render History`) with structured table views, natural card spacing, and a clean 9-item `File` menu; moves `Check Native DOF support` and `Refresh 3D character previews` into `Settings -> Troubleshooting & Recovery`.
- **Cross-Demo Event Indexer & Moment Finder (SQLite `replay_catalog.db`):** indexes `.dem` replay folders in the background across parallel CPU workers with `Cancel Index`, SHA-256 deduplication, <1 ms unchanged-file fast-skip, live streaming results, and 1-click `Jump to Moment`.
- **Render Take History & 1-Click Recall Settings:** stores the last 20 recorded takes in `DemoWorkspace` JSON (codec, FPS, resolution, shutter, passes, and output path) with 1-click `Recall Settings` onto Export and `Reveal Folder`.
- **Headless `dolly-render` CLI:** `--no-ui` command-line subcommand validating shots and `queue.json` batches, emitting structured JSON-lines progress to stdout, and returning stable process exit codes.
