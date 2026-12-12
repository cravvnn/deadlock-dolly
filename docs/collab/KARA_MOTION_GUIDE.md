# Dolly motion guide (from Kara)

For Andrew and his AI agents: how anything in the in-game overlay (C++/ImGui) moves, fades or reacts.
Paths are relative to the repo root. Line numbers were checked on the `collab/kara-ui` branch on 2026-12-12; re-check them before you edit.

## 1. How to use this guide

Kara's rules override every source below. Before changing anything that moves, fades or changes colour, pick its
token (section 3) and follow its recipe (section 4). No new numbers: if no token fits, add one to section 3 with a
one-line reason. Section 5 lists today's faults, section 6 how to prove a change, section 7 the checklist.
"Starting value" = a judgement: tune it from frame traces. "Ask Kara" = do not ship it without her yes. Show her
before/after recordings, never end-state screenshots alone.

### Kara's rules (binding)

1. **No linear or eased movement.** "never make move linear across the app". No `t`-based tweens, no cubic or
   smoothstep curves, no fixed-duration timers for anything that moves. Movement is a spring that retargets from the
   current on-screen value and velocity, so it can be interrupted. Critically damped (zeta 1) unless the hand carried
   momentum into it.
2. **Colour and opacity: fast in, slow out.** The pressed state applies at once, in the same frame.
3. **Hover must feel smooth, not "too linear".** No blue hover indicators, no gray hover fills, no extra indicators.
4. **Weight is for things she moves with her hand.** "i wanna feel like it really pushes ... like you feel weight and
   collision a bit". The held thing follows the hand 1:1. The neighbours it touches show contact and mass.
5. **No overshoot or swing when anything opens or closes.** Her complaint "opening and closing animation feels weird
   now" came from added overshoot. Open and close are smooth and critically damped, with no bounce.
6. **Live preview, not indicators.** Items make room; no coloured insertion lines. The dragged object stays the real
   object at full strength: no ghost, no shadow carrier, no tooltip standing in for it.
7. **Never animate height when a transform or clip can do it.** One motion source per change: never two springs or
   tweens on the same property. No first-frame jump.
8. **Verify from in-between frames and traces**, not end states. When she complains about motion, record old vs new
   frame by frame before changing anything.
9. **Research shipped products first** and base the design on what they share.

## 2. Principles (research)

Each line: rule, number, source. Token rows cite them as P1-P13. "ui-skills: x" = skill x of the ui-skills library
(https://ui-skills.com).

1. Movement is a spring, never a curve: a curve cannot start from the current velocity when retargeted. Default
   bounce is 0. ("Animate with springs", WWDC23, https://developer.apple.com/videos/play/wwdc2023/10158/)
2. Tune by response T and damping ratio zeta: omega = 2*pi/T, k = omega^2, c = 2*zeta*omega (mass 1). (WWDC23;
   Flutter `SpringDescription.withDampingRatio`,
   https://api.flutter.dev/flutter/physics/SpringDescription/SpringDescription.withDampingRatio.html)
3. A tap has no momentum, so it gets 100 % damping. Only a gesture that carried momentum may overshoot: zeta 0.8 =
   1.5 %. Kara's rule 5 is stricter: never on open/close. ("Designing Fluid Interfaces", WWDC18,
   https://developer.apple.com/videos/play/wwdc2018/803/)
4. Retarget, never restart: keep position and velocity and head for the new target. (WWDC23; "Spring-It-On: The
   Game Developer's Spring-Roll-Call", https://theorangeduck.com/page/spring-roll-call)
5. Direct manipulation is 1:1 and keeps the grab offset. Start a drag after a small threshold: Apple about 10 pt,
   Dear ImGui `io.MouseDragThreshold` 6 px. (WWDC18; https://raw.githubusercontent.com/ocornut/imgui/master/imgui.cpp)
6. Decide the release outcome from where the item would come to rest, not where it was let go. Projection =
   x + (v/1000)*r/(1-r), v per second. Apple's example uses UIScrollView's deceleration rate: `.fast` (r = 0.99)
   projects about 0.1 s * v, `.normal` (r = 0.998) about 0.5 s * v. (WWDC18)
7. Release velocity comes from recent history, not the last frame: Flutter fits the last 100 ms and treats a pointer
   that has not moved for 40 ms as stopped.
   (https://raw.githubusercontent.com/flutter/flutter/master/packages/flutter/lib/src/gestures/velocity_tracker.dart)
8. Weight is mass, felt when you push or drag, not when you tap: heavier things give less and settle slower.
   (ui-skills: feel; WWDC18; "Invisible Details of Interaction Design", https://rauno.me/craft/interaction-design)
9. Movement shows the drop position: resting items move out of the way, in 0.2 s in shipped libraries.
   (react-beautiful-dnd design principles,
   https://raw.githubusercontent.com/atlassian/react-beautiful-dnd/HEAD/docs/about/design-principles.md, and its
   `outOfTheWay: 0.2`, https://raw.githubusercontent.com/atlassian/react-beautiful-dnd/HEAD/src/animation.js; dnd-kit
   defaults, https://raw.githubusercontent.com/clauderic/dnd-kit/master/packages/sortable/src/hooks/defaults.ts)
10. Colour and opacity use a first-order exponential, quick in and relaxed out: 125 ms in, 450 ms out, in the
    frame-rate-independent form 1 - exp(-dt/tau). ("An Interactive Guide to CSS Transitions",
    https://www.joshwcomeau.com/animation/css-transitions/; "Frame Rate Independent Damping using Lerp",
    https://www.rorydriscoll.com/2016/03/07/frame-rate-independent-damping-using-lerp/)
11. Exits are quicker than entrances: 225/195 ms (Material), 300 in / 200-250 out (NN/g). On desktop, 150-200 ms
    is normal, and 500 ms or more feels like a drag. (https://m1.material.io/motion/duration-easing.html;
    https://www.nngroup.com/articles/animation-duration/)
12. Frequency gate, for new decorative motion only: 100+ uses a day gets none, tens a day gets under 150 ms or none
    (ui-skills: animate-expo); keyboard-started actions are not animated ("You don't need animations",
    https://emilkowal.ski/ui/you-dont-need-animations). Kara's rules win: hover, press, drawer open/close, collapse
    and drag always follow their tokens. Drawers opened by a hotkey: ask Kara.
13. Do not animate width or height ("Building performant expand & collapse animations",
    https://developer.chrome.com/blog/performant-expand-and-collapse). ImGui redraws everything each frame, so a clip
    rect or an offset costs nothing. A zeta-1 spring from rest has the same shape both ways, so a collapse avoids the
    article's "eased-in reverse" problem.

Also cited: Material 3 springs, k 300 slow spatial, 800 slow effects, 1400 fast spatial
(https://github.com/material-components/material-components-android/blob/master/docs/theming/Motion.md); Carbon
expansion 240 ms (https://carbondesignsystem.com/elements/motion/overview/).

## 3. Dolly motion tokens (code units)

The engine already exists. `RailDesignState::Spring` (native/src/dolly_rail_design.hpp:849) is an exact,
closed-form, critically damped step. It is stable at any dt and clamps dt to 0.05 s. Use it for everything that
moves. (`k::Spring()`, native/src/dolly_rail_kit.hpp:70, is a layout spacer, not motion.) Units:

- `omega` (rad/s), as passed to `Spring::step(dt, omega, snap)`. T = 2*pi/omega.
- From rest, zeta 1 reaches 50 % at 1.68/omega, 90 % at 3.89/omega, settled (98 %, the ui-skills: feel definition)
  at 5.83/omega and 99 % at 6.64/omega.
- Distances are design px times the layout scale `s`. Colour and opacity use
  `c += (t - c) * (1 - exp(-dt / tau))`, which reaches 95 % at 3*tau.

| Token | Use | Model, value | 90 % / settled | Basis | Code |
|---|---|---|---|---|---|
| `kFadeInTau` | hover in, any colour/opacity going to the emphasised or visible state | exp, tau 0.035 s | 95 % at 105 ms | P10 (125 ms in); tens/day under 150 ms (ui-skills: animate-expo) | new constant; starting value |
| `kFadeOutTau` | hover out, colour/opacity going back to rest or hidden | exp, tau 0.10 s | 95 % at 300 ms | P10 (450 ms out); M3 slow effects spring T 0.22 s | new constant; starting value |
| press | pressed colour | instant, same frame; on release it fades back with `kFadeOutTau` | 0 ms | < 0.1 s reads as instant (https://www.nngroup.com/articles/response-times-3-important-limits/) | new |
| hover peek | rail button grows 18 px under the pointer | spring, omega 21 | 185 / 278 ms | existing | keep `kRailHoverOmega` (dolly_rail_panel.cpp:42) |
| drawer open | top-rail and side-edge drawers: width, height, content | spring, omega 19.5, zeta 1, zero-overshoot clamp on | 199 / 299 ms | existing `kRailOpenOmega`; taps get 100 % damping (P3) | keep `kRailOpenOmega` (:41); the height joins it |
| drawer close | the same drawers closing | spring, omega 19.5 (unchanged) | 199 / 299 ms | P11: close at 0.6-0.875x the open time (omega 22-32) | **ask Kara** before changing open/close |
| make room | siblings during reorder, a neighbour's hop, Esc restore | spring, omega 22 | 177 / 265 ms | Framer Motion layout spring 500/40 = omega 22.4 (zeta 0.89 in source, we use 1; ui-skills: micro-interaction); P9 | keep `kRailSlotOmega` (:44) |
| follow open | siblings of an opening drawer | none: x is laid out from the drawer's current width | same as drawer | one source per change | keep (dolly_rail_panel.cpp:648-671 already does this) |
| mode slide | Replay <-> Stage rail slide | spring, omega 17.5 | 222 / 333 ms | M3 slow spatial k 300 = omega 17.3, for screen-size travel | keep `kRailSlideOmega` (:43); fix the sequencing (A11) |
| drag follow | held item | 1:1 with the pointer, grab offset kept; starts after 5 px*s | 0 ms | P5 | keep the 5 px*s threshold (dolly_rail_panel.cpp:454) |
| slack | the threshold travel when a drag starts | offset decay: on activation o = drawn x - (pointer x - grab offset); draw pointer x - grab offset + o; o springs to 0, omega 80-105, v0 0 | o 90 % gone 37-49 ms, settled 56-73 ms | inertialization (P4); a spring chasing the pointer would lag it by about 2v/omega | new; starting value |
| push | neighbour touched by the held item | function of the hand: gap 5 px -> 2 px (3 px travel), then give = e*G/(G+e), G = 10 px*s | none (1:1 coupled) | values from Kara's HTML prototype (Dec 2026) | new; starting value |
| hop | swap point | at half a pitch (35 px*s); the neighbour then uses `make room` from where it is | 177 / 265 ms | react-beautiful-dnd moves a neighbour when the dragged centre crosses its edge | change (A5) |
| rail wall | held item pushed past a rail end | rubber band: shown = o*D*0.55/(D + 0.55*o), D = 16 px*s | 5.7 px at 16 px over, 12.4 px at 100 | UIScrollView c = 0.55 (https://www.holko.pl/2014/07/06/inertia-bouncing-rubber-banding-uikit-dynamics/); D from the prototype | new; starting value |
| drop | released item settling into its slot | spring, omega 22, zeta 1, starts at release x and v, **no** zero-overshoot clamp | 177 / 265 ms from rest | P3: momentum may carry. Released on the slot it overshoots by v/(e*omega): under 0.5 px below 30 px/s, at most 5.9 px (s = 1) | change (A6); **ask Kara** about any overshoot |
| throw | release velocity and target | v over the last 100 ms of samples; v = 0 if the last move is older than 40 ms; cap 1200 px*s/s; target = slot nearest x + 0.1 s * v, at most one slot past the slot under the release point (as today) | n/a | P6, P7 | change (A7); 0.1 s is a starting value |
| expand / collapse | disclosure bodies, Studio cards, Anim waveform drawer (36 + 18 px) | spring on the revealed height, drawn through a clip (4.7), omega 22, the same both ways; the chevron angle reads the same spring | 177 / 265 ms | accordions are one reversible motion (ui-skills: transitions-polish); P13; Carbon expansion 240 ms | new; starting value |
| tooltip | every tooltip | delay: `ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)` (ImGui 1.91.9b: pointer at rest 0.15 s on the item, so a sweep shows none; no custom timer); in `kFadeInTau`; out `kFadeOutTau` at its last spot, no input | 105 ms in, 300 ms out | `HoverStationaryDelay`, `HoverDelayShort` 0.15 s (imgui.cpp) | **ask Kara** (today: instant in and out) |
| popover | dropdowns, menus, modals, Studio pop-ups | open: alpha `kFadeInTau` plus a 6 px offset from the trigger side on omega 28; close: keep drawing for 150 ms, alpha tau 0.05 s, no input | 139 / 208 ms | UI motion under 300 ms; a 180 ms select feels faster than a 400 ms one; never start at scale 0 ("7 practical animation tips", https://emilkowal.ski/ui/7-practical-animation-tips) | new; starting value |
| value | a value the system changes (Reset, preset, undo, sync) | knob/fill position: spring, omega 40; the number text shows the final value at once; values the user drags or types: 1:1, no animation | 97 / 146 ms | derived T 0.12-0.17 s (M3 fast spatial k 1400, T 0.168 s) | new; **ask Kara** |
| Studio / dock | Studio card open, upward Studio drawer, dock height, dock re-dock | the same as drawer open, omega 19.5 | 199 / 299 ms | one family for panels | new use of `kRailOpenOmega` |
| reduced motion | `ReducedMotion=1` | positions and sizes snap; the two fades stay | fades as above | WCAG 2.3.3 (https://www.w3.org/WAI/WCAG22/Understanding/animation-from-interactions.html) | change (A20); **ask Kara** (a test locks today's behaviour) |

Px springs rest at |x - target| < 0.5 px and |v| < 2 px/s. `Spring::step` hard-codes 0.0005 / 0.005 for 0-1
progress (rail_design.hpp:894; 0.5 there is half a drawer) and always clamps (:882-887). Add
`step(dt, omega, snap, bool clamp = true, float rest_x = 0.0005f, float rest_v = 0.005f)` and never change the
defaults that open, hover and slide use. Apple's drawer zeta 0.8 and the M3 Expressive springs (zeta 0.8, 0.6) are
not for open or close.

## 4. Recipes

### 4.1 Rules for every recipe

- **One motion source per change.** Alpha, icon offset, sibling x and shadow are functions of the driver. Only
  colour and opacity run their own exp channel: a spring starts from zero speed and cannot be "fast in" (omega 21
  moves 4.9 % in the first 60 Hz frame; tau 0.035 moves 37.9 %).
- **Interruption.** Retarget with `Spring::set()`; `snap()` a running spring only for reduced motion or a real
  teleport. Today `set()` zeroes the velocity when the new target is against the motion (rail_design.hpp:865-866,
  A8): slot, drop and drag springs must keep it (`set(t, keep_velocity)`); open/close waits for Kara. Never queue
  animations; never gate input for more than about 100 ms.
- **First frame.** Start a spring at the on-screen value, with v = 0 or the hand's velocity. No motion from
  `ImGui::GetTime()`; clamp dt to 0.05 s in every helper. Auto-size windows skip their first frame (ImGui), so set
  their spring state explicitly.
- **Frame rate.** Exact steps or `1 - exp(-dt/tau)`, never a per-frame factor such as `v = 0.65*v + ...`.

```cpp
// Colour/opacity channel: fast in, slow out, frame-rate independent (sketch).
inline float Fade(float c, float target, float dt) {
    dt = std::min(dt, 0.05f);
    const float tau = target > c ? kFadeInTau : kFadeOutTau;
    c += (target - c) * (1.f - std::exp(-dt / tau));
    return std::abs(target - c) < 0.002f ? target : c;
}
// Per-widget hover/press state stored by ID (sketch; key it apart from the widget's own ID).
struct HoverPress { float hover, press; };
HoverPress HoverT(ImGuiID id, bool hovered, bool held);  // press = 1 at once while held, then Fade() down
```

### 4.2 Hover

- Text and icon ink go from muted to primary through `HoverT(id).hover`; an existing resting fill may change tint.
  Smooth only hover colours that exist today: Checkbox and Tab have none, so add none.
- `kFadeInTau` in, `kFadeOutTau` out from the frame the pointer leaves. Between rows or buttons, one fades out while
  the next fades in; nothing blinks off in between.
- Rail buttons: the 18 px peek stays on the hover spring (omega 21); the icon colour moves to the hover float (today
  it rides the peek spring, dolly_rail_panel.cpp:745-747, :1186-1189).
- Must not: scale or lift; delay the hover-out.

### 4.3 Press

- The pressed colour appears in the frame of mouse-down; the action commits on mouse-up. Dragging off cancels and
  dragging back re-arms (ImGui `ButtonBehavior` already does both). After release, press fades with `kFadeOutTau`
  into the hover value.
- Must not: add a press scale or ripple unless Kara asks.

### 4.4 Drawer open and close (top rail and side edge)

- The width uses `open_spring` (omega 19.5). The open height is a spring H (omega 19.5) toward the measured content
  height. Visible height = closed + (H - closed) * progress: one driver per change (open -> progress, content -> H).
  Snap H only while progress is 0.
- Top-rail drawers grow down out of the rail and go back into it. Side drawers grow from their own edge.
- Content is laid out at full size and clipped to the drawer rect, so rows never re-lay. Fade-in starts at progress
  0.35 (63 ms) with `kFadeInTau`; on close it fades with `kFadeOutTau` inside the clip. Controls accept input from
  progress 0.6 (104 ms). This changes a test (A9).
- The zero-overshoot clamp stays on for these springs.
- Must not: tween the height; gate input until 96 %.

### 4.5 Neighbours making room

- When a drawer opens or closes, its neighbours are laid out from its current width, with no spring of their own
  (correct today).
- During a reorder, every non-held slot runs `make room`. Each swap retargets it and keeps its velocity.
- Must not: leave a gap that holds its space while the item leaves.

### 4.6 Drag, push, drop, throw (rail buttons; the same for any reorderable list)

1. Press: store the grab offset (done today). A drag starts after 5 px*s; the `slack` offset takes up that travel:
   on activation o = slot x - (pointer x - grab offset), draw pointer x - grab offset + o, o springs to 0. Never make
   the button a spring that chases the pointer: it lags by about 2v/omega all drag (11 px at 500 px/s, omega 80).
2. Held: the real button at full strength, on top, attached to its rail edge. No ghost, no shadow, no tooltip.
3. Contact: a neighbour stays still until the gap has closed from 5 px to 2 px (3 px of hand travel). Then the hand
   carries it with resistance: after e px it has given e*10/(10+e) px*s, 3.3 px at 5 and 7.6 px at 32. Buttons
   behind it are shoved so no gap gets smaller than 2 px. A function of the hand, not a spring, so it never lags.
4. Hop: at half a pitch (35 px*s) the order swaps. The neighbour springs to its new slot (omega 22) from where it
   was pushed, keeping its velocity.
5. Rail ends: the `rail wall` rubber band, not a hard clamp. The item comes back on omega 22 when the hand returns.
6. Release: velocity from the sample history (`throw`); target = the slot nearest the projection. The drop spring
   (omega 22, zeta 1) starts at the release x and v with the clamp off (section 3). The settling item still pushes
   what it touches. Released on its slot it overshoots by v/(e*omega): under 0.5 px below 30 px/s, at most 5.9 px
   (computed for 50-1200 px/s, 70 px pitch).
7. Esc: everything springs back to the saved order (omega 22) from where it is.

Must not: let the held item lag the hand (weight goes to the neighbours and the release); make the neighbour wait
until it is fully covered; decide the outcome from the release point alone.

### 4.7 Collapse and expand

- API: `bool k::BeginCollapsible(ImGuiID id, bool open)` steps Hs (omega 22, toward Hfull or 0), pushes a clip of
  height Hs and returns `open || Hs > 0`. `k::EndCollapsible()` pops the clip, records Hfull (the body's laid-out
  height) and moves the cursor to body top + Hs, so the rows below slide. The drawer's height spring then follows the
  now-continuous `used_height`.
- Call sites change from `if (open) { rows }` to `if (k::BeginCollapsible(id, open)) { rows; k::EndCollapsible(); }`:
  17 `k::Disclosure`/`k::SectionDisclosure` uses in native/src/dolly_rail_drawers.cpp (e.g. :563, :2038, :4612-4614).
- State per ImGuiID (Hs, velocity, Hfull) in `ImGuiStorage` or a map. Before the first expand Hfull is unknown: that
  frame lays the rows out at Hs = 0, `EndCollapsible` records Hfull, and the spring targets it from the next frame
  (no jump). In the hidden measure pass (`d.measuring`), return `open` and snap.
- The chevron angle is 90 deg * Hs / Hfull: the same source, not a second animation.
- Studio cards: the same model, opening from header height (Library) or from 0, with the content fade from 4.4.
- Must not: insert or remove rows in one frame; resize a child window every frame when a clip would do.

### 4.8 Tooltips, popovers, menus, modals

- Tooltip: the `tooltip` token, no movement, at Kara's offset next to the cursor (`ShowTooltip`). It fades out the
  same way a popover closes.
- Dropdowns and menus come from their trigger: a 6 px offset and alpha. ImGui destroys a popup on close and its rows
  vanish with it (native/src/dolly_rail_kit.cpp:676-716), so for 150 ms re-submit the same content in a plain window
  with `ImGuiWindowFlags_NoInputs` at the last rect, alpha on the `popover` close tau.
- Modals are centred: alpha only, plus at most a 4-6 px offset.
- Must not: start at scale 0; bounce; scale text (ImGui has no cheap vertex transform for it).

### 4.9 Mode switch (Replay <-> Stage)

- Today it runs three strict phases (A11). Instead, start the slide-out when every open drawer is below 0.35
  progress (114 ms). Aim the slide-out past the edge: target 1.3, swap layouts at >= 1.0, which takes 160 ms at
  omega 17.5 and leaves at speed. Then slide in. About 0.65 s instead of 1.07 s, with no overshoot. The phase
  timings are a starting value.
- Opacity stays a function of the slide (one source).

### 4.10 Value change

- Values the user scrubs, drags or steps with the keyboard: 1:1, no animation.
- Values the system sets (Reset, Snap, preset, undo, collab sync): only the knob or fill position glides on
  omega 40; the number text shows the final value at once, never values the state never had. **Ask Kara**.
- When the driver switches (the user grabs a value mid-glide), keep an offset and let it decay on the same spring,
  so nothing pops (inertialization, "Spring-It-On").

### 4.11 Reduced motion

- Today `reduced_motion_` is an ini key (`[DollyUI][Preferences] ReducedMotion=`, native/src/dolly_ui_layout.cpp:23
  and :129). It has no UI and does not read Windows.
- With it on, positions and sizes snap. The two fades stay: colour and opacity are not motion (WCAG 2.3.3). This
  changes a test (A20).
- Whether to follow the Windows animation setting (`SPI_GETCLIENTAREAANIMATION`,
  https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-systemparametersinfow) is Kara's call.
  Do not add UI for it.

## 5. Audit: where the code breaks the rules today

Confirmed by reading the code on 2026-12-12. Priorities: H = fix first, M = next, L = when touching the file.

| # | file:line | What | Problem | Fix | Pri |
|---|---|---|---|---|---|
| A1 | native/src/dolly_rail_panel.cpp:585-599, :604-608 | Replay drawer height | A 320 ms cubic ease-out tween on `ImGui::GetTime()` (rule 1). Each content change restarts it at top speed: a 200 px change starts at 1875 px/s, 14.8 % in the first 60 Hz frame. Wall clock vs clamped dt: a hitch desyncs height and width. (Its product with `open_spring` is fine: one driver per change.) | Replace `Height` (dolly_rail_design.hpp:960-963) with a `Spring` per tab in design px, omega 19.5 (recipe 4.4). Delete the tween. | H |
| A2 | native/src/dolly_rail_panel.cpp:966-984, :999-1002 | Stage side-drawer height | The same tween at 280 ms: 16.8 % in the first frame. `it.scroll` is decided from the in-flight value (:984), so the scrollbar can appear mid-motion. | Same fix as A1. Decide scroll from the target height. | H |
| A3 | native/src/dolly_studio_panel.cpp:211-218 (resets :477, :619, :1176, :1375, :2149) | Studio card heights (Library, Outliner, Inspector) | Exp smoothing with tau 55 ms starts at top speed: 26.1 % of the change in one 60 Hz frame (78 px of 300 px). dt is not clamped: a 100 ms hitch does 84 % in one frame. Card open/close is not animated: the height resets to 0 and snaps. | A `Spring` per card slot (omega 19.5), dt clamped. Animate open and close (recipe 4.7). Keep the reduced-motion snap for positions. | H |
| A4 | native/src/dolly_rail_kit.cpp:493-547, :549-574, :860-904; native/src/dolly_studio_kit.hpp:388-470; rail icons native/src/dolly_rail_panel.cpp:745-747, :1186-1189 | Hover and press colours of kit widgets | Every existing hover/press colour snaps in one frame on enter and leave (rules 2, 3). Rail icon ink rides the peek spring: slow in (4.9 % in the first frame) and as slow out. | One `HoverT(id, hovered, held)` helper with `kFadeInTau`/`kFadeOutTau`, pressed at once, mixed with `theme::Mix`, only where a hover/press colour exists today. Checkbox (:817-857) and Tab (:914-943) have none: add none. Fading their checked/selected change: **ask Kara**. | H |
| A5 | native/src/dolly_rail_panel.cpp:494-528 (Replay), :870-895 (Stage); ends :466-468, :866-868 | Drag-to-reorder neighbours | A neighbour swaps only when the held centre passes its centre: after a full pitch (70 px*s), when the held button covers it completely. Nothing reacts to contact before that (rule 4). The rail ends are a hard clamp. | `push` + `hop` at half pitch + `rail wall` (recipe 4.6). | M |
| A6 | native/src/dolly_rail_panel.cpp:428-446, :826-844; clamp native/src/dolly_rail_design.hpp:882-887 | Drop/throw settle | The release velocity is kept, but the zero-overshoot clamp cuts it to omega*distance near the slot: 1000 px/s at 10 px out becomes 220 px/s in one frame. It reads as a wall, not mass. | Release springs step with the clamp off (zeta 1, section 3) and target the projection (recipe 4.6). Open/close/hover/slide keep the clamp. | M |
| A7 | native/src/dolly_rail_panel.cpp:462-465, :862-865 | Pointer velocity | The per-frame EMA `0.65*v + 0.35*inst` ignores dt: its tau is 77/39/16/10 ms at 30/60/144/240 Hz, so the 900 px*s/s flick fires differently per refresh rate. The first active frame divides all the pre-threshold travel by one dt. | A ring buffer of (time, pos) over the last 100 ms; v = 0 if the last move is older than 40 ms (`throw`). | M |
| A8 | native/src/dolly_rail_design.hpp:865-866 (`Spring::set`) | Retarget against the motion | Velocity is set to 0, so a reversal stops dead in one frame. Keeping it, an opening drawer reversed at 50 % travels about 5 % further (about 20 px of 444 px) for 20 ms, then returns smoothly. The test at native/tests/rail_regressions.hpp:189-194 only checks for jumps. | `set(t, keep_velocity)` for slot, drop and drag springs. Open/close: decide with Kara from old-vs-new recordings (rule 5). | M |
| A9 | native/src/dolly_rail_panel.cpp:704-718, :1111-1127 | Drawer content fade and input gate | Slow in, fast out: the opposite of rule 2. On open it starts at 95 ms, is 50 % at 145 ms and 90 % at 250 ms; on close it is gone in 78 ms. Controls stay disabled until progress 0.96 (257 ms), which swallows a quick click. | Recipe 4.4. The test at native/tests/rail_regressions.hpp:171-173 ("Drawer text appears before the drawer clears half its opening progress") still passes but states the old intent: with Kara's OK, reword it to "no text before progress 0.35". | M |
| A10 | native/src/dolly_rail_kit.cpp:860-904; uses e.g. native/src/dolly_rail_drawers.cpp:563, :2038, :4612 | Disclosure sections | Rows insert or remove in one frame. The drawer edge then follows on the A1 tween, so on collapse the drawer bottom stays empty for up to 320 ms. The chevron swaps between two strokes. | Recipe 4.7 (`BeginCollapsible`; chevron from the same spring). | M |
| A11 | native/src/dolly_rail_panel.cpp:57-97, :303-342 | Replay <-> Stage switch | Three strict phases: close (340 ms), slide out to 0.985 (353 ms), slide in to 99 % (379 ms). About 1.07 s, over twice the 400 ms NN/g limit for big moves. | Recipe 4.9 (overlap, aim past the edge), about 0.65 s. **Ask Kara** whether the strict order is intended. | M |
| A12 | native/src/dolly_rail_kit.cpp:662-716; native/src/dolly_rail_drawers.cpp:143, :3197, :4020, :7169, :8403, :8601, :9659; native/src/dolly_studio_panel.cpp:973, :1551-1612, :1754-1762 | Dropdowns, menus, modals, the Studio upward drawer | They appear and vanish in one frame, unlike the rail drawers' spring. | Popovers: `popover` token. The Studio upward drawer: recipe 4.4. | M |
| A13 | native/src/dolly_anim_panel.cpp:655-674 | Anim waveform drawer (36 px) and Face bar (18 px) | A fixed 120 ms linear phase shaped by smoothstep (rule 1). Reversing flips the velocity in one frame. It ignores `reduced_motion_` (no use in the file). | A `Spring` (omega 22, px) on `drawer_h`; the lanes below follow it as an offset (`kLanesY`). Snap under reduced motion. | M |
| A14 | native/src/dolly_rail_transport.cpp:1047-1057; heights :57-66 | Transport dock drag, re-dock, height | The drag adds `MouseDelta` only after ImGui's 6 px threshold, so the bar sits up to 6 px off the grab point for the whole drag. A double-click teleports it home. Height changes (188/341/230/48 px) snap, and the drawers' max heights jump with them. | Offset = offset at press + `GetMouseDragDelta(0, 0.0f)` (the default threshold returns 0, then the full delta: a 6 px jump), or keep the threshold and use the `slack` offset decay. Re-dock on a spring per axis and dock height on a spring (omega 19.5) that also feeds the drawer limits. | M |
| A15 | native/src/dolly_studio_panel.cpp:829-864 | Outliner drag-to-reparent | The row stays put while a tooltip ("Drop X on its new parent") follows the cursor. The target gets a 1.5 px blue `accent_hover` outline (rules 3, 6). Nothing makes room. | Draw the held row 1:1 under the pointer at full strength. Slide or indent the target's children on `make room` as the preview. Remove the outline. | M |
| A16 | native/src/dolly_studio_kit.hpp:398-399, :439-441; native/src/dolly_studio_panel.cpp:637-642, :858-859; native/src/dolly_rail_fields.cpp:316-322; native/src/dolly_clip_popup.cpp:774-775; native/src/dolly_rail_kit.cpp:707-709 | Gray fills that exist only on hover | Hover-only fills (rule 3), and they snap. The readout pill is commented as a deliberate "drag to scrub" cue. Menu rows may need a highlight for the keyboard. | **Ask Kara** which fills are hers. The rest go ink-only through `HoverT`. | M |
| A17 | native/src/dolly_rail_kit.cpp:426-429 | (i) info icon hover | The ink turns `accent_default` (blue, 0x2f5cb7) on hover (rule 3). | Ink `text_dim` -> `text_primary` through `HoverT`. | M |
| A18 | native/src/dolly_rail_panel.cpp:454-468, :852-868 | Drag start | The button stays in its slot while pending, then jumps up to 5 px*s to the pointer on the activation frame. | `slack` offset decay (recipe 4.6, step 1). | L |
| A19 | native/src/dolly_rail_kit.cpp:1480-1499; callers e.g. native/src/dolly_rail_panel.cpp:777-778, :1212-1213 | Tooltips | They show on the first hover frame with no delay and no fade, so sweeping across the rail flashes one tooltip per button. | `tooltip` token, once Kara agrees. | L |
| A20 | native/src/dolly_rail_panel.cpp:259-260, :706-707, :1113-1114; `Spring::step` snap | Reduced motion | It also snaps colour and opacity fades (the chrome fade, drawer content, hover colour). | Keep the fades; snap positions and sizes only (recipe 4.11). This fails native/tests/rail_regressions.hpp:214-220 (text alpha 255 on the first ReducedMotion frame): with Kara's OK, test "geometry snaps in frame 1; text alpha >= 242 (95 %) by 105 ms (3*kFadeInTau)". | L |
| A21 | native/src/dolly_rail_design.hpp:904-922, :956-957 | Legacy cubic `Motion` | Unused cubic-phase tween code. An agent may copy it. | Delete it. | L |

Not checked: other `BeginPopup` sites beyond those listed, the camera PiP, the Clip popup internals and the 3D marks.
Audit them with the section 7 checklist.

## 6. How to verify

- **Frame traces.** For every changed property, log one row per frame: `frame, t, dt, value, velocity, target`.
  Extend the harness in native/tests/rail_regressions.hpp, which already steps frames with a fixed `io.DeltaTime`.
  Check that:
  - value has no step larger than |v|*dt + 0.5 px;
  - velocity is continuous (no sign flip without a new target, no drop to 0 in one frame);
  - open/close never passes its target (max <= target + 0.5 px);
  - the settle time matches 5.83/omega within one frame.
- **Frame rates.** Run the same scripted input at 30, 60, 144 and 240 Hz and sample at t = 1/6 s (5/10/24/40
  frames); positions must agree within 2 px. (The existing test, rail_regressions.hpp:254-267, samples
  round(0.15*rate) frames, i.e. 167/150/153 ms, so it needs 8 px.) Add one 100 ms frame mid-motion: the value must
  not jump further than a 50 ms step allows. Exp fades clamp dt too.
- **Interrupt tests.** Reverse a drawer at 25/50/75 % of open and of close. Open a second drawer mid-open. Grab a
  button that is still settling. Release exactly halfway to a hop. Press Esc mid-drag. Each continues from the
  on-screen value with no jump.
- **First frame.** Each animated element's frame-1 value equals what was on screen (or its rest value). A drawer
  opening moves 4.3 % in its first 60 Hz frame at omega 19.5, never more than 15 %.
- **By hand**, Release build in game, at low and high fps: one line each for a slow drag, a hard flick, a flick the
  wrong way, letting go exactly halfway, grabbing mid-motion, keyboard only, reduced motion. Watch at 2-5x slow
  motion, frame by frame (ui-skills: feel).
- **For Kara.** Old and new side by side from the same scripted input, at 60 fps and the game's low fps, at full
  speed, at 0.25x and as a frame strip, with the value/velocity plot next to it. When she complains about motion,
  make this recording before changing anything.

## 7. Checklist for every UI change

- [ ] Every moving or fading property uses a section 3 token. New decorative motion passes the P12 gate.
- [ ] No tween, curve, smoothstep, `GetTime()` motion or per-frame lerp factor.
- [ ] One driver per change; derived visuals are functions of it.
- [ ] Retargets keep value and velocity. Input is never blocked waiting for a settle.
- [ ] No first-frame jump. dt is clamped to 0.05 s.
- [ ] Open/close: zeta 1, no overshoot, from and back to its rail or edge.
- [ ] Colour: fast in, slow out, pressed at once. No blue, no hover-only gray fill, no new indicator, no hover state
      on a widget that has none.
- [ ] Hand-moved things: 1:1 with the grab offset; weight in the neighbours and the release; live preview, no
      ghost, no shadow, no insertion line.
- [ ] Height and size through a clip or offset. Reduced motion: positions snap, fades stay.
- [ ] A behaviour a test locks changes only with Kara's OK; then update the test.
- [ ] Traces at 30/60/144/240 Hz plus a 100 ms hitch, the interrupt tests, and old-vs-new recordings for Kara.
