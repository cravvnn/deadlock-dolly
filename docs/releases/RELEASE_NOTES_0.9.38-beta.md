### Deadlock Dolly v0.9.38-beta

**0.9.38-beta**

- **Stage Map Piece Editing, Visible 3D Bounds & Safer `All lights off` Map Lighting.**
  **Before:** Stage maps offered no way to adjust individual map props or mute map lighting, and chunking scenery or disabling environment reflections either broke picking or darkened metallic cars and street props.
  **After:** Stage's **Map** drawer now includes **Edit map pieces** with visible 3D wireframe bounds (blue boxes move or hide individual props with standard `G` / `R` / `S` Stage gizmo controls; gold boxes hide compact baked chunks) and **Map lamps** with individual lamp muting plus an **All lights off** toggle that mutes map direct lights, diffuse light probes, stationary lights, and sunlight while preserving environment cubemaps so metallic cars and props keep normal reflections.

- **Smoothed POV Follow, Projectile Follow v2, Physical Camera Shake & Tabbed Camera/Follow Drawers.**
  **Before:** Player POV and projectile attachments passed raw aim jitter straight into the camera, camera shake lacked physical impulse and trauma decay, and the in-game Camera and Follow drawers stacked long controls onto one scrolling view.
  **After:** Replay and Stage add spring-damped **POV Smoothing**, multi-phase **Projectile Follow v2**, **Physical Camera Shake** with impulse and trauma response, and reorganized Kara-styled tabbed **Camera** and **Follow** drawers.

- **Working 3D Text Color Pickers, Simpler Replay HUD Choices & Live Take / Stage Polish.**
  **Before:** 3D Text tint and emissive inputs rejected non-white RGB values without a color picker, pressing `F9` in Replay could overlap Dolly and stock game HUDs while `F8` dropped Follow, and deleting keys on a recorded live take left hidden dense motion playing underneath.
  **After:** Custom Mesh and 3D Text **Tint** and **Emissive** controls now use the unified Kara `[swatch] HEX` HSV color picker across in-game and desktop panels with live colored rendering, Replay HUD visibility uses clean HUD choices without the conflicting `F9` HUD toggle (while `F8` keeps Follow active), Stage tooltips render cleanly above floating toolbars, and deleting live-take keys clears or trims the underlying dense stream cleanly.

- **Weather Realism, Unified Edit Undo, Blender NPR Materials & Native `.vnmclip` Repacking.**
  **Before:** Stage weather lacked world wetness and depth-aware volumetric response, edits across panels could diverge in undo ordering, Blender exports missed Deadlock NPR material settings, and custom Stage animations could not repack into native `.vnmclip` files.
  **After:** Stage Weather adds realistic wet-surface response, Stage and Replay share a unified edit-order undo ledger, Blender exports preserve Deadlock NPR materials and map builder fidelity, and Dolly includes a native KV3 / `.vnmclip` repacker with `FeModel` cloth-constraint support.
