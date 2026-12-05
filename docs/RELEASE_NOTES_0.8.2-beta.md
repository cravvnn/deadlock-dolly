### Deadlock Dolly v0.8.2-beta

**0.8.2-beta**

- **Volumetric Smoke & Vapor Plumes + Expanded Scene Lighting.** *Before:* atmospheric fog only covered the whole map globally and lights lacked volumetric fog, ortho outer cone, and easy in-place prop swapping. *After:* place up to 16 GPU volumetric smoke/steam/vapor plumes that work even with Weather off, dial volumetric fog and ortho outer cone on Scene lights, swap any placed prop's model without losing its transform or keyframes, rename multi-cam tracks, offset camera Look At targets, and aim hero eye/head Look At toward any object or world point.

- **NLE-Style Replay & Campaths Dock + Reliable Curve Handles & Bone Picker.** *Before:* the Replay and Campaths timelines used a basic thin slider bar, empty-plot drags in the Curve Editor could hijack Bezier handle grabs, Bone Picker could silently refuse shots loaded or carried over without a highlighted camera row, and switching between Stage and Replay silently carried over placed objects. *After:* Replay and Campaths now feature an Anim-style NLE ruler (`mm:ss · tick` and seconds), framed event/camera lanes, blue vertical playhead needle, and mini-map zoom/scroll bar; Curve Editor scrubbing stays on the ruler and playhead needle so Bezier handles always grab cleanly; Bone Picker works on loaded and carried-over shots; and switching between Stage, Replay, maps, or `.dem` files offers Save & start fresh / Start fresh / Keep scene.

- **Root-Motion Clip Controls, Selected-Bone `G` / `R` Posing & Timeline Right-Click FX.** *Before:* unchecking "In place" in the Rig drawer or Browse Clips did not update active timeline strips, characters with root motion walked away from their gizmo, `G` and `R` viewport transforms paused while the Rig drawer was open, and right-clicking a clip offered no general FX browser or track creation. *After:* Rig and Browse Clips controls edit the active strip live, selection markers/gizmos/`F` focus follow walking characters, `+ Chain` inserts at the playhead in gaps, strip menus add speed controls and a `Seamless` badge, right-clicking clips or clip lanes adds FX and extra FX tracks below the character, and `G`/`R` modal bone and IK transforms work even with the Rig drawer open.

- **Quieter Live Stages, Vanilla Launch Toggle & Crash Diagnostics.** *Before:* Stage mode in Midtown or Hideout could still emit passive souls, pickups, and announcer/hero voicelines, troubleshooting broken map/addon mods required uninstalling them manually, and `engine2.dll` resource-manifest crashes showed a generic error. *After:* Stage mode silences background souls, pickups, midboss timers, and voice chatter cleanly, Launch Setup adds a one-click **Skip game mods (vanilla assets)** toggle, `engine2.dll` read-at-`0x158` crashes show a targeted troubleshooting hint, 32-tick replays warn upfront, and bundled FFmpeg selection gives clear feedback.

#### Full List of Changes in v0.8.2-beta

##### Replay & Campaths NLE Dock, Curves & Bone Picker
- **Anim-Style Replay & Campaths Bottom Dock:** upgraded both `Replay` and `Campaths` tabs to match the `Anim` NLE layout — crisp time ruler (`mm:ss · tick` labels in Replay, seconds in Campaths), framed dark track lane with clickable kill/death flags and gold camera keyframe diamonds, blue vertical playhead needle with top drag cap, live `mm:ss / mm:ss` replay clock readout, and a bottom mini-map zoom/scroll bar with wheel zoom, right/middle-drag pan, and double-click fit.
- **Curve Editor Handle Grab Reliability:** removed empty-plot drag scrubbing across Camera, Move, and Face curve editors so scrubbing only starts on the time ruler or playhead needle; increased Bezier/ease and tangent handle grab radius with nearest-handle priority and hand/resize cursors.
- **Bone Picker on Loaded & Carried-Over Shots:** fixed Bone Picker and companion attach actions silently refusing shots with cameras when no desktop camera table row was highlighted (falling back to camera `0` to match the in-game panel), plus clearer disabled/tooltip states on `Point: Eyes / Weapon / Bone Picker...`.
- **Stage ↔ Replay & Demo Switch Confirmation Prompt:** switching between Stage and Replay, switching Stage maps, or opening a different `.dem` replay with work open now asks **Save & start fresh** / **Start fresh** / **Keep scene** (Esc cancels).

##### Scene Builder, Plumes & Lighting
- **Volumetric Plumes:** place up to 16 volumetric steam, smoke, mist, or vapor plumes directly in the Scene drawer and Scene page (works standalone with Weather off or layered with Weather on).
- **Expanded Light Controls:** added Volumetric Fog controls on Scene lights and Outer Cone control on Ortho lights, with full save/load and animation support.
- **Prop Model Swap:** swap the VPK model of an existing placed prop while keeping its position, rotation, scale, attachments, and Move keys.
- **Multi-Cam Rename & Look At Upgrades:** rename multi-camera tracks (`Cam A`, `Cam B`, ...), apply world/local offsets to camera **Look At** targets, and aim hero eye/head **Look At** at another placed object or world point.

##### Rigging, Animation Timeline & Stage FX
- **Selected-Bone `G` / `R` Modal Transforms:** press `R` to rotate a picked bone and `G` to move an IK limb target or pelvis height with `X`/`Y`/`Z` axis locks, live axis guides, and one-step Undo even while the Rig drawer is open.
- **Root Motion & Timeline-Aware Clip Controls:** Rig drawer and Browse Clips `In place`, `Loop`, and `Speed` controls now edit the active timeline strip immediately; markers, gizmos, surface snap, and `F` focus track root-motion travel; clips without `m_totalDelta` fall back cleanly across loops; and clips with no baked root motion display a subtle note when `In place` is off.
- **Playhead-Aware Clip Chaining & Strip Controls:** `+ Chain` places clips at the current playhead when positioned in a gap (and continues chaining seamlessly when on a strip), and clip strip context menus include a `0.25x–2.0x` Speed slider and a `Seamless` loop badge.
- **Timeline Right-Click FX & Tracks:** right-clicking any clip strip or empty clip lane offers **Add FX here...**, **Add FX track**, and **+ Muzzle flash**, revealing the character's FX track immediately below them.
- **Stage Mode Quieting:** expanded Stage mode silencing in both Midtown and Hideout to quiet passive tick-gold periods, pickups, powerups, KOTH, midboss spawn timers, announcer VO, and hero voice chatter while preserving Stage SFX (restored cleanly on resume or disconnect).

##### Reliability, Mod Isolation & Packaging
- **Skip Game Mods (Vanilla Assets):** added a one-click toggle on the Launch Setup card (for both Replay and Stage) to launch with stock game assets only, ignoring installed mods/addons.
- **`engine2.dll` `0x158` Crash Recognition:** Dolly recognizes Source 2 `AppendToResourceManifest` read-at-`0x158` crashes in crash dialogs and exported diagnostics and recommends enabling **Skip game mods (vanilla assets)**.
- **32-Tick Replay Notice & Quick-Win Fixes:** warns upfront when opening 32-tick replays, improves bundled FFmpeg selection feedback, and resolves edge cases across cloth loop-wrap settling, multi-camera cuts, and Stage UI responsiveness.
