<div align="center">

<img src="assets/dolly.png" width="120" alt="Deadlock Dolly logo">

# Deadlock Dolly

**A cinematic camera-path, scene builder, and animation suite for Deadlock.**

[![Download](https://img.shields.io/badge/Download-Releases-2ea44f?logo=github&logoColor=white)](https://github.com/cravvnn/deadlock-dolly/releases)
[![Sponsor](https://img.shields.io/badge/Sponsor-db61a2?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/cravvnn)
[![Discord](https://img.shields.io/badge/Discord-Join-5865F2?logo=discord&logoColor=white)](https://discord.gg/deadlockediting)
[![Report an issue](https://img.shields.io/badge/Report%20an%20issue-6e7781?logo=github&logoColor=white)](https://github.com/cravvnn/deadlock-dolly/issues)

![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078D4)
![License](https://img.shields.io/badge/license-MIT-2ea44f)
[![Latest release](https://img.shields.io/github/v/release/cravvnn/deadlock-dolly?include_prereleases&label=latest%20release&color=orange)](https://github.com/cravvnn/deadlock-dolly/releases/latest)

![Deadlock Dolly demo](assets/dolly-demo.gif)

</div>

Direct Deadlock cinematics from local `.dem` replays or from scratch on live
offline stages. Spawn heroes, props, and dynamic lights straight from Deadlock's
VPK archives, pose and animate full character rigs with IK, expressions, cloth
physics, and VPK clip chaining, shape multi-camera cuts and After Effects-style
2D Bezier curves, and export compositing-ready video, depth, and isolated layers
— directly inside the game or from the desktop app.

**Current source: 0.9.11-beta · Windows x64 · DirectX 11.**
Native source changes need a matching rebuilt helper. The portable app includes
Python and Tcl/Tk; no separate installation is needed.

> **Local replays & offline stages only — use at your own risk.** Dolly injects
> a native DLL into Deadlock. Keep `-insecure` in Deadlock's launch options while
> using Dolly. Close your Dolly editing session before launching Deadlock normally.

[Quick start](#quick-start) · [Features](#features) · [Guides](#guides) ·
[Compatibility](#compatibility) · [Support](#support) · [Contributors](#contributors)

## Quick start

1. Download the **Windows x64 ZIP** from [Releases](https://github.com/cravvnn/deadlock-dolly/releases) and extract it completely. Keep `_internal` beside `Dolly.exe`.
2. Open Steam, close any running Deadlock, and keep `-insecure` in the game's launch options.
3. Run **Dolly.exe**, select your Deadlock executable, and pick a mode:
   - **Replay mode:** select a local `.dem` replay and click **Open replay in Dolly**.
   - **Stage mode (no replay needed):** switch **Launch Setup** to **Stage**, pick **Hideout** or **Midtown**, and click **Open stage in Dolly**.
4. Frame a view and press **Ctrl+Alt+K** to capture a camera, or press **F8** to open the in-game rail, spawn heroes/props/lights in the left **Scene** drawer, sequence clips and keys in **Anim**, and shape curves in **Curves**.

Start the editing game through Dolly. It launches its own process with
`-dev -insecure -console` and refuses an already running game.

| Default shortcut | Action |
| --- | --- |
| **Ctrl+Alt+K** | Capture a camera (lands at the Anim playhead in Stage mode) |
| **F8** | Show or hide Dolly's in-game panels |
| **F9** | Switch to Deadlock's replay controls (or **Easy Ease** selected key in Curves) |
| **F5** / **Space** | Play or stop the camera shot / timeline |
| **Backspace** | Stop and restore (outside Anim editing) |
| **G / R / S** (+ **X / Y / Z**) | Blender-style viewport Move / Rotate / Scale with axis locks in Scene Builder |
| **Shift + `` ` ``** | Expand or restore the Curve Editor fullscreen (After Effects-style) |
| **Ctrl+C / V / D** | Copy, paste, or duplicate selected keys, clips (auto-crossfade), cuts, and FX |
| **Alt+G** | Toggle viewport guides |

Bindings can be changed under **Controls** (with separate **Replay** and **Scene Builder** tabs);
existing saved bindings may differ. See the [in-game editor guide](docs/UI_REWORK.md)
and the [user guide](docs/USER_GUIDE.md) for the full workflow.

For a video walkthrough, watch the [Dolly tutorial](https://www.youtube.com/watch?v=6l0pWXf1sVo)
by [EsteemFPS](https://www.youtube.com/@EsteemFPS).

## Features

Deadlock Dolly works in two workflows from the same app — edit cinematic shots
inside recorded `.dem` matches in **Replay Mode**, or direct custom scenes from
scratch with no replay required in **Stage Mode** (and combine scene objects,
lights, curves, atmosphere, and export tools across both).

| Replay Mode — Cinematic Camera Tool | Stage Mode — Scene Builder & Animation |
| --- | --- |
| Author smooth multi-camera paths & cuts over any local `.dem` match | Launch directly into live **Hideout** or **Midtown** stages (no `.dem` needed) |
| Follow heroes, attach cameras to bones (**Bone Picker**), and jump to kills | Spawn & direct heroes, props, and dynamic **Spot / Omni / Directional / Barn** lights |
| Animate framing, aspect ratio, DOF rack focus, Look At, and Camera Shake | Pose rigs with **FK**, **Limb IK**, expressions, bodygroups, **VPK clips** & live **cloth** |
| Record 30–600 FPS video, depth, EXR, World/Players/Effects layers & reconstructed audio | Sequence clips, poses, moves, lights, **Stage FX**, and camera cuts on the **Anim** timeline |

### Replay Mode — Cinematic Camera Tool
- **Camera paths & multi-camera cuts.** Capture views across a local `.dem`
  replay, author multiple independent camera tracks (`Cam A`, `Cam B`, ...) with
  reusable cut strips, preview live 3D path guides, and scrub or jump directly to
  match kills with `Replay | Campaths | Curves | Anim` on the bottom dock.
- **Follow & Bone Picker.** Follow any replay participant with the game's camera,
  adjust framing, or attach a camera to a specific bone with per-camera
  vertical-aim lock and camera-relative movement. See the
  [Bone Picker guide](docs/BONE_PICKER.md).
- **Framing & depth of field.** Animate aspect ratio and supported DOF controls
  alongside the camera path.
- **Game & reconstructed replay audio.** Capture game audio or reconstruct clean
  voice/SFX audio directly from replay packets in both real-time and fixed-step
  exports (the verified extractor installs automatically on first use).
- **Experimental replay repair.** Create a separate repair copy for a specific
  replay manifest problem while leaving the original `.dem` untouched.

### Stage Mode — Scene Builder & Animation
- **Live offline stages (no replay required).** Launch straight onto Deadlock's
  **Hideout** or **Midtown** maps with an optional **Pause map events** toggle to
  silence passive match noise while staging, opening directly into `Anim | Curves`.
- **VPK asset browser with 3D thumbnails.** Search and spawn heroes, props, and
  world models straight out of Deadlock's VPK archives with GPU-rendered 3D
  preview thumbnails (also usable to layer custom objects and lights into replays).
- **3D gizmos & Blender-style viewport controls.** Move, rotate, and scale any
  object with viewport gizmos or modal **`G` / `R` / `S`** hotkeys and
  **`X` / `Y` / `Z`** axis locks, switch World/Local space, focus the camera on
  any selection, and save/reload full projects with Undo/Redo.
- **Real-time dynamic lighting.** Spawn **Spot**, **Omni**, **Directional**, and
  **Barn** lights with vivid sRGB-to-linear color rendering, HSV color picker,
  intensity, range, cone angles, physically blended softness, animated light
  keyframes, and optional **Players**-layer inclusion.
- **Hero rigging, FK posing & Limb IK.** Pick and rotate hero bones right in the
  viewport (`Bones` defaults on), grab hand/foot **Limb IK** diamonds with foot
  pinning and pelvis height, mirror poses left/right, and bake cleanly back to FK.
- **Quick Poses, Hands, Face, Appearance & Pose Library.** Apply one-click Quick
  Poses and Hand presets, sculpt facial morphs and expression sliders (Blink,
  Smile, Brows, Tilt, Squint, Sneer, Pucker, Jaw, Strength), aim with **Look at
  camera**, toggle bodygroups and accessories, attach props to character bones or
  hands, and save/reuse custom presets in the **Pose Library**.
- **VPK animation clip browser & chaining.** Browse hero and shared VPK clips
  with live 3D hover preview, optional stick-figure preview, compatibility badges
  (`Ok`, `Retarget`, `Additive`), **In Place** / **Loop** / **Speed**, **Freeze to
  pose**, and **`+ Chain`** sequencing with automatic `0.15 s` crossfade blends.
- **Live secondary cloth physics.** Coat, hair, cape, and tail simulation with
  body-collider push-out, weather wind coupling, freeze-drape, and automatic
  loop-wrap settling so looping animations never whip or shake cloth.
- **NLE `Anim` timeline & Stage FX.** Sequence **Clips**, **Pose keys**, **Move
  keys**, **Light keyframes**, **Stage FX cues** (up to 7 stacked FX lanes per
  target), and **Camera Cut strips** with multi-select, `Ctrl+C`/`V`/`D`
  clipboard (auto `0.15 s` `X` crossfades on clips and lane stacking on FX),
  `Home`/`End` navigation, Auto-Key, `Cam` / `Free` live preview lock (`C`),
  `Trails` / `Ghosts` / `Bones` 3D blocking overlays, and **Stage Reference SFX**
  audio export.

### Shared Across Both Modes
- **After Effects-style Curve Editor (`Curves`).** Unified single-canvas graph
  for **Camera**, **Move**, and **Face** channels with 2D Bezier handles (`-0.5`
  to `1.5` overshoot), `F9` Easy Ease, Linear / Easy Ease / Step / Custom
  presets, shared key ease with flat-axis handle hiding, **Normalize** overlay,
  click-and-drag playhead scrubbing, `Space` play/stop, Stage loop-to-Anim
  distance, and **`Shift +` `` ` ``** fullscreen mode.
- **Cinema camera rigging.** **Framing Guides**, **Look At** target tracking,
  **DOF Focus Target** live rack-focusing, and procedural **Camera Shake**.
- **Real-time Atmosphere, Weather & Lens Rain.** DX11 volumetric fog/atmosphere
  controls, wind-driven weather effects, and GPU **Lens Rain** water droplets.
- **Video, depth, layers & 8K stills.** Real-time or fixed-step 30–600 FPS
  H.264 / HEVC / lossless FFV1 exports, paired depth masters, float EXRs, After
  Effects & USD camera bundles, World / Players / Effects isolated layer takes,
  and up to 8K stills with players-only mattes and cut-out hero presets.
- **ReShade integration & Discord Rich Presence.** Optional color and verified
  depth-based ReShade effects with a bundled crosire/prod80 shader library and
  `Home` key isolation while editing in Dolly (extract **ReShade64.dll** using
  7-Zip; **do not run the installer or install it into Deadlock for Dolly** — see
  the [ReShade setup guide](docs/VIDEO_AND_RESHADE.md#set-up-reshade)), plus
  optional [Discord Rich Presence](docs/DISCORD_PRESENCE.md) with private file
  paths.

## Guides

Start with the [documentation index](docs/README.md) for all current guides.

| What you need | Guide |
| --- | --- |
| Setup, controls, replay preparation and recovery | [User guide](docs/USER_GUIDE.md) |
| Camera, Follow, Bone Picker, curves and saved layouts | [In-game editor](docs/UI_REWORK.md) |
| Recording, encoders, audio and ReShade | [Video and ReShade](docs/VIDEO_AND_RESHADE.md) |
| High-resolution screenshots and mattes | [Screenshots](docs/SCREENSHOTS.md) |
| Depth, isolated layers and capture limits | [Layer export](docs/LAYER_EXPORT.md) |
| Camera metadata for compositing | [Camera bundle](docs/CAMERA_BUNDLE.md) |
| Updates and interrupted-update recovery | [Updating and recovery](docs/UPDATING.md) |

## Compatibility

Native mode requires reviewed builds of Deadlock's `client.dll`, `engine2.dll`
and `tier0.dll`. Dolly checks the installed modules before loading its native
helper. Reviewed build definitions are published separately from releases, so a
client-only update can often be supported without downloading a new Dolly
build. See [published build definitions](docs/DEFINITIONS.md).

Use **Settings → Troubleshooting & recovery → Startup controls → Check game build**
to check your installation. **Console (legacy)** opens the manual Startup controls
when selected. It can remain usable across a client-only update when its separate
configuration and unlocker requirements still pass. It does not provide native
recording or layers, and is not guaranteed to survive every game update.
Camera compatibility does not by itself establish support for Depth or Players
output. See the [user guide](docs/USER_GUIDE.md) for build checks and recovery;
the [maintainer reference](docs/internal/GAME_UPDATES.md) explains compatibility review.

Dolly is in beta. High FPS and high-resolution output depend on the game,
encoder and GPU; the available settings do not guarantee every workload.
Fixed-step Color exports can carry game or reconstructed audio through the
engine's frame-locked WAV recorder; extra layer takes stay silent. Depth, matte
and replay-seeking limits are covered in the guides above.

## Application updates

Packaged Windows builds check the published Latest release in the background
when automatic checking is enabled. The notice shows **What's changed**,
**Update now** and **Later**; manual checks are under **Settings → Updates**.

Every update requires **Update now**. Nothing downloads or installs before that
click, and **Later** leaves the update available. If Dolly asks you to save work
or close the game, do that and click **Update now** again. Settings, shots and
external tool paths are preserved. See [updating and recovery](docs/UPDATING.md).

Dolly also refreshes the small
[published build definitions](docs/DEFINITIONS.md) file in the background when
automatic checking is enabled. That file only adds game builds that are already
reviewed, is cached beside `Dolly.exe`, and never installs or runs anything.

## Session files

Dolly temporarily mounts its plugins for each editing session, restores the
original `gameinfo.gi` after unlocker initialization and removes its generated
plugin folder when the game exits. If Dolly closes first, its cleanup helper
waits for that game process. Keep logs and recovery backups after an interrupted
session.

With Deadlock closed, use **File → Recover game configuration** to check an
interrupted session. Configuration conflicts and unrecognized files are left
intact. The [user guide](docs/USER_GUIDE.md) covers recovery and conflicting HUD mods.

## Development

Run the source editor with Python 3.10+ and Tcl/Tk:

```console
python -m dolly
```

The basic source editor needs no pip dependencies; native features require the
compiled Windows helper. Full regression checks and optional audio workflows
need their documented dependencies. See [Building](docs/BUILDING.md) for setup
and the pinned Windows toolchain, and [Contributing](CONTRIBUTING.md) for development guidance.

`SOURCE_FILES.txt` defines the clean source export. Logs, personal replays,
settings and build outputs stay out of Git.

## Support

Contact **@Cravvnn on Discord**, join the [Deadlock Editing Discord](https://discord.gg/deadlockediting),
or [report an issue](https://github.com/cravvnn/deadlock-dolly/issues).
Include the Dolly version, the action that failed and the ZIP from
**Export diagnostics**. If the app does not open, include
`logs/Dolly_startup.log` and `logs/Dolly.log` when available.

Review diagnostics before posting publicly; they can contain local paths and
replay names.

## Contributors

- [@ux-kara](https://github.com/ux-kara) — complete 0.9.0-beta in-game Replay and Stage UI/UX redesign, desktop interface design, artwork treatments, and desktop dialog polish.
- [@zero-r3x1](https://github.com/zero-r3x1) — faster After Effects and USD camera exports, Unicode USD shot names ([PR #32](https://github.com/cravvnn/deadlock-dolly/pull/32)), and the Circle/Orbit camera rig idea ([PR #51](https://github.com/cravvnn/deadlock-dolly/pull/51)).
- [@ExoCalibra](https://github.com/ExoCalibra) — Bone and Weapon vertical-aim lock and camera-relative movement in attached preview ([PR #29](https://github.com/cravvnn/deadlock-dolly/pull/29)).
- [@SamuelCurrid](https://github.com/SamuelCurrid) — After Effects and USD camera exports, camera tracks and forward-seek undershoot recovery ([PR #25](https://github.com/cravvnn/deadlock-dolly/pull/25), [PR #28](https://github.com/cravvnn/deadlock-dolly/pull/28)).
- [@paralin](https://github.com/paralin) — Linux/Proton Steam discovery, Wine mount-point handling and interrupted plugin-cleanup recovery.
- [@tbhtho](https://github.com/tbhtho) — in-game UI rework and saved panel layouts.
- [@s34532](https://github.com/s34532) — custom particle effects, native confetti rain, game-only audio capture and reconstructed clip audio.
- [@Hesykhia](https://github.com/Hesykhia) — high-resolution screenshot export with players-only mattes; update-control feedback.

See [Credits](CREDITS.md) for the project's creator, each contributor's work,
HLAE and other references, libraries and development tools from Dolly's history.

## Code Signing Policy

Official Windows builds are compiled from public source in this repository's
GitHub Actions workflow and verified with SHA-256 checksums (`SHA256SUMS.txt`).

- **Scope:** Code signing applies only to first-party Deadlock Dolly
  executables and DLLs compiled from source in this repository
  (`Dolly.exe`, `DollyApp.exe`, `DollyNative.dll`, `DollyGameAudio.exe`,
  `DollyReplayIndex.exe`, and `DollyReplayTracks.exe`). Third-party bundled
  components retain their upstream binaries and license notices under
  `third_party/`.
- **Privacy policy:** Deadlock Dolly runs locally on your machine and collects
  no telemetry, analytics, or personal data. Network access is limited to
  checking GitHub Releases and the published build-definitions file when you
  request an update check or enable automatic checking; no replays, game files,
  or diagnostics are ever uploaded automatically.

## License

Dolly source uses the [MIT license](LICENSE.txt). Bundled components retain
their own notices under `third_party/` and `native/vendor/`. Artwork has
separate terms in [assets/README.md](assets/README.md).

## Releases

- [Downloads and published release notes](https://github.com/cravvnn/deadlock-dolly/releases)
- [0.8.16-beta release notes](docs/RELEASE_NOTES_0.8.16-beta.md)
- [0.8.15-beta release notes](docs/RELEASE_NOTES_0.8.15-beta.md)
- [0.8.14-beta release notes](docs/RELEASE_NOTES_0.8.14-beta.md)
- [0.8.13-beta release notes](docs/RELEASE_NOTES_0.8.13-beta.md)
- [0.8.12-beta release notes](docs/RELEASE_NOTES_0.8.12-beta.md)
- [0.8.11-beta release notes](docs/RELEASE_NOTES_0.8.11-beta.md)
- [0.8.10-beta release notes](docs/RELEASE_NOTES_0.8.10-beta.md)
- [0.8.8-beta release notes](docs/RELEASE_NOTES_0.8.8-beta.md)
- [0.8.7-beta release notes](docs/RELEASE_NOTES_0.8.7-beta.md)
- [0.8.6-beta release notes](docs/RELEASE_NOTES_0.8.6-beta.md)
- [0.8.5-beta release notes](docs/RELEASE_NOTES_0.8.5-beta.md)
- [0.8.4-beta release notes](docs/RELEASE_NOTES_0.8.4-beta.md)
- [0.8.2-beta release notes](docs/RELEASE_NOTES_0.8.2-beta.md)
- [0.8.0-beta release notes](docs/RELEASE_NOTES_0.8.0-beta.md)
- [0.7.34-beta release notes](docs/RELEASE_NOTES_0.7.34-beta.md)
- [0.7.26-beta release notes](docs/RELEASE_NOTES_0.7.26-beta.md)
- [0.7.2-beta release notes](docs/RELEASE_NOTES_0.7.2-beta.md)
- [0.7.0-beta release notes](docs/RELEASE_NOTES_0.7.0-beta.md)
- [0.6.97-alpha release notes](docs/RELEASE_NOTES_0.6.97-alpha.md)
- [0.6.83-alpha release notes](docs/RELEASE_NOTES_0.6.83-alpha.md)
- [0.6.81-alpha release notes](docs/RELEASE_NOTES_0.6.81-alpha.md)
- [0.6.80-alpha release notes](docs/RELEASE_NOTES_0.6.80-alpha.md)
- [Complete changelog](docs/CHANGELOG.md)
