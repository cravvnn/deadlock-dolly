### Deadlock Dolly v0.9.35-beta

**0.9.35-beta**

- **New `Auto` Ease Button (`Ctrl+F9`) in Both In-Game and Desktop Curve Editors.**
  **Before:** once **Easy ease** (`F9`), **Linear**, **Step**, or custom Bezier handles were applied to a camera keyframe, neither Curve Editor offered a way to clear that override back to the shot's continuous curve, leaving users stuck with per-key stops.
  **After:** both Curve Editors now include an **`Auto`** button (`Ctrl+F9`) right beside `Linear | Easy ease | Step` that highlights whenever a segment follows the shot's continuous curve and clears any per-key ease override in one click.

- **Eliminated Zero-Speed Stalls on Sharp `Track` Speed Ramps.**
  **Before:** on fast-to-slow-to-fast `Track` camera paths (≥ 3:1 speed change between neighboring segments), the arc-length timing clamp allowed endpoint slopes up to `3×` the slow segment's average speed (or `0` at endpoints), causing the camera to stall to `0 u/s` mid-segment or pause on slow transitions.
  **After:** `Track` clamps non-hold knot speeds into `[0.5×, 2.0×]` of adjacent segment speeds so every moving segment stays strictly above `0.5×` its average speed with zero pauses or reversals, while repeated-position keys remain clean holds.

- **Per-Segment Eases Keep the Curved 3D `Track` Rail.**
  **Before:** applying **Easy ease**, **Linear**, or custom Bezier handles to a `Track` segment bypassed the 3D rail and flattened that segment into a straight chord between the two keys.
  **After:** eased `Track` segments ease the push along the same smooth 3D centripetal Catmull-Rom rail with exact split incoming/outgoing derivatives at segment boundaries, matching Python preview and native playback bit-for-bit.
