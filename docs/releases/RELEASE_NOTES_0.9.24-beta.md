### Deadlock Dolly v0.9.24-beta

**0.9.24-beta**

- **Hero-Only Isolation Lights, Soft Reflection Toggle & Stage/Replay Light Rigging.**
  **Before:** Stage and Replay lights always spilled across background walls and props, lacked per-light hero isolation, and used a full-width Soft reflection button in the light drawer.
  **After:** lights add per-light **Hero-only isolation** (lighting all heroes or a single target hero through a dedicated DX11 matte pass with zero world spill), parented **Light mounts** across Stage and Replay with bone-socket presets and aim targets, a compact **Soft reflection** checkbox beside **Cast shadows**, and native **Projectile follow** in Replay.

- **Clean Killfeed, True POV HUD & Replay Timeline Polish.**
  **Before:** capturing POV gameplay or match highlights required toggling raw Deadlock F9 HUD overlays, the killfeed could not be styled or baked cleanly into exports, and the Replay timeline had a fixed height.
  **After:** Replay adds a native **Clean killfeed** (baked into exports when enabled) and **True POV HUD** with individual HUD toggles replacing the legacy F9 overlay workflow, plus vertical top-edge timeline resizing and unwarped top-anchored eye watermark framing.

- **Render Queue, Multi-Pass Optical Stills, 4K–16K Tiled Stills & Split Screenshot Controls.**
  **Before:** batching multiple shots required manual exports one by one, stills were capped to monitor window resolution without multi-sample optical DOF accumulation, and there was no separate quick full-frame screenshot button beside Hero + plate.
  **After:** Dolly adds an in-game and desktop **Render Queue** (with dependency ordering, pause/resume, retry, CLI manifest support, and optional timing sidecars), **4K/8K/16K Tiled Stills** and **True-Lens Optical HDR Stills** with camera-relative CBV jitter, and separate **Hero + plate** and lossless full-frame **Screenshot** buttons styled to the Kara UI standard.

- **Custom Community VPK Maps, 14-Pin Face Gizmos & Limb IK Pole / Space Switching.**
  **Before:** Stage was restricted to stock Deadlock maps, facial posing relied only on slider lists, and Limb IK chains lacked world/pelvis/chest space switching and pole-vector gizmos.
  **After:** Stage adds a **Custom Maps** picker for local `.vpk` maps with clean unmount/restore on exit, face-rigged heroes gain **14-pin on-face viewport gizmos** with sticky Mirror/Poses controls, and **Limb IK** adds per-limb space switching (`World`, `Pelvis`, `Chest`, `Parent`) and interactive pole-vector handles in both Stage and Replay.
