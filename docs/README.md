# Deadlock Dolly Documentation

Start with [Getting started](GETTING_STARTED.md) to install and launch Dolly,
then pick the guide for what you are making.

## Core Guides

| Guide | What it covers |
| --- | --- |
| [Getting started](GETTING_STARTED.md) | Install, first launch, Linux/Proton, default shortcuts, and customizing controls |
| [Replay mode](REPLAY_MODE.md) | Camera paths, Track curves, Replace vs Move here, Follow, True POV HUD, Clean Kill-Feed, Projectile Follow, Replay → Stage Lift |
| [Stage & rigging](STAGE_AND_RIGGING.md) | Hideout/Midtown/Custom maps, custom `.glb`/`.obj` & 3D text, dynamic & Hero-Only lights, FK/Limb IK, 14-pin face, cloth, clips, Anim, Stage FX, Stage Collab |
| [In-game editor](IN_GAME_EDITOR.md) | Desktop sidebar, Kara's top rail, left drawers, pop-out cards, saved layouts, NLE dock, and Curves |
| [Exporting](EXPORTING.md) | Video, audio, Optical DOF + Hero Tracking, EXR/layers, Render Queue, `.dlyfilm` stitching, stills, Blender/AE/USD |
| [Troubleshooting](TROUBLESHOOTING.md) | Game build checks, interrupted-session recovery, HUD mod conflicts, Windows errors, and diagnostics |

## Detailed References

| Guide | What it covers |
| --- | --- |
| [Video and ReShade](VIDEO_AND_RESHADE.md) | Graphics profiles, encoders, audio, ReShade 6.x + Custom FX folder, and After Effects / USD camera import |
| [Layer export](LAYER_EXPORT.md) | Depth, HDR EXR / AOVs, Cryptomatte, World, Players, NPCs, Effects passes, and limits |
| [Screenshots](SCREENSHOTS.md) | Lossless screenshots, Hero + plate cut-outs, 4K–16K tiled stills, and True-Lens Optical HDR stills |
| [Bone Picker](BONE_PICKER.md) | Attach cameras to replay bones, Dead Eyes, Free aim, and vertical-aim lock |
| [Camera bundle](CAMERA_BUNDLE.md) | Paired `camera.json` format and projection conventions for compositing |
| [Supported camera cvars](SUPPORTED_CAMERA_CVARS.md) | The 7 frame-synchronized native Citadel DOF controls and framing curve ([JSON](SUPPORTED_CAMERA_CVARS.json)) |
| [Updating and recovery](UPDATING.md) | Packaged Windows app updates and interrupted-update recovery |
| [Published build definitions](DEFINITIONS.md) | How data-only Deadlock update support works |
| [Discord Rich Presence](DISCORD_PRESENCE.md) | Activity status settings and privacy |

The [repository README](../README.md) is the quick overview. The Windows ZIP
also includes `Start_Here.txt` and bundled export, camera-control, and update
guides.

## Development & Credits

- [Building](BUILDING.md) — source setup and the pinned Windows toolchain.
- [Contributing](../CONTRIBUTING.md) — development workflow and checks.
- [Credits](../CREDITS.md) — contributors, references, and bundled libraries.
- [Maintainer references](internal/README.md) — technical architecture notes,
  game-update reviews, and archived plans.

## Release History

- [Published releases](https://github.com/cravvnn/deadlock-dolly/releases)
- [Complete changelog](CHANGELOG.md)
- Current source release notes: [0.9.31-beta](RELEASE_NOTES_0.9.31-beta.md)
- Historical per-version release notes are archived under `docs/releases/`.
