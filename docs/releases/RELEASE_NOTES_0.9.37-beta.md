### Deadlock Dolly v0.9.37-beta

**0.9.37-beta**

- **Full-Body Stage Live Hero Takeover with Ability & Gunfire FX Capture.**
  **Before:** Stage **Record live take** only sampled camera movement and guessed a locomotion clip, leaving shooting, aiming, melee, dashes, abilities, ultimates, and their particle effects unrecorded while keeping a duplicate placed hero standing on top of you.
  **After:** clicking **Record live take** on any placed Stage hero now swaps Deadlock into that playable hero, teleports you to the actor's exact position and yaw, unlocks abilities with fast cooldowns and infinite ammo, hides the duplicate actor during capture, and records 30 Hz full-body skeletal motion plus live ability and gunfire `.vpcf` FX cues onto lossless `DLYDNS01` streams (or editable Base pose keys under **Live take options**), restoring your original cvars and actor cleanly on stop or cancel.

- **Non-Destructive Animation Layers, 60 Hz Dense Streams & Feathered Curve Sculpting.**
  **Before:** editing bone or facial animation on top of a lifted replay or live performance overwrote Base keyframes directly, long skeletal captures hit the 2,048-row pose ceiling, and smoothing or shaping noisy curves had to be done one keyframe at a time.
  **After:** characters now support non-destructive additive and override **Animation Layers** (`DLYLAY01`) with selectable gold pose keys, weight envelopes, body masks, and bake-down, lossless `DLYDNS01` dense skeletal streams outside the 64 KiB page cap, and S2FM-style feathered **Curve Sculpting** (`Smooth`, `Jitter`, `Simplify`, `Round`, `Blend default`, `Blend playhead`) across Camera, Move, Bone, and Face curves with live preview and atomic Undo.

- **Cleaner Rig Drawer, Fixed Face Controls & Auto-Showing 3D Face Pins.**
  **Before:** the Stage Rig drawer stacked dense controls and tooltips across misaligned boxes, adjusting facial sliders or expressions could snap back instead of holding, and 3D facial pins stayed hidden on several heroes and framing distances.
  **After:** the Rig drawer now uses a single-row Pose category switcher (`Body | IK | Hands | Face | Extras | Looks | Bone`) with a calmer expression tray and **Fine-tune** disclosure, facial expressions and sliders persist cleanly without snapping back, and 3D Face Pins appear automatically when opening **Face** on every supported hero.

- **Corrupt Replay Crash Repair, Multi-Shot `.dlyfilm` Hardening, HLAE CamPath Export & DX11 Device Recovery.**
  **Before:** replays corrupted by a mid-match `CopyNewEntity` class-index mismatch or stale entity update crashed Deadlock silently, multi-shot `.dlyfilm` hot-switches and stitches could drift across cuts, HLAE `.xml` campath interchange was missing, and GPU device-reset or alt-tab events could stall native post-FX and depth passes.
  **After:** Dolly's replay repair pipeline now surgically repairs crashing entity updates in both Python and Go Fast Replay servers, `.dlyfilm` multi-shot switching and stitching are hardened with TLA+ verified state transitions, HLAE campath export/import is built in, and a shared DX11 device sentinel keeps overlay, post-FX, optical DOF, hero relight, and custom mesh rendering resilient across device resets.
