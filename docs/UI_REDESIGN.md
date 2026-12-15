# Dolly's redesigned interface

Kara's desktop design, in-game top rail, left-edge Scene/Rig drawers and NLE
bottom dock share one shot model across Replay mode and Stage mode. Existing
shot files keep their saved camera behavior.

## Desktop sidebar

- **Replay / Launch Setup:** choose Deadlock and a `.dem` replay (or launch
  directly into **Stage mode** on Midtown or Hideout), sort or filter replays,
  toggle **Skip game mods (vanilla assets)**, or use **Repair...** beside a
  replay. Shot files are in the File menu; **Stop / restore** and startup
  cancellation sit in the footer.
- **Camera:** capture and edit camera paths, the unified **Curves** editor,
  cinematography (**Look At**, **Rack Focus**, **Camera Shake**) and **Attach
  Camera** (**Lock vertical aim** affects Bone/Weapon aim; Eyes is unaffected).
- **Look:** edit depth of field, effect tracks, debug views and scene
  appearance.
- **Scene:** edit weather (collapsible **Wind**, **Precipitation**, **Ground and
  haze**, **Sky and fog**, **Lens**), volumetric plumes, placed props, heroes,
  lights and rigs — the same shot state as the in-game **Scene** and **Rig**
  drawers.
- **Export:** choose camera source, container (`MP4`, `MOV`, `MKV`), encoder,
  fixed-step timing, depth/EXR, world/players/effects passes, audio/Stage SFX
  reference WAV, Blender scene (`.blend`), camera tracks (`.jsx`/`.usd`) and still-image options.
- **Controls & Settings:** rebind shortcuts, graphics profiles, recovery,
  ReShade, updates, Discord Rich Presence and mod preferences.

## In-game rail, drawers and dock

- **Top rail:** **Camera**, **Follow** (Replay only), **Bone Picker**, **Look**
  and **Export** open one top drawer at a time; **Campaths** on the right stays
  open alongside them.
- **Left-edge slide-outs:** **Scene** (**Weather**, **Library**, **Scene**
  outliner/inspector) and, whenever a hero is placed, **Rig** (FK bones, Limb
  IK, Quick Poses, Hands, Face morphs, Bodygroups, Look At, Cloth, VPK Clip
  Browser). Opening a left drawer closes any open top drawer, and vice versa.
- **Bottom NLE dock:** **Replay** (Replay only), **Campaths**, **Anim** and
  **Curves** share an NLE ruler, blue vertical playhead needle and bottom
  mini-map zoom/scroll bar. Drag empty dock background to float it; double-click
  to return to the bottom dock.
- **Shortcuts & input:** **F8** shows or hides the editor; **Escape** closes
  open drawers first, then returns to flying (text fields and popups keep
  Escape). Clicking empty viewport space closes drawers without releasing input.
  See the [in-game editor guide](UI_REWORK.md) for the full control reference.

## Fonts and classic fallback

Page titles use Oracle Medium when available (Dolly reads the verified private
Oracle cache and never distributes game fonts), with bundled Inter for body and
controls. The classic overlay remains available by setting
`DOLLY_OVERLAY_UI=classic` before starting Dolly.
