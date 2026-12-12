# UI Relay Handoff (`collab/kara-ui`)

- **Relay Rules:** Read `docs/collab/UI_RELAY.md` before editing.
- **TURN:** `KARA`
- **Last Handoff Commit:** `e6572cad` (merged `origin/main` `0.8.24-beta` via `777bf90d`, built preview app + Motion Guide fixes + Stage FX + cross-edge drag + checkbox contrast in `4ad387c4`, then fixed Anim Voice/SFX clip-header clipping & added interactive `+ Library → Audio` + realistic waveforms in `e6572cad`)
- **Needs Native DLL Rebuild:** `no` (already rebuilt on `0.8.24-beta` with Deadlock builds 6912 & 6913 support; `native/bin/win64/DollyNative.dll` + `native/build_info.json` + `docs/internal/FORMAL_COVERAGE.json` are all up to date)
- **Active Surfaces:** In-game Stage / Replay overlay (`native/src/dolly_rail_*`, `dolly_overlay_panel.hpp`, `dolly_ui_layout.cpp`, `dolly_studio_panel.cpp`, `dolly_studio_kit.hpp`) + standalone preview (`docs/collab/preview/DollyOverlayPreview.exe`)

---

## IMPORTANT — Tell Kara First: What's New From Main (`0.8.22`–`0.8.24-beta`)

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

## How to Open the Game-Free Overlay Preview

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

## Kara, please check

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

## Verified / Not Yet Verified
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

## Exact Next Step (Kara)
1. Review the **"What's New From Main (`0.8.22`–`0.8.24-beta`)"** summary above — especially `07_new_0824_anim_multibus_audio.png` and `08_new_0824_library_audio.png` before your Figma timeline polishing.
2. Open **`docs/collab/preview/DollyOverlayPreview.exe`** and review the screenshots/motion strips in `docs/collab/screenshots/` against the **"Kara, please check"** table.
3. Reply with your decisions on the **ask Kara** motion items (and any Figma timeline specs / tweaks), flip `TURN:` back to `ANDREW`, and push `collab/kara-ui`.
