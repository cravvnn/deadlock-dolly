### Deadlock Dolly v0.9.19-beta

**0.9.19-beta**

- **Pre-Tonemap Scene-Linear Optical DOF, Linear Motion Blur Shutter & AgX/ACES Display Output.**
  **Before:** lens blur and multi-sample motion blur operated after Deadlock's sRGB tonemapper with uniform box shutter weights, flattening bright highlights and bokeh discs, while Look's Post-FX controls were packed into a single cramped column.
  **After:** Look adds a pre-tonemap 5-stage **Optical DOF (HDR)** engine (f-stop aperture, focal length, blade polygon, anamorphic squeeze, cat's-eye vignetting, and automatic engine DOF suppression), **Pre-tonemap HDR Post-FX** with AgX/ACES display transforms and balanced **Color & film** / **Lens & grain** cards, and fixed-step **scene-linear motion blur** with Bell, Triangle, and Box centered shutter profiles.

- **Draw-Level Cryptomatte v1.2.0 EXR, Moustache Lens Optics, Per-Camera HUD Rules & Dead Eyes Follow.**
  **Before:** EXR exports lacked object/material Cryptomatte mattes, lens warp stopped at Fisheye/Panini without glass-edge optics, HUD visibility had to be toggled manually when switching cameras, and attached bone cameras snapped away or accumulated runaway aim when heroes died or moved.
  **After:** Export now defaults **Capture layers** to a dedicated right column with **Crypto Hero / Object / Material** float32 OpenEXR passes packed into **Multi-Part EXR** alongside Beauty HDR and ZIP16 float32 Depth EXR; Look adds **Moustache (k1/k2)** warp and **Glass-edge optics**; Follow adds per-camera-mode HUD rules (`No HUD`, `Killfeed only` with Dolly's Kara killfeed, `Spectator HUD`, `Full HUD`); and Bone camera adds **Dead Eyes** (`Hold` / `Ragdoll` with respawn teleport protection), 1:1 **Free aim**, and click-to-pick hero targeting.

- **Full Kara Section Drag, Column Collapse, Floating Cards & Separate Replay/Stage Layouts.**
  **Before:** drawer sections in Replay and Stage stayed locked to fixed columns and could not be popped out, collapsed, or customized per workspace.
  **After:** every Replay drawer (`Camera`, `Follow`, `Bone`, `Look`, `Export`) and Stage drawer (`Scene`, `Library`, `Weather`, `FX`, `Rig`, `Settings`, `Export`, `Bone`) supports hover drag grips, pop-out floating cards, collapse, right-click move/hide menus, 500 ms closed-pill spring-open, automatic 2-to-1 column shrinking, and separate persisted Replay vs. Stage layouts.

- **Paused Reverse-Z Particle-Light Flicker Fix, Weather-Off Stage Plumes & OpenEXR Hardening.**
  **Before:** paused replays at high/uncapped FPS flickered on particle-attached lights (such as Seven's Storm Cloud) due to GPU queue overrun, Stage volumetric plumes required enabling Weather to render, and OpenEXR preview size math risked narrow-width overflow.
  **After:** Dolly fences the DX11 Present queue during paused replays to keep reverse-Z sprites steady, renders Stage volumetric plumes and fog volumes with Weather turned Off (including wall-clock drift while paused), and widens OpenEXR preview buffer multiplications.
