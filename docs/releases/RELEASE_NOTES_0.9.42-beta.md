### Deadlock Dolly v0.9.42-beta

**0.9.42-beta**

- **Keyframed Optical DOF (HDR) with Inline Diamonds & Timeline Tracks.**
  **Before:** Optical DOF (HDR) focus distance, aperture, focal length, and max blur stayed static across a shot unless driven live by a Focus target, and unchecking **Link Rack Focus** could still inherit a stale tracked focus distance.
  **After:** **Look > Optical DOF (HDR)** now puts inline Kara keyframe diamonds beside **Aperture**, **Focal length**, **Focus dist**, and **Max blur** (hollow when static, muted when animated, gold on a key, with right-click easing and clear), adds native **Optical DOF** keyframe tracks on both the **Anim** and **Replay** timelines with click-to-jump, drag-to-retime, `Delete` removal, and right-click easing (`Smooth`, `Linear`, `Ease in`, `Ease out`, `Hold`), interpolates focus pulls smoothly in log space across Replay, Stage, Play cinematic, Click-to-Focus, and fixed-step export, and saves keyframes in `.dolly.json`.

- **In-Game Hero Shader Editing & Custom Sun / Ray Shadows.**
  **Before:** styling hero materials (toon shading, ink outlines, rim lights, emission glow, or tint overrides) required exporting outside Deadlock, and map lighting had no way to re-aim directional sunlight or cast custom ray shadows across the scene.
  **After:** **Look > Hero shader** and **Rig > Looks** add live per-instance shader overrides (toon ramp, ink outline, rim glow, emission, fresnel, and tint presets), and **Map > Sun & Ray Shadows** adds opt-in directional sunlight and depth-traced / DXR 1.1 ray shadows with azimuth, elevation, softness, bounce, and sun/shadow tint controls in live preview and exports.

- **Slim Companion Desk & Cleaner Map Pieces Picking.**
  **Before:** the desktop window duplicated older camera, rig, and stage editing tabs that now live inside the in-game Kara overlay, and **Map Pieces** editing in Hideout and Midtown drew stacks of false wireframe boxes over particle smoke columns and decal overlays.
  **After:** the desktop app is streamlined into a compact Companion Desk focused on launch, live session status, saves, tools, and settings, and **Map Pieces** now skips particle-spawned smoke columns, instanced particle meshes, mesh-builder transients, and decal overlays for cleaner selection and faster map scans.
