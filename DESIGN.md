---
version: alpha
name: Dolly-blue
description: "The visual system for Deadlock Dolly: a dark cinematic editing suite that sits beside, and inside, a running game. Near-black neutral surfaces, white and gray Inter text, one cobalt accent for the action or value in use, gold for camera keys, and hand-cut artwork that moves in held poses. It describes the desktop app built with pkg/ui and the in-game overlay it has to match."

# Desktop colors. Source: TOKENS in dolly/ui_theme.py. Names match the source, with hyphens.
colors:
  # Window and panels
  bg: "#070809"
  panel: "#0f1012"
  panel-alt: "#17171a"
  field: "#17171a"
  notes-pane: "#151718"
  rail: "#0b0c0e"
  rail-hover: "#1e1e1e"
  edge: "#29292d"
  card-edge: "#161616"
  card-edge-pinned: "#373737"
  # Text
  text: "#ffffff"
  strong: "#ffffff"
  muted: "#a6a6a6"
  dim: "#5d5d5d"
  # Action
  accent: "#2f5cb7"
  accent-hover: "#3d6cc9"
  accent-active: "#284f9d"
  accent-ink: "#ffffff"
  button: "#29292d"
  button-hover: "#34343a"
  button-active: "#222226"
  selected: "#29293f"
  selected-ink: "#ffffff"
  selected-edge: "#2f5cb7"
  selected-blue: "#2f5cb7"
  track: "#29292d"
  scroll-hover: "#34343a"
  # Status
  status-ready: "#a6a6a6"
  status-busy: "#2f5cb7"
  status-error: "#e0705f"
  danger: "#e0705f"
  warn: "#d9bd76"
  warn-bg: "#332f22"
  # Disabled
  disabled-bg: "#17171a"
  disabled-fg: "#5d5d5d"
  field-disabled: "#131416"
  muted-disabled: "#5b5b5c"
  text-disabled: "#878889"
  edge-disabled: "#1c1d20"
  accent-disabled: "#1f3665"
  # Curves and keys
  curve-x: "#50aaff"
  curve-y: "#a9c3a4"
  curve-z: "#96b9d6"
  curve-rotation: "#d7c27f"
  curve-before: "#b8c5cb"
  curve-key: "#6496fb"
  camera-marker-selected: "#e8c879"
  keycap: "#a2adb4"
  keycap-ink: "#12161a"
  # Backdrop and sidebar
  stage-top: "#111827"
  backdrop: "#08090b"
  backdrop-shard: "#0a0c10"
  backdrop-rim: "#111316"
  sidebar-top: "#121a2a"
  sidebar-edge-top: "#2e2e2e"
  sidebar-edge-bottom: "#060709"
  nav-selected-to: "#101626"
  nav-idle-to: "#000000"
  # Window bars
  titlebar-left: "#101827"
  titlebar-right: "#0a0e14"
  titlebar-line: "#252525"
  bar-line-clear: "#2c2d30"
  linkbar-left: "#090a0b"
  linkbar-right: "#050709"
  linkbar-line: "#191919"
  linkbar-ink: "#222222"
  caption-tint: "#ffffff"
  caption-close: "#c42b1c"
  # Unselected tabs, inherited from the classic overlay
  tab-dim: "#181d21"
  tab-dim-selected: "#243033"
  tab-dim-overline: "#3d5f5a"

# In-game additions. Source: native/src/dolly_rail_theme.hpp and dolly_curve_panel.cpp.
# Every other in-game color is the desktop token of the same role.
colors-overlay:
  field: "#0e0e0e"
  field-soft: "#17171a"
  list-selected: "#1f2027"
  list-hover: "#17171a"
  tab-selected: "#29292d"
  thumb-placeholder: "#26272d"
  text-dim: "#8b8b93"
  text-hover: "#d4d4d8"
  icon-disabled: "#5d5d5d"
  primary-shortcut: "#9398a8"
  border-chip: "#1b1b1b"
  check-rim: "#666972"
  check-on-rim: "#5d5d5d"
  key-gold: "#e8b44a"
  pin-kill: "#d4d4d8"
  pin-death: "#ff727a"
  playhead: "#ffffff"
  timeline-stroke: "#373737"
  axis-x: "#f0525a"
  axis-y: "#7dc242"
  axis-z: "#4c8df6"
  axis-w: "#e9a23b"
  curve-ninth: "#6fd3c8"

typography:
  wordmark:
    fontFamily: "VALVE Oracle Medium, Inter SemiBold, Segoe UI Semibold"
    fontSize: 21px
  page-title:
    fontFamily: "VALVE Oracle Medium, Inter SemiBold, Segoe UI Semibold"
    fontSize: 21px
  card-title:
    fontFamily: "VALVE Oracle SemiBold, Inter SemiBold, Segoe UI Semibold"
    fontSize: 15px
    lineHeight: 18px
  sticker:
    fontFamily: "VALVE Pulp Bold, Inter Bold, Segoe UI Black"
    fontSize: 16px
    textTransform: uppercase
  body:
    fontFamily: "Inter, Segoe UI"
    fontSize: 12px
  small:
    fontFamily: "Inter, Segoe UI"
    fontSize: 11px
  icon:
    fontFamily: "Segoe Fluent Icons, Segoe MDL2 Assets"
    fontSize: 13px

rounded:
  tag: 3px
  control: 4px
  popup: 6px
  card: 6px
  bubble: 7px
  modal: 10px
  rail-tab: 31px

spacing:
  tight: 5px
  row: 10px
  card-gap: 15px
  column-gap: 20px
  card-pad: 20px
  page: 40px
  page-narrow: 24px

sizes:
  window: "1200 x 810px"
  control: 30px
  control-overlay: 34px
  table-row: 36px
  menu-row: 28px
  sidebar: 190px
  nav-row: 40px
  window-bar: 29px
  main-column: 613px
  side-column: 297px

motion:
  ease: "1 - (1 - t)^3"
  hover-in: 120ms
  hover-out: 180ms
  press: 120ms
  slide: 200ms
  wheel: 140ms
  edge-fade: 150ms
  notice-in: 220ms
  boil: 500ms
  resize-settle: 250ms

components:
  card:
    backgroundColor: "{colors.panel}"
    border: "1px solid {colors.card-edge}"
    rounded: "{rounded.card}"
    padding: "{spacing.card-pad}"
  button-primary:
    backgroundColor: "{colors.accent}"
    hover: "{colors.accent-hover}"
    pressed: "{colors.accent-active}"
    textColor: "{colors.accent-ink}"
    rounded: "{rounded.control}"
    height: "{sizes.control}"
  button-secondary:
    backgroundColor: "{colors.button}"
    hover: "{colors.button-hover}"
    pressed: "{colors.button-active}"
    textColor: "{colors.text}"
  button-quiet:
    backgroundColor: none
    textColor: "{colors.muted}"
    hover: "{colors.text}"
  field:
    backgroundColor: "{colors.field}"
    textColor: "{colors.muted}"
    caret: "{colors.text}"
    rounded: "{rounded.control}"
    height: "{sizes.control}"
    padding: "0 13px"
  dialog:
    backgroundColor: "{colors.bg}"
    padding: "24px 22px 24px 20px"
---

# Deadlock Dolly design system

This guide defines how Dolly looks and behaves. It covers two surfaces:

- the **desktop app**, built with `pkg/ui`, which this guide specifies in full;
- the **in-game overlay**, drawn by the native Windows helper. The desktop app must match it, so its measurements are recorded here as facts to match.

The values come from the shipped interface. Each section names the file that owns them. When this guide and the source disagree, check the running app, then fix whichever one is wrong. Proposals that change today's behavior are marked **Change**.

All sizes are design pixels at 100% scale unless a unit says otherwise.

## Product character

Dolly is a cinematic editing suite for Deadlock. People use it for long sessions, with a game running next to it or underneath it, to place cameras, pose characters, shape curves and export footage. The picture is the work. The interface stays dark, neutral and quiet so that the picture is the brightest and most colorful thing on screen.

Four traits carry the identity:

1. **Neutral near-black chrome.** Window `bg` `#070809`, cards `panel` `#0f1012`. The grays are close to neutral so they do not tint the user's judgment of color.
2. **One cobalt accent.** `accent` `#2f5cb7` marks the main action, a filled value or an active connection. If two things on a card are blue for different reasons, one of them is wrong.
3. **Gold means a camera key.** `key-gold` `#e8b44a` on timelines, `camera-marker-selected` `#e8c879` for the selected marker. Gold is never decoration.
4. **Cut-paper artwork.** A dark shard behind the page and tilted sticker buttons hold a pose, then snap to the next one. This is the one expressive part of the interface, and it stays at the edges, away from the controls.

The interface design is by Kara ([@ux-kara](https://github.com/ux-kara)). Dolly is made by [Cravvnn](https://github.com/cravvnn). The link bar credits both.

## Writing

- Name the action and its object: **Open replay in Dolly**, **Open stage in Dolly**, **Save & start fresh**. Avoid **OK** when a verb fits.
- Use sentence case for labels, buttons and messages. Card titles may use title case, as they do today: **Launch Setup**, **Shot Playback**. Stickers are uppercase.
- State the result, then what to do. "Finish recording before editing cameras." is a complete notice.
- Put units beside the field, not in the label: `s`, `x`, `u`.
- Put background detail in an info bubble. Put anything the user must know before acting on the card itself.
- Write a shortcut the way the binding prints it: `Ctrl+Alt+K`.

Two pairs of words change with the mode. Replay mode says **Speed**; Stage mode says **Timescale**. Replay mode shows **Follow** and the **Replay** dock tab; Stage mode hides **Follow** and disables the **Replay** tab, with the reason in its tooltip.

## Color and surfaces

Desktop tokens live in `TOKENS` in `dolly/ui_theme.py`. The in-game rail receives the same values through `tools/generate_ui_tokens.py`, which writes `native/src/dolly_rail_tokens_generated.hpp`. Add or change a color there, never in a control.

`NATIVE_TOKENS` in the same file is an older teal and graphite palette. It is used by the classic overlay, which users get with `DOLLY_OVERLAY_UI=classic`. Do not use it for new work. The desktop palette inherits a few of its values, and they are listed below.

### Surfaces

| Token | Value | Use |
| --- | --- | --- |
| `bg` | `#070809` | Window and dialog base |
| `panel` | `#0f1012` | Cards, menus, tables, the dock |
| `field`, `panel-alt` | `#17171a` | Inputs, keycaps, info bubbles, disabled button plates |
| `notes-pane` | `#151718` | Release highlights inside the update notice |
| `rail` | `#0b0c0e` | Base tone for rails |
| `rail-hover` | `#1e1e1e` | Start of a sidebar row's hover fade |
| `edge` | `#29292d` | Popup borders, scrollbar thumb, checkbox border |
| `card-edge` | `#161616` | The 1 px border of a card and dividers inside it |
| `card-edge-pinned` | `#373737` | The border of pinned and floating surfaces: the playback card and the in-game dock |

Surfaces are separated by small steps. A field on a card has a contrast of only 1.06:1, and a card edge 1.05:1. That is intentional for calm chrome, but it means **a surface step alone never identifies a control**. Its text, icon or placeholder must do that.

### Text

| Token | Value | On `panel` | Use |
| --- | --- | --- | --- |
| `text`, `strong` | `#ffffff` | 19.0:1 | Titles, button labels, selected rows, live values |
| `muted` | `#a6a6a6` | 7.8:1 | Labels, field values at rest, supporting text |
| `dim` | `#5d5d5d` | 2.9:1 | Placeholders, disabled labels, idle info icons, version text |

`dim` is below the 4.5:1 needed for body text. The in-game rail already uses a lighter `text-dim`, `#8b8b93` at 5.6:1.

**Change:** in `pkg/ui`, use `#8b8b93` for any dim text that a person has to read, such as hints, placeholders and the version line. Keep `dim` for disabled text and idle decoration.

### Action and state

| State | Tokens | What accompanies the color |
| --- | --- | --- |
| Main action | `accent` `#2f5cb7`, hover `#3d6cc9`, pressed `#284f9d`, ink `#ffffff` | A verb |
| Other action | `button` `#29292d`, hover `#34343a`, pressed `#222226` | A verb |
| Selected choice | `selected` `#29293f` fill with `text` | Position, or a tick for toggles |
| Ready | `status-ready` `#a6a6a6` | The status line's words |
| Busy | `status-busy` `#2f5cb7` | The status line's words, plus the progress line |
| Error | `status-error`, `danger` `#e0705f` | What failed and what to do |
| Warning | `warn` `#d9bd76` on `warn-bg` `#332f22` | A triangle with "!" and a sentence |
| Disabled | The `*-disabled` tokens | The reason, in an info bubble or beside the control |

White on `accent` is 6.3:1, so it works for labels. `accent` on `panel` is 3.0:1: enough for a filled shape or a thick line, not for text. When blue text or a thin line is needed, use `curve-key` `#6496fb`, which is 6.6:1.

Disabled controls look like the normal control at 50% opacity over `panel`. The desktop palette ships those mixes as opaque colors because Tk could not blend: `field-disabled` `#131416`, `muted-disabled` `#5b5b5c`, `text-disabled` `#878889`, `edge-disabled` `#1c1d20`, `accent-disabled` `#1f3665`. `pkg/ui` can blend, so apply `Style.opacity` 0.5 to the control instead, and keep the tokens for places that sit on another surface.

### Timeline and curve colors

These colors identify data. Do not reuse them for chrome.

| Item | Value | Where |
| --- | --- | --- |
| X, Pitch | `#f0525a` | In-game curves and gizmos |
| Y, Yaw | `#7dc242` | In-game curves and gizmos |
| Z, Roll | `#4c8df6` | In-game curves and gizmos |
| Aspect ratio, fourth channel | `#e9a23b` | In-game curves |
| Ninth channel color | `#6fd3c8` | In-game curves |
| Camera and pose keys | `#e8b44a` | Timeline diamonds, favorite stars |
| Playhead | `#ffffff` | All dock views |
| Kill marker | `#d4d4d8` | Replay dock |
| Death marker | `#ff727a` | Replay dock |
| Desktop curves X, Y, Z | `#50aaff`, `#a9c3a4`, `#96b9d6` | Camera Curves card |
| Desktop rotation, before-edit | `#d7c27f`, `#b8c5cb` | Camera Curves card |

The desktop graph and the in-game graph use different axis colors today, so the same channel changes color when a user switches between them. **Change:** use the in-game axis colors in the `pkg/ui` graph.

Always print the channel name beside its color. Red and green are not enough to tell X from Y for every user.

### Opacity

Chrome over the game is mostly **opaque**. Drawers, rail tabs and the dock paint solid `panel`. The game shows through the gaps between them, and through the whole overlay when the user is working in the viewport.

| Opacity | Use | Source |
| --- | --- | --- |
| 100% | Drawers, rail tabs, dock, cards, dialogs | `dolly_rail_panel.cpp`, `dolly_rail_transport.cpp` |
| 88% | The "Piloting" light banner | `dolly_sandbox_scene_ui.cpp` |
| 60% | `bg` scrim behind the palette, settings and other in-game modals | `dolly_studio_panel.cpp` |
| 50% | Disabled controls | `dolly_rail_kit.cpp` |
| 40% | The dock while a drawer overlaps it; a disabled sticker | `dolly_rail_panel.cpp`, `stickers.py` |
| 30% | All overlay chrome while the right button is held, or while a gizmo, ring or limb is dragged | `dolly_rail_panel.cpp` |
| 14% | All overlay chrome while an asset is dragged into the scene | `dolly_rail_panel.cpp` |

Fading the whole overlay during a viewport gesture is a core behavior. It gives the user the full picture at the moment they need it, without closing anything.

### Backdrop

The desktop page sits on artwork in three layers (`dolly/ui/backdrop.py`):

1. a vertical gradient from `stage-top` `#111827` to `bg` `#070809`;
2. a still picture: photo, ink wash, sigil and halftone rim, stored at 1010 by 810;
3. the dark shard, a polygon in `backdrop-shard` `#0a0c10` with eight hand-cut poses.

The backdrop is fixed to the window. Cards scroll over it. Text on the bare backdrop is limited to the page header, status line, footer links and feedback lines. Everything else goes on a card.

The sidebar has its own gradient, starting at `sidebar-top` `#121a2a`, with faint statue art from y 260 down. The Shot Playback card has a halftone and magic-circle drawing behind its controls.

The files and their SHA-256 hashes are listed in `assets/ui/manifest.json`. Verify each file before use. If the set is missing or changed, draw the gradient and the shard's design pose and carry on. See `assets/README.md` for the artwork's license terms.

## Typography

| Role | Face and size | Use |
| --- | --- | --- |
| Wordmark, page title | VALVE Oracle Medium 21 | "Deadlock Dolly", the page header, dialog titles |
| Card title | VALVE Oracle SemiBold 15 on an 18 px line | Card headings |
| Sticker | VALVE Pulp Bold 16, uppercase | START, CANCEL, STOP/RESTORE |
| Body | Inter 12 | Labels, fields, buttons, menus |
| Small | Inter 11 | Version line, details, tags |
| Icon | Segoe Fluent Icons 13 | Info, chevrons |

The in-game overlay uses six roles: Body Inter 12, Body Medium Inter Medium 12, Small Inter 11, Chip Inter Medium 11, Title Oracle 18 and Label Oracle 12.

Rules:

- **Inter ships with Dolly.** Regular, Medium, SemiBold and Bold are in `assets/fonts/inter` under the SIL Open Font License, with its license file.
- **The VALVE faces never ship.** They are used only when Windows already has them, or when Dolly finds them in the user's own Deadlock install and their size and SHA-256 match (`dolly/ui/fonts.py`). Otherwise the title falls back to Inter SemiBold. Check every layout with the fallback, because many users will see it.
- Text that hugs its box is measured with the font in use. Never size a button from a character count.
- The VALVE faces report a shallow descent. The true values are 0.30 em for Oracle and 0.40 em for Pulp. Center titles with those numbers or the descenders clip.
- Use tabular figures for time, frame and coordinate values if the text system supports them. Otherwise give the value a fixed-width box so the row does not shift while it scrubs.
- Long labels end in "…" and show the full text on hover. Paths and replay names also need a way to copy the full value.

## Iconography

- Sidebar icons are drawn in a 16 px cell in two inks: `muted` at rest, `text` when hovered or selected. The sheet (`assets/ui/nav_icons@*.png`) covers seven pages. It has no **Tools** icon yet.
- In-game icons are strokes on a 16 px grid, 1.25 px wide (`dolly_studio_kit.hpp`, `dolly_rail_icons.cpp`).
- The Dolly mark is 22 px beside the wordmark, with 33 and 44 px versions for larger scales.
- An icon without a label needs a tooltip and an accessible name. Rail tabs show their name on hover.

## Spacing, sizing and scale

| Token | Value | Use |
| --- | --- | --- |
| `tight` | 5 | Checkbox to label, field to unit |
| `row` | 10 | Between rows, and between controls in a row |
| `card-gap` | 15 | Between stacked cards; card title to content |
| `column-gap` | 20 | Between card columns |
| `card-pad` | 20 | Inside a card |
| `page`, `page-narrow` | 40, 24 | Page margin when the page area is at least 940 wide, and below that |

| Radius | Use |
| --- | --- |
| 4 | Buttons, fields, checkboxes, selected rows, keycaps |
| 6 | Cards, menus, popups, the dock, the update notice |
| 7 | Info bubbles |
| 8 to 10 | In-game help card, command palette |
| 31 | The bottom corners of an in-game rail tab, which hangs from the screen edge |

Desktop controls are 30 px high. In-game controls are 34 px, because they are read at a distance and used over a moving picture. Table rows are 36, menu rows 28, sidebar rows 40.

### Display scale

`dolly/ui/scale.py` owns scaling. The user can choose Auto, 85, 100, 115, 125, 150, 175 or 200%. Auto follows the monitor's Windows setting and never goes below 100%.

- Convert once, at the edge: `int(value * scale + 0.5)`.
- A hairline is `max(1, int(scale))` device pixels, so it stays crisp at 150%.
- Artwork comes in 1x, 1.5x and 2x. Use the largest one that is not larger than the scale.
- Recalculate when the window moves to a monitor with a different scale.

`pkg/ui` already works in points and is per-monitor DPI aware on Windows. Multiply by the user's chosen scale divided by the monitor scale, in one function, and keep every other number in design pixels.

The in-game overlay scales differently: the smaller of width / 1920 and height / 1080, raised to the Windows scale when the 1120 px dock still fits (`rail_layout_scale` in `dolly_rail_panel.cpp`). Text sizes in the two surfaces therefore match in design pixels, not on screen.

## Layout: desktop app

```text
┌──────────────────────────────────────────────────────────┐
│ File  Edit            Untitled shot              _  □  × │ title bar, 29
├────────────┬─────────────────────────────────────────────┤
│ Deadlock   │ Page title                      game status │ header
│ Dolly      │ Subtitle                                    │
│            │ [ Update notice, when there is one ]        │
│ Home       │ ┌───────────────────────┐ ┌───────────────┐ │
│ Camera     │ │ main column, 613      │ │ side, 297     │ │ cards
│ Look       │ │                       │ │               │ │ scroll
│ Scene      │ └───────────────────────┘ └───────────────┘ │
│ Export     │ ┌─────────────────────────────────────────┐ │
│ Tools      │ │ Shot Playback, pinned on some pages     │ │
│ Controls   │ └─────────────────────────────────────────┘ │
│ Settings   │ links                                       │
│            │ ● status              [CANCEL] [START]      │ footer
├────────────┴─────────────────────────────────────────────┤
│ YouTube  Discord │ credits                               │ link bar, 29
└──────────────────────────────────────────────────────────┘
 190          the rest
```

The window opens at 1200 by 810. Its minimum is 920 by 640 plus the two bars, reduced to 90% of the work area on small screens.

### Title bar and link bar

Dolly draws its own title bar (`dolly/ui/window_bars.py`): **File** and **Edit** on the left, the shot name, and minimize, maximize and close on the right, each 42 px wide. Its background runs from `titlebar-left` `#101827` to `titlebar-right` `#0a0e14`. Close turns `caption-close` `#c42b1c` on hover.

It must keep every native Windows behavior: drag to move, snap, double-click to maximize, drag a maximized window to restore it, right-click for the window menu, resize from every edge, and Alt+F4. If a custom bar cannot do all of that, use the standard Windows title bar in dark mode and put **File** and **Edit** in the first row of the page.

The link bar holds the YouTube and Discord links and the credits. Its idle ink, `linkbar-ink` `#222222`, has a contrast of 1.25:1 and is close to invisible until hovered. **Change:** use `#8b8b93`.

### Sidebar

Eight pages in this order: **Home**, **Camera**, **Look**, **Scene**, **Export**, **Tools**, **Controls**, **Settings**. The brand sits above them, with the version and driver state on one line. The rows start at y 121.

- Selected: a 3 px white bar on the left, a fade from `selected` to `nav-selected-to`, white icon and label.
- Hover: a fade of `rail-hover` from 20% to 60%, and the label turns white.
- Selection is immediate. The page, label and icon change at once; only the highlight slides, over 200 ms.
- Keyboard: one Tab stop. Up, Down, Home and End move, Enter or Space opens. The focused row has a 1 px `accent` outline.

### Pages

| Page | Main column | Side column | Playback |
| --- | --- | --- | --- |
| Home | Launch Setup with a **Replay / Stage** switch, then Selected Replay and Replay Library, or Stage Map | None | No |
| Camera | Capture, Cameras, Camera Curves | Selected Camera, Attach Camera | Pinned |
| Look | Animated Tracks, Track Editor | Particles, Citadel Depth of Field, Fixed Values, Debug View | Pinned |
| Scene | Weather, or Objects and lights, chosen by a switch at the top | The matching inspector | Pinned |
| Export | Video Export, Recording, Screenshot | Output Passes, Advanced, Blender Scene | No |
| Tools | Moment Finder, Replay to Stage & Motion Capture, or Recent Takes, chosen by a switch at the top | Details for the selected item | No |
| Controls | Search, then **Replay / Scene Builder** tabs over the shortcut cards | None | No |
| Settings | Updates, Troubleshooting & Recovery, Game & Files, Replay Graphics Profiles, NVIDIA DLSS, ReShade, Discord Rich Presence, Replay Mod Overrides | None | No |

Rules that hold for every page:

- Two columns, 613 and 297 with a 20 px gap. Neighboring cards share their top and bottom edges.
- With extra width, the side column takes a quarter of it, up to 160 px, and the main column takes the rest (`column_layout` in `kit_page.py`). With too little width, the page becomes one column: main cards, then side cards.
- When a page is short on height, tables lose rows before cards lose controls. Home never scrolls at the supported window sizes.
- The content that scrolls ends 29 px above the footer links, or 22 px when the page area is shorter than 780 px.
- Pinned Shot Playback stays below the scrolling cards. If that would leave less than 160 px to scroll, it joins them as the last card.

## Layout: in-game overlay

The overlay is not part of the `pkg/ui` app. The desktop app shares its data, names and colors, so changes to either one need a check of the other. **F8** shows and hides it.

```text
 ┌Camera┐┌Follow┐┌Bone┐┌Look┐┌Paths┐      ┌Stage┐┌View┐┌Export┐
 └──────┘└──────┘└────┘└────┘└─────┘      └─────┘└────┘└──────┘
                                                      Replay mode

                       the game picture

      ┌Replay┐┌Curves┐┌Anim┐
      ├─────────────────────────────────────────────────┐
      │ transport          ruler          tools         │
      │ lanes                    │ playhead             │
      │ ▂▂▂▂▂▂▂▂ overview ▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂▂ │
      └─────────────────────────────────────────────────┘
                             1120
```

### Rail

A tab is 65 px wide, with 5 px between tabs. It hangs from the screen edge with rounded lower corners, and grows into its drawer when opened, so the user can see which tab the drawer belongs to.

| Mode | First group | Second group |
| --- | --- | --- |
| Replay, along the top | Camera, Follow, Bone, Look, Campaths | Stage, Camera viewport, Export |
| Stage, on the left and right edges | Scene, Library, Weather, FX, Rig | Camera, Camera viewport, Export |

**Stage** in Replay mode and **Camera** in Stage mode switch the rail layout. **Camera viewport** opens the floating camera monitor. Users can drag tabs to reorder them.

### Drawers

- 400 px wide, or 810 px for **Look**, **Export** and **FX**. Padding is 20 px.
- One drawer is open at a time. Opening another one closes it, **Campaths** included.
- Content fades in during the last half of the opening movement, so the user never sees controls squeezed.
- A drawer grows with its content until 12 px from the bottom of the screen, then scrolls inside itself. When it overlaps the dock, the dock fades to 40%.
- Clicking empty space in the viewport closes open drawers. The user keeps control of the editor.

**Scene drawer** (Stage): the list of placed objects and an inspector for the selected one. **Library** holds the assets: characters, props, lights and plumes, with search, favorites and drag to place. **Weather** has one accordion with Wind, Precipitation, Ground and haze, Sky and fog, and Lens. **Rig** opens on a placed character and covers pose, clips, limb IK, cloth and appearance.

### Bottom dock

The dock is 1120 px wide and sits 8 px above the bottom edge, with its three tabs, **Replay**, **Curves** and **Anim**, on its upper left. The selected tab has a `button` plate. In Stage mode **Replay** is disabled and its tooltip says "Open a replay to use Replay mode." The dock's border is `timeline-stroke` `#373737`, 1.5 px.

- Drag its empty background to move it. It snaps to the center within 18 px. Double-click to dock it again.
- `T` collapses it to a 40 px bar, at most 880 px wide.
- Every view has a ruler on top, one white playhead, and an overview strip at the bottom.
- The wheel scrolls lanes and `Shift` plus wheel pans time. `Ctrl` or `Alt` plus wheel zooms at the pointer. Dragging with the right or middle button pans. Double-clicking the ruler fits everything.

### Anim timeline

| Part | Size |
| --- | --- |
| Dock height | 190 to 560, following the content until the user resizes it |
| Lane labels | 140 wide; tracks run from x 160 to 1100 |
| Ruler | 20 high |
| Camera and cuts lanes | 32; the user can set 24 to 64, and the other lanes follow |
| Character, object and FX lanes | 36, never less than 34 |
| Key and move lanes under a character | 30, never less than 28 |
| Cuts lane, expanded | At least 42, with thumbnails |
| Key diamond | 5 from center to corner |
| Edge grab zone | 6 |

The camera lane is first, then the cuts lane when there is more than one camera. Each character follows with its clips, pose keys, moves and FX. Props and lights come next, and world FX last. A character's lanes fold under its name. Drag a clip to move it and its edges to trim. Drag a diamond to retime it, with `Shift` to snap. Overlapping clips crossfade. **Trails**, **Ghosts** and **Bones** show the same motion in the viewport.

### Curve editor

One graph for **Camera**, **Move** and **Face** channels. The camera has X, Y, Z, Pitch, Yaw, Roll, Aspect ratio and Speed.

- Keys are diamonds, 3.75 px from center to corner, or 5 px and white when selected. Bezier handles are 3 px circles.
- Handles stay inside the graph but may overshoot the value range from -0.5 to 1.5.
- The ease presets are Linear, Easy Ease (`F9`), Step and Custom.
- **Normalize** scales each curve to the graph. Always show that it is on, because the vertical axis no longer has one unit.
- `Shift` with the backtick key, or the button on the card, turns **fullscreen** on and off: the same card with a 12 px margin on every side. It is the same editor with the same selection, zoom and unsaved gesture rules, not a second window. Escape cancels a drag; it does not leave fullscreen.

### Palette, help and monitor

- **Command palette** (`K`): 560 px wide, 44 px rows, eight rows at most, over a 60% scrim. Type to filter, arrows to move, Enter to run, Escape to close.
- **Help card**: opened from the info button. Sections of keys and actions in up to two columns.
- **Camera viewport**: a floating monitor of the master shot, a camera or a key. It stays solid when the rest of the overlay fades.

## Components

The desktop measurements come from `dolly/ui/kit_controls.py`, `kit_styles.py`, `kit_card.py` and `kit_page.py`. In-game equivalents are in `dolly_rail_kit.cpp`.

### Cards

`panel` fill, 1 px `card-edge` border, 6 px radius, 20 px padding. The title is on an 18 px line; content starts 15 px below it; rows are 10 px apart. An optional info icon sits 6 px after the title, and card-level actions align right on the title line.

Cards do not nest. Use a divider, a disclosure or a group label inside a card. A card that opens details places them 15 px below its disclosure row and pushes the cards below it down.

### Buttons

| Kind | Rest | Hover | Pressed | Disabled |
| --- | --- | --- | --- | --- |
| Primary | `accent`, white label | `accent-hover` | `accent-active`, 1 px down | `field` plate, `dim` label |
| Secondary | `button`, white label | `button-hover` | `button-active`, 1 px down | `field` plate, `dim` label |
| Quiet | Label only, `muted` | `text` | `text`, 1 px down | `dim` label |
| Danger (in-game) | Label only, `danger` | Lighter red | `button-active` plate | `text-dim` label |

Buttons are 30 px high with 13 px side padding, or 10 px when compact. They act on release inside the button; moving out cancels. Use one primary button per card, and one per dialog.

### Stickers

START, CANCEL and STOP/RESTORE are the app's session controls. They sit at the lower right of the footer: an uppercase label on a slightly tilted paper, 36 px high. START is `accent`; the other two are `button`. The paper tilts and the label stays level. CANCEL takes START's place only while a startup can be cancelled. A disabled sticker shows at 40%.

Do not use stickers for ordinary actions. Their weight comes from there being two or fewer.

### Checkboxes and switches

- The checkbox is a 12 px box, 4 px radius, 5 px before its label. Off is `field` with an `edge` border. On is `accent` with a white tick. The label is part of the target.
- Checkboxes are for settings that apply at once and for options in a form. In-game checkboxes use a gray fill with a tick instead of blue.
- A **segmented switch** picks one of two or three views, such as **Replay / Stage**. The selected segment has a `button` plate and white text; the others are `muted` text. It is not used for on and off.

### Fields

30 px high, `field` fill, no visible border, 13 px side padding. The value is `muted` at rest and the caret is `text`. A field that is not being edited shortens a long value with "…". Numeric fields hug their widest value and put the unit outside. The search field has a magnifier and a `dim` placeholder.

Validate on commit. Keep the text the user typed, say what is wrong below the field in `status-error`, and never replace the value silently.

### Dropdowns

The closed control looks like a field with a `muted` chevron, and has an `accent` outline while open. The list is `panel` with an `edge` border, 6 px radius and 28 px rows, at least as wide as the control and at most ten rows. It opens 4 px below, or above when there is no room.

Up, Down, Home, End, PageUp and PageDown move. Typing a letter jumps to the next match. Enter chooses. Escape closes without a change. Tab closes and moves on. If the options change or the control becomes disabled while the list is open, a choice closes the list and does nothing.

### Sliders

A 4 px track in `button`, an `accent` fill and a 12 px white thumb. Pressing the track jumps to that point. Arrow keys move 1%, with `Shift` 0.1%; PageUp and PageDown move 10%; Home and End go to the limits. Pair every slider with a number field when the exact value matters. One drag is one undo step.

### Shot Playback

One component, used on Camera, Look and Scene. It must be the same instance of state on all three, not three copies.

1. Shot time: slider, time field, "s".
2. **Play shot**, **Pause**, **Stop / restore**, and playback speed on the right: 0.05, 0.1, 0.25, 0.5, 1, 2 or 4x.
3. **Playback options**, closed by default: checkboxes, preview and seek, frame rate (30, 60, 120) and console smoothing (Off, Light 80 ms, Balanced 160 ms, Strong 280 ms).

While the user drags the slider, incoming time updates must not move the thumb. The border is `card-edge-pinned` so the card reads as fixed.

### Tables and lists

36 px rows on `panel` with `dim` headings. The selected row turns from `muted` to `text`. **Change:** also give it a `selected` fill, because a text color alone is easy to miss in a long list. The scrollbar appears only when rows overflow. An empty table says what will appear there and offers the action that fills it.

### Keycaps and shortcut rows

A row is: label, keycap, **Clear**, **Reset**. The keycap is a `field` plate at least 88 px wide; keycaps on a card share the widest width. An unbound action reads **Unbound** in `dim`. While its dialog waits for a key, the dialog reads **Press a shortcut...** and the keycap's `accent` outline goes on and off with the boil clock, or stays on when motion is off. Recording proposes a change; it is saved only when the user confirms. `F7` is reserved for the game console and is refused with that reason.

### Info icons and bubbles

A 13 px "i" in `dim` that turns `accent` on hover. The bubble is a `field` plate with an `edge` border. It opens after 150 ms, or at once on keyboard focus, and closes at once on leave or Escape. It is up to 300 px wide with a 7 px radius, stays inside the window, and never takes focus. It must not hold an action or the only copy of a warning.

### Dialogs

`bg` surface with a 21 px title. Question dialogs have a 22 px icon: a circled "?" or "i" in `accent`, or a triangle with "!" in `warn`. Actions align right, 10 px apart. In the current dialogs the primary action is at the far right, the alternative to its left, and a quiet **Cancel** left of that. In a three-way question the quiet choice is at the far left.

Escape cancels and Return runs the primary action. The primary action must therefore be the safe one, as it is in **Save & start fresh**. **Change:** when the only way forward loses work, Return does nothing until the user has moved focus to that button. A dialog keeps Tab inside it and returns focus to the control that opened it.

Switching between Replay and Stage with unsaved work asks a three-way question: **Save & start fresh**, **Start fresh**, **Keep scene**.

### Notices and status

- **Update notice**: a card under the page header, 70 px high, with an `accent` edge and badge. It offers **Later**, **What's changed** and **Update now**. Nothing downloads before **Update now**. After **Later** it becomes a small reminder in the header.
- **Inline notice**: `field` plate, 4 px radius, info icon, wrapped text. Use it where an action is unavailable, next to that action.
- **Status line**: a dot and one sentence in the footer. Ready, busy or error. While work runs, a 205 by 3 px `accent` segment steps along the bottom of the page.
- An error stays until the user acts or the state changes. It never disappears on a timer.

## Motion

There are two kinds of movement, and they never mix.

### Eased transitions

They answer the user's input (`dolly/ui/tween.py`). The curve is `1 - (1 - t)^3`: fast at first, then settling, never past the target.

| Token | Time | Use |
| --- | --- | --- |
| `hover-in`, `hover-out` | 120, 180 ms | Control color, sidebar rows |
| `press` | 120 ms | Press colors |
| `slide` | 200 ms | Sidebar highlight |
| `wheel` | 140 ms | Wheel scrolling |
| `edge-fade` | 150 ms | Scroll-edge fades |
| `notes` | 180 ms | Opening the release highlights |
| `notice-in` | 220 ms | The update notice appearing |

Rules:

- **Respond in the same event.** The first step is drawn when the input arrives, not on the next frame.
- **Move by time, not by frame.** A late frame lands further along; it does not make the transition longer.
- **Interrupt from the current value.** A new target starts where the control is now. It never jumps to an end first.
- **Change the state at once.** Only the paint is eased. A click during a transition acts on the new state.
- **Stop completely.** With nothing moving, no frame timer runs.
- Dragging, scrollbars, keyboard scrolling and programmatic scrolling are immediate, and they stop any easing in progress.

### Boil

Boil is the hand-cut look: a pose is held, then replaced, with nothing in between (`dolly/ui/boil.py`). One clock per window ticks every 500 ms, so everything changes together.

- The backdrop shard, busy dot and progress line step on the clock. Stickers step every third tick, about every 1.5 seconds, and once when the pointer arrives.
- The clock stops while the window is hidden or minimized, and waits 250 ms after a resize ends.
- Boil is for artwork and running work only. Cards, buttons, text and fields do not boil at rest. The one exception is the outline of a keycap that is waiting for the user to press a shortcut.

### Scroll-edge fades

On pages that scroll, cards fade into the backdrop at an edge that cuts them off. The band is 40 px, or a third of the viewport if that is smaller, with a smoothstep alpha curve (`dolly/ui/fade.py`). It appears only at an edge with more content, over 150 ms.

Today this uses separate layered windows, because Tk cannot blend. In `pkg/ui`, draw it in the scene as a gradient above the scroll area, with `blocks_input: false`. The rules about hiding it while the window moves then no longer apply.

### In-game movement

The overlay uses critically damped springs, which can change target without a jump. Do not copy these numbers into the desktop app; they are here so that changes stay consistent.

| Movement | Angular frequency |
| --- | --- |
| Drawer open, 400 px and 810 px | 18.48, 15.71 |
| Drawer close, 400 px and 810 px | 24.17, 20.94 |
| Rail hover in and out | 28.56, 20.94 |
| Press | 41.89 |
| Dock height | 28.56 |

Closing is faster than opening, and wide drawers are slower than narrow ones. Control hover inside a drawer settles in about 70 ms in and 150 ms out.

### Reduced motion

Desktop motion is off when Windows animation effects are off or `DOLLY_UI_MOTION=0`. The overlay has its own `ReducedMotion` preference. With motion off, every transition shows its end state at once and boiling artwork keeps its design pose. The progress line stays visible in one place, so the status sentence has to carry the news that work is running. No information may exist only as movement.

## Interface invariants

Seven small TLA+ models sit beside the desktop UI code. Each one checks a local rule that has a real failure behind it. The `pkg/ui` app must keep these rules whatever its code looks like.

| Model | Rule in plain words | Checked properties |
| --- | --- | --- |
| `Admission.tla` | A job reserves the busy state **before** anyone is told about it, so a listener cannot start a second one. If that notification fails, the reservation is released. | `NoNestedAdmission`, `SuccessReserved`, `FailureReleased`, `Returns` |
| `LayerAdmission.tla` | Each capture step submits the request that belongs to it. A refused request stays pending. | `RightRequest`, `RefusalPreserved`, `Returns` |
| `LayerQueueAdmission.tla` | A request that failed before it was queued is kept and can be retried. An accepted one is delivered once. If it is unclear whether it was queued, it is held, not retried. | `FailureRetained`, `AcceptedOwned`, `UnknownHeld` |
| `CameraOwnership.tla` | Editing the new shot never changes the old one. Undo relies on that. | `OriginalPreserved` |
| `PopupSelection.tla` | A dropdown applies only the row the user saw, and only if the control is still enabled. | `VisibleChoice`, `EnabledChoice`, `Returns` |
| `ScrollCommand.tla` | A scroller that has been destroyed leaves no timer or callback behind. | `TimerOwned`, `CommandOwned`, `Returns` |
| `FadeSurface.tla` | A fade surface is either completely ready or completely released. | `NoLeaks`, `Usable` |

### What this means for the design

- **Busy** (Admission): draw the button as busy from the same state change that accepts the job. There is no moment when the job is accepted and the button still looks ready.
- **Refused and unknown** (LayerAdmission, LayerQueueAdmission): these are two different states with two different messages. Refused offers **Try again**. Unknown says that the result needs checking and does not offer a blind retry.
- **Undo** (CameraOwnership): an edit builds a new shot value. Views get read access only.
- **Open lists** (PopupSelection): the message for a choice carries the option's identity and the revision of the list the user saw, not just a row number. The update function drops the message if either no longer matches.
- **Removed views** (ScrollCommand): timers belong to state, not to widgets. When a page is gone, its message must have no effect.
- **Fade surfaces** (FadeSurface): drawing the fade in the scene removes the separate surface, and this rule with it. Keep the all-or-nothing rule for images and any other native resource.

### Limits of the models

They cover one component each, with small bounds. They do not prove that the whole interface is correct, that a job finishes, or that the app survives a crash. `SPECS.md` lists the exact scope and exclusions. Every model has deliberately broken variants in its `.mutants.json` file, and the checker must catch each one. Run them with:

```console
python tools/check_tla.py --json
```

When a rule moves into new code, update the model and its named implementation in the same change. A model that describes deleted code protects nothing.

## Accessibility

### Keyboard focus

**Change:** show keyboard focus on every control.

Today only the sidebar draws an outline. Buttons, fields, checkboxes and cards work from the keyboard but show no ring, so a keyboard user cannot see where they are. In `pkg/ui`:

- draw a 2 px `curve-key` `#6496fb` ring, 2 px outside the control. It has a contrast of 6.6:1 on a card and 7.0:1 on the window. The gap matters on a blue primary button, where the ring alone would be only 2.2:1;
- show it for keyboard focus only (`FocusModality.shows_focus_ring`);
- do not let a card or scroll area clip it;
- scroll a focused control into view, with at least 14 px of margin.

Tab follows reading order: title bar, sidebar, header, cards from top to bottom, playback, footer. Groups such as the sidebar and segmented switches are one Tab stop with arrow keys inside.

### Contrast and color

- Text a user has to read: at least 4.5:1. Icons, focus rings and shapes that carry meaning: at least 3:1.
- `accent` is 3.0:1 on `panel` and 2.8:1 on `field`. Use it as a fill with white content, or together with a shape such as a tick. An outline on a field is not enough on its own, so a shortcut being recorded also says **Press a shortcut...**
- Never use color alone for state, channel or track type. Pair it with a word, icon, shape or position.

### Screen readers

- Every control has a name, a role, a value and a disabled state. The name is the visible label.
- Give icon buttons the name of the action: "Close", not "X".
- Announce when a job starts, finishes or fails. Do not announce every percent or every playhead step.
- Mark the backdrop, sticker papers, card art and the brand mark as decoration.
- The curve graph and timelines need another route to the same edits: the key table and number fields on the desktop pages. A canvas is never the only way to change a value.

### Targets

Controls are 30 px high. Small glyphs, such as the 13 px info icon, the 12 px checkbox and the 12 px slider thumb, get a target of at least 24 by 24 px.

## Keyboard shortcuts

These are the defaults from `dolly/editor_actions.py` and `dolly/bindings.py`. Users can change most of them under **Controls**, so the interface must print the current binding and never a fixed one.

### Desktop window

| Keys | Action |
| --- | --- |
| `Ctrl+N`, `Ctrl+O`, `Ctrl+S` | New, open, save shot |
| `Ctrl+Z`, `Ctrl+Y` or `Ctrl+Shift+Z` | Undo, redo |
| `Escape`, `Return` | Cancel, confirm a dialog |

### In game, both modes

| Keys | Action |
| --- | --- |
| `Ctrl+Alt+K` | Capture a camera |
| `Ctrl+Alt+R` | Replace the selected camera |
| `PageUp`, `PageDown` | Previous, next camera |
| `F5` | Play the camera path |
| `Backspace` | Stop and restore |
| `F8` | Show or hide Dolly's panels |
| `F9` | Show or hide the game's own interface; Easy Ease in Curves |
| `F10` | Fly while paused |
| `F4` | Start or stop recording |
| `Alt+G` | Framing guides |
| `R` | Level the view, outside object editing |
| `Ctrl+Alt+Backspace` | Clear all cameras |
| `K` | Command palette |
| `V` | FX filter |
| `T` | Collapse or expand the timeline |
| `Ctrl+Comma` | In-game settings |

### Replay mode

| Keys | Action |
| --- | --- |
| `P` | Pause or resume |
| `Comma`, `Period` | Seek backward, forward |
| `[`, `]` | Set loop in, out |
| `Shift+L`, `Alt+L` | Toggle, clear the loop |
| `M` | Add a bookmark |

### Stage mode and scene editing

| Keys | Action |
| --- | --- |
| `G`, `R`, `S` | Move, rotate, scale the selection |
| `X`, `Y`, `Z` | Lock to an axis during a transform |
| `Ctrl`, `Shift`, `Alt` | Fine, fast, snap during a transform |
| Left click or `Enter`; right click or `Escape` | Confirm; cancel a transform |
| `O` | Scene drawer |
| `Shift+D` | Drop the object to the surface |
| Middle drag; `Shift` + middle drag; wheel | Orbit; pan; zoom |

### Timeline and curves

| Keys | Action |
| --- | --- |
| `Space` | Play or stop |
| `Home`, `End` | Go to the start, end |
| `Ctrl+C`, `Ctrl+V`, `Ctrl+D` | Copy, paste, duplicate the selection |
| `Delete` or `Backspace` | Delete the selection |
| `C` | Camera preview or free view |
| `M` | Drop a marker |

### Which action a key runs

The same key can mean different things. The app must offer a key in this order and stop at the first part that uses it:

1. a shortcut recorder that is listening;
2. a text field being edited;
3. an open menu, dialog or palette;
4. a drag or transform in progress;
5. the timeline, curve or viewport under the pointer;
6. the open drawers;
7. global shortcuts.

Escape follows this order one step at a time. One press never cancels a drag **and** closes a drawer.

## Building it with pkg/ui

The notes below were checked against the `ui` package that comes with Blood 0.0.19.

### Structure

The app is one state value, one `draw` function and one update function. `draw` reads state and never changes it. The update function handles a message and returns quickly; file, game and encoder work runs elsewhere and comes back as a message.

- Name states in enums. A startup is `Idle`, `Starting`, `Cancelling`, `Running` or `Failed` with a reason, not four booleans. The START, CANCEL and STOP/RESTORE stickers all derive from that one value.
- Pass the current time in with the message. Do not read a clock inside state code.
- Subscribe to changes from the game link. Do not add a polling timer.

### Tokens and styles

`ui.kit` controls take a `ui.tokens.Theme`, which is `Dark` or `Light`. Those are the package's own palettes, not Dolly's. Build a small Dolly kit on `ui.Style` with the tokens in this guide, and borrow behavior from `ui.kit` where it fits: `slider_snap`, `slider_step_by`, `MenuState` and `AccordionState` hold logic without colors.

Keep the tokens in one module. This sample compiles as shown, below a `namespace` line:

```blood
pub const PANEL: u32 = 0x0f1012
pub const CARD_EDGE: u32 = 0x161616
pub const TEXT: u32 = 0xffffff
pub const ACCENT: u32 = 0x2f5cb7
pub const ACCENT_HOVER: u32 = 0x3d6cc9
pub const ACCENT_ACTIVE: u32 = 0x284f9d

pub const HOVER: ui.motion.Token = ui.motion.Token {
    enter: ui.motion.Spring { duration: 0.12, bounce: 0.0 },
    exit: ui.motion.Spring { duration: 0.18, bounce: 0.0 },
}

fn rgb(hex: u32) -> ui.Color { ui.Color.from_rgb(hex, 1.0) }

pub fn card_style() -> ui.Style {
    ui.Style.plain().with_bg(rgb(PANEL)).with_border(1.0, rgb(CARD_EDGE)).with_radius(6.0).with_pad_all(20.0)
}

pub fn primary_style() -> ui.Style {
    ui.Style.plain()
        .with_bg(rgb(ACCENT))
        .with_hover_bg(rgb(ACCENT_HOVER))
        .with_pressed_bg(rgb(ACCENT_ACTIVE))
        .with_color(rgb(TEXT))
        .with_radius(4.0)
        .with_pad_xy(13.0, 0.0)
        .with_font(ui.Font.sized(12.0, 0u8))
}
```

### How the parts map

| Dolly part | Build with |
| --- | --- |
| Page and cards | `v.row`, `v.col` and `v.scroll` with a card `Style`; `v.memo` for cards that rarely change |
| Buttons | `v.button_box` with a fixed height of 30 |
| Fields | `v.text_field` with a `ui.FieldSpec`; its default height is 34, so set 30 |
| Long lists | `v.list`, drawing only the visible rows |
| Dropdowns and dialogs | An overlay layer. Overlays block input by default; keep that for these |
| Curve graph and timelines | `v.canvas` with `cubic_bezier` and `line`; `v.on_drag` for keys and handles |
| Eased values | `v.spring` with a token. `Style.transition` takes one spring, so it cannot give hover separate in and out times |
| Boil clock | `Shell.every` at 500 ms, declared only while the window is visible, motion is on and something is boiling |
| Backdrop | One uploaded image and one small canvas for the shard, below the scroll area |
| Fonts | `Runner.font` with a file path. On Windows it loads a file without installing it, which suits both Inter and the verified VALVE faces |
| Links | `ui.desktop.open_url` |

### Details that are easy to miss

- **Shortcuts:** on Windows and Linux, `pkg/ui` reports the Ctrl key as `cmd` in `ui.Mods`. Ctrl+S is `ui.Mods { cmd: true }`. Put this in one helper.
- **Canvas limits:** a canvas draws at most 256 strokes and 128 triangles, and drops the rest without an error. Split timelines by lane and check the dropped count in tests.
- **Reduced motion:** the package does not read the Windows animation setting. The app reads it and passes `ui.MotionPref`. Dolly's rule is to show end states at once, so use `.Instant`, not `.Reduced`, which keeps fades and scroll easing.
- **Roles:** the accessibility roles include button, switch, text field, list and dialog, but no slider, checkbox or tab. Put the kind and value in the label, such as "Shot time, slider, 4.20 seconds".
- **Style ids** last for one frame. Create them in `draw` and do not keep them.

### Checks for a change

1. The control works with the mouse and with only the keyboard, and focus is visible.
2. Every state has been seen: rest, hover, pressed, focus, disabled, busy, error and empty.
3. It holds at 85, 100, 150 and 200% scale, at the minimum window size, and in one column.
4. It holds with the Inter fallback and with a very long replay name.
5. It holds with motion off.
6. Tests drive the update function directly and use `ui.Window.headless` for layout. An idle window draws no frames.
7. If the change touches a rule under **Interface invariants**, the model checker passes.

## Do and don't

**Do**

- Keep the picture brighter and more colorful than the interface.
- Show the current binding beside an action that has one.
- Keep a control in place when its state changes. Disable it with a reason instead of hiding it.
- Let the user cancel any drag with Escape, and make each drag one undo step.
- Use the same name for a thing on the desktop and in the game.

**Don't**

- Add a second accent color, or use gold for anything but keys and favorites.
- Put text directly on the backdrop art, apart from the header and footer.
- Animate layout that the user is reading or typing in.
- Use a sticker, boil or tilt on an ordinary control.
- Copy Tk workarounds. Pre-mixed disabled colors, retained window surfaces, layered fade windows and prebuilt hover frames solve problems that `pkg/ui` does not have.

## Open questions

1. **Title bar.** `pkg/ui` on Windows opens a standard framed window or a borderless panel that stays on top. Neither gives a custom bar with native snapping. Dolly needs support for this in the package, or it uses the standard dark title bar.
2. **Shortcut recorder.** Key events in `pkg/ui` do not include modifier keys on their own or the side mouse buttons, and Dolly allows both as bindings. The recorder needs another input source.
3. **Curve colors.** Moving the desktop graph to the in-game axis colors is proposed above and needs the designer's agreement.
4. **Focus ring.** The missing ring was a deliberate choice in the current design. The ring proposed above needs the designer's review, but not having one is not an option.
5. **Tools icon.** The sidebar art set needs an eighth icon.

## Sources

| Topic | File |
| --- | --- |
| Colors and fonts | `dolly/ui_theme.py`, `dolly/ui/fonts.py`, `tools/generate_ui_tokens.py` |
| Scale | `dolly/ui/scale.py` |
| Window and pages | `dolly/ui/window_bars.py`, `window_chrome.py`, `sidebar.py`, `chrome.py`, `kit_page.py`, `stage_page.py` |
| Controls | `dolly/ui/kit_controls.py`, `kit_styles.py`, `kit_card.py`, `dropdown_popup.py`, `playback_card.py` |
| Dialogs and notices | `dolly/ui/confirm.py`, `question_dialog.py`, `update_notice.py` |
| Motion and art | `dolly/ui/tween.py`, `boil.py`, `fade.py`, `backdrop.py`, `stickers.py`, `assets/ui/manifest.json` |
| Rules | `dolly/ui/*.tla`, `SPECS.md` |
| In-game overlay | `native/src/dolly_rail_theme.hpp`, `dolly_rail_kit.cpp`, `dolly_rail_panel.cpp`, `dolly_rail_transport.cpp`, `dolly_anim_panel.cpp`, `dolly_curve_panel.cpp`, `dolly_studio_panel.cpp` |
| Workflows and shortcuts | `README.md`, `docs/UI_REWORK.md`, `dolly/editor_actions.py`, `dolly/bindings.py` |

Three details in `docs/UI_REWORK.md` are out of date. The current overlay has three dock tabs, not four, with camera paths inside **Replay**. Its playhead is white, not blue. **Campaths** closes the other drawers instead of staying open beside them.
