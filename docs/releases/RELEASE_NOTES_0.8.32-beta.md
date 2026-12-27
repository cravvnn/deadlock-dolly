### Deadlock Dolly v0.8.32-beta

**0.8.32-beta**

- **Native Blender 5.3 Scene Exporter (`.blend`) & Procedural Hero Auto-Rig.** *Before:* Dolly only exported raw camera scripts (`.jsx`, `.usda`) and legacy `.crav` traces, with no direct way to open a lit Deadlock shot and rigged heroes inside Blender. *After:* `Export .blend` in both Stage and Replay modes slices Deadlock's map geometry to your camera frustum, reconstructs Source 2 materials, lightmaps, fog, and lighting for EEVEE 5.3 and Cycles, builds a procedural IK/FK control rig (Foot Roll, Finger Curl, Eye Look-At, IK/FK snap, and embedded Rig UI panel) on every exported hero, and removes the legacy `.crav` backend completely.

- **Live FX Previews & Anim Playback While Paused in Replay Mode.** *Before:* hovering effects in Browse FX, adjusting an FX cue menu, or playing/scrubbing the Anim timeline while a replay was paused showed nothing until the replay resumed. *After:* Dolly steps active preview and paused Anim FX particle handles on the game thread while a replay is paused so FX previews animate live in Replay mode just like Stage mode.

- **Replay Lift Map Entities & Seamless In-Place Stage Transition.** *Before:* lifting a replay span to Stage brought over heroes without nearby Guardians, Walkers, Patrons, Shrines, Troopers, or props, and transitioning in-place from Replay to Stage could fault on a still-armed replay camera or reset `sv_cheats`. *After:* `Lift Replay Span to Stage` captures nearby Guardians, Walkers, Patrons, Shrines, Troopers, and props around the camera and heroes (toggleable in the dialog), and switching into Stage in-place disarms the replay camera and restores `sv_cheats 1` cleanly.

- **Stage Character Curves, Clip Root-Motion Baking & Live FX Cue Previews.** *Before:* editing character motion curves in Stage required manual move keys instead of converting moving VPK clips, and tweaking FX cue offsets lacked an immediate cue-menu preview. *After:* the Curves editor exposes character Move tracks directly, `Bake movement to Move keys` converts clip root motion into editable curves in one Undo step, and opening an FX cue menu previews placement live in the viewport.
