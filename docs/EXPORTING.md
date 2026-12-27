# Exporting Video, EXR Layers, Stills & 3D Scenes

[Documentation](README.md) · [Video & ReShade](VIDEO_AND_RESHADE.md) · [Layer export](LAYER_EXPORT.md) · [Screenshots](SCREENSHOTS.md)

Everything you create in Replay Mode or Stage Mode exports straight from the
desktop **Export** tab or the in-game **F8 → Export** drawer. Existing output
files and take folders are never overwritten.

## Video & Audio

- **Frame rates & formats:** record `30`–`600` FPS in `.mp4`, `.mkv`, or `.mov`
  using H.264, HEVC, or lossless **FFV1 (`.mkv`)**.
- **Real-time vs Fixed-step:** real-time capture records as the game plays;
  **Fixed-step export (frame-accurate)** paces the engine to exact output frames
  (`Export speed / Video FPS`), ideal for `300`/`600` FPS slow motion, heavy
  shaders, motion blur, and layered passes.
- **Audio:** both **real-time** and **Fixed-step** Color exports support
  **Include game audio** (game-only audio, no desktop/Discord bleed) and
  **Include reconstructed audio** (rebuilt from replay packets, including slow
  motion at `0.25×`/`0.5×`). Stage Mode also offers **Export reference SFX** for
  a synced WAV + cue sheet. Extra isolated layer passes remain silent.
- **Recording:** press **`F4`** or click **Record video** (or **Record POV** for
  Player POV). Authored shots finalize automatically at the end; free-camera
  takes run until **Finish recording**. If you are actively following a hero in
  Replay while **Camera source** is still on `Camera path`, Dolly shows a
  one-click **Switch to Player POV** notice right above **Record video**.

For detailed encoder, graphics profile, and resolution settings, see
[Video and ReShade](VIDEO_AND_RESHADE.md).

## Optical Look, DOF & ReShade

Shape your look live in **F8 → Look** (and desktop **Look**) before recording:

- **Optical DOF (HDR):** pre-tonemap 5-stage optical bokeh (f-stop aperture,
  focal length, blade polygon, anamorphic squeeze, cat's-eye vignetting) with
  built-in **Hero / Target Focus Tracking** — pick any Replay hero or Stage
  character/prop from the **Focus target** dropdown or click **Pick** in the 3D
  viewport, choose `Head / Chest / Pelvis / Origin`, and dial **Focus offset**
  and **Pull smoothing** with a live tracked distance readout.
- **Citadel DOF:** Deadlock's 7 frame-synchronized native DOF controls (see
  [Supported camera cvars](SUPPORTED_CAMERA_CVARS.md)).
- **Pre-tonemap HDR Post-FX & Motion Blur:** **Color & film** (AgX / ACES
  display transforms), **Lens & grain** (including **Moustache (k1/k2)** warp
  and glass-edge optics), and fixed-step **scene-linear motion blur** (Bell,
  Triangle, or Box shutter profiles).
- **ReShade 6.x:** supports any 64-bit ReShade `6.0`–`6.9.1+` full add-on
  runtime (API 10–21) with verified scene depth (`DEPTH`), bundled presets, and
  a persistent **Custom FX** folder preserved across updates. Always extract
  `ReShade64.dll` with 7-Zip — never run the ReShade installer into Deadlock.
  See [Set up ReShade](VIDEO_AND_RESHADE.md#set-up-reshade).

## EXR, Depth, Cryptomatte & Isolated Layers

Enable **Output passes** / **Capture layers** in Export (requires Fixed-step and
an FFmpeg encoder):

- **Scene-Linear 16-bit HDR EXR & Cinema AOVs:** capture pre-tonemap **Beauty
  HDR EXR**, linear premultiplied **Players HDR EXR**, **World Normals**,
  **Emission HDR EXR**, **Dynamic Shadows EXR**, lossless **ZIP16 float32 Depth
  EXR**, and draw-level **Cryptomatte v1.2.0** (`Crypto Hero / Object /
  Material`) packed into a single-file **Multi-Part EXR** sequence.
- **ProRes & MP4 Layer Passes:** **Depth master (`.mov`)**, **World** (with
  optional **Hide dynamic shadows** for clean plates), **Players** (with linear
  edge anti-aliasing and automatic snow suppression), **NPCs** (creeps and
  troopers), and **Effects** (particles with alpha).

See [Layer export](LAYER_EXPORT.md) and [Camera bundle](CAMERA_BUNDLE.md) for
exact output folders, depth calibration, and pass limits.

## Render Queue

Batch multiple shots without babysitting each render:

1. Open **Render Queue** in desktop **Export** or in-game **F8 → Export**.
2. Click **+ Add current shot** (Dolly validates that the shot has a playable
   path and non-zero duration before queueing) or load a queue manifest.
3. Reorder items, set dependencies, pause/resume, or retry failed items. Each
   completed job can also write a timing sidecar.

## Multi-Shot `.dlyfilm` Sequences & Stitching

Chain multiple Replay and Stage shots into one film project (`.dlyfilm`):

- **4-Way In-Place Hot Switcher:** jump between shots across `Replay ↔ Replay`,
  `Stage ↔ Stage`, `Replay ↔ Stage`, and `Stage ↔ Replay` inside a single
  Deadlock session without relaunching the game (accessible in desktop **Export
  → Film Sequence** and the in-game **Export → Film sequence** section).
- **Queue & stitch film:** renders every shot through a crash-safe Render Queue
  DAG and stitches the final MP4 automatically — using lossless stream copy for
  matching straight cuts, or normalized `xfade` / `acrossfade` transitions (with
  automatic silent-track synthesis) for dissolves, fades, wipes, and mixed
  audio.
- **NLE Timeline Export:** export your multi-shot sequence in one click to
  **OpenTimelineIO (`.otio`)** or **CMX 3600 (`.edl`)** for DaVinci Resolve,
  Premiere Pro, or After Effects.

## High-Resolution Stills & Screenshots

In **Export**, choose the still mode that fits your shot:

- **Screenshot:** fast, lossless full-frame still of the current view.
- **Hero + plate** (**Take screenshot**): captures `plate.png`, 16-bit
  `hero_alpha.png`, cut-out `hero_rgba.png`, `hero_isolated.png`, and optional
  `depth.exr`.
- **4K / 8K / 16K Tiled Stills:** renders crisp ultra-high-resolution stills
  beyond your monitor size using deterministic fixed-step tile capture.
- **True-Lens Optical HDR Stills:** multi-sample camera-jitter optical depth of
  field accumulation for ultra-clean photographic bokeh stills.

See [Screenshots](SCREENSHOTS.md) for full file details and Photoshop tips.

## Blender, After Effects & USD Exports

### Blender 5.2 / 5.3 & DollyBake
Export full Stage scenes directly to **`.blend`** or **`.usda`**:

- **DollyBake** (engine-free C++ solver) bakes real skeletal hierarchies
  (`UsdSkel`), 46-channel FACS facial blendShapes, prewarmed secondary cloth
  physics, and capsule colliders cleanly into Stage exports.
- The **Blender 5.2 / 5.3** exporter preserves alpha coverage on foliage with
  translucent leaf backlighting, isolates Stage lights from Cycles world fog via
  linked volume twins, auto-scales EEVEE volumetric bounds to camera distance,
  indexes world geometry spatially for fast navigation, and keeps facial
  shape-key F-curves intact.

### After Effects (`.jsx`) & USD Camera (`.usda`)
Tick **Export After Effects camera (`.jsx`)** or **Export USD camera
(`.usda`)** in **Camera source** to save validated per-frame camera motion and
keyframe markers alongside your video. See
[Export the camera](VIDEO_AND_RESHADE.md#export-the-camera) for step-by-step
import instructions.
