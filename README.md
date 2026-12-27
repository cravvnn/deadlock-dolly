<div align="center">

<img src="assets/dolly.png" width="112" alt="Deadlock Dolly logo">

# Deadlock Dolly

**Cinematic cameras, custom stages, and animation for Deadlock.**<br>
In-game DirectX 11 overlay and desktop editor for local replays and offline stages.

[![Download](https://img.shields.io/badge/Download-Releases-2ea44f?logo=github&logoColor=white)](https://github.com/cravvnn/deadlock-dolly/releases)
[![Guides](https://img.shields.io/badge/Guides-Docs-0078D4?logo=readthedocs&logoColor=white)](docs/README.md)
[![Discord](https://img.shields.io/badge/Discord-Join-5865F2?logo=discord&logoColor=white)](https://discord.gg/deadlockediting)
[![Sponsor](https://img.shields.io/badge/Sponsor-db61a2?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/cravvnn)
[![Report an issue](https://img.shields.io/badge/Report%20an%20issue-6e7781?logo=github&logoColor=white)](https://github.com/cravvnn/deadlock-dolly/issues)

[![Latest release](https://img.shields.io/github/v/release/cravvnn/deadlock-dolly?include_prereleases&label=latest%20release&color=orange)](https://github.com/cravvnn/deadlock-dolly/releases/latest)
![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078D4)
![License](https://img.shields.io/badge/license-MIT-2ea44f)

![Deadlock Dolly demo](assets/dolly-demo.gif)

</div>

---

**Deadlock Dolly** works right inside Deadlock or from the desktop app, with no separate Python install required.

Shoot smooth multi-camera paths inside local `.dem` replays, or jump onto a live offline stage to spawn heroes, light sets, pose character rigs, and animate scenes from scratch. When your shot is ready, export high-framerate video, depth passes, isolated layers, or Blender and After Effects cameras.

**Current source: 0.9.33-beta · Windows x64 · DirectX 11**

> **Local replays and offline stages only (use at your own risk).** Dolly loads a local helper DLL into the editing session it launches. Keep `-insecure` in Deadlock's Steam launch options while using Dolly, and close your editing session before playing normally.

## Two Ways to Create

| **Replay Mode:** Shoot Inside Matches | **Stage Mode:** Build Scenes From Scratch |
| --- | --- |
| Open any local `.dem` replay and direct multi-camera paths, cuts, Follow, Bone Picker, and True POV shots | Launch straight onto **Hideout**, **Midtown**, or custom maps with no `.dem` replay required |
| Layer custom lights, weather, props, optical blur, and clean kill-feed directly over match action | Spawn heroes, props, custom `.glb`/`.obj` models, 3D text, and lights; pose, rig, and animate on the **Anim** timeline |

Move freely between both: **Replay → Stage Lift** pulls live match heroes, ragdolls, NPCs, and stock ability FX into an editable Stage scene, and **`.dlyfilm`** sequences stitch Replay and Stage shots together in one session.

## Quick Start

1. Download the **Windows x64 ZIP** from [Releases](https://github.com/cravvnn/deadlock-dolly/releases) and extract the whole folder (keep `_internal` beside `Dolly.exe`).
2. Open Steam, close any running Deadlock, and keep `-insecure` in Deadlock's launch options.
3. Run **Dolly.exe**, confirm your Deadlock executable, and either choose a local `.dem` (**Replay**) or switch **Launch Setup** to **Stage** (**Hideout**, **Midtown**, or custom map), then click **Open in Dolly**.
4. Fly to a view and press **`K`** to capture a camera, press **`F8`** to open the in-game panels, and press **`F5`** to play your shot.

Prefer a video walkthrough? Watch the [Dolly tutorial](https://www.youtube.com/watch?v=6l0pWXf1sVo) by [EsteemFPS](https://www.youtube.com/@EsteemFPS).

## Core Shortcuts

| Default shortcut | Action |
| --- | --- |
| **`K`** | Capture camera (lands at the Anim playhead in Stage mode) |
| **`Ctrl+Alt+K`** | Open Quick search palette |
| **`F8`** | Show or hide Dolly's in-game panels |
| **`F9`** | Game UI / True POV in Replay, or **Easy Ease** selected key in Curves |
| **`F5`** / **`Space`** | Play or stop the shot / timeline |
| **`F4`** | Start or finish recording |
| **`Backspace`** | Stop and restore camera |
| **`G` / `R` / `S`** (+ **`X` / `Y` / `Z`**) | Move, rotate, or scale objects and bones with axis locks |
| **`Shift +` `` ` ``** | Expand or restore the Curve Editor fullscreen |
| **`Alt+G`** | Toggle framing guides |

Every shortcut (including mouse side buttons) can be customized in **Controls**. Existing saved bindings are preserved across updates.

## What's Included

| Area | Highlights |
| --- | --- |
| **Cameras & Cuts** | Loop-free **Track** path default (plus Spline, Smooth, Linear), **Replace** vs **Move here**, multi-camera cut strips, Follow, Bone Picker, Projectile Follow, Look At, Camera Shake, and After Effects-style 2D Bezier **Curves**. |
| **Stage & Custom 3D/Text** | Live **Hideout**, **Midtown**, and custom community maps; game heroes and props with 3D thumbnails; custom **`.glb` / `.obj`** 3D meshes and beveled extruded **3D text**. |
| **Rigging & Animation** | Viewport FK bones, **Limb IK** with pole handles and space switching, 14-pin on-face posing, live secondary cloth physics, game animation clip chaining, multi-track **Anim** timeline, **Stage FX**, and live **Stage Collab**. |
| **Lighting & Atmosphere** | Real-time **Spot**, **Omni**, **Directional**, and **Barn** lights, **Hero-Only** isolation lights with zero world spill, dynamic weather, lens rain droplets, and volumetric smoke/steam plumes. |
| **Optical Look & ReShade** | Pre-tonemap **Optical DOF (HDR)** with live **Hero Tracking**, Citadel DOF, film/color grading, and **ReShade 6.x** support with a persistent **Custom FX** folder preserved across updates. |
| **Export & Compositing** | 30–600 FPS video with real-time or fixed-step audio, 16-bit HDR EXR / depth / Cryptomatte / isolated layers, **Render Queue**, **`.dlyfilm`** multi-shot stitching + `.otio`/`.edl`, 4K–16K tiled & optical stills, **Blender 5.2/5.3** + **DollyBake**, and After Effects / USD cameras. |

## Guides

Browse the full [documentation index](docs/README.md) or jump straight to a guide:

| Guide | What it covers |
| --- | --- |
| [Getting started](docs/GETTING_STARTED.md) | Install, first launch, Linux/Proton, shortcuts, and customizing controls |
| [Replay mode](docs/REPLAY_MODE.md) | Camera paths, Track curves, Follow, True POV HUD, Clean Kill-Feed, Projectile Follow, Replay → Stage Lift |
| [Stage & rigging](docs/STAGE_AND_RIGGING.md) | Maps, custom `.glb`/`.obj` & 3D text, lights, FK/Limb IK, 14-pin face, cloth, clips, Anim, Stage FX, Stage Collab |
| [In-game editor](docs/IN_GAME_EDITOR.md) | Top rail, left drawers, pop-out cards, saved layouts, Curves, and the bottom NLE dock |
| [Exporting](docs/EXPORTING.md) | Video, audio, Optical DOF, EXR/layers, Render Queue, `.dlyfilm` stitching, stills, Blender/AE/USD |
| [Video & ReShade](docs/VIDEO_AND_RESHADE.md) | Graphics profiles, encoders, ReShade 6.x setup, Custom FX folder, and bundled shaders |
| [Troubleshooting](docs/TROUBLESHOOTING.md) | Build checks, definitions, interrupted-session recovery, HUD mod conflicts, and diagnostics |

## Compatibility, Updates & Safety

- **Game updates:** Native mode verifies reviewed builds of Deadlock before loading. Many hotfixes are supported automatically through [published build definitions](docs/DEFINITIONS.md) without a new download.
- **Updates:** Packaged builds check for new releases in the background and show **What's changed**. Nothing downloads or installs until you click **Update now**, and all settings, shots, and custom ReShade shaders stay untouched. See [Updating and recovery](docs/UPDATING.md).
- **Clean sessions:** Dolly uses a separate session settings folder and restores your original `gameinfo.gi` automatically. If a session is ever interrupted, close Deadlock and use **File → Recover game configuration** (see [Troubleshooting](docs/TROUBLESHOOTING.md)).

## Support

Need help or want to share a shot? Join the [Deadlock Editing Discord](https://discord.gg/deadlockediting), reach **@Cravvnn** on Discord, or [open an issue](https://github.com/cravvnn/deadlock-dolly/issues). Include your Dolly version, what failed, and the ZIP from **Export diagnostics** (review paths before posting publicly).

## Contributors

- [@ux-kara](https://github.com/ux-kara): complete 0.9.0-beta in-game Replay and Stage UI/UX redesign, desktop interface design, artwork treatments, and desktop dialog polish.
- [@zero-r3x1](https://github.com/zero-r3x1): faster After Effects and USD camera exports, Unicode USD shot names ([PR #32](https://github.com/cravvnn/deadlock-dolly/pull/32)), and the Circle/Orbit camera rig idea ([PR #51](https://github.com/cravvnn/deadlock-dolly/pull/51)).
- [@ExoCalibra](https://github.com/ExoCalibra): Bone and Weapon vertical-aim lock and camera-relative movement in attached preview ([PR #29](https://github.com/cravvnn/deadlock-dolly/pull/29)).
- [@SamuelCurrid](https://github.com/SamuelCurrid): After Effects and USD camera exports, camera tracks, and forward-seek undershoot recovery ([PR #25](https://github.com/cravvnn/deadlock-dolly/pull/25), [PR #28](https://github.com/cravvnn/deadlock-dolly/pull/28)).
- [@paralin](https://github.com/paralin): Linux/Proton Steam discovery, Wine mount-point handling, and interrupted plugin-cleanup recovery.
- [@tbhtho](https://github.com/tbhtho): in-game UI rework and saved panel layouts.
- [@s34532](https://github.com/s34532): custom particle effects, native confetti rain, game-only audio capture, and reconstructed clip audio.
- [@Hesykhia](https://github.com/Hesykhia): high-resolution screenshot export with players-only mattes and update-control feedback.

See [CREDITS.md](CREDITS.md) for full credits, libraries, and project references.

## Code Signing & Privacy

Official Windows builds are compiled from public source via GitHub Actions and verified with `SHA256SUMS.txt`. Code signing applies only to first-party Dolly binaries (`Dolly.exe`, `DollyApp.exe`, `DollyNative.dll`, `DollyGameAudio.exe`, `DollyReplayIndex.exe`, `DollyReplayTracks.exe`); third-party components keep their upstream notices under `third_party/`. Dolly runs locally with zero telemetry or analytics, and network access is strictly limited to checking GitHub Releases and published build definitions when enabled.

## License & Releases

MIT license (see [LICENSE.txt](LICENSE.txt) and [assets/README.md](assets/README.md)). Download packaged builds from [GitHub Releases](https://github.com/cravvnn/deadlock-dolly/releases) or read the [complete changelog](docs/CHANGELOG.md). Interested in building from source? See [Building](docs/BUILDING.md) and [Contributing](CONTRIBUTING.md).

---

<p align="center">
  Questions, ideas, or a cinematic to share? Join us on
  <a href="https://discord.gg/deadlockediting">Discord</a>.
</p>
