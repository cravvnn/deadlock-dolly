# Kara's in-game overlay spec: Replay / Stage layout (12-11) and fixes (12-12)

Kara designed and tested this in an HTML prototype of the overlay (a private claude.ai artifact; Kara can share the link). The real overlay on `collab/kara-ui` (0.8.20-beta) does not have this layout yet. Kara's own words are quoted; everything else is how her Claude read them. Items marked **open** are Kara's to decide.

## 1. Two layouts

> "scene, library, and weather belongs to stage mode, it will be now on top right side, along side with new settings drawer, and export drawer, the campath is gonna be now on left side, upon pressing stage drawer it will change layout to stage mode layout, in this stage mode layout there is gonna before mentiond drawers but the gonna appear horizontally on left side of the screen"

### Replay layout (the normal one)
- **Top-left rail:** Camera, Follow, Bone, Look, Campaths. Campaths moves here from the right.
- **Top-right rail:** Stage, Settings, Export.
  - **Stage** is an action button: it switches to the Stage layout.
  - **Settings** is a new drawer (content in 5).
- **Bottom:** the transport dock, as now.

### Stage layout
- **Left edge:** buttons for Scene, Library, Weather, FX and Rig.
  - FX (12-12): Kara: "fx drawer is scene mode drawer". FX lives only in Stage, not in Replay. The default spot, next to Weather, was picked by Kara's Claude; she can drag it elsewhere.
  - They are stacked down the left screen edge, at about y 390, 65 px each with 5 px gaps.
  - Each drawer slides out **sideways** from the edge, in its button's place.
  - The buttons below an open drawer move down by the drawer's height.
- **Right edge:** Camera, Settings, Export, top to bottom (12-12, see 3).
  - Settings and Export open sideways from the right edge.
  - Camera is an action button back to the Replay layout.
- **Bottom:** the transport dock stays in both layouts ("dock stays"). Its content follows the mode, as the app has it.

### Switching between them
- Springs only, never linear, and no overshoot (Kara dislikes overshoot on open and close).
- Open drawers close first. The leaving buttons slide out past their edge, and the arriving ones slide in from theirs.
- Each mode keeps its own arrangement (order, moved sections, collapsed state) across switches and restarts.

## 2. An open side drawer never hides the other side buttons (12-12)

Kara: "Keep them visible."

- **The band:** side buttons and drawers live between y 84 and 22 px above the docked transport.
- **When a drawer opens:** the whole edge group lifts, never above 84, until its **last** button fits the band.
- **The cap:** each drawer's card is capped at band height − (buttons on that edge − 1) × 70 px, and a taller card scrolls inside.
- **Short windows only:** if a window is too short for even that, the buttons below may slide out past the edge until the drawer closes.

## 3. Stage right edge: Camera, Settings, Export (12-12)

> "in scene mode its camera, settings, export in order"

- The way back to Replay is a **Camera** button with a camera icon. It replaces the Dolly logo button the prototype had.
- Order top to bottom: Camera, Settings, Export.

## 4. The two mode buttons are glitched (12-12)

> "both camera mode and scene mode buttons are hella glitched and they stick out"

- **Which buttons:** the Stage button (Replay, top right) and the Camera button (Stage, right edge).
- **What's wrong:** both must look and move exactly like the other buttons in their group, in every state (rest, hover, press, focus, during and after a mode switch).
- **Known cause:** in the prototype, the Stage icon is about twice as tall as the other rail icons and sits lower. Use a 23 px icon box like the others.

## 5. Settings drawer content (12-12)

> "adding content to settings" — content: "what works best"

- **Source:** the overlay's existing Studio Settings panel (`OverlayPanel::draw_studio_settings`), in Kara's drawer style.
- **Section "Viewport gizmos":**
  - Slider "3D gizmos & rings", 50–200 %
  - Slider "Bone dots & IK", 50–200 %
  - Checkbox "Constant screen-space size"
  - Checkbox "Shape rig bone controls"
- **Reset defaults:** a quiet button, enabled only when something differs from the defaults.
- **Live:** changes show in the viewport at once.
- **Nothing else** goes in Settings.

## 6. Side drawers' opening animation feels clunky (12-12)

> "each side drawers opening animations"

- **Which drawers:** all seven side drawers (Scene, Library, Weather, FX, Rig, Settings, Export).
- **Opening:** one smooth slide on a spring with no overshoot, with no fight between the slide, the buttons below moving down and the group lift, and no jump on the first frame.
- **Closing:** mirrors the opening.

## 7. Arranging drawers in Stage (12-12)

> "arranging drawers in scene mode"

- **Draggable side buttons:** the side-edge buttons can be dragged to reorder, like the top rail turned 90 degrees.
  - **Same feel:** the held button follows the hand 1:1, with no carrier and no shadow. Contact and push work like the top rail, and so do click-or-drag, Esc to cancel and the throw.
- **Persistence:** the order is kept per mode across switches and restarts.
- **Fit:** the "keep them visible" fit (2) still holds after a reorder.
- **Between edges (12-12, Kara: "sidebars can be rearranged"; she chose "also between edges"):** a side button can also be dragged from the left edge to the right edge and back, like the top rail allows a side change. Every Stage drawer, FX included, opens sideways from whichever edge it sits on, and both edges keep the "keep them visible" fit (2).

## Kara's general rules for this UI

- Only what she asked for: no extra UI. Sentence case. Labels beside fields. One blue button per panel. A reset is a quiet button at the end of what it resets.
- Motion: springs, smooth hover, no blue hover indicators, no gray hover fills, no added overshoot.
- Drawer style: her "After V2" frame in Figma (34 px rows, inset fields that hug their content, segmented controls, no footer, card padding 20).
