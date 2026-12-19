# UI Relay Handoff (`collab/kara-ui`)

- **Relay Rules:** Read `docs/collab/UI_RELAY.md` before editing.
- **TURN:** `ANDREW`
- **Last Handoff Commit:** `17673c3f` on `collab/kara-ui-0.9.2` (Kara → Andrew, 2026-12-20: the 0.9.2 UI, based on `v0.9.1-beta`; see the first section). Earlier: `fe5927ef` on this branch (2026-12-18).
- **Needs Native DLL Rebuild:** `yes` for `collab/kara-ui-0.9.2` (native overlay code changed). `no` for the docs on this branch.
- **Active Surfaces:** In-game Stage / Replay overlay (C++), the desktop prompt dialogs (`dolly/ui/question_dialog.py`, `dolly/ui/text_dialog.py`), and the new prototype `docs/collab/prototype/`.

---

## 0.9.2 UI: the 0.9.1 overlay redrawn to Kara's prototype (2026-12-20)

- **Branch:** `collab/kara-ui-0.9.2`, based on `v0.9.1-beta` (`39a447a2`), head `17673c3f`. Code only: 21 changed files under `native/`. No new files, no DLL, no `build_info.json`, no `SOURCE_FILES.txt` / `FORMAL_COVERAGE.json` changes. It is not merged into this branch or into main.
- **Goal:** keep 0.9.1's logic, functions, settings, actions and IDs, and draw everything like the HTML prototype (`docs/collab/prototype/`).
- **Needs Native DLL Rebuild:** `yes`. The release (version bump, DLL, tag, main) stays with you.

### What changed, by area
- **Kit** (`dolly_rail_kit`, `dolly_rail_fields`, theme): kit.css values for buttons, dropdowns, segmented controls, sliders (solid disabled thumb), checkboxes (ticked `#29292D` with rim `#5D5D5D`, unticked `#17171A` with rim `#666972`), steppers in the bar look, hint boxes (`#8B8B93`), tooltips (0.30 s / 0.30 s), Oracle titles.
- **Replay bar** (`dolly_rail_transport`, `dolly_rail_loop`): docked 28 px above the bottom with 20 px gaps; Customise and Shortcuts panels as in the prototype (Full / Minimal / Mine presets, anatomy, rows light their part on the bar); crisp 1 px rims; the readout takes h:mm:ss, mm:ss, seconds or a tick. The In/Out set underline, marks, kill pins and menus keep 0.9.1's behaviour and IDs.
- **Anim dock** (`dolly_anim_panel`, `dolly_clip_popup`): prototype track order (Camera / Cuts, actors, Music, Voice, SFX, Face, Stage FX). The audio rows sit in the lanes, and opening them never scrolls the Camera row away. Prototype clip look; Voice / SFX waveforms after the clip name (a quiet 5 px band along the bottom when the name is cut); Duck depth; Solo / Mute; one badge label source (OK / Retarget / Additive / Static).
- **Curves** (`dolly_curve_panel`): prototype card, lane-height side bar, Speed view with Fit, key diamonds, output time in the Speed tooltip. Customise / Minimal hide parts per the prototype's parts list.
- **Replay drawers** (`dolly_rail_drawers`): Camera, Follow, Bone, Look, Campaths, Export and Settings restyled, with end dividers and stable `###` IDs. Campaths undo / redo have a 24 px hit box.
- **Stage drawers** (`dolly_rail_drawers`, `dolly_sandbox_scene_ui`, `dolly_studio_panel`): Scene, Library, Weather, FX and Rig restyled. FX categories are a segmented control again (same ID).
- **Rail** (`dolly_rail_panel`, `dolly_ui_layout`, `dolly_camera_pip_ui`): rail motion (make room, then wipe). Stage drawers reach over the dock, and the bar fades under them. The view tools sit at the pills' top and stay clear of the bar. The top-rail handover is bounded.

### Checks (overlay_smoke on a hidden desktop, Oracle font present)
- **Pass (exit 0):** default smoke, `--rail-hook-check`, `--rail-check`, `--kara-check`, `--collab-check`, `--rail-stage`, `--rail-studio`, `--collab-preview`, `--wave1-preview`, `--rail-motion`, `--rail-ui-fixes`, `--rail-rig`, `--rail-gizmo`, `--rail-anim`, `--kara-preview`.
- **Fails: `--rail-left`** ("Combo pick: the dropdown did not open: ##sandbox-filter"). It fails the same way on an untouched `v0.9.1-beta` build (checked tonight), so this branch did not cause it. The test picks Filter::Characters (index 8) from a props list that has had 8 entries since 0.8.5, through a Library tab that the rail layout hides.
- **Not built or run:** the other test programs (only overlay_smoke was built). In `clip_browse_tests.cpp` only the three expected badge words changed.
- **Tests:** where a check asserted an old look that the prototype changes, it was updated to the prototype value. The logic review found no weakened logic check; there are more checks than in 0.9.1.
- **Build note:** this machine's ninja recorded no header dependencies (localized `/showIncludes` prefix). After a header-only change, delete the overlay_smoke objects before trusting a run.

### Prototype parts with no code (not added; your call)
- Replay bar: Customise "Drawers" column; Skip back / forward (Shift+, / Shift+.); step size on right-click; Alt+drag a camera's time; Z for Zoom to In and Out; per-part right-click "Hide" menu; In..Out red past 120 s.
- Anim: locks on the audio rows; "Loop" in Browse clips details.
- Curves: In/Out band on the ruler; Loop for Replay playback.
- Camera: Updates/s. Export: RenderLock `.crav` section.
- Scene: "Attached to" for characters and lights. FX: the animated Preview (0.9.1's 3D FX browser stays).
- Kit: the disclosure height spring and the slider value glide.

### Kept from 0.9.1 (not in the prototype), restyled
- Replay bar: Customise tool in the tab, bar grip, bar menu rows (Shortcuts, Hide the timeline, Reset bar position), player menu with K/D, kill tooltip, editable readout.
- Anim: hero portraits, the Cuts row and "+ Cut", Duck / S / mute buttons, the Face row, the Sync pill, extra Add menu rows.
- Curves: the FOV box, Play / Stop cinematic, the "Custom" ease, blocking reasons in the graph.
- Drawers: Camera rigs and guides, Stop / restore, Stage Timescale, Look extras, Export Blur / .blend / Lift to Stage / Sky / Clean plate, the Campaths clear-all confirm, the Rig extras, the Scene extras, Weather Stage FX / Sky / Lens.
- Rail: the bottom-left status chip, the PiP placeholder, pill drag and reorder, the view tools' menus.

### Decisions made overnight (design doubt: prototype; behaviour doubt: 0.9.1)
- Curves: Customise / Minimal hide parts per the prototype's parts list. `kMinimalBarMask` is the same as 0.9.1.
- Stage FX categories: a segmented control, as in 0.9.1 (the first pass had made it a dropdown).
- Voice / SFX waveforms kept (people find speech by them), drawn after the clip name.
- Anim audio rows never auto-scroll, so Camera stays the first row (Kara: cameras are never hidden).
- The Jump menu closes after a toggle (0.9.1).
- Shortcuts captions "Loop range" and "Right-click the bar" kept, because they are true for 0.9.1.
- Dock gap 28 px; the legacy Unified Studio test layout keeps 8.

### Still open (small)
- Curves card is 340 px; the prototype is 355. Change the fixed 341 in `dolly_rail_transport.cpp` (`docked_transport_height`, `target_design_h`) to 187 + lane + max(136, 4 x lane), so the graph gets its 136 px and the side bar can grow the docked lane.
- FX categories: at 265 px four names are shortened with "...". Hug the labels with less padding, or use two rows.
- Music waveform: the prototype is one flat grey (`#59595F`); ours has a brighter played part and core.
- Replay card rim is 1.5 px (prototype 1 px), so its contents sit 1 px high.
- Checkbox gap 5 px for "Pause after capture" and "Hero wakes" (the kit gap is 8).
- Look: no end divider under the left column. Curves expand icon is mirrored. The PiP "Capture" label uses Oracle; it should be Inter 500.
- Segmented: hit cells are equal shares, but the selected item is drawn wider.
- A double-click on the Curves value labels also re-docks a moved bar. Fit in the Speed view resets the other curve views.
- A few ImGui IDs differ from 0.9.1 (sandbox "Include in players", Settings sliders, `##curve-fullscreen`, Customise presets). Nothing saved uses them.
- The FOV box is 66 px (prototype 64): the kit DragField leaves width - 26 for centred text.
- The Settings drawer (tab 9) can't be opened in 0.9.1: the layout loader swaps 9 for 14. Keep or remove?
- Add the U+2026 / U+2013 glyph ranges; an InputField "soft" option; `widths[]` says FX 810 but the content is 680; Look particle presets stay clickable while particles are off; `--rail-check <dir>` stops at shot 13.

---


## Kara's check of 0.9.0-beta (2026-12-19): fix these first

Checked against `docs/collab/prototype/`, using Kara's in-game screenshots (not committed) and the `origin/main` code. Thank you, most of the prototype made it in.

**Keep (Kara agrees)**
- Ticked checkboxes grey (`#29292D`, `#5D5D5D` rim, white tick).
- **Customise** as a button in the top bar (easier to find than the prototype's right-click), and its panel: Full / Minimal / Mine, Reset, an eye per part.
- The grab handle on the bar.
- Hero portraits and fold chevrons on hero rows in Anim.
- The empty-timeline hint ("Place a character or a prop in the Scene drawer to animate it.").
- The Asset browser drawer.
- Lift to Stage now up to 300 s, and Delete only removes a Scene object when the 3D view owns the keys: both fixed, thanks.

**Fix**
1. **Everything draws about 12 % too small.** `rail_layout_scale()` (`native/src/dolly_rail_panel.cpp`) is `min(width / 1920, height / 1080)`: on a 16:10 screen at 150 % Windows scale that gives 1.33, not 1.5. Text measured about 14 % smaller than the prototype, controls about 12 %. Please follow the display scale (DPI) so it matches the prototype at the same Windows scale.
2. **Anim rows are too short:** `kClipLane 28`, `kKeyLane / kCameraLane / kFxLane 24` (`dolly_anim_panel.cpp`). The prototype's rows are about 36. The lane-height slider is also missing in Stage Anim.
3. **Row names are in VALVE Oracle.** Anim lane names use `Role::Label`, which `dolly_rail_kit.cpp` draws in Oracle. Oracle is for section titles only. Row names should be Inter, not bold.
4. **Stage tabs** show only `Anim | Curves` (the `stage_ui_` branch in `dolly_rail_transport.cpp`). Keep `Replay | Curves | Anim` in both modes, as in the prototype.
5. **Outliner** (with its count) is missing from the top bar. Keep it next to Customise.
6. A floating **"All"** label in the middle of the Anim toolbar: remove it.
7. The **loop** button uses a single round arrow, which reads as reset. Use the prototype's loop arrows.
8. Remove the **"+ FX"** pill from the Stage FX row. Add ▾ → Stage effect already does it, and no other row has its own add button.
9. Remove the **"Cam A ▾"** dropdown on the camera row: there is only one camera.
10. **Clip names** are faint grey on purple (hard to read). Use the prototype's clip text colour.
11. **Locks:** some rows show a filled grey lock box, others an outline lock. Use one look, the prototype's outline lock.
12. **"Paradox ..."** is cut with a space before the dots. Use "Paradox…".
13. The **playhead** runs down through the zoom bar and crosses the empty-timeline hint. The zoom bar has no key marks or playhead tick. Both should match the prototype.
14. In drawers, body text ("Placement options", its summary, "Surface", "Snap grid (16 units)", card names) is about 4–5 % smaller than the title and tabs compared with the prototype.

15. **Hints must all look the same.** Today they come in three looks:
    - The placement hint is a box with an (i) icon ("Drag a prop or light into the scene to place it.").
    - Rig's empty state is plain dim text under the title ("Place a hero or NPC from the Library to pose it here.").
    - Live FX filter's empty list has two lines inside the list ("Nothing is emitting right now." / "Scrub or play to a moment with effects.").
    - The empty Anim timeline hint is plain text in the lane.

    **Kara chose the box with the (i) icon for every hint.** Use it for Rig, the Live FX filter empty list, the Anim timeline and any other hint or empty state.

16. **Customise shows the same list on every tab.** The four columns are fixed (`kCol0`–`kCol3` in `dolly_rail_transport.cpp`, around line 3370). So with Anim open it still lists Replay parts (Lift to Stage, Resume chip, Player picker, Seek here, Pause after capture, Play cinematic). The Anim parts are missing: Add, Record and key, Clip tools, Blend, View overlays. So are the Curves parts (Camera / Move / Face, Normalize, Fit and expand, Ease, Undo and redo) and Outliner. The prototype lists only the open tab's parts (`PARTS` in the prototype's `index.html`, filtered by tab).
17. **Info icons don't match.** The drawer titles (Asset browser, Live FX filter) use an outline (i), but the bar's info button is a filled grey circle. Use the outline one everywhere, as in the prototype.
18. **Anim row names don't line up.** Hero names start after their portrait, but "Barn light" and "Stage FX" start at the left edge. Give non-hero rows a line icon in the same spot so every name starts at the same x.
19. **Drop the grey "Clip" word** after each hero name. It doesn't add anything, and it's what squeezes "Paradox…".
20. **Ruler numbers bump into the In/Out brackets:** "0 s" touches the In bracket, and "10 s" sits against the Out bracket. Keep the labels clear of the brackets.
21. **A key at 0 s is cut in half** at the lane's left edge (seen on the camera row). Keys at the very start should show whole.

**Please explain (Kara will decide)**
- **"Free / Cam"** on the camera row (view through the camera or free) is useful, but it reads like a label there. Could it live with the Stage view tools?
- The **clip tool** icons and the **right-hand icon group** differ from the prototype: no hand tool, and an extra waveform ▾. What does each do?
- The purple **"Dynamo Singularity"** effect sits on the **Barn light** row while the Stage FX row is empty. Is it on the right row?

---

## From Kara (2026-12-18): build the prototype into the overlay

### 1. The prototype is the spec: `docs/collab/prototype/`

It is a game-free HTML prototype of the whole overlay as Kara wants it: the Replay bar v5 (timeline), every drawer, the Stage view tools, and how they all move. Where this note and the prototype disagree, the prototype wins. Kara will judge your build against it.

**Kara (2026-12-18): the prototype is probably final.** Build it as it is; expect only small fixes from her side, not another redesign round.

- **Open it:** double-click `docs/collab/prototype/index.html` in Edge or Chrome. Or run `python -m http.server 8000` in that folder and open `http://localhost:8000/`. Install Inter and VALVE Oracle for the right fonts; it falls back to Segoe UI.
- **Getting around:** the top bar switches Replay and Stage. Right-click the bar and pick **Customise** to see every part it has. The bar's (i) button lists the shortcuts.
- **Code map:**
  - `index.html`: the Replay bar, the Stage view and its tools.
  - `overlay/js/kit.js` + `overlay/css/kit.css`: the shared controls and tokens. These are the closest match to `dolly_studio_kit.hpp` / `dolly_rail_kit`.
  - `overlay/js/rail.js` + `layout.js`: rail buttons, drawer open and close, saved layout.
  - `overlay/js/motion.js`: every spring, with its numbers.
  - `overlay/drawers/*.js`: one file per drawer.
  - Comments explain each choice. Quoted lines are Kara's own words.
- `heroes/` and `overlay/heroes/` are hero portraits for the mock data only.

### 2. What is new compared with your 0.8.24 overlay

**Replay bar (timeline)**
- **Tabs:** there are three (Replay, Curves, Anim). The Campaths tab is gone, and Seek here sits next to the camera arrows.
- **Top bar:**
  - Kara's top bar is 549 × 45.5. Collapsed, it still shows the current mode's name.
  - The chevron beside it drops the whole timeline out of the window, while the top bar stays.
  - The bar drags anywhere; a double-click sends it home.
- **Cameras and jumps:**
  - Camera numbers never disappear, at any zoom or lane height. Click a number, or Alt-drag it.
  - There are jumps to kills and deaths, zoom to In/Out, and match In/Out to cameras.
  - Fights are tinted in the preview strip.
- **Lanes and marks:**
  - Lanes can be made taller. Numbers, pins, clips, keys and curve dots grow with them.
  - Marks show a pencil on hover. A double-click opens a name box with colours and Delete.
- **Curves:**
  - Click a number to type it.
  - Normalize, Custom ease (after dragging a gold handle), and Speed keys (add, delete, reset to 1x, "Plays for").
  - The X/Y/Z list is plain coloured letters; click one to show only that line. Curves are thin lines with small diamond keys.
  - Only typed values for the Camera curves are new work for you. The rest already exists in the app.
- **Anim:**
  - It starts at 0 s, and its length can be changed (drag the end or type it).
  - Lift to Stage works by In/Out, with a way back.
  - Transitions can be dragged at both edges.
  - The clip tool strip has Split, Slip and Stretch.
  - Right-click a block to give it a colour from the marks palette.
  - The names column is 140 px, with a lock per row.
  - Record is red when on.
- **Blend:** the number scrubs. Drag = 0.005 s per px, Shift is finer, a click types, Esc puts it back.
- **Customise:**
  - It hides any part of the bar, plus drawer buttons, side strips and the view ring.
  - Presets are Full, Minimal and Mine (Mine remembers your own hidden set).
  - While it is open, clicking parts on the bar never hides them.
  - Customise and the shortcuts panel drag by their background, snap to the middle, go home on a double-click, and remember their place across restarts.

**Drawers and rail**
- **Over the bar:** drawers may lie over the bar and reach the window bottom. The bar fades to 40 % under them, and comes back on hover, while dragging, or with its own menus open.
- **Stacking:** last used is on top. Open or press a drawer and it comes over Customise or the shortcuts panel; press one of those and it comes back over.
- **Replay drawers** open like Stage: first the neighbouring pills glide aside, then the drawer wipes down from the top. Closing is the reverse.
- **Stage only:**
  - An open side drawer sends the other buttons of its edge away in a wave, nearest first. The chosen button glides to the centre, then the drawer slides out. Closing reverses it.
  - Replay keeps the other pills visible.
  - Stage side buttons are centred on the window height and reorder by an up-down drag (while no drawer of that edge is open).
  - An open drawer drags along its edge by its handle. It snaps to the middle and is remembered per drawer.
- **Rail:**
  - The camera window button comes before Export in both modes, so Export is last.
  - There is no Settings drawer in the prototype.
- **Camera viewport:** a third right button in Replay, also in Stage.
  - It opens a raw 16:9 window (no title, no x) that draws the scene through the camera path at the playhead.
  - Drag it from the picture and resize it from the corner. Esc or its button closes it.
- **Scene:**
  - A 3D double-click on an object opens the Scene drawer at its Inspector; one click only selects.
  - The Inspector has Drop to ground and a Constraints section.
- **Weather and FX:** Weather has a fourth tab, Particles (the ambient particles). FX has a Preview on the left.
- **Empty clicks:** in Replay an empty click closes all drawers. In Stage it closes only the right-edge drawer. Esc closes all.
- **See-through:**
  - Holding the right mouse button makes the whole overlay see-through; a short right-click is still the menu.
  - Moving an object in 3D by more than 3 px does the same. The camera window stays solid.

**Stage view tools (new for the app)**
- Left and right tool strips (34 px buttons), the all-in-one gizmo, and a view ring on the floor with pan and zoom buttons.
- All of them drag, a double-click sends them home, and they can be removed by right-click or in Customise.
- Clip tools and view overlays share one look: grey fill when on, no bright outline.

**Design system rules (please apply them to the C++ kit too)**
- **Checkboxes:** a ticked checkbox is grey like the bar's: fill `#29292D`, a 1 px rim `#5D5D5D`, white tick. **Never blue.** Unticked keeps your `#666972` rim.
- **Blue** is only for the one primary button per panel, the playhead, and slider fills.
- **Steppers** use the bar's look: one box `[value ⌄ | ‹ ›]`. The value comes first, then a full-height divider, then both arrows together (28 px). This covers Camera Step and View, Bone Target, Weather preset, the Campaths pager, and the bar's player and camera pickers.
- **Lists:**
  - Rows are 34 high (40 with a portrait, 48 with two lines), padding 0 8, gap 8, and a `#29292D` line under each.
  - Selected is `#1F2027`, with no outline and no blue edge.
  - They sit inside a well: field fill, `#29292D` rim, radius 4, 2 px scrollbar.
- **Collapsibles:**
  - Only section-title rows get the chevron in a 24 px box at the row end. Smaller rows keep the small 8 px chevron.
  - Title collapsibles are movable sections (drag, reorder, pop out).
- **Colours:** dim text `#8B8B93`, one red `#E0705F`, key gold `#E8B44A`.
- **Picture pickers** (Bone Target's hero) start the picture 8 px in.

**Motion**
- Use the springs in `overlay/js/motion.js`. Add no overshoot on open or close. Everything is interruptible and respects reduced motion.

### 3. Desktop prompts (Python, in this commit)
- `dolly/ui/question_dialog.py` and `dolly/ui/text_dialog.py`:
  - 24 design px from the window edge to the icon, and to the text and last button, on both sides.
  - The icon is centred on the title's first line.
  - The three-choice quiet button sits under the text column.
  - Buttons stay on the right (Kara's choice).
- **Verified:** `tests/test_window_chrome_dialogs.py` 8/8 PASS.
- **Not verified:** `tests/test_recovery_updater_boundaries.py` could not import on Kara's PC (no `numpy` there); please run it. `test_camera_session_contracts.py` will flag the two changed `.py` hashes. `FORMAL_COVERAGE.json` was not edited from Kara's side, per the relay rules.

### 4. Found while designing (your code, from reading it, not tested in game)
- **Delete in Curves:** with a Scene object selected and the Curves tab in use, Delete can remove the whole Scene object. The `ImGuiKey_Delete` branch in `native/src/dolly_sandbox_scene_ui.cpp` (around line 5017 on `main`) only checks `anim_owns_keys`.
- **Lift to Stage** squeezes the camera path and stops at 10 s (`MAX_SPAN_SECONDS` in `dolly/replay_lift.py`).

### 5. Still waiting for Kara (please don't guess these)
- The motion items marked **ask Kara** (A6, A8, A9, A11, A16, A19, A20 and the rest, listed further down).
- The app's other popups, such as the selected-prop panel, are not designed yet.

### 6. Exact next step (Andrew)
1. Merge `origin/main` (`0.8.36-beta`). The DLL and `build_info.json` conflicts are yours.
2. Add the 79 new files under `docs/collab/prototype/` to `SOURCE_FILES.txt` / `FORMAL_COVERAGE.json` if your tooling needs them.
3. Build sections 2 and 4 into the overlay. Then hand back like last time: the preview exe, screenshots of every changed screen, and a "Kara, please check" table. Set `TURN: KARA` and push.

---

# Earlier: Andrew → Kara handback (0.8.24-beta), kept for reference

## (Then) Tell Kara First: What's New From Main (`0.8.22`–`0.8.24-beta`)

> **Agent instruction (from `UI_RELAY.md`):** Summarize these newly merged features to Kara **before** starting new UI/Figma work, especially because she is starting **timeline polishing in Figma** next.

`origin/main` (`0.8.24-beta`) has been merged into `collab/kara-ui`. Here is what is now live in the codebase and visible in the preview app:

1. **New Anim Timeline Multi-Bus Audio Lanes (`0.8.24-beta` — directly affects Figma timeline polishing!):**
   - The **Anim** tab on the bottom transport now has auto-collapsing **Music**, **Voice**, **SFX**, and **Face** lanes with unified smooth waveforms, **Solo (`S`)** / **Mute** controls per bus, a **`-8 dB` auto-ducking** indicator (FFmpeg sidechain ducking when dialogue plays), clip blocks (`Voice` + `SFX`), and separate stem export.
   - **See it now:** `docs/collab/screenshots/07_new_0824_anim_multibus_audio.png` — and click the **`Anim`** tab inside `DollyOverlayPreview.exe` to inspect the live interactive timeline with sample Music/Voice/SFX/Face waveforms!
2. **New `+ Library → Audio` (In-Game) & Voice & Sound Studio (Desktop) (`0.8.24-beta`):**
   - Indexes Deadlock's stock VPK hero voicelines, abilities, weapons, and official offline VO transcripts with **Character › Partner › Convo** drill-down, spoken-quote search, single-tab filter bar (`Convos / VO / Abilities / Weapons`), inline play/stop, and Oracle typography (`k::Role::Title` / `k::Role::Label`).
   - **See it now:** `docs/collab/screenshots/08_new_0824_library_audio.png` — and open the **Library** drawer → **`Audio`** tab inside `DollyOverlayPreview.exe` to click through sample Character › Partner › Convo transcripts, Abilities, and Weapons!
3. **Face Capture Upgrades (`0.8.24-beta`):**
   - Opt-in local MIT Rhubarb phoneme lip-sync (with optional transcript guidance), 6-DoF head roll/XYZ tracking, spine lean, and a live webcam preview.
4. **Portable `.dlypack` Shot Bundler, Tokenized Output Paths & Categorized Saves (`0.8.24-beta`):**
   - One-click `.dlypack` shot export/import with SHA-256 verification, allowlisted output templates (`{demo}`, `{shot}`, `{hero}`, `{pass}`, etc.), categorized shot saves, and debounced shadow-light drag refresh.
5. **Deadlock Builds 6912 & 6913 Support + Reliability Fixes (`0.8.22`–`0.8.23-beta`):**
   - `DollyNative.dll` now supports the latest Dec 11 Deadlock hotfixes (6912 & 6913), fixes the hideout `cvar_unhide` startup crash (`WinError 10054`), ships direct VPK stand-idle poses, and bundles Mozilla CA roots (`certifi`) so Updater / Steam QR downloads no longer hit SSL errors.

---

## (Then) How to Open the Game-Free Overlay Preview

You no longer need Deadlock running to test layout or motion:

1. Pull `collab/kara-ui` and double-click **`docs/collab/preview/DollyOverlayPreview.exe`** (standalone 6.9 MB Windows DX11 app with automatic WARP fallback — runs the exact production C++ overlay code in a resizable window, no console window).
2. **Controls inside the preview:**
   - **Click / hover / drag** any top-rail or side-edge button, open every drawer (including Settings and Stage FX), click **Stage / Camera** to watch the mode switch both ways, drag buttons along an edge or **across between left & right edges in Stage**, and click **`Anim`** on the bottom transport to see the new `0.8.24-beta` multi-bus audio timeline.
   - **Hotkeys (preview-only, no extra UI added):**
     - `F2` — toggle sample Replay vs Stage data
     - `F3` — toggle Unified Studio layout (to inspect A3 card springs)
     - `F4` — toggle Reduced Motion
     - `F5` — reset rail layout to defaults (layout persists in `preview-layout.ini` beside the exe so you can test restarts)
     - `Esc` — close open drawers / cancel drag

---

## (Then) Kara, please check

Screenshots and 60 Hz motion contact strips are committed in `docs/collab/screenshots/`:

| What changed | Where to see it | What to check |
|---|---|---|
| **Standalone game-free preview** | `docs/collab/preview/DollyOverlayPreview.exe` | Opens cleanly in a normal resizable window; covers Replay, Stage, FX, Settings, Anim multi-bus timeline, hover, drag, and mode switch without Deadlock. |
| **FX moved to Stage left edge** (Spec §1) | `03_stage_layout.png`, `04_stage_fx_open.png`, `05_stage_scene_open_5btn.png`, `strip_02_fx_open_close.png` | Default order is `Scene, Library, Weather, FX, Rig`; FX uses the wide two-column drawer width (`Live FX filter` + `Ambient particles / Stage FX`); Replay FX remnant removed; Quick Search `"FX filter"` & hotkey open Stage FX; legacy 4-button Stage INI saves auto-migrate by inserting FX after Weather; all 5 left buttons stay in the vertical keep-visible band when a drawer opens. |
| **Drag between edges in Stage** (Spec §7) | `06_stage_cross_edge_reordered.png`, `strip_03_stage_drag_push_cross.png` | Drag any Stage button across to the opposite edge; keeps Section 2 vertical band fit on both edges and persists across restart via `preview-layout.ini`. |
| **Unchecked checkbox rim ≥ 3:1** | `02_replay_settings_open.png`, `04_stage_fx_open.png` | Shared `k::Checkbox` border raised to `#666972` (~3.46:1 against `#0f1012` card, ~3.30:1 against `#16171a` field). Visible in Settings, FX (`Enable particles`), and transport (`Pause after capture`). |
| **Motion H-items (`A1`, `A2`, `A3`, `A4`)** | Live in `DollyOverlayPreview.exe` + `strip_02_fx_open_close.png` | **A1/A2:** Replay & Stage drawer heights now use critically-damped `Spring` (`omega 19.5`, no wall-clock cubic tween); scroll decided from target height. **A3:** Studio card heights use `Spring` (`omega 19.5`, clamped `dt`). **A4:** Kit widget hover/press colors (`Button`, `ChevronButton`, `DisclosureRow`, `InfoIcon`, `InfoButton`, `studio_kit` `icon_button`/`pill`) and rail icons use `k::Fade` (`35 ms` in / `100 ms` out, instant press); Checkbox & Tab keep zero hover fill. |
| **Motion drag & polish (`A5`, `A7`, `A8` slot/drag, `A17`, `A18`, `A21`)** | Live in `DollyOverlayPreview.exe` + `strip_03_stage_drag_push_cross.png` | **A5:** Coupled contact push (`5->2 px` gap with `e*10/(10+e)` give) + half-pitch `35 px` hop + `rail wall` rubber band. **A7:** 100 ms `(time, pos)` ring-buffer throw velocity (`0` if idle > 40 ms) + `0.1 s * v` projection. **A8:** Slot make-room springs preserve velocity on retarget (`keep_velocity = true`). **A17:** `(i)` icon hover changed from blue to `text_dim -> text_primary`. **A18:** `slack` offset decay removes the 5 px jump on drag start. **A21:** Deleted unused legacy cubic `Motion`/`Height` tweens. |
| **New `0.8.24-beta` Anim Multi-Bus Audio + Voice/SFX clipping fix** | `07_new_0824_anim_multibus_audio.png` + `Anim` tab in `DollyOverlayPreview.exe` | Check the Music / Voice / SFX / Face lanes, `-8 dB` duck pill, Solo/Mute controls, realistic waveforms, and the fixed `14 px` Voice/SFX clip headers (`smoke_bomb_cast` underscores and `y` descenders no longer clip; SFX lane raised to `36 px` so its waveform has full breathing room). |
| **New `0.8.24-beta` `+ Library → Audio`** | `08_new_0824_library_audio.png` + Library → `Audio` tab in `DollyOverlayPreview.exe` | Check the single-row filter bar (`Search quotes...`, `Convos / VO / Abilities / Weapons`, `All heroes`), Character › Partner › Convo drill-down (try clicking **Haze → Seven → Convo 01**), and Oracle typography. |

### Skipped on Purpose (Waiting for Kara's Answers)
Every item marked **ask Kara** in `docs/collab/KARA_MOTION_GUIDE.md` was intentionally left untouched:
- **A6** (drop/throw overshoot with zero-overshoot clamp off)
- **A8** (keeping momentum on open/close drawer reversal)
- **A9** (changing drawer content fade-in from 0.50 to 0.35 & input gate from 0.96 to 0.60, which updates a locked test)
- **A11** (overlapping mode-switch phases from ~1.07 s down to ~0.65 s — see `strip_01_mode_switch.png` for the current 3-phase timing)
- **A16** (hover-only gray fills on scrub pills / menu rows / studio rows)
- **A19** (tooltip hover delay & fade)
- **A20** (keeping color/opacity fades under Reduced Motion, which updates a locked test)
- Close speed change, Checkbox/Tab checked fade, value knob glide (`4.10`), and Windows `SPI_GETCLIENTAREAANIMATION` auto-detect (`4.11`).
- **M-items deferred for next pass** once Kara reviews the preview: `A10` (`BeginCollapsible` disclosures), `A12` (dropdown/menu fade-out), `A13` (Anim waveform drawer spring — good to coordinate with Kara's upcoming Figma timeline polish!), `A14` (transport dock drag slack/spring), `A15` (outliner drag-to-reparent).

---

## (Then) Verified / Not Yet Verified
- **Native builds (MSVC Release x64):** `DollyNative.dll`, `overlay_smoke.exe`, and `DollyOverlayPreview.exe` all built cleanly.
- **Native automated checks (all PASS):**
  - `overlay_smoke.exe` (full DX11 WARP overlay/layout/picker/PiP smoke)
  - `overlay_smoke.exe --collab-check`
  - `overlay_smoke.exe --rail-hook-check`
  - `overlay_smoke.exe --kara-check` & `--kara-preview` (v2 spec: FX in Stage, 5-button fit, checkbox `#666972` rim, A5 contact push + half-pitch hop, cross-edge drag + INI persistence + legacy 4-button Stage INI migration)
  - `DollyOverlayPreview.exe` standalone launch/render/clean-close smoke PASS.
- **Python CI checks (all PASS):**
  - `source_files` + `validate_publish_body` (`0.8.24-beta`, 1875 source files)
  - `test_camera_session_contracts.py` (6/6 PASS — `FORMAL_COVERAGE.json` reconciled for the 9 modified C++ files)
  - `test_build_tooling.py`, `test_replay_tracks.py`, `test_ingame_audio_bus.py` (48/48 PASS).
- **Not yet updated:** Legacy pre-spec tests inside `overlay_smoke --rail-check` that assume old Replay Campaths-on-right / Scene-in-Replay layout (still intentionally deferred until Kara signs off before merging PR #58 to `main`).

## (Then) Exact Next Step (Kara)
1. Review the **"What's New From Main (`0.8.22`–`0.8.24-beta`)"** summary above — especially `07_new_0824_anim_multibus_audio.png` and `08_new_0824_library_audio.png` before your Figma timeline polishing.
2. Open **`docs/collab/preview/DollyOverlayPreview.exe`** and review the screenshots/motion strips in `docs/collab/screenshots/` against the **"Kara, please check"** table.
3. Reply with your decisions on the **ask Kara** motion items (and any Figma timeline specs / tweaks), flip `TURN:` back to `ANDREW`, and push `collab/kara-ui`.
