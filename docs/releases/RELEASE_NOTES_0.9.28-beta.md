### Deadlock Dolly v0.9.28-beta

**0.9.28-beta**

- **Custom `.glb` & `.obj` 3D Meshes With Hardware 8x MSAA & Zero-Stall Import.**
  **Before:** Scene and Stage authoring was limited to stock Deadlock props, characters, lights, and audio assets, with no way to bring in external 3D models.
  **After:** a new **Custom** tab in both the in-game Kara Library and desktop Scene page imports `.glb` and `.obj` meshes on a non-blocking background picker (automatically staging long file paths and generating fast preview thumbnails), renders them with zero-stall GPU view selection and hardware 8x/4x MSAA anti-aliasing against real scene depth, and supports Lit NPR, Lit PBR, Unlit/Emissive glow, tint, roughness, metallic, and smooth ink outlines.

- **Extruded DirectWrite 3D Text In-Game & On Desktop.**
  **Before:** placing 3D titles or world-space callouts inside a shot required compositing outside Deadlock.
  **After:** **+ 3D Text** generates smooth 8-step beveled extruded typography from installed Windows fonts (`Segoe UI`, `Arial`, `Impact`, `Georgia`, `Consolas`, `Bahnschrift`, `Times New Roman`, `Verdana`) on a background worker thread with Enter/Set commits, full gizmo placement, depth occlusion, and hardware MSAA edges at full framerate.

- **Engine-Free C++ DollyBake & Stage USD Real Skeleton / BlendShape Export.**
  **Before:** exporting posed or animated Stage heroes to USD lacked real skeletal rigs, facial FACS blendShapes, and cloth collider data.
  **After:** a new engine-free C++ `DollyBake` solver exports real `.vnmskel_c` joint hierarchies (`UsdSkel`), 46-channel FACS facial morphs, 1.5s cloth prewarm, and `PHYS` tapered capsule colliders directly into Stage `.usda` exports.

- **Blender 5.2 & 5.3 Exporter Upgrades (Foliage, Cycles Lighting, Fog & Spatial Speed).**
  **Before:** exported foliage lost edge density at distance, Stage lights in Cycles could blow out world volume fog, EEVEE volumetric bounds stayed fixed, and dense map scenes took longer to build and navigate.
  **After:** the Blender exporter preserves alpha coverage when downscaling foliage with translucent leaf backlighting, isolates Stage lights from Cycles world fog via linked volume twins, auto-scales EEVEE volumetric end to camera distance, indexes world chunks spatially with decimated occlusion geometry, and preserves facial shape-key F-curves.
