### Deadlock Dolly v0.9.50-beta

**0.9.50-beta**

- **Deadlock Build 6969 Support (January 1, 2027 Patch).**
  **Before:** Deadlock Build `6969` (`VersionDate Jan 01 2027 15:20:04`, `Steam buildid 27844057`) shipped new Steam depot manifests (`1422451`, `1422452`, `1422456`) and an updated `server.dll`, leaving `stock-provenance.json` and `definitions.json` stale for installs without cached Steam manifests.
  **After:** added Build `6969`'s reviewed Steam depot triple to `assets/editing/stock-provenance.json`, `assets/editing/profile.json`, and `definitions.json`, and verified that all 11 reviewed client, engine, renderer, audio, Panorama, particle, mesh, resource, and filesystem modules plus `pak01_dir.vpk` and `gameinfo.gi` match Build `6968` byte-for-byte.

- **Full Offline & Live Verification On Deadlock Build 6969.**
  **Before:** Build `6969` had not yet been checked end-to-end across compiled native feature surfaces or live Replay and Stage sessions.
  **After:** verified all 22/22 compiled feature surfaces via `tools/check_game_update.py --require-compiled` and live-tested Replay (`12/12` hero roster, bottom player selector, standalone overhead health bars & names, 256-bone Bone Camera & Bone Picker, Follow/POV/Projectile Follow v3) and in-place Stage (`dl_hideout` train `func_mover` sync and Stage overhead bars) on Build `6969`.

### Deadlock Dolly v0.9.49-beta

**0.9.49-beta**

- **Stopped Stock Deadlock HUD From Popping Up On Bone Camera / Bone Picker Attach.**
  **Before:** attaching to a hero with Bone Picker or `Attach here` mapped live HUD presets to `POV` (`Full HUD`, turning on `citadel_hud_visible 1`, viewmodels, and own-health HUD), causing Valve's entire replay UI to pop back onto screen every time you detached and reattached.
  **After:** Bone Camera / Bone Picker attach preview now maps to the `Follow` camera kind (defaulting to `No HUD`, matching shot playback and export), verified live across repeated attach, detach, and reattach cycles on Deadlock Build `6968`.

- **Scoped Live `POV` HUD Presets Strictly To Active Player POV.**
  **Before:** `_active_live_hud_kind` classified `Bone Camera` preview and any free or `Hero chase` view as `POV` whenever Export -> Source happened to be set to `Player POV`, allowing HUD preset updates outside Player POV to reveal the full game HUD unexpectedly.
  **After:** live HUD preset resolution now treats `Bone Camera` preview and `Hero chase` as `Follow` and free camera as `Free`, reserving `POV` HUD presets exclusively for active `Player POV` follow or playback/recording.

### Deadlock Dolly v0.9.48-beta

**0.9.48-beta**

- **Standalone Overhead Health Bars & Player Names Toggle.**
  **Before:** the Scene appearance checkbox (*Hide floating health bars*) was inverted, did not control `citadel_unit_status_enabled` or player name visibility, and could not show floating health bars and player names independently of Valve's main HUD in Replay or Stage mode.
  **After:** replaced it with a positive **Overhead health bars & names** toggle in Look -> Scene appearance that shows or hides floating health bars and player names cleanly on their own (with zero Valve HUD when No HUD is active, or hidden under Spectator HUD), suppresses them automatically during non-Color auxiliary layer passes, and clears Stage photomode blocking when enabled.

- **Streamlined Player POV Workflow & Projectile Follow v3.**
  **Before:** shooting Player POV clips required manually pausing the replay, switching the export source away from camera paths, and juggling separate duration controls, while Projectile Follow used wall-clock timing, could lock onto other players' projectiles, and had no lateral framing angles or live telemetry.
  **After:** single-click Follow auto-switches the export source to Player POV when fewer than two camera keys exist, `Prepare POV` auto-pauses playing replays, added **Preview POV**, **Bake POV to Camera Path** (RDP curve bake), editable custom durations, inline In/Out/Clear take controls, and POV stills/Hero+plate exports; Projectile Follow v3 adds followed-hero owner filtering (fixing the `C_BasePlayerPawn` schema crash on Build `6968`), deterministic replay-time `dt`, **Behind / Side / Front** angles with lateral offset, live telemetry, and Target Lock.

- **Fixed Stage Live Map Prop Desync (Hideout Train & Movers).**
  **Before:** exporting Stage clips on maps with moving scene entities such as the Hideout train drifted out of sync with live preview because shutter sub-steps were not multiplied into `host_framerate`, speed curves did not sync `host_timescale`, and `func_mover` entities kept running during recording setup.
  **After:** Stage `Players` captures multiply step FPS by shutter sub-steps and retain shutter sampling on non-frozen takes, speed and curve playback journals and syncs `host_timescale`, and `func_mover` entities pause and resume cleanly across recording setup, stop, error, and disconnect paths.

- **Cinematography, Atmosphere, Hotkeys & ReShade Improvements.**
  **Before:** `EffectsBlack` / `EffectsWhite` matte plates lacked shutter motion blur, `All lights off` could dim metal surfaces and props instead of just emissive bulbs and signs, camera keys could not be jumped to directly with number keys, and ReShade depth/shader setup and hotkey conflicts had to be checked manually.
  **After:** enabled SDR shutter motion blur on `EffectsBlack` / `EffectsWhite` matte plates (preserving exact difference matting), narrowed `All lights off` to real lights and emissive windows/neon/lamp bulbs, added `1..0` / `Shift+1..0` direct camera key jumps, feathered snow overhang edges with crystal sparkle, added ReShade Reversed-Z Depth setup and shader-pack scanning, and added a same-scope conflict banner plus collapsible visual keyboard map on the Controls page.

### Deadlock Dolly v0.9.47-beta

**0.9.47-beta**

- **Full Native Compiled Build 6968 Support (Hero Roster, Portraits, Follow & Bone Picker).**
  **Before:** upgrading from `0.9.45-beta` or `0.9.46-beta` left an older cached `DOLLY_DEFINITIONS.json` beside `Dolly.exe` that shadowed the newer bundled definitions, while compiled native headers still targeted Build `6965`, leaving `Bone camera -> Target` stuck on `Free path`, bottom timeline player icons missing, and timeline player clicks unable to move the camera to the selected hero.
  **After:** Build `6968` is now compiled natively across every compatibility profile, generated header, Follow anchor, attach runtime, and manifest pin (zero reliance on remote definitions), and `definitions.py` now prefers a newer bundled `_internal/definitions.json` over stale or obsolete-ABI cached files while preventing stale CDN startup refreshes from downgrading active definitions.

- **Fixed Stage Bone Camera Append, Stage F-Focus & Bone Camera Status Clarity.**
  **Before:** clicking `Append bone camera` in Stage mode and pressing `F` to focus on a placed Stage object were dropped by native action validation, desktop `Bone Picker...` with an empty shot did not open the picker after starting an attached view, failed startup schema queries never retried, and an empty replay hero roster silently showed only `Free path`.
  **After:** admitted Stage Bone Camera (`ApplyCameraRig` ops 10/11) and `SceneSandboxFocusCamera` pose payloads in native validation, added automatic retries for startup attach schema queries, wired desktop `open_bone_picker=True` and offset keys cleanly, and added clear in-drawer status notices in `Bone camera` whenever schema fields are loading or no heroes are present at the current tick.

- **Strict Compiled Release Verification & Preload Compatibility Guard.**
  **Before:** `Check game compatibility` did not recognize ABI 5 `automatic preload` coverage, and `tools/check_game_update.py` could pass solely via `definitions.json` without alerting when compiled native profiles lagged behind the installed Deadlock build.
  **After:** `compatibility.py` now recognizes ABI 5 preload profiles, and `tools/check_game_update.py --require-compiled` enforces full compiled profile, generated header, and PE span verification before every release.

### Deadlock Dolly v0.9.46-beta

**0.9.46-beta**

- **Working Follow Panel & Timeline Player Teleport on Deadlock Build 6968.**
  **Before:** on Build `6968`, the in-game Follow panel showed `Follow unavailable for this game build.` and clicking players on the Replay timeline could not follow or teleport to them because Follow availability and player-focus helpers still checked Build `6965` pins instead of active build definitions.
  **After:** Follow availability, Follow panel hero selection (Player POV and Hero chase), and timeline click-to-follow / player teleport now read directly from active ABI 5 build definitions on Build `6968` and future updates.

- **Fixed Build 6968 Native Hero Roster & Bone Attach Runtime.**
  **Before:** the Build `6968` definition placed `attach_runtime.initializer` `0x30` bytes ahead of its checked instruction sequence, preventing native attach discovery from populating live replay heroes for Follow, Bone Picker, and POV attach.
  **After:** corrected the Build `6968` attach initializer RVA (`0x225f2f0`) with backwards-compatible fallback for cached `0.9.45` definitions, verified live across all 12 replay heroes in Replay mode and Scene Sandbox in Stage mode.

- **Complete Cross-Subsystem Patch Verification for Deadlock Updates.**
  **Before:** offline game-update checks did not validate raw `client.dll` PE byte-proofs, team-color AOBs, or Panorama clock imports, allowing offset drift in secondary subsystems to slip past patch checks.
  **After:** expanded `tools/analyze_update.py` and `tools/check_game_update.py` with real-PE byte-proof checks (`attach_runtime`, `minimap`, and `follow_anchor` CALL targets), team-color AOB verification, Panorama clock import checks, and shifted future-build regression tests covering Follow and player teleport.

### Deadlock Dolly v0.9.45-beta

**0.9.45-beta**

- **Deadlock Build 6968 Support (December 30, 2026 Patch).**
  **Before:** updating Deadlock to Build `6968` (`client.dll`, `server.dll`, and updated Steam depot manifests) blocked launch admission and left Dolly unable to attach its native camera, Follow, replay, confetti, gameplay effects, and volumetric fog hooks on the new patch.
  **After:** updated Dolly's Build `6968` compatibility definitions, Steam depot provenance, volumetric fog profile, and native fast-path pins for both Replay and Stage modes, verified live with Dolly's built-in `tier0.dll` ConVar unhide in direct server mode.

- **Offline-Ready Build Definitions Inside Portable Releases.**
  **Before:** fresh installs or offline launches without a cached `DOLLY_DEFINITIONS.json` beside `Dolly.exe` could not read newly published build definitions until an online refresh completed.
  **After:** Dolly now bundles the latest `definitions.json` inside the portable app as an offline fallback whenever no cached `DOLLY_DEFINITIONS.json` is present yet, while continuing to honor cached refreshes and fail-closed validation.

### Deadlock Dolly v0.9.44-beta

**0.9.44-beta**

- **Working Mouse & Keyboard Input on ReShade 6.9.0 and 6.9.1 (All ReShade 6.x Supported).**
  **Before:** ReShade `6.9.0` and `6.9.1` introduced an upstream regression where runtimes created through `ReShadeCreateEffectRuntime` were omitted from ReShade's internal runtime registry, leaving the in-game ReShade menu showing `"No keyboard or mouse input available."` with a frozen cursor even when installed cleanly.
  **After:** Dolly now includes a verified, fail-closed compatibility shim specifically for ReShade `6.9.0` and `6.9.1` that registers and cleans up the runtime cleanly across startup, swapchain resize, and exit while leaving ReShade `6.0` through `6.8.x` and fixed `6.9.2+` builds completely untouched.

- **Zero-Error Bundled Shader Compilation on ReShade 6.9.x.**
  **Before:** the bundled `kMirror.fx` shader failed to compile under ReShade `6.9.x` (`error X3003: redefinition of 'CMath_Med3_FLT1'`) because `shared/cMath.fxh` defined `CMath_Med3_FLT1` twice, triggering ReShade's red shader error banner on startup.
  **After:** removed the duplicate `CMath_Med3_FLT1` definition in `shared/cMath.fxh` so all bundled shaders compile cleanly across ReShade `6.0` through `6.9.1+`.

### Deadlock Dolly v0.9.43-beta

**0.9.43-beta**

- **Stable Custom Fog & Depth Effects Under Scaled / Upscaled Rendering and Bridges.**
  **Before:** playing with render scale below 100%, FSR1, FSR2, DLSS, or dynamic resolution caused Source 2's depth-upscale pass to trip Dolly's depth validator and flash or drop custom fog, especially near bridges and dynamic props whose late constant buffers could replace the frame's camera projection.
  **After:** Dolly now recognizes Source 2's depth-only fullscreen upscale pass cleanly while matching camera calibration against the world render viewport, preserves verified `PerView` camera constants across late draws, interleaved depth targets, and deferred command lists, and keeps custom fog, weather, Optical DOF, hero relighting, and depth passes rock-solid across native and upscaled rendering.

- **Working Mouse Input & Clear Diagnostics in the ReShade Overlay.**
  **Before:** opening the managed ReShade menu locked ImGui navigation to keyboard-only while Deadlock could keep re-centering or clipping the cursor, and inherited `RESHADE_DISABLE_INPUT_HOOK` environment variables or late SDL3 raw-mouse registration could trigger `"No keyboard or mouse input available."`
  **After:** opening ReShade now hands off mouse input cleanly, blocks Deadlock cursor warps and clips while the ReShade overlay is open, releases boundless look cleanly on switch, strips inherited `RESHADE_DISABLE_INPUT_HOOK` automatically, validates swapchain window ownership, resyncs raw input registrations before opening the menu, and reports ReShade input capture warnings directly in Settings and the Activity Log.

- **In-Game & Desktop Audio Export Controls + Companion Desk Wiring Fixes.**
  **Before:** the in-game Export drawer had no toggles for Replay game audio or reconstructed audio, the desktop Export tab kept both audio checkboxes tucked inside a collapsed disclosure without syncing immediately to the overlay, and several Companion Desk actions (Copy Crash ZIP, Import Mocap, Live Hero Take, Ragdoll Pose Settle, and Camera Rigs) referenced stale internal helper names.
  **After:** **Include game audio** and **Include reconstructed audio** are now front-and-center in both the in-game Export drawer (right above **Record video**) and the desktop Export tab, sync live in both directions, and all Companion Desk actions (including Copy Crash ZIP and Stage Workflows tools) are fully wired end-to-end.

### Deadlock Dolly v0.9.42-beta

**0.9.42-beta**

- **Keyframed Optical DOF (HDR) with Inline Diamonds & Timeline Tracks.**
  **Before:** Optical DOF (HDR) focus distance, aperture, focal length, and max blur stayed static across a shot unless driven live by a Focus target, and unchecking **Link Rack Focus** could still inherit a stale tracked focus distance.
  **After:** **Look > Optical DOF (HDR)** now puts inline Kara keyframe diamonds beside **Aperture**, **Focal length**, **Focus dist**, and **Max blur** (hollow when static, muted when animated, gold on a key, with right-click easing and clear), adds native **Optical DOF** keyframe tracks on both the **Anim** and **Replay** timelines with click-to-jump, drag-to-retime, `Delete` removal, and right-click easing (`Smooth`, `Linear`, `Ease in`, `Ease out`, `Hold`), interpolates focus pulls smoothly in log space across Replay, Stage, Play cinematic, Click-to-Focus, and fixed-step export, and saves keyframes in `.dolly.json`.

- **In-Game Hero Shader Editing & Custom Sun / Ray Shadows.**
  **Before:** styling hero materials (toon shading, ink outlines, rim lights, emission glow, or tint overrides) required exporting outside Deadlock, and map lighting had no way to re-aim directional sunlight or cast custom ray shadows across the scene.
  **After:** **Look > Hero shader** and **Rig > Looks** add live per-instance shader overrides (toon ramp, ink outline, rim glow, emission, fresnel, and tint presets), and **Map > Sun & Ray Shadows** adds opt-in directional sunlight and depth-traced / DXR 1.1 ray shadows with azimuth, elevation, softness, bounce, and sun/shadow tint controls in live preview and exports.

- **Slim Companion Desk & Cleaner Map Pieces Picking.**
  **Before:** the desktop window duplicated older camera, rig, and stage editing tabs that now live inside the in-game Kara overlay, and **Map Pieces** editing in Hideout and Midtown drew stacks of false wireframe boxes over particle smoke columns and decal overlays.
  **After:** the desktop app is streamlined into a compact Companion Desk focused on launch, live session status, saves, tools, and settings, and **Map Pieces** now skips particle-spawned smoke columns, instanced particle meshes, mesh-builder transients, and decal overlays for cleaner selection and faster map scans.

### Deadlock Dolly v0.9.41-beta

**0.9.41-beta**

- **Synchronized POV HUD Animations & Real-Time FFmpeg Recording.**
  **Before:** fixed-step POV exports stepped Deadlock's game clock by `host_framerate` while Panorama HUD animations still ran on wall-clock time (making HUD pulses and flashes speed up 3x to 20x in the exported video), and non-fixed-step FFmpeg recordings discarded the entire MP4 if even a single source frame dropped.
  **After:** Dolly now locks `panorama.dll` and `panoramauiclient.dll` to the active `host_framerate` during fixed-step exports so HUD elements animate at true video cadence, and real-time (non-fixed-step) FFmpeg color exports hold the previous frame across brief game hitches to preserve exact duration and complete cleanly instead of discarding the clip.

- **Working `Ally-green / Enemy-red HUD` in Replays.**
  **Before:** Deadlock's spectator replay controller always reports team `1`, causing the game's HUD, minimap, killfeed, and healthbar color checks to stay locked on Spectator Amber/Sapphire even with **Ally-green / Enemy-red HUD** enabled.
  **After:** **Ally-green / Enemy-red HUD** now switches replay HUD healthbars, in-world enemy markers, killfeed, and minimap team rings and enemy ziplines cleanly to POV Ally-Green / Enemy-Red relative to the observed hero without disturbing spectator controls or health-HUD handoff, and restores automatically on disable or exit.

- **ReShade 6.9.1 Shader Priority, Clean Logs & One-Click `Open ReShade log`.**
  **Before:** Dolly's bundled shaders appeared ahead of user `Custom` and added FX folders in `ReShade.ini` (allowing older bundled headers to shadow newer ReShade 6.9.1 packs), older ReShade 6.x runtimes logged a false API-version error on startup, and `ReShade.log` was hidden in `%APPDATA%` without appearing in Dolly's log or Diagnostics ZIP.
  **After:** `Custom` and added FX folders now take precedence over bundled shaders (including migrating existing `ReShade.ini` files), Dolly probes the runtime's matching ReShade 6.x API first for clean logs, **Settings > ReShade** adds an **Open ReShade log** button and automatically surfaces failing `.fx` shader names and compiler errors in Settings and the Activity Log, and **Export diagnostics** automatically bundles `ReShade.log` and `ReShade.ini`.

### Deadlock Dolly v0.9.40-beta

**0.9.40-beta**

- **Faster Deadlock Update Support & Built-In Native ConVar Unlocking.**
  **Before:** most Deadlock hotfixes required rebuilding and shipping a new patched `server.dll` cvar unlocker and a new `Dolly.exe` release, and several native feature tables relied on hardcoded per-build addresses.
  **After:** Native mode now unlocks hidden and development ConVars directly inside `tier0.dll` and forwards straight to Deadlock's own `server.dll`, converts Confetti, Map Edit, Gameplay Effects, Scene Sandbox normalizers, and DX11 renderer diagnostics to runtime locators (restoring build `6965` queue diagnostics), and upgrades remote `definitions.json` to ABI 5 with additive runtime contracts and Steam depot entries so ordinary game hotfixes can be supported with a fast data update instead of a full rebuild.

- **Smoother Replay Lift, Longer Live Hero Takes & Clean 4-Way Session Switching.**
  **Before:** Replay Lift and Live Hero Take flushes ran on the main native bridge worker thread (pausing responsiveness), Live Takes silently stopped at 150 seconds while pre-allocating ~147 MB upfront, leftover capture IPC files could affect another launch, and switching worlds in-place could carry over stale map edits, weather, post-FX, or camera cuts.
  **After:** Replay Lift and Live Take pose solving now run on joinable background threads with live-PID-safe IPC handling, Live Takes allocate in smaller chunks up to 600 seconds and warn explicitly if the duration cap is reached, Replay Lift supports clean cancellation and exit detection, and switching between Replay, Stage, and maps clears all active wire overlays and camera cuts with fail-closed timeouts.

- **DX11 Resize Safety, Atomic Video Sidecars, Fast Replay Recovery & Demo Repair Fixes.**
  **Before:** resizing or Alt-Tabbing Deadlock could leak GPU pipeline references or mark a truncated recording as completed, sidecar write failures could leave orphaned MP4s behind, a Fast Replay server crash while playing could stall playback, per-PID movie-audio markers stayed in `%TEMP%` after exit, and demo repair skipped multi-snapshot delta checks or ignored corrupt protobuf packets.
  **After:** DX11 resize and device-reset share one complete GPU teardown with refcounted depth resources and cleanly stoppable custom-mesh workers, mid-take resizes and sidecar failures fail atomically without leaving orphaned recordings (while preserving finalized takes and foreign files), Fast Replay detaches cleanly on server death without trapping Deadlock, per-PID movie-audio markers and dead-session `gameinfo.gi` entries clean up cleanly on exit, and Go demo repair validates protobuf decoding and scans multi-FullPacket deltas.

### Deadlock Dolly v0.9.39-beta

**0.9.39-beta**

- **Reliable Project Saving, Auto-Save Recovery & Full Stage / Environment Persistence.**
  **Before:** saving a project could fail on OneDrive-redirected Documents folders, Controlled Folder Access, missing parent directories, or active FX solo filters; environment-only saves were blocked when no cameras existed; and reopening a Stage scene dropped its map, mode, exposure pin, map-event pause, or Replay HUD state.
  **After:** Dolly now resolves Windows Documents via `SHGetKnownFolderPath` with an automatic `%LOCALAPPDATA%\DeadlockDolly` fallback, creates missing folders cleanly, strips transient solo filters, saves environment-only setups with zero cameras (surfacing the save dialog above Deadlock), keeps rolling 20-second crash-safe auto-saves with **File > Recover last autosave…**, and persists and live-applies Stage map, mode, exposure pin, map-event pause, and Replay HUD visibility across sessions.

- **Replay Capture Overwrite Prompt & Direct Timeline Camera Chip Editing.**
  **Before:** pressing `K` (**Capture**) on a Replay tick that already had a camera overwrote that camera silently with no confirmation, and retiming or acting on a Replay camera chip required switching to the **Campaths** drawer.
  **After:** pressing `K` on an occupied Replay tick now opens a Kara in-game confirmation card (**Replace Camera NN** / **Cancel**, with desktop confirmation too), and Replay timeline camera chips now support horizontal drag-to-retime (including before the shot start tick) plus a right-click menu (**View camera**, **Replace with current view**, **Replace & move here**, **Delete camera**).

- **Custom-Map Stage Launch, Scene Sandbox Crash Protection & Build `6938–6965` Support.**
  **Before:** launching Stage mode on a custom map raised an argument error, rapid Scene Sandbox edits or map teardowns could race against world destruction, Replay-only disconnects could skip clearing native configs on reconnect, stock depot provenance was one update away from its 64-entry cap, and recent Deadlock `tier0.dll` builds missed the `0x210020` setter entry.
  **After:** custom-map Stage launches forward `custom_map` cleanly, Scene Sandbox synchronizes world teardown with SEH guards and verified layout gating, Replay disconnects always reset native state cleanly, the provenance cap is raised to 256 depots, and recent `tier0.dll` builds register the `0x210020` setter.

### Deadlock Dolly v0.9.38-beta

**0.9.38-beta**

- **Stage Map Piece Editing, Visible 3D Bounds & Safer `All lights off` Map Lighting.**
  **Before:** Stage maps offered no way to adjust individual map props or mute map lighting, and chunking scenery or disabling environment reflections either broke picking or darkened metallic cars and street props.
  **After:** Stage's **Map** drawer now includes **Edit map pieces** with visible 3D wireframe bounds (blue boxes move or hide individual props with standard `G` / `R` / `S` Stage gizmo controls; gold boxes hide compact baked chunks) and **Map lamps** with individual lamp muting plus an **All lights off** toggle that mutes map direct lights, diffuse light probes, stationary lights, and sunlight while preserving environment cubemaps so metallic cars and props keep normal reflections.

- **Smoothed POV Follow, Projectile Follow v2, Physical Camera Shake & Tabbed Camera/Follow Drawers.**
  **Before:** Player POV and projectile attachments passed raw aim jitter straight into the camera, camera shake lacked physical impulse and trauma decay, and the in-game Camera and Follow drawers stacked long controls onto one scrolling view.
  **After:** Replay and Stage add spring-damped **POV Smoothing**, multi-phase **Projectile Follow v2**, **Physical Camera Shake** with impulse and trauma response, and reorganized Kara-styled tabbed **Camera** and **Follow** drawers.

- **Working 3D Text Color Pickers, Simpler Replay HUD Choices & Live Take / Stage Polish.**
  **Before:** 3D Text tint and emissive inputs rejected non-white RGB values without a color picker, pressing `F9` in Replay could overlap Dolly and stock game HUDs while `F8` dropped Follow, and deleting keys on a recorded live take left hidden dense motion playing underneath.
  **After:** Custom Mesh and 3D Text **Tint** and **Emissive** controls now use the unified Kara `[swatch] HEX` HSV color picker across in-game and desktop panels with live colored rendering, Replay HUD visibility uses clean HUD choices without the conflicting `F9` HUD toggle (while `F8` keeps Follow active), Stage tooltips render cleanly above floating toolbars, and deleting live-take keys clears or trims the underlying dense stream cleanly.

- **Weather Realism, Unified Edit Undo, Blender NPR Materials & Native `.vnmclip` Repacking.**
  **Before:** Stage weather lacked world wetness and depth-aware volumetric response, edits across panels could diverge in undo ordering, Blender exports missed Deadlock NPR material settings, and custom Stage animations could not repack into native `.vnmclip` files.
  **After:** Stage Weather adds realistic wet-surface response, Stage and Replay share a unified edit-order undo ledger, Blender exports preserve Deadlock NPR materials and map builder fidelity, and Dolly includes a native KV3 / `.vnmclip` repacker with `FeModel` cloth-constraint support.

### Deadlock Dolly v0.9.37-beta

**0.9.37-beta**

- **Full-Body Stage Live Hero Takeover with Ability & Gunfire FX Capture.**
  **Before:** Stage **Record live take** only sampled camera movement and guessed a locomotion clip, leaving shooting, aiming, melee, dashes, abilities, ultimates, and their particle effects unrecorded while keeping a duplicate placed hero standing on top of you.
  **After:** clicking **Record live take** on any placed Stage hero now swaps Deadlock into that playable hero, teleports you to the actor's exact position and yaw, unlocks abilities with fast cooldowns and infinite ammo, hides the duplicate actor during capture, and records 30 Hz full-body skeletal motion plus live ability and gunfire `.vpcf` FX cues onto lossless `DLYDNS01` streams (or editable Base pose keys under **Live take options**), restoring your original cvars and actor cleanly on stop or cancel.

- **Non-Destructive Animation Layers, 60 Hz Dense Streams & Feathered Curve Sculpting.**
  **Before:** editing bone or facial animation on top of a lifted replay or live performance overwrote Base keyframes directly, long skeletal captures hit the 2,048-row pose ceiling, and smoothing or shaping noisy curves had to be done one keyframe at a time.
  **After:** characters now support non-destructive additive and override **Animation Layers** (`DLYLAY01`) with selectable gold pose keys, weight envelopes, body masks, and bake-down, lossless `DLYDNS01` dense skeletal streams outside the 64 KiB page cap, and S2FM-style feathered **Curve Sculpting** (`Smooth`, `Jitter`, `Simplify`, `Round`, `Blend default`, `Blend playhead`) across Camera, Move, Bone, and Face curves with live preview and atomic Undo.

- **Cleaner Rig Drawer, Fixed Face Controls & Auto-Showing 3D Face Pins.**
  **Before:** the Stage Rig drawer stacked dense controls and tooltips across misaligned boxes, adjusting facial sliders or expressions could snap back instead of holding, and 3D facial pins stayed hidden on several heroes and framing distances.
  **After:** the Rig drawer now uses a single-row Pose category switcher (`Body | IK | Hands | Face | Extras | Looks | Bone`) with a calmer expression tray and **Fine-tune** disclosure, facial expressions and sliders persist cleanly without snapping back, and 3D Face Pins appear automatically when opening **Face** on every supported hero.

- **Corrupt Replay Crash Repair, Multi-Shot `.dlyfilm` Hardening, HLAE CamPath Export & DX11 Device Recovery.**
  **Before:** replays corrupted by a mid-match `CopyNewEntity` class-index mismatch or stale entity update crashed Deadlock silently, multi-shot `.dlyfilm` hot-switches and stitches could drift across cuts, HLAE `.xml` campath interchange was missing, and GPU device-reset or alt-tab events could stall native post-FX and depth passes.
  **After:** Dolly's replay repair pipeline now surgically repairs crashing entity updates in both Python and Go Fast Replay servers, `.dlyfilm` multi-shot switching and stitching are hardened with TLA+ verified state transitions, HLAE campath export/import is built in, and a shared DX11 device sentinel keeps overlay, post-FX, optical DOF, hero relight, and custom mesh rendering resilient across device resets.

### Deadlock Dolly v0.9.36-beta

**0.9.36-beta**

- **Fixed Missing & Silent Audio in Fixed-Step Replays, 4× Motion Blur, Reconstructed Audio & Render Queue.**
  **Before:** recording a slow fixed-step Replay take while unfocused could mute Deadlock (`snd_mute_losefocus 1`) and capture silence, `4×` motion blur at `960 Hz` could drop audio on quantized sub-frame timestamps, checking **Include reconstructed audio** could abort MP4 audio muxing if any single sound failed extraction (with error popups hidden while the in-game overlay was active), and **Render Queue** exports dropped audio completely.
  **After:** Replay fixed-step exports now keep audio unmuted while unfocused and restore your setting afterward, `4×` motion-blur sub-frames stay locked to `movie_frame`, game audio always muxes into the MP4 before optional reconstruction runs (with failed assets skipped cleanly and recording errors surfaced), and **Render Queue** exports capture and mux audio with container-matched `.mp4`/`.mkv` outputs.

- **Higher In-Game FPS & Lower Native GPU/CPU Overhead.**
  **Before:** the overlay's 1-slot frame fence drained the GPU pipeline on every Present, Hero Isolation Lights ran up to 14 blocking GPU readbacks per frame, EXR exports spawned fresh OS threads and compressors per frame, `player_capture` reserved 71 MB of static memory even when unused, idle heroes re-solved full rigs every cloth tick, and background workers re-copied unchanged shared-memory payloads at 200 Hz.
  **After:** pipelined 2-slot `DONOTFLUSH` fencing, GPU `BuildViewCS` Hero Relight, GPU cut-thumbnail downsampling, persistent EXR worker/compressor pooling, lazy event allocation, bulk entity chunk reads, cached DLL hashes, and decoupled idle cloth ticks cut GPU stalls, CPU spin, and memory footprint substantially across Replay and Stage sessions.

- **Faster Camera Evaluation, Timeline Editing, Undo History & Desktop UI.**
  **Before:** live playback and slider drags repeatedly validated and deep-copied the entire project, timeline batch operations scaled quadratically, desktop polling re-checked ReShade files on every tick and rebuilt all 200 Scene catalog tiles on hover, and desktop Scene sandbox edits silently dropped camera state.
  **After:** compiled camera/cvar evaluators, copy-on-write edits and structural-sharing undo history, `O(K log K)` batch timeline capture, header-only playhead writes, TTL-cached ReShade checks, in-place Scene tile hover updates, and version-cached Collab digests make editing, scrubbing, and playback dramatically lighter and more responsive.

- **Faster Blender, EXR, Matting, Audio DSP, VPK & Fast Replay Streaming.**
  **Before:** Blender bake parsing, world frustum culling, Players edge anti-aliasing, Stage SFX mixing, beat/lip-sync analysis, VPK lookups, and Fast Replay indexing/seeking spent heavy CPU and memory in scalar loops and per-packet allocations.
  **After:** zero-copy NumPy bake views, vectorized glTF culling and audio DSP, bit-exact sparse binary16 edge anti-aliasing, persistent EXR codec workers, VPK extension-span indexing, and 128-bit inline Go replay decoding with deduplicated baselines cut export times, seek spikes, and replay memory across the board.

### Deadlock Dolly v0.9.35-beta

**0.9.35-beta**

- **New `Auto` Ease Button (`Ctrl+F9`) in Both In-Game and Desktop Curve Editors.**
  **Before:** once **Easy ease** (`F9`), **Linear**, **Step**, or custom Bezier handles were applied to a camera keyframe, neither Curve Editor offered a way to clear that override back to the shot's continuous curve, leaving users stuck with per-key stops.
  **After:** both Curve Editors now include an **`Auto`** button (`Ctrl+F9`) right beside `Linear | Easy ease | Step` that highlights whenever a segment follows the shot's continuous curve and clears any per-key ease override in one click.

- **Eliminated Zero-Speed Stalls on Sharp `Track` Speed Ramps.**
  **Before:** on fast-to-slow-to-fast `Track` camera paths (≥ 3:1 speed change between neighboring segments), the arc-length timing clamp allowed endpoint slopes up to `3×` the slow segment's average speed (or `0` at endpoints), causing the camera to stall to `0 u/s` mid-segment or pause on slow transitions.
  **After:** `Track` clamps non-hold knot speeds into `[0.5×, 2.0×]` of adjacent segment speeds so every moving segment stays strictly above `0.5×` its average speed with zero pauses or reversals, while repeated-position keys remain clean holds.

- **Per-Segment Eases Keep the Curved 3D `Track` Rail.**
  **Before:** applying **Easy ease**, **Linear**, or custom Bezier handles to a `Track` segment bypassed the 3D rail and flattened that segment into a straight chord between the two keys.
  **After:** eased `Track` segments ease the push along the same smooth 3D centripetal Catmull-Rom rail with exact split incoming/outgoing derivatives at segment boundaries, matching Python preview and native playback bit-for-bit.

### Deadlock Dolly v0.9.34-beta

**0.9.34-beta**

- **Preserve Full HUD / Camera-Mode HUD Preset During Player POV Recording.**
  **Before:** starting a **Player POV** recording dropped the project's `HUD follows camera mode` preset (such as `POV → Full HUD` or `Spectator HUD`) and unconditionally hid the in-game HUD the moment **Record POV** was pressed.
  **After:** **Player POV** recordings now inherit the active `HUD follows camera mode` preset and apply it on Color takes (keeping **Full HUD** or **Spectator HUD** visible throughout the recording), while auxiliary export plates (`world`, `players`, `effects`, `sky`, `depth`) still stay cleanly hidden so mattes never bake HUD elements.

- **Restored README Icon Badges & Instant Latest-Release Badge.**
  **Before:** `README.md` used plain header links, repeated headline text in the subheader, and relied on a dynamic GitHub API Shields.io badge that frequently stalled or failed to load.
  **After:** `README.md` restores the icon badge buttons (`Download`, `Guides`, `Discord`, `Sponsor`, `Report an issue`), switches the release badge to an instant static CDN badge, and tightens the intro copy for cleaner reading.

### Deadlock Dolly v0.9.33-beta

**0.9.33-beta**

- **Instant Native Shader-Loading Notice on Startup.**
  **Before:** the Hideout shader-loading card waited on Deadlock's Panorama prewarm timer before appearing, leaving the screen without status feedback for several seconds after clicking past the welcome screen.
  **After:** the card now renders directly in the native DX11 overlay (`420 × 112` dark card with the familiar icon, `Loading shaders`, replay/stage subtitle, and subtle chalk watermark) the moment Deadlock clears the welcome screen, while collapsing the delayed Panorama duplicate so it never appears twice.

- **Players & NPCs Layer Recording Status (`Finish recording`) Fix.**
  **Before:** during a Players or NPCs isolated matte capture pass, the in-game Export drawer still showed `Record POV` / `Record cinematic` instead of `Finish recording`, `F4` did not trigger stop, and manually stopping mid-pass could leave remaining queued passes running.
  **After:** active player/NPC capture is now reported through native recording status so the Export drawer flips immediately to `Finish recording` with live progress, `F4` stops the capture cleanly, and early manual finish clears remaining queued passes and restores the scene without wedging.

- **Smoother Matched Replay-to-Stage README Demo GIF & Repository Cleanup.**
  **Before:** `assets/dolly-demo.gif` had a slight camera jump entering the Replay orbit, and local development notes were tracked in the repository.
  **After:** `assets/dolly-demo.gif` is recaptured at 18 FPS with pixel-matched Replay and Stage transitions (8.72 MB), and stray local notes are removed from the source tree.

### Deadlock Dolly v0.9.32-beta

**0.9.32-beta**

- **Loop-Free Track Path Default & In-Game Path Curve Selector.**
  **Before:** new shots defaulted to unclamped global `Spline` interpolation, which swung camera paths into wide loops through geometry whenever keyframe spacing or timing was uneven, and switching path curve modes required alt-tabbing to the desktop window.
  **After:** new shots default to loop-free **Track** interpolation (existing saved shots preserve their saved curve mode), and the in-game **Camera** drawer now exposes **Path curve** (`Track`, `Spline`, `Smooth`, `Linear`) synced bidirectionally with the desktop editor.

- **Pose-Only Replace Plus Dedicated Move-Time Replace (`Move here`).**
  **Before:** replacing a selected camera always kept its original timestamp, so scrubbing to a new replay moment or Anim playhead and replacing could not retime the keyframe.
  **After:** **Replace** remains pose-only for safe in-place reframing, while a new **Move here** / **Move & replace** action in the desktop Camera tab, in-game Campaths footer, and Anim timeline right-click menu updates both pose and timestamp (cleanly shifting `start_tick` and all shot keys/tracks when moving earlier than the shot start, syncing to the Stage Anim playhead, and refusing duplicate timestamps).

- **Follow / Player POV Recording Tick-Sync & Stage Playback Crash Fix.**
  **Before:** paused Player POV recordings could time out after 8 seconds when Fast Replay's stream tick was slightly ahead of the paused engine tick, and playing or recording a Stage camera path raised `AttributeError` from a stale Range DOF check left in `stage_mode.py`.
  **After:** `prepare_pov_recording` verifies both replay and rendered engine ticks before skipping seek so POV recordings converge immediately, and Stage playback/recording starts cleanly without the removed Range DOF call.

- **Modlock-Style README, Split Guides, Archived Release Notes & New Replay-to-Stage Demo GIF.**
  **Before:** `README.md` was 317 lines with outdated shortcuts (`Ctrl+Alt+K`), `docs/` held 239 release-note files alongside an 87 KB `USER_GUIDE.md`, packaged `Start_Here.txt` / `Portable_Start_Here.txt` and `SUPPORTED_CAMERA_CVARS.md` were out of date, and `assets/dolly-demo.gif` was a 14.4 MB pre-Kara replay-only loop.
  **After:** `README.md` is streamlined to a clean 143-line overview, `USER_GUIDE.md` is split into 6 focused guides (`GETTING_STARTED.md`, `REPLAY_MODE.md`, `STAGE_AND_RIGGING.md`, `IN_GAME_EDITOR.md`, `EXPORTING.md`, `TROUBLESHOOTING.md`), historical release notes are archived under `docs/releases/`, shipped guides and `SUPPORTED_CAMERA_CVARS.md` match current defaults (`K` Capture, Optical DOF, ReShade 6.x + Custom FX), and `assets/dolly-demo.gif` is a sharper 7.57 MB loop showcasing Kara Replay UI into a Dynamo Singularity orbit transitioning smoothly into Kara Stage Rig UI and a spotlight-lit Stage orbit.

### Deadlock Dolly v0.9.31-beta

**0.9.31-beta**

- **Multi-Version ReShade 6.x Support (v6.0–v6.9.1+) & Persistent Custom Effects Folder.**
  **Before:** Dolly hardcoded ReShade API 20 (rejecting older 6.x add-on DLLs like 6.5–6.7 and capping newer 6.9+ builds), rejected custom shader packs with `.fx` files inside subfolders, wrote non-recursive `EffectSearchPaths` / `TextureSearchPaths`, and offered no persistent drop-in folder for user shaders.
  **After:** Dolly updates its vendored ReShade headers to `v6.9.1` (API 21), negotiates `ReShadeRegisterAddon` across API 10–21 so any 64-bit ReShade 6.x full add-on runtime (`v6.0` through `v6.9.1+`) loads and reports its version cleanly, validates DLL architecture/exports before launch, auto-creates a persistent `%APPDATA%\DeadlockDolly\ReShade\Custom\` (`Shaders\` and `Textures\`) folder preserved across updates, wires recursive `\**` search paths so nested shader packs (iMMERSE, AstrayFX, qUINT, Prod80, SweetFX, etc.) compile cleanly on ReShade Reload, and adds **Add FX folder...** and **Custom FX folder** buttons in Settings → ReShade.

- **Faster Out-of-Game Desktop UI Startup & Panel Switching.**
  **Before:** desktop startup built rounded control PNGs pixel-by-pixel in Python (~3.8 s) and switching tabs through `ttk.Notebook` unmapped and remapped whole pages with synchronous backdrop catch-ups and retained-surface repaints (~104 ms per switch).
  **After:** vectorized and cached `rounded_image` PNG generation cuts launch time roughly 2.5–3×, and replacing the tabless `ttk.Notebook` with a lazy offscreen `StackedNotebook` cuts warm tab switches to ~3 ms while keeping DWM surfaces warm and gating backdrop/fade updates to the active tab.

- **Default Capture Keybind (`K`) & Quick Search (`Ctrl+Alt+K`) Swap.**
  **Before:** capturing a camera keyframe defaulted to `Ctrl+Alt+K` while the Scene Quick Search palette defaulted to `K`.
  **After:** new installs and reset defaults bind **Capture camera** to `K` and **Quick search palette** to `Ctrl+Alt+K`; existing users' saved `settings.json` keybinds (including older settings files) are preserved untouched.

### Deadlock Dolly v0.9.30-beta

**0.9.30-beta**

- **Remove Legacy Valve Range DOF (`r_dof_override*` / `slang.dll`) & Rebalance In-Game Look Panel.**
  **Before:** the in-game Look drawer opened with a crowded 4×5 grid led by Valve's legacy **Depth of field** (`r_dof_override*`) section—which relied on Deadlock's unshipped `slang.dll` shader compiler—and desktop Look and Settings carried `+ Range DOF` and `Check Native DOF support`.
  **After:** legacy range DOF and its `slang.dll` preflight are removed across native, Python runtime, and desktop UI while keeping **Citadel DOF** and **Optical DOF (HDR)** intact (and silently stripping legacy `r_dof_override*` entries when opening older `.dolly.json` files). The Replay Look drawer now opens in a compact, balanced 4×4 layout (`Citadel DOF`, `Optical DOF (HDR)`, `Lens & grain`, `Debug view` on the left; `Particles`, `Scene appearance`, `Live FX filter`, `Color & film` on the right), trimming 65 px collapsed and 114 px expanded above the timeline while keeping `Optical DOF (HDR)`, `Lens & grain`, and `Color & film` visible side by side.

- **Live Hero & Target Focus Tracking Directly Inside Optical DOF (HDR).**
  **Before:** Optical DOF's `Link Rack Focus` had no focus-target picker of its own (forcing users into Citadel DOF, which stayed greyed out while Optical DOF suppressed engine DOF) and only updated rack focus during Play cinematic rather than live editing.
  **After:** **Optical DOF (HDR)** now includes the Kara **Focus target** dropdown (all Replay heroes and Stage characters/props), 3D viewport **Pick** button, `Head / Chest / Pelvis / Origin` anchor pills, **Focus offset**, **Pull smoothing**, and live tracked distance readout (`in (track)` / `f/X.X · Track` badge), tracking the selected target live every frame across free-cam, Follow, Bone, Spectator, Stage editing, and Play cinematic / export.

### Deadlock Dolly v0.9.29-beta

**0.9.29-beta**

- **Replay-Lift v2: Death Ragdolls, Full-Range NPCs & 1:1 Stock `.vpcf` FX + Tracers.**
  **Before:** lifting a replay span into Stage missed NPCs past entity index 512, dropped dying heroes when their ragdoll spawned, omitted replay ability particles and gunfire tracers, capped Stage FX at 32 cues, and failed to trigger from the in-game Lift to Stage button.
  **After:** Replay-Lift v2 captures hero death-to-ragdoll handoffs with full pitch/yaw/roll angles, discovers mid-span NPCs and ragdolls across the full entity range, lifts 1:1 stock Source 2 `.vpcf` ability effects and gunfire tracers pinned to Stage actor bones/muzzles with `CP0`–`CP3` keyframes, expands Stage FX capacity to 96 cues across the runtime and Anim timeline, and fixes in-game Lift to Stage dispatch and text wrapping.

- **Multi-Shot `.dlyfilm` Sequences & 4-Way In-Place Hot Switcher.**
  **Before:** editing a multi-shot montage across different replays or between Replay and Stage required closing and relaunching Deadlock for every shot.
  **After:** `.dlyfilm` sequences let you chain Replay and Stage shots and hot-switch across all four transitions (`Replay ↔ Replay`, `Stage ↔ Stage`, `Replay ↔ Stage`, `Stage ↔ Replay`) inside one Deadlock session without relaunching, with a collapsible **Film sequence** section in the in-game Export pill right above Render Queue.

- **Crash-Safe Multi-Shot Film Stitching & `.otio` / `.edl` Timeline Export.**
  **Before:** combining rendered shots into one edit or moving cuts and transitions into an external NLE had to be assembled manually outside Dolly.
  **After:** **Queue & stitch film** runs a crash-safe Render Queue DAG that renders each shot and stitches the final MP4 automatically (lossless stream copy for matching cuts, or normalized `xfade` / `acrossfade` with silent-track synthesis for dissolves, fades, wipes, and mixed audio), plus one-click OpenTimelineIO (`.otio`) and CMX 3600 (`.edl`) export.

- **Replay Weather Fix, Rack Focus Cinematic Playback Fix & Kara Desktop Export Polish.**
  **Before:** turning on Weather inside Deadlock replays (`map="start"`) failed to bake the map grid against `dl_midtown.vpk`, collapsing Weather hid its four sub-tab buttons, playing a cinematic with Citadel DOF + Rack Focus enabled without an explicit focus-distance track failed with `"Native effect count does not match the shot"`, and the desktop Film Sequence and Render Queue cards had mismatched button styling and extra right-hand whitespace.
  **After:** Replay weather resolves Deadlock's stock replay map aliases straight to `dl_midtown.vpk`, the four Weather sub-tabs (`Conditions`, `Sky and fog`, `Ground and lens`, `Particles`) stay pinned at the top of the Weather drawer, native playback accounts for Rack Focus's automatic focus-distance binding cleanly, and both desktop **Film Sequence** and **Render Queue** cards use matching full-width Kara rounded button bars.

### Deadlock Dolly v0.9.28-beta

**0.9.28-beta**

- **Custom `.glb` & `.obj` 3D Meshes With Hardware 8x MSAA & Zero-Stall Import.**
  **Before:** Scene and Stage authoring was limited to stock Deadlock props, characters, lights, and audio assets, with no way to bring in external 3D models.
  **After:** a new **Custom** tab in both the in-game Kara Library and desktop Scene page imports `.glb` and `.obj` meshes on a non-blocking background picker (automatically staging long file paths and generating fast preview thumbnails), renders them with zero-stall GPU view selection and hardware 8x/4x MSAA anti-aliasing against real scene depth, and supports Lit NPR, Lit PBR, Unlit/Emissive glow, tint, roughness, metallic, and smooth ink outlines.

- **Extruded DirectWrite 3D Text In-Game & On Desktop.**
  **Before:** placing 3D titles or world-space callouts inside a shot required compositing outside Deadlock.
  **After:** **+ 3D Text** generates smooth 8-step beveled extruded typography from installed Windows fonts (`Segoe UI`, `Arial`, `Impact`, `Georgia`, `Consolas`, `Bahnschrift`, `Times New Roman`, `Verdana`) on a background worker thread with Enter/Set commits, full gizmo placement, depth occlusion, and hardware MSAA edges at full framerate.

- **Engine-Free C++ DollyBake & Stage USD Real Skeleton / BlendShape Export.**
  **Before:** exporting posed or animated Stage heroes to USD lacked real skeletal rigs, facial FACS blendShapes, and cloth collider data.
  **After:** a new engine-free C++ `DollyBake` solver exports real `.vnmskel_c` joint hierarchies (`UsdSkel`), 46-channel FACS facial morphs, 1.5s cloth prewarm, and `PHYS` tapered capsule colliders directly into Stage `.usda` exports.

- **Blender 5.2 & 5.3 Exporter Upgrades (Foliage, Cycles Lighting, Fog & Spatial Speed).**
  **Before:** exported foliage lost edge density at distance, Stage lights in Cycles could blow out world volume fog, EEVEE volumetric bounds stayed fixed, and dense map scenes took longer to build and navigate.
  **After:** the Blender exporter preserves alpha coverage when downscaling foliage with translucent leaf backlighting, isolates Stage lights from Cycles world fog via linked volume twins, auto-scales EEVEE volumetric end to camera distance, indexes world chunks spatially with decimated occlusion geometry, and preserves facial shape-key F-curves.

### Deadlock Dolly v0.9.27-beta

**0.9.27-beta**

- **Faster Multi-Pass OpenEXR, 8-Thread Native EXR Writing & Wind Fluid Rewinds.**
  **Before:** assembling multi-pass OpenEXR sequences decompressed and recompressed every frame in Python, native EXR encoding ran single-threaded, and scrubbing backward or looping weather wind shots replayed up to 7,200 fluid steps from scratch.
  **After:** matching multi-pass OpenEXR assembly streams validated compressed chunks directly (hundreds of times faster with byte-identical output), native EXR writing parallelizes scanline chunks across up to 8 threads with SSE2 ZIP16 encoding, and `WindFluidSolverDX11` restores backward scrubs from a 16-slot GPU checkpoint ring.

- **Lower DX11 Viewport Overhead Across HDR Tap, Optical DOF & Hero Isolation.**
  **Before:** per-draw COM queries, repeated pixel-shader SRV scans, and linear `ProducerTable` lookups added CPU/DX11 overhead whenever Optical DOF, HDR/AOV taps, or Hero-Only Isolation Lights were active.
  **After:** DX11 hooks use lock-free atomics, a 64-bit SRV bitmask, SSE2 float16 HDR proof analysis, and open-addressed hash tables for player/producer tracking, cutting hook and scene-tracker overhead 4x–10x while keeping bit-exact output.

- **Faster Replay Track Extraction, Fast Replay Seeks, Demo Startup & VPK Browsing.**
  **Before:** extracting replay hero tracks scanned `.dem` files single-threaded across all 8,192 entity slots, reading demo metadata scanned full files, multi-CVAR startup/profile queries ran serially, and VPK catalogs rebuilt paths on every open.
  **After:** `DollyReplayTracks` decodes DEM segments in parallel (~65x faster), `DollyReplayServer` cuts `Live.Seek` allocations 4x and speeds `Live.Snapshot` 10x, demo tick metadata reads in O(1), console queries batch into single roundtrips, and VPK model/sound browsers plus particle thumbnails load and search in milliseconds.

- **Smoother 50 Hz Stage Editing, Faster USD Exports & Snappier Stage Collab.**
  **Before:** idle 50 Hz editor ticks re-validated full projects and probed disk repeatedly, dragging objects triggered uncoalesced SHM/Undo churn, dense multi-hero Stage USD exports ran quadratic keyframe lookups, and Stage Collab edits sent extra socket writes and full-state deepcopies.
  **After:** idle ticks skip unchanged SHM blocks, drag bursts coalesce cleanly, Stage USD export sweeps keyframes in linear time with precomputed quaternion slerps (~9x faster), and Stage Collab adds `TCP_NODELAY`, coalesced frames, dead-socket heartbeat abort, and O(1) Undo rebase checks.

### Deadlock Dolly v0.9.26-beta

**0.9.26-beta**

- **Zero-Dependency Clean Screenshots, 4K–16K Tiled Stills & True-Lens Optical Stills.**
  **Before:** clicking **Screenshot** or capturing **4K / 8K / 16K Tiled Stills** and **True-Lens Optical Stills** crashed in the packaged Windows app with `ModuleNotFoundError: No module named 'PIL'` (leaving empty output folders behind) and could abort mid-tile on high-FPS paused scenes if FFmpeg cold-start triggered real-time frame-drop protection.
  **After:** tile and clean screenshot decoding runs directly on NumPy + FFmpeg PPM pipes with zero Pillow dependency, uses deterministic fixed-step backpressure so tiles never drop frames, and cleans up empty output folders if a capture is cancelled or fails.

- **Render Queue Playable-Shot Validation & Startup Race Fix.**
  **Before:** **+ Add current shot** allowed queuing shots without a valid playable camera path (failing immediately after 0 frames), and `RecordingSession` could misread the initial `"recording"` state as finished playback before the replay began rolling.
  **After:** **+ Add current shot** validates that the active shot has at least 2 keyframes and a non-zero duration with a clear error message, and `RecordingSession` waits for actual playback start (`playing_now=True`) and verifies the final encoder state before marking a queued item complete.

### Deadlock Dolly v0.9.25-beta

**0.9.25-beta**

- **Replay F9 / True POV Preserves Your Followed Hero & Toggles Cleanly.**
  **Before:** pressing F9 in Replay while already following a hero jumped onto the first hero in the roster (`players[0]`) instead of keeping your selected hero or returning to Free cam, because `_selected_follow_hero` was never saved on Follow selection.
  **After:** picking a hero in Follow remembers that hero for Replay F9 / True POV, pressing F9 while already following cleanly returns to Free cam, and re-entering True POV restores your remembered hero (falling back safely if the replay changed).

- **Export Follow-to-POV Guard Styled to Kara Standards.**
  **Before:** clicking **Record video** while actively following a hero in Replay silently tore down Follow and played any leftover Camera path or Bone Attach keyframes if **Camera source** was still on `Camera path`.
  **After:** when Follow is active and **Camera source** is still `Camera path`, **Export → Capture** surfaces a Kara notice right above **Record video** with a one-click **Switch to Player POV** button so you can record the live followed hero without digging into collapsed sections.

- **Always-Reachable Stop / Restore & Locked Timeline Scrubbing Hint.**
  **Before:** the **Stop / restore** button vanished once playback paused or during **Bone Attach preview**, and hovering a locked timeline ruler gave no explanation for why scrubbing was disabled.
  **After:** **Stop / restore** remains visible in the Camera drawer throughout playback, recording, and Bone Attach preview, and hovering a locked timeline ruler displays a clear Kara tooltip naming the active lock and your **Stop / restore** hotkey.

### Deadlock Dolly v0.9.24-beta

**0.9.24-beta**

- **Hero-Only Isolation Lights, Soft Reflection Toggle & Stage/Replay Light Rigging.**
  **Before:** Stage and Replay lights always spilled across background walls and props, lacked per-light hero isolation, and used a full-width Soft reflection button in the light drawer.
  **After:** lights add per-light **Hero-only isolation** (lighting all heroes or a single target hero through a dedicated DX11 matte pass with zero world spill), parented **Light mounts** across Stage and Replay with bone-socket presets and aim targets, a compact **Soft reflection** checkbox beside **Cast shadows**, and native **Projectile follow** in Replay.

- **Clean Killfeed, True POV HUD & Replay Timeline Polish.**
  **Before:** capturing POV gameplay or match highlights required toggling raw Deadlock F9 HUD overlays, the killfeed could not be styled or baked cleanly into exports, and the Replay timeline had a fixed height.
  **After:** Replay adds a native **Clean killfeed** (baked into exports when enabled) and **True POV HUD** with individual HUD toggles replacing the legacy F9 overlay workflow, plus vertical top-edge timeline resizing and unwarped top-anchored eye watermark framing.

- **Render Queue, Multi-Pass Optical Stills, 4K–16K Tiled Stills & Split Screenshot Controls.**
  **Before:** batching multiple shots required manual exports one by one, stills were capped to monitor window resolution without multi-sample optical DOF accumulation, and there was no separate quick full-frame screenshot button beside Hero + plate.
  **After:** Dolly adds an in-game and desktop **Render Queue** (with dependency ordering, pause/resume, retry, CLI manifest support, and optional timing sidecars), **4K/8K/16K Tiled Stills** and **True-Lens Optical HDR Stills** with camera-relative CBV jitter, and separate **Hero + plate** and lossless full-frame **Screenshot** buttons styled to the Kara UI standard.

- **Custom Community VPK Maps, 14-Pin Face Gizmos & Limb IK Pole / Space Switching.**
  **Before:** Stage was restricted to stock Deadlock maps, facial posing relied only on slider lists, and Limb IK chains lacked world/pelvis/chest space switching and pole-vector gizmos.
  **After:** Stage adds a **Custom Maps** picker for local `.vpk` maps with clean unmount/restore on exit, face-rigged heroes gain **14-pin on-face viewport gizmos** with sticky Mirror/Poses controls, and **Limb IK** adds per-limb space switching (`World`, `Pelvis`, `Chest`, `Parent`) and interactive pole-vector handles in both Stage and Replay.

### Deadlock Dolly v0.9.23-beta

**0.9.23-beta**

- **Deadlock Build 6965 (`Dec 25 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 25 build `6965` (`SourceRevision` `11368517`, Steam `BuildID` `27678042`) updated `client.dll` (`SizeOfImage` `0x4663000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6965` `client.dll` contracts, Follow anchors (`0x28e47c0`, retaining `PLAYER_DATA_PREDICATE_SLOT` `0xae0`), gameplay effects hooks (`0x3518400`), Scene Sandbox light/shadow normalizers (`0x23A7D10`), confetti particle table (`0x18aa630`), and fog volume pins are relocated and live-verified across Fast Replay, Game Follow, and Stage Midtown.

- **Rebuilt Bundled CVar Unlocker & Synced Build 6965 Steam Depot Provenance.**
  **Before:** build `6965` updated `server.dll` (`SizeOfImage` `0x4c1e000`, `CCitadelGameConfiguration` secondary vtable `0x2d1fcb8`) and Steam depot manifests (`1422451`, `1422452`, `1422456`), rejecting the previous `6962` unlocker binary and failing Dolly's stock configuration provenance check on launch.
  **After:** the bundled static-CRT cvar unlocker (`server.dll`) is rebuilt covering build `6965` and `assets/editing/stock-provenance.json` (`63/64` reviewed depots) plus `assets/editing/profile.json` are synced, while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and exact `gameinfo.gi` restoration.

### Deadlock Dolly v0.9.22-beta

**0.9.22-beta**

- **Deadlock Builds 6961 & 6962 (`Dec 25 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 25 updates (`6961` / `SourceRevision` `11368259` and `6962` / `SourceRevision` `11368286`) updated `client.dll` (`SizeOfImage` `0x4662000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6961` and `6962` `client.dll` contracts, Follow anchors (`0x28e37e0`, retaining `PLAYER_DATA_PREDICATE_SLOT` `0xae0`), gameplay effects hooks (`0x3517380`), Scene Sandbox light/shadow normalizers (`0x23A7C70`), confetti particle table (`0x18aa4a0`), and fog volume pins are relocated and live-verified across Fast Replay, Game Follow, and Stage Midtown.

- **Rebuilt Bundled CVar Unlocker & Synced Build 6961/6962 Steam Depot Provenance.**
  **Before:** builds `6961` and `6962` updated `server.dll` (`CCitadelGameConfiguration` secondary vtable `0x2d1ebf0` / `0x2d1ec10`) and Steam depot manifests (`1422451`, `1422452`, `1422456`), rejecting the previous `6960` unlocker binary and failing Dolly's stock configuration provenance check on launch.
  **After:** the bundled static-CRT cvar unlocker (`server.dll`) is rebuilt covering both builds `6961` and `6962` and `assets/editing/stock-provenance.json` (`62/64` reviewed depots) plus `assets/editing/profile.json` are synced, while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and exact `gameinfo.gi` restoration.

### Deadlock Dolly v0.9.21-beta

**0.9.21-beta**

- **Deadlock Build 6960 (`Dec 24 2026`) Support & Rebuilt Bundled CVar Unlocker.**
  **Before:** Deadlock's December 24 build `6960` (`SourceRevision` `11368011`, Steam `BuildID` `27661533`) updated `client.dll`, `server.dll` (`CCitadelGameConfiguration` secondary vtable `0x2d1ec10`), and Steam depots `1422451`/`1422452`/`1422456`, blocking editing launches and rejecting the previous `6959` unlocker binary.
  **After:** all reviewed build `6960` `client.dll` contracts, Follow anchors (`0x28e3810`), gameplay effects, Scene Sandbox normalizers, confetti tables, fog volumes, and Steam depot provenance (`60/64` reviewed depots) are synced alongside a rebuilt static-CRT bundled cvar unlocker (`server.dll`).

- **Shifted `C_BasePlayerPawn` Virtual Slot (`0xad8` -> `0xae0`) & Live Build 6960 Verification.**
  **Before:** build `6960` inserted a virtual method at `+0x730` on `C_BasePlayerPawn` / `C_CitadelObserverPawn`, shifting Follow's `PLAYER_DATA_PREDICATE_SLOT` by `+8` bytes (`0xad8` to `0xae0`) and invalidating the previous Follow anchor spans.
  **After:** `PLAYER_DATA_PREDICATE_SLOT` (`0xae0`) and the affected Follow anchor spans are updated against the build `6960` binary, while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI are live-verified across Fast Replay, Game Follow, and Stage Midtown.

### Deadlock Dolly v0.9.20-beta

**0.9.20-beta**

- **Deadlock Build 6959 (`Dec 24 2026`) Support & Rebuilt Bundled CVar Unlocker.**
  **Before:** Deadlock's December 24 build `6959` (`SourceRevision` `11367892`, Steam `BuildID` `27660441`) updated `client.dll`, `server.dll` (`CCitadelGameConfiguration` secondary vtable `0x2d1ab68`), and Steam depots `1422451`/`1422452`/`1422456`, blocking editing launches and rejecting the previous `6954` unlocker binary.
  **After:** all reviewed build `6959` `client.dll` contracts, Follow anchors (`0x28df790`), gameplay effects, Scene Sandbox normalizers, confetti tables, fog volumes, and Steam depot provenance (`59/64` reviewed depots) are synced alongside a rebuilt static-CRT bundled cvar unlocker (`server.dll`), while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI remain live-verified across Stage Midtown and Fast Replay.

- **Lighter Windows Bundle (~66 MiB Smaller ZIP), Smoother Optical DOF Bokeh & Escape/Console Visibility.**
  **Before:** the Windows package bundled a duplicate `imageio_ffmpeg` binary and the full `scipy`/OpenBLAS stack alongside Dolly's pinned FFmpeg, multi-pass Optical DOF showed circular dot-grid patterns on bright specular lights, and enabling Optical DOF blurred Deadlock's Escape Exit menu and F7 console.
  **After:** replacing two `scipy.signal` calls with pure NumPy and dropping `imageio_ffmpeg`/`scipy` from packaging trims ~66 MiB from the Windows ZIP (~167 MiB on disk) with zero feature loss, Optical DOF uses smooth jittered bokeh reconstruction (`5.264` down to `0.390` edge gradient), and Optical DOF/Post-FX automatically step aside whenever Deadlock's Escape menu or F7 console is open.

- **Players Edge Anti-Aliasing, Winter Snow Guard, Shadowless Clean World Plate & NPCs Isolation.**
  **Before:** isolated `Players` layer cutouts showed aliased silhouette stair-stepping and captured seasonal winter snow particles, `World` clean plates retained dynamic character shadows, and neutral creeps/troopers lacked their own isolation pass.
  **After:** `Players` adds linear RGBA16F morphological edge anti-aliasing and suppresses winter snow (`r_citadel_snow 0`) automatically during Players/NPCs passes, `World` adds **Hide dynamic shadows**, and Export adds a dedicated **NPCs** isolation layer.

- **Replay Weather Pill, Replay Live FX Filter, Follow Polish, Kara Drag Fixes & Compact First-Run Defaults.**
  **Before:** Replay hid the **Weather** pill and lacked native **Live FX filter** access, Follow's hero picker showed truncated `...` text and bobbed vertically on crouch/slide, dragging sections into lower Column 1 space or onto closed pills could fail, and fresh downloads opened every drawer section expanded.
  **After:** **Weather** returns to the Replay top rail (migrating existing layouts cleanly), **Live FX filter** moves into Replay -> **Look** with VPK **Ability 1-4** badges/filters and hover-to-blink, Follow adds **Steady crouch / slide** and a clean `Select a hero` picker, Kara section drag works cleanly across Column 1 empty space and closed pills, and fresh installs start with compact collapsed sections while preserving existing users' saved layouts across updates.

### Deadlock Dolly v0.9.19-beta

**0.9.19-beta**

- **Pre-Tonemap Scene-Linear Optical DOF, Linear Motion Blur Shutter & AgX/ACES Display Output.**
  **Before:** lens blur and multi-sample motion blur operated after Deadlock's sRGB tonemapper with uniform box shutter weights, flattening bright highlights and bokeh discs, while Look's Post-FX controls were packed into a single cramped column.
  **After:** Look adds a pre-tonemap 5-stage **Optical DOF (HDR)** engine (f-stop aperture, focal length, blade polygon, anamorphic squeeze, cat's-eye vignetting, and automatic engine DOF suppression), **Pre-tonemap HDR Post-FX** with AgX/ACES display transforms and balanced **Color & film** / **Lens & grain** cards, and fixed-step **scene-linear motion blur** with Bell, Triangle, and Box centered shutter profiles.

- **Draw-Level Cryptomatte v1.2.0 EXR, Moustache Lens Optics, Per-Camera HUD Rules & Dead Eyes Follow.**
  **Before:** EXR exports lacked object/material Cryptomatte mattes, lens warp stopped at Fisheye/Panini without glass-edge optics, HUD visibility had to be toggled manually when switching cameras, and attached bone cameras snapped away or accumulated runaway aim when heroes died or moved.
  **After:** Export now defaults **Capture layers** to a dedicated right column with **Crypto Hero / Object / Material** float32 OpenEXR passes packed into **Multi-Part EXR** alongside Beauty HDR and ZIP16 float32 Depth EXR; Look adds **Moustache (k1/k2)** warp and **Glass-edge optics**; Follow adds per-camera-mode HUD rules (`No HUD`, `Killfeed only` with Dolly's Kara killfeed, `Spectator HUD`, `Full HUD`); and Bone camera adds **Dead Eyes** (`Hold` / `Ragdoll` with respawn teleport protection), 1:1 **Free aim**, and click-to-pick hero targeting.

- **Full Kara Section Drag, Column Collapse, Floating Cards & Separate Replay/Stage Layouts.**
  **Before:** drawer sections in Replay and Stage stayed locked to fixed columns and could not be popped out, collapsed, or customized per workspace.
  **After:** every Replay drawer (`Camera`, `Follow`, `Bone`, `Look`, `Export`) and Stage drawer (`Scene`, `Library`, `Weather`, `FX`, `Rig`, `Settings`, `Export`, `Bone`) supports hover drag grips, pop-out floating cards, collapse, right-click move/hide menus, 500 ms closed-pill spring-open, automatic 2-to-1 column shrinking, and separate persisted Replay vs. Stage layouts.

- **Paused Reverse-Z Particle-Light Flicker Fix, Weather-Off Stage Plumes & OpenEXR Hardening.**
  **Before:** paused replays at high/uncapped FPS flickered on particle-attached lights (such as Seven's Storm Cloud) due to GPU queue overrun, Stage volumetric plumes required enabling Weather to render, and OpenEXR preview size math risked narrow-width overflow.
  **After:** Dolly fences the DX11 Present queue during paused replays to keep reverse-Z sprites steady, renders Stage volumetric plumes and fog volumes with Weather turned Off (including wall-clock drift while paused), and widens OpenEXR preview buffer multiplications.

### Deadlock Dolly v0.9.18-beta

**0.9.18-beta**

- **Deadlock Build 6957 (`Dec 24 2026`) Steam Depot Provenance Support.**
  **Before:** Deadlock's December 24 build `6957` (`SourceRevision` `11367257`, `BuildID` `27653490`) rotated content depot `1422456` to manifest `5950701031500009465`, blocking Dolly launch on installs whose Steam `depotcache` does not retain the new manifest alongside the game library.
  **After:** `assets/editing/stock-provenance.json` (`58/64` reviewed depots) and `assets/editing/profile.json` pin build `6957`'s depot manifest (`1422456_5950701031500009465`) directly so editing sessions admit cleanly via `reviewed_installed_depots` across all Steam library layouts.

- **Verified Unchanged Build 6957 Binaries, Unlocker, Configs & Panorama UI.**
  **Before:** build `6957` bumped `steam.inf` and four `pak01` VPK chunks without an explicit build `6957` verification record.
  **After:** `client.dll`, `server.dll` (and bundled static-CRT cvar unlocker), `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs (`gameinfo.gi`, `cfg/`), `video_defaults_0..3.txt`, and Panorama UI are confirmed byte-identical to build `6956` and live-verified across Stage Midtown and Fast Replay with exact `gameinfo.gi` restoration.

### Deadlock Dolly v0.9.17-beta

**0.9.17-beta**

- **Deadlock Build 6956 (`Dec 24 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 24 build `6956` updated `client.dll` (`SizeOfImage` `0x4659000`, `SourceRevision` `11367165`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6956` `client.dll` contracts, Follow anchors (`0x28df7b0`), gameplay effects hooks (`0x3510ce0`), Scene Sandbox light/shadow normalizers (`0x23A3710`), confetti particle table (`0x18a5ef0`), and fog volume pins are relocated and live-verified across Stage Midtown and Fast Replay.

- **Synced Build 6956 Steam Depot Provenance & Verified Unchanged Unlocker/Engine Pairing.**
  **Before:** Deadlock build `6956` updated Steam depot manifests (`1422451`, `1422452`, `1422456`), failing Dolly's stock configuration provenance check on launch.
  **After:** `assets/editing/stock-provenance.json` and `assets/editing/profile.json` are synced to build `6956` while unchanged `server.dll` (bundled static-CRT cvar unlocker), `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks, `pcm-sample-map-v1` movie-audio pairing, and exact `gameinfo.gi` restoration across Stage Midtown and Fast Replay.

### Deadlock Dolly v0.9.16-beta

**0.9.16-beta**

- **Deadlock Build 6954 (`Dec 23 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 23 build `6954` updated `client.dll` (`SizeOfImage` `0x4659000`, `SourceRevision` `11367024`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6954` `client.dll` contracts, Follow anchors (`0x28df7b0`), gameplay effects hooks (`0x3510dd0`), Scene Sandbox light/shadow normalizers (`0x23A3090`), confetti particle table (`0x18a5b70`), fog volume pins, and Steam depot provenance are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Rebuilt Bundled CVar Unlocker for Build 6954 `server.dll`.**
  **Before:** Deadlock build `6954` updated `server.dll` (`0x4c11000` -> `0x4c12000`, `CCitadelGameConfiguration` secondary vtable `0x2d19bb8`), refusing the previous `6953` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6954` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942`/`6947`/`6950`/`6953` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6953` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).

### Deadlock Dolly v0.9.15-beta

**0.9.15-beta**

- **Deadlock Build 6953 (`Dec 23 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 23 build `6953` grew `client.dll` (`SizeOfImage` `0x4658000` -> `0x4659000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6953` `client.dll` contracts, Follow anchors (`0x28df7d0`), gameplay effects hooks (`0x3510dd0`), Scene Sandbox light/shadow normalizers (`0x23A2F40`), confetti particle table (`0x18a5a20`), fog volume pins, and Steam depot provenance are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Rebuilt Bundled CVar Unlocker for Build 6953 `server.dll`.**
  **Before:** Deadlock build `6953` updated `server.dll` (`0x4c12000` -> `0x4c11000`, `CCitadelGameConfiguration` secondary vtable `0x2d19b28`), refusing the previous `6950` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6953` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942`/`6947`/`6950` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6950` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).

- **Hide Panorama Client Status Banners in Stage & Replay Captures.**
  **Before:** Deadlock's `CitadelClientStatus` overlays (such as the top-left `UPDATE AVAILABLE / DOWNLOAD ON STEAM` badge and GC/Steam/matchmaking notices) stayed visible in recordings even when `citadel_hud_visible` was `0`.
  **After:** Dolly's bundled Panorama UI override (`pak02_dir.vpk`) collapses all seven `CitadelClientStatus` banners during Stage and Replay sessions so captures stay clean even if Valve pushes a hotfix mid-render.

- **Raise `shot.json` Sidecar Audit Cap to 40 MiB for Long Captures.**
  **Before:** fixed-step takes longer than a few minutes produced `shot.json` sidecars larger than the old 1 MiB audit read cap, emitting a false missing-sidecar warning on valid long captures.
  **After:** `export_audit`, `movie_audio`, and `player_layer` share a 40 MiB sidecar cap matching the native 262,144-frame camera limit so hour-long 60 FPS captures audit cleanly.

### Deadlock Dolly v0.9.14-beta

**0.9.14-beta**

- **Deadlock Build 6950 (`Dec 23 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 23 build `6950` grew `client.dll` (`SizeOfImage` `0x4655000` -> `0x4658000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6950` `client.dll` contracts, Follow anchors (`0x28de7c0`), gameplay effects hooks (`0x350fe10`), Scene Sandbox light/shadow normalizers (`0x23A2AE0`), confetti particle table (`0x18a55c0`), fog volume pins, and Steam depot provenance are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Rebuilt Bundled CVar Unlocker for Build 6950 `server.dll`.**
  **Before:** Deadlock build `6950` grew `server.dll` (`0x4c0c000` -> `0x4c12000`, `CCitadelGameConfiguration` secondary vtable `0x2d18b08`), refusing the previous `6947` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6950` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942`/`6947` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6947` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).

### Deadlock Dolly v0.9.13-beta

**0.9.13-beta**

- **Deadlock Build 6947 (`Dec 22 2026`) Support Across Camera, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 22 build `6947` grew `client.dll` (`SizeOfImage` `0x4654000` -> `0x4655000`), shifting camera, preload, Follow anchor/target, minimap, gameplay effects, confetti, and Scene Sandbox addresses and blocking Native Camera and Fast Replay sessions.
  **After:** all reviewed build `6947` `client.dll` contracts, Follow anchors (`0x28dc9c0`), gameplay effects hooks (`0x350ddf0`), Scene Sandbox light/shadow normalizers (`0x23A1520`), confetti particle table (`0x18a4000`), and fog volume pins are relocated and live-verified across Stage Midtown and Fast Replay while unchanged `engine2.dll`, `tier0.dll`, and `soundsystem.dll` keep their reviewed hooks and `pcm-sample-map-v1` movie-audio pairing.

- **Updated Stock Editing Config & Steam Depot Provenance for Build 6947.**
  **Before:** Build `6947` updated Deadlock's stock `steam_input_manifest.vdf` (adding `Item5` Steam Input bindings) alongside new Steam depot manifests, triggering Dolly's stock config integrity check on launch.
  **After:** `assets/editing/cfg/steam_input_manifest.vdf`, `cfg-manifest.json`, `stock-provenance.json`, and `profile.json` are synced to build `6947` so editing sessions verify cleanly while keeping stock `gameinfo.gi`, video defaults, and Panorama UI intact.

- **Rebuilt Bundled CVar Unlocker for Build 6947 `server.dll`.**
  **Before:** Deadlock build `6947` shifted `server.dll` (`0x4c0c000`, `CCitadelGameConfiguration` secondary vtable `0x2d15248`), refusing the previous `6942` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6947` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940`/`6942` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with `6942` predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).

### Deadlock Dolly v0.9.12-beta

**0.9.12-beta**

- **Deadlock Build 6942 (`Dec 22 2026`) Support Across Camera, Replay Stream, Follow, Effects & Scene Sandbox.**
  **Before:** Deadlock's December 22 build `6942` updated `client.dll`, `engine2.dll`, `soundsystem.dll`, and `server.dll`, blocking Native Camera, Fast Replay streaming, Follow target tracking, gameplay effects, confetti particles, and Scene Sandbox light/shadow pins.
  **After:** all reviewed `client.dll` (`0x4654000`) and `engine2.dll` (`0x907000`) contracts, Follow anchors, replay stream vtables/proofs, gameplay effects hooks, Scene Sandbox light/shadow normalizers (`0x23A0D30`), confetti particle table (`0x18a38b0`), fog volume pins, and Steam depot provenance are relocated and live-verified on build `6942`.

- **Updated Sound Capture & Movie-Audio Support for Build 6942 `soundsystem.dll`.**
  **Before:** Build `6942` updated `soundsystem.dll` (`SizeOfImage` grew from `0x6c0000` to `0x6c1000`, relocating `vmix_start`, `event_name`, and the voice table from `0x658f80` to `0x658fc0`), preventing exact sound-capture matching and fixed-step movie-audio pairing.
  **After:** all five audio hooks and five voice-table references (`0x658fc0`) are re-verified in `soundsystem-2026-12-22-6942.json`, paired with build `6942` `engine2.dll` in `bridge_win.cpp`, tested against the real `soundsystem.dll` image, and live-verified (`pcm-sample-map-v1`) in Stage Midtown and Fast Replay.

- **Rebuilt Bundled CVar Unlocker for Build 6942 `server.dll`.**
  **Before:** Deadlock build `6942` shifted `server.dll` (`0x4c0c000`, `CCitadelGameConfiguration` secondary vtable `0x2d15288`), refusing the previous `6940` unlocker binary.
  **After:** the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6942` `server.dll` + unchanged `tier0.dll` (preserving `6938`/`6940` support, `kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking, with predecessor-mutant rejection and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).

### Deadlock Dolly v0.9.11-beta

**0.9.11-beta**

- **Deadlock Builds 6938 & 6940 (`Dec 22 2026`) Support Across Camera, Replay Stream, Follow, Effects & Scene Sandbox.** *Before:* Deadlock's December 22 builds `6938` and `6940` updated `client.dll`, `engine2.dll`, `tier0.dll`, and `server.dll` (including shifting `ReplayCamera.HUD_TAKEOVER_COUNT` from `0x284` to `0x29c` and moving the `tier0.dll` CVar setter), blocking Native Camera, Fast Replay streaming, Follow target tracking, gameplay effects, confetti particles, and Scene Sandbox light/shadow pins. *After:* all reviewed `client.dll` (`0x4654000`), `engine2.dll` (`0x907000`), and `tier0.dll` (`0x3fa000`) contracts, Follow anchors, replay stream vtables/proofs, movie-audio clock hooks (`host_framerate` `0x8b5fc8`), native/gameplay effects hooks, Scene Sandbox light/shadow normalizers, confetti particle table, fog volume pins, and Steam depot provenance are relocated and live-verified for builds `6938` and `6940`.

- **Rebuilt Bundled CVar Unlocker for Builds 6938 & 6940 `server.dll` & `tier0.dll`.** *Before:* Deadlock builds `6938` and `6940` shifted `server.dll` (`0x4c0c000`, `CCitadelGameConfiguration` secondary vtable `0x2d15298` / `0x2d152a8`) and shifted all 46 `tier0.dll` `CCvar` vtable slots by `+0x20`, refusing the previous `6915` unlocker binary. *After:* the bundled static-CRT cvar unlocker is rebuilt and verified for exact builds `6938` and `6940` `server.dll` + `tier0.dll` (with `cvar_slots_6938.inc`, unchanged `CUtlLinkedList` layout verified for `DollySafeGetConVarData` bounds checking, predecessor-mutant rejection, and live-verified Stage Midtown & Fast Replay sessions with exact `gameinfo.gi` restoration).

### Deadlock Dolly v0.9.10-beta

**0.9.10-beta**

- **Scene-linear 16-bit HDR EXR & Cinema AOVs in-game and on desktop.**  
  **Before:** Dolly only exported tonemapped 8-bit SDR video and tonemapped ProRes player mattes, crushing glowing weapons, abilities, and highlights to `1.0` with no world normals, emission, or dynamic shadow passes.  
  **After:** Capture pre-tonemap 16-bit scene-linear Beauty HDR EXR, linear premultiplied Players HDR EXR, World Normals (`mat_debug` or zero-pass depth normals), Emission HDR EXR, Dynamic Shadows EXR (multiply, with optional SSAO / DF-AO), and single-file Multi-Part EXR sequences — available right inside the Replay and Stage in-game Export drawers and synced live with the desktop Export tab.

- **Lossless ZIP16 Depth EXR sequences (2×–4× smaller on disk).**  
  **Before:** Enabling `EXR sequence (float)` under Depth wrote raw uncompressed 32-bit float frames (~8.3 MB/frame at 1080p, ~14.7 MB/frame at 1440p).  
  **After:** Standalone Depth EXR sequences and `Screenshot (hero + plate)` `depth.exr` captures now write lossless ZIP16-compressed 32-bit float `Z` OpenEXR frames via vendored OpenEXRCore + libdeflate with bit-for-bit identical float precision, keeping `Depth master (.mov)` unchanged and retaining full read support for legacy uncompressed depth EXRs.

- **Bounded FFmpeg memory and one-click crash ZIP clipboard copy.**  
  **Before:** Long multi-pass FFmpeg encodes ran without an OS memory ceiling, and sharing a crash diagnostics ZIP in Discord required navigating to the file in Explorer manually.  
  **After:** FFmpeg encode and mux helpers now run inside a 3 GiB Win32 Job object with clean exit teardown, and generated crash diagnostic ZIPs automatically copy to the Windows clipboard as a pasteable file (`CF_HDROP`) with a one-click `Copy Crash ZIP` link.

#### Full technical details

<details>
<summary>Click to expand full technical changelog</summary>

- **Vendored OpenEXRCore + libdeflate writer (`third_party/openexr_core`, `third_party/libdeflate`, `dolly_exr_writer.hpp`, `dolly_exr_writer.cpp`, `dolly/exr_io.py`):**
  - Vendored pure-C `OpenEXRCore v3.3.17` (BSD-3-Clause) and `libdeflate v1.27` (MIT) with static CMake targets and provenance manifests.
  - Added atomic single-part, multi-part, and streaming tiled OpenEXR writing (`ZIP16`, `ZIPS`, `PIZ`, `None`) with Rec.709 chromaticities metadata, `double` attributes, and optional non-overwrite publish safety (`native_exr_multichannel_tests`).
  - Added pure-Python `dolly/exr_io.py` supporting `FLOAT32`/`HALF16`, `ZIP16`/`ZIPS`/`None`, and OpenEXR 2.0 multi-part read/write.
- **Pre-tonemap DX11 HDR tap & Cinema AOV pipeline (`dolly_hdr_tap.hpp`, `dolly_hdr_tap_win.cpp`, `dolly_video_win.cpp`, `dolly_media.hpp`, `dolly/media_wire.py`, `dolly/aov_profile.py`, `dolly/aov_export.py`, `dolly/aov_normals.py`, `dolly/player_layer.py`, `dolly/project.py`):**
  - Captures scene-linear `R16G16B16A16_FLOAT` pre-tonemap beauty frames with HDR-chain SRV provenance (including typeless `RGBA16F` and deferred contexts), wired over `DLYAOV01`/`DLYAOS01` media shared memory and verified by `HdrTapLifecycle.tla` and `native_hdr_tap_warp_tests`.
  - Added linear RGBA16F premultiplied Players HDR EXR, `mat_debug NORMAL_WS` and 0-pass depth-reconstructed World Normals (`normal.X/Y/Z` with black-sky zeroing), journaled Emission HDR EXR with static-lightmap residual detection, Dynamic Shadows multiply ratio EXR with Hermite smoothstep floor ramp and optional SSAO/DF-AO toggle, OpenEXR 2.0 Multi-Part EXR assembly, and default-omitted Schema `v29` `aov_profile` persistence (verified by `MultiLayerMatteRecovery.tla` and `tests/test_exr_aov.py`).
- **In-game Export drawer AOV wiring & live sync (`dolly_editor.hpp`, `dolly_editor_win.cpp`, `dolly_rail_drawers.cpp`, `dolly_rail_design.hpp`, `dolly_overlay_win.cpp`, `dolly/editor_wire.py`, `dolly/editor_publication.py`, `dolly/editor_dispatch.py`, `dolly/gui.py`, `dolly/ui/export_page.py`):**
  - Added collapsible `Cinema HDR EXR & AOVs` section under `Capture layers` sitting flush inside both the Replay top-right Export pill and the Stage right-side Export pill, packed into `EditorConfig.flags` bits 16–25 (zero ABI size growth) with `EditorAction::SetVideoAov` (`257`) and automatic motion-blur gating.
- **Lossless ZIP16 Depth EXR upgrade (`dolly_depth.hpp`, `dolly_depth.cpp`, `dolly_depth_sequence_win.cpp`, `dolly/depth_exr.py`):**
  - Removed the legacy uncompressed hand-rolled Depth EXR writer and routed standalone Depth EXR sequences and `Screenshot (hero + plate)` `depth.exr` output through `dolly_exr_writer` (`Compression::Zip`, `PixelType::Float`), preserving all `dolly*` metadata, `Depth master (.mov)` standalone operation, and atomic non-overwrite checks while upgrading `dolly/depth_exr.py` to decode `ZIP16`, `ZIPS`, and legacy uncompressed depth EXRs.
- **FFmpeg Job cap & diagnostics clipboard (`dolly/ffmpeg_run.py`, `dolly/player_layer.py`, `dolly/dialogs.py`, `dolly/gui.py`):**
  - Enforced `FFMPEG_MEMORY_LIMIT_BYTES` (3 GiB) on FFmpeg `ProcessJob` wrappers and added `CF_HDROP` clipboard copy (`Copy Crash ZIP`) for crash diagnostic bundles.

</details>

### Deadlock Dolly v0.9.9-beta

**0.9.9-beta**

- **Accurate in-game match timer during Fast Replay.**  
  **Before:** Under Fast Replay, Deadlock's top-center HUD match clock counted Dolly session playback time instead of the actual match timer and ignored timeline scrubbing completely (for example, showing `1:19` after scrubbing 30 minutes into a match).  
  **After:** The in-game match timer now tracks the real scrubbed replay clock across forward and backward seeks, pauses, and end-of-replay holds while keeping Classic Replay and live gameplay unchanged.

- **Stage prop deselection and free orbit camera.**  
  **Before:** Once a prop was placed in Stage, clicking empty space, pressing Esc, or clicking the selected row in Scene objects left it selected, keeping its XYZ gizmo on screen and locking the middle-mouse orbit camera to that prop.  
  **After:** You can now deselect props cleanly by clicking empty viewport space, pressing Esc, clicking the selected row again in Scene objects, or clicking the new Deselect button, immediately hiding the gizmo and freeing the orbit camera.

- **Consistent Spacebar playback across overlay tabs.**  
  **Before:** Pressing Space in Anim started the replay without being able to pause it again, Curves Speed and Move/Face views ignored Space, and Replay / Campaths had no Space shortcut.  
  **After:** Space now cleanly plays and pauses the active tab's transport across Replay (with or without Campaths open), Curves (Camera, Move/Face, and Speed), and Anim (staying synced across worker handoffs and stopping active cinematics), while never stealing Space during Flight or typing.

- **Easier to read release notes and leaner repository.**  
  **Before:** Release notes packed each title, Before, and After into one dense paragraph with italic labels, while source control tracked 58 MB of compiled binaries and 112 obsolete Deadlock profiles.  
  **After:** Highlights now break cleanly onto separate lines with bold labels and a collapsible technical changelog below, compiled Windows binaries ship cleanly via GitHub Releases, and native profiles retain only recent Deadlock builds (`6899`–`6915`) and active sound baselines.

#### Full technical details

<details>
<summary>Click to expand full technical changelog</summary>

- **Fast Replay in-game match timer fix (`dolly_replay_clock.hpp`, `dolly_replay_stream.hpp`, `dolly_replay_stream_win.cpp`, `native_clock_drift_win.hpp`, `bridge_win.cpp`, `replay_clock_tests.cpp`, `ring.go`, `live.go`, `session.go`):**
  - Dynamically locates `C_CitadelGameRules::GetGameClockSeconds` in `client.dll` via `"game_clock"` -> `GetGameClockString` and `.pdata` bounds with fail-closed instruction verification (no hardcoded build RVAs).
  - Publishes a 16-slot seqlock-protected match-clock anchor ring at offset `1280` of the Fast Replay shared header (`DollyReplayServer` computes the exact match clock directly from `CCitadelGameRulesProxy`'s uncorrupted `m_eGameState`, `m_flGameStartTime`, `m_nTotalPausedTicks`, `m_bGamePaused`, and `m_nPauseStartTick` before writing records), making the HUD timer immune to `engine2.dll`'s `demo_resume` -> `ResetGamePausedTicks()` wipe on replays with mid-match pauses.
  - While Fast Replay is attached, `DollyNative.dll` evaluates `GetGameClockSeconds` from the server-published anchor ring at the executed `replay_tick` (with Street Brawl / dev CVar offsets preserved and a `MatchClockIdleCache` live fallback for older servers), freezing cleanly on pauses and `AtEnd` keepalives.
  - Added C++ regression tests in `native/tests/replay_clock_tests.cpp` (`parse_game_clock_seconds_layout`, `evaluate_fast_replay_match_clock`, `MatchClockIdleCache`) and Go tests in `ring_test.go` and `session_test.go` (`TestLayout`, `TestMatchClockAnchors`).
- **Stage prop deselection & orbit pivot fix (`dolly_overlay_panel.hpp`, `dolly_rail_drawers.cpp`, `dolly_sandbox_scene_ui.cpp`, `dolly_clip_popup.cpp`, `dolly_overlay_win.cpp`, `dolly_studio_panel.cpp`, `stage_ui_regressions.hpp`):**
  - Added a single `OverlayPanel::clear_sandbox_selection` helper shared across empty-viewport left-clicks (guarded against floating UI tools/View Cube, modals, and Rig-drawer character bone misses), `Esc` cascade (closes open drawers first, then deselects the selected prop, then closes the overlay), Scene objects list toggle-clicks, the new inspector `Deselect` button, the `...` menu `Deselect` entry, and Ctrl+K `Clear selection`.
  - Enabled mouse-wheel zoom while actively holding middle-mouse orbit even with no prop selected, and added C++ Stage regression coverage in `native/tests/stage_ui_regressions.hpp`.
- **Overlay Spacebar & Anim replay-sync pause fix (`dolly_anim_panel.cpp`, `dolly_curve_panel.cpp`, `dolly_rail_transport.cpp`, `dolly_overlay_panel.hpp`):**
  - Added a `2.5 s` busy-handoff grace window (`replay_sync_busy_until`) in `dolly_anim_panel.cpp` and gated `external_pause` on `!state.busy` so Python's `PlayPause` / loop-wrap `SeekReplayTick` worker handoff (`state.busy = true`) no longer aborts `anim_.replay_sync_playing` immediately after starting synced playback.
  - Enabled pausing a standalone already-running replay and stopping an active cinematic directly from the Anim Play/Pause button and Spacebar.
  - Unified overlay Spacebar gating in `OverlayPanel::poll_overlay_space` (claiming `ImGuiKey_Space` via `SetKeyOwner` before `IsKeyPressed` while yielding to text inputs, modifiers, Flight `Move up`, RMB look-through, Quick Search palette, and popups).
  - Wired Spacebar in Replay / Campaths (`dolly_rail_transport.cpp`, updating `##tr-play` tooltip and Shortcuts sheet to show `Space / P`), `Curves -> Move/Face` (`draw_curve_anim_workspace`), and `Curves -> Speed` (`draw_curve_speed_workspace`, also extracting and running `poll_curve_cinematic_prepare` so prepared cinematics start cleanly from Speed view).
  - Added C++ regression tests in `native/tests/anim_dock_regressions.hpp` covering Anim busy-handoff pause, standalone replay pause, active cinematic stop, Replay tab Space, Campaths drawer Space, Flight guard, and Curves Speed cinematic prepare/play/stop.
- **Release notes format & updater parser (`dolly/release_notes.py`, `docs/internal/UPDATING.md`, `tests/test_build_tooling.py`):**
  - Updated `dolly/release_notes.py` to accept both bold `**Before:**` / `**After:**` and legacy italic `*Before:*` / `*After:*` while preserving duplicate-tag rejection and stopping in-app highlight parsing at non-version headings (`#### Full technical details`).
  - Updated `docs/internal/UPDATING.md` publisher instructions and added `ReleaseNotesFormatTests` in `tests/test_build_tooling.py`.
- **Repository & profile cleanup (`c05f835e`, `68a64a10`):**
  - Pruned 112 historical `native/profiles/` JSON files prior to build `6899`, keeping builds `6899`–`6915`, matching `scenesystem` profiles (`6899`, `6905`), and the 4 active `soundsystem` baselines (`09-09`, `10-20-6801`, `11-05-6853`, `12-10-6905`).
  - Untracked and gitignored `/native/bin/win64/`, `/native/build_info.json`, and `/native/replay_index/{bin,obj}/` (keeping `third_party/cvar_unlocker/bin/win64/server.dll` tracked), routed `.NET` build intermediates to `build/replay_index/`, and ensured fresh-clone test isolation.

</details>

### Deadlock Dolly v0.9.8-beta

**0.9.8-beta**

- **Clean World & Sky Plates, Depth-Backed Post-FX, `<100%` Render-Scale Guard & 8K Stills.** *Before:* active weather, wet roads, atmosphere, and plumes leaked into Clean World and Sky layer plates; God Rays and Viewfinder focus peaking passed a null depth buffer and had reversed-Z near-plane sky misclassification, uncalibrated `near_z / d` distance math, and a first-use shader compile hitch; 10 DX11/shader modules misaligned or failed under `<100%` render scale; the 128 MiB depth staging cap rejected 5K/8K frames; and `screenshot.py` ran two pure-Python pixel loops over hero stills. *After:* weather/atmosphere/plumes skip Clean World and Sky plates cleanly, God Rays and Focus Peaking sample cropped scene depth with reversed-Z sky gating, calibrated `PerViewConstantBuffer_t` linear depth (failing closed when uncalibrated), and a fast looped raymarch, all 10 DX11/shader consumers (including ReShade `"DEPTH"`) honor `DepthViewportRect` with half-texel inward clamping (verified by `ViewportSubrectContract.tla`), depth readback admits 5K/8K frames up to 512 MiB, and hero still PNG export runs in single-pass vectorized NumPy.

- **6-Slot Multi-Clip Animation Stacking, Additive Reference Modes & Facial Detail Rig Controls.** *Before:* Stage character animation evaluated at most two active clips with shared blend/additive flags, dropped the live bind-pose rest reference on additive strips, diverged between live playback and onion-skin ghost preview, and failed to wire the Rig drawer's `Face L/R` detail slider and reset op. *After:* both live playback and onion-skin ghost preview evaluate up to 6 simultaneous active clips in stack order with per-clip weights, masks, and explicit `Identity` / `BindPose` / `FirstFrame` additive references, and `Face L/R` detail adjustments and pair resets apply cleanly in Stage.

- **Blender 5.3 Slotted-Action Export, Scene Fidelity & Render History Recall.** *Before:* Blender export failed to emit slotted F-curves in Blender 5.3, dropped rest-pose bone returns, inverted camera/prop roll sign, omitted DOF and replay tracks/cuts/cinema settings, leaked plume/fog helpers into prop specs, missed active Stage map and composition resolution, and Render History failed to record completed takes or recall settings onto the active demo workspace. *After:* Blender export writes Blender 5.3 slotted actions with rest-pose keys, corrected roll sign, FNV-1a bone lookup, quaternion continuity, camera DOF, replay tracks/cuts/timeline markers, and active Stage map/resolution context, while Render History reliably records completed takes newest-first and recalls settings into the active workspace.

- **Bounded Helper Memory, Replay Catalog Resilience & Streamlined Codebase.** *Before:* transient replay parser and FFmpeg helpers ran without memory limits or concurrency caps, repeatedly re-parsing corrupt demos on startup, crash diagnostic ZIPs could exceed Discord/upload limits when large dumps were present, and generated follow/preset tables plus UI/Blender helpers carried heavy duplication. *After:* Win32 Job objects bound helper memory (`2 GiB` parsers / `3 GiB` FFmpeg) with a 3-slot `HelperPool` and SQLite catalog tombstones for failed demos, crash bundles enforce a tiered `9.5 MiB` default budget (verified by `CrashZipBudget.tla`), and Round 2 compaction removes 33,500+ lines across native C++, Python, and generated headers while keeping every active Dolly feature intact.

### Deadlock Dolly v0.9.7-beta

**0.9.7-beta**

- **Retired Legacy Overlay & Disabled Picker Codepaths.** *Before:* Dolly still carried pre-Kara curve/bone-picker branches, a retired test-only legacy studio layout, and disabled object-picker, prop-probe, and depth-normal modules alongside the active Kara overlay and Stage sandbox. *After:* those dead legacy surfaces are removed while keeping every active Replay, Curves, Anim, Follow, Stage, Audio, Video/EXR, ReShade, and Blender feature intact (cutting 34,500+ lines across native C++, Python, HLSL, and Go).

- **Unified Overlay Drawers, Curve Canvas, Anim Timeline & Scene Sandbox Helpers.** *Before:* Kara rail drawers, curve canvases and lanes, Anim FX browsers, gizmo drag paths, VPK KV3/LZ4 thumbnail decoders, and Stage world teardown duplicated overlapping implementations across separate codepaths. *After:* each subsystem shares a single unified implementation with identical behavior, verified across all 87 native MSVC tests, 13 Go replay packages, 131 Python test modules, 118 TLA+ models, and live Deadlock build `6916` smoke and export testing.

- **Streamlined Desktop UI, Blender Export & Schema Version Dispatch.** *Before:* desktop dialogs, Win32 layering helpers, editor event dispatch, cached native publication, Blender shader/rig export passes, and saved shot schema loaders (v1–v26) repeated large per-case boilerplate blocks. *After:* schema loading, event dispatch, and shared UI/Blender helpers are consolidated into table-driven routines while preserving full compatibility with saved v2–v26 projects and existing wire ABIs.

### Deadlock Dolly v0.9.6-beta

**0.9.6-beta**

- **Fast Replay Dynamic Mid-Match Spawn Group & Manifest Fix.** *Before:* in custom/local-server replays that load extra hero or item spawn groups after tick `0`, scrubbing forward on the timeline jumped to a higher `max_spawngroup_creationsequence` without delivering the skipped spawn-group messages, causing Deadlock to discard every subsequent entity packet (freezing all models) and display red `ERROR` props or missing animation graphs/particles. *After:* `DollyReplayServer` preloads unique dynamic resource spawn groups at stub opening and in `DEM_SpawnGroups`, delivers any remaining post-signon spawn-group loads or manifest updates ahead of `PacketEntities` on seeks, clamps future creation ticks, suppresses dynamic manifest unloads across backward seeks, and preserves sent-state tracking across stream rewinds.

- **Complete 12-Player Replay List, Authoritative Steam Names & Hero Portraits.** *Before:* the in-game Replay player picker omitted 0-kill/0-death players (showing 11 of 12), showed fallback `"Player N"` labels for 0-kill players, and displayed a `"SWAN"` placeholder portrait for Paradox (along with missing or mismatched portraits for Lash, Nurse, and Deadpack). *After:* `DollyReplayIndex` joins `userinfo` string-table entries with `PostMatchDetails` to return all 12 real match participants with their real Steam names while filtering out spectators and SourceTV, and the native VPK portrait map resolves Paradox (`chrono_sm_psd`), Lash (`lash_sm_psd`), Nurse (`nurse_sm_psd`), and Deadpack (`deadpack_sm_psd`) cleanly across all 45 playable heroes.

- **Live Bottom-Left FOV Control in Follow Mode.** *Before:* the bottom-left `FOV` readout stayed disabled while in Game Follow mode, preventing live field-of-view changes during Follow preview or Player POV capture. *After:* dragging, typing, or right-click resetting the bottom-left `FOV` field works live in Follow mode (paused or playing, clamped to `10°–170°`), overrides `view + 0x498` directly without locking stock hero movement offsets, carries cleanly into Player POV export and weather/particles, and resets automatically when leaving Follow mode.

- **Spline Default Camera Interpolation.** *Before:* brand-new shots and newly started camera paths defaulted to `smooth` interpolation. *After:* new shots, fresh resets, and Replay-to-Stage lifts default to `spline` (C² natural cubic spline) interpolation while saved shots keep their saved mode and legacy files without an explicit mode continue loading as `smooth`.

### Deadlock Dolly v0.9.5-beta

**0.9.5-beta**

- **Deadlock Build 6915 (`Dec 19 2026`) Support Across Camera, Replay Stream, Follow & Effects.** *Before:* Deadlock's December 19 build `6915` updated `client.dll`, `engine2.dll`, and `server.dll`, blocking Native Camera, Fast Replay streaming, Follow target tracking, gameplay effects, confetti particles, and Scene Sandbox light/shadow pins. *After:* all reviewed `client.dll` (`0x447e000`) and `engine2.dll` (`0x907000`) contracts, Follow anchors, replay stream vtables/proofs, movie-audio clock hooks (`host_framerate` `0x8b5fa8`), gameplay-effects hooks, Scene Sandbox light/shadow normalizers, confetti particle table, and Steam depot provenance are relocated and verified for build `6915`.

- **Rebuilt Bundled CVar Unlocker for Build 6915 `server.dll`.** *Before:* Deadlock build `6915` shifted `server.dll` (`0x49f4000`) and its `CCitadelGameConfiguration` secondary vtable (`0x2be8be0`, slots `0x9c3c44` / `0x9c3c50` / `0x9c8580`), refusing the previous `6912` unlocker binary. *After:* the bundled static-CRT cvar unlocker is rebuilt and verified for exact build `6915` `server.dll` + `tier0.dll` (`1,424` pair/table checks and predecessor-mutant rejection), keeping `DollySafeGetConVarData` slot-43 bounds checking and clean `gameinfo.gi` restoration intact.

### Deadlock Dolly v0.9.4-beta

**0.9.4-beta**

- **Default `F4` Record & `Ctrl+Alt+Backspace` Clear-Cameras Shortcuts.** *Before:* starting/stopping recording and clearing all cameras had no default hotkeys. *After:* `Start / stop recording` defaults to `F4` and `Clear all cameras` defaults to `Ctrl+Alt+Backspace` (rebindable in **Controls → Camera**, migrated cleanly into existing settings without overwriting conflicting user bindings, clearing immediately from Panel or Flight with `Ctrl+Z` undo).

- **Dynamic Live Keybind Labels Across Tooltips, Menus & Shortcuts.** *Before:* timeline hover tooltips, ruler context menus, drawer tooltips (`Drop to ground`, `Player POV`, `Record video`, `Clear all`), and the Shortcuts & Anatomy modal displayed hardcoded default keys even after rebinding. *After:* every in-game shortcut label reads live configured bindings from native snapshots and updates immediately when rebound (omitting the shortcut suffix or showing `Unbound` when cleared).

- **Seamless Follow Panel Handoff, Player Switching & Timeline Scrub.** *Before:* clicking `Apply follow` in the Follow drawer handed input to `game_ui` so unpausing popped up Deadlock's regular F9 demo UI, and switching players from the bottom rail or scrubbing the Replay timeline while following timed out on PlayerView confirmation (`m_iObserverMode = 2` vs `citadel_spectator_mode = 3`) or closed Dolly's panel. *After:* clicking `Apply follow`, switching players, or scrubbing the Replay timeline keeps Dolly's panel open with `FOLLOW_AIM` active and zero F9 demo UI flash on unpause, and Campaths `Clear all` drops its trailing ellipsis.

- **Clean Scene Appearance Defaults ON at Startup.** *Before:* `Hide Citadel glow`, `Hide floating health bars`, and `Near player opacity fix` started unchecked every Replay and Stage session. *After:* all three Scene appearance toggles start enabled automatically on Replay and Stage startup while snapshotting exact original ConVars so unchecking or disconnecting restores cleanly.

### Deadlock Dolly v0.9.3-beta

**0.9.3-beta**

- **Smooth Fast Replay Playback & Exports (No Disappearing Ragdolls or Player/FX Stutter).** *Before:* rewinding to a shot's start tick left deleted future entity handles in Deadlock's deferred-destroy window, so mid-playback entity creation fired a `+5.0 s` (`+320` tick) `flush()` curtime jump that immediately expired client ragdolls right after landing, froze players for 4 frames with a backward clock snap, and tore down all player-tied FX; resuming from pause (`Idle -> Play`) also triggered a full `jumpTo` particle teardown on tick 1 and a `+1` tick opening camera jump. *After:* `DollyReplayServer` drains backward-seek deferred destroys right at the seek boundary (`PostSeekFlush` + `idleResync`), resyncs `Idle -> Play` timestamps and `ActiveModifiers` in place with zero particle/sound teardown, and `DollyNative.dll` anchors smoothly across the `RecordIdle -> active` tick transition so ragdolls stay grounded and players/FX play smoothly from frame 0.

- **Bundled Zstd Replay Decompression (No Python 3.14 Required).** *Before:* fetching newer Valve Deadlock replays compressed with zstd failed in the portable Windows build with `"requires Python 3.14+ stdlib compression.zstd"`. *After:* `DollyReplayServer.exe` ships a streaming RFC 8878 `zstd-decompress` command built on its bundled `klauspost/compress/zstd` decoder, so `Fetch replay` extracts both bzip2 and zstd replays out of the box with zero extra downloads, full SHA-256 verification, and mid-stream cancellation.

- **True PlayerView Follow Camera, Stock Hero Rig Default & Live Unlocked Offsets.** *Before:* Follow forced Deadlock spectator mode 2 (`Hero Chase`) with fixed `citadel_camera_overrides_enabled = 1` (`-135 / -34 / 0`), locking per-hero camera offsets and disabling the `Distance`, `Shoulder`, and `Height` controls while the replay played. *After:* Follow defaults to Deadlock's native `PlayerView` (mode 3) with a `PlayerView | Hero Chase` mode toggle and `Stock hero | Custom` rig switch; `Stock hero` keeps each hero's native rig unlocked so the camera tracks character movement, aim, dashes, and abilities naturally, and switching mode or tuning `Distance`, `Shoulder`, and `Height` updates live even during playback.

- **Automatic Timeline In/Out Range for Player POV Exports.** *Before:* exporting `Player POV` kept a manual `1s..120s` duration picker active unless an extra `Use In/Out range` checkbox was ticked. *After:* whenever an `In ([)` to `Out (])` range is set on the Replay timeline, `Player POV` exports automatically lock to that exact timeline window (hiding the duration dropdown and checkbox in both the in-game Export drawer and desktop Export page), falling back cleanly to the duration picker only when no In/Out range is set.

- **Kara UI Cleanliness Pass: Working Dropdowns, Styled Popups, Help Anatomy & Even RMB Fade.** *Before:* `Weather -> Preset` (and other joined steppers) failed to open due to an ImGui popup ID scope mismatch, clickable menus like `Add v` rendered raw zero-padding ImGui popups, `Outliner` still appeared on the top tab strip, Quick Search `Search` / `Console (F7)` failed to focus or toggle on, Asset Browser tiles rendered a nested box inside a box, Audio quote rows clipped line 2, Stage `Rig` opened toward the bottom of the screen, `Browse clips` kept an empty 3D stick-figure preview box, Anim `(i)` opened a legacy hover card, the drag grip sat unevenly over `Blend`, and holding RMB in `Curves` left the ruler, plot background, and `#ball` ring opaque. *After:* all joined-stepper dropdowns open cleanly, 28 popup and context menus share Kara's padded `#0F1012` card styling (with `Add v` anchored directly to its button), `Outliner` is removed from `#tab` and `Customise`, Quick Search focuses cleanly and toggles `Console (F7)` properly, Asset Browser tiles and VPK thumbnails render on one flat `#17171A` card, Audio quote rows expand to 48 px with clean clipping, Stage `Rig` centers vertically like every other drawer, `Browse clips` trims to a compact 632x580 two-column window, Anim `(i)` opens Kara's visual Shortcuts & Anatomy modal across all three tabs, `#tab` uses a symmetric left-side 6-dot drag grip, and every Curves/Anim/Replay/Stage HUD color fades evenly on RMB hold.

### Deadlock Dolly v0.9.2-beta

**0.9.2-beta**

- **1:1 Kara Curves Tab & Speed Curve Editor.** *Before:* the in-game `Curves` tab diverged from Kara's ([@ux-kara](https://github.com/ux-kara)) redesign in toolbar layout, channel controls, easing bar, and Speed mode controls. *After:* `Curves` matches Kara's layout across `[Camera | Move | Face]`, 6-button transport, `1x` speed picker, `Normalize` and `Fit`, blue ruler, active `Cam A` chip, `Position` / `Rotation` / `Framing` / `Speed` groups with smooth RGB curves and hollow tangent handles, logarithmic Speed curve (`Reset to 1x`, `Add key`, trash), `#side` lane resizer, `#preview` zoom bar, and `[Camera n/N | < >]`, `Seek here`, `Ease [Linear | Easy ease | Step]`, undo/redo, `Pause after capture`, and `Play cinematic` footer.

- **1:1 Stage 3D View Ring (`#ball`) & Viewport Tool Strips.** *Before:* Stage mode's floating viewport widget and tool strips missed several icons, depth-sorted ring cues, and snap labels compared to Kara's prototype. *After:* `#vtools` (`Move`, `Rotate`, `Scale`, `All`) and `#vnav` (`Zoom`, `Pan`, `Camera`, `Grid`) render crisp 22x22 vector icons from Kara's paths inside 40 px pills, and `#ball` renders a depth-sorted front/back orbit ring with RGB axes, 6-face hover snapping, and an unclipped face label below the disc.

- **Customise Drawers Column, Full-Height Stage Drawers & 10-Drawer 1:1 Polish.** *Before:* `Customise` omitted per-drawer visibility toggles and truncated long labels, tall Stage drawers stopped early above the dimmed bottom bar, `FX` clipped its `Hidden` chip against `Reset`, and icons/copy drifted across `Scene`, `Weather`, `Rig`, `Look`, `Camera`, `Follow`, `Bone`, and `Campaths`. *After:* `Customise` adds the `Drawers` column with vector rail icons and live visibility toggles across Replay, Curves, and Anim (with stacked `Tab` + `Stage view` groups in Stage), Stage drawers expand to full viewport height over the dimmed dock, `FX` widens to Kara's 810 px dual-column symmetry (`360 + 50 + 360`), Replay `FOV` displays `90.00°`, `Anim` fixes `||` duration dragging and Hand/Bones/Padlock/Camera icons, and all 10 drawers align with Kara's layout and iconography.

- **Midtown Stage Startup Crash Mitigation & Clear Crash Diagnostics.** *Before:* launching Midtown Stage sent `changeteam 2` immediately after `citadel_destroy_all_npcs` with no settle delay, which could crash Deadlock (`0xC0000005`), and when Deadlock exited unexpectedly the desktop dialog only reported `"The console is disconnected"`. *After:* Midtown Stage waits a brief interruptible settle window with liveness checks between clearing NPCs and switching teams, and `_require_connection()` waits briefly for the exited game process so real crash exit codes are surfaced instead of a generic disconnect message.

### Deadlock Dolly v0.9.1-beta

**0.9.1-beta**

- **True Windows DPI Scaling, Exact Body Typography & Unified Overlay Hints.** *Before:* on 16:10 and hi-DPI screens (such as 2560x1600 at 150% Windows scaling) the overlay drew ~12% smaller than intended, drawer body copy shrank another 4–5% relative to headings, info icons mixed filled grey circles with outlines, and empty states appeared in three different styles. *After:* `rail_layout_scale` follows Windows display DPI while keeping rail margins inside the viewport, body fonts render at exact untruncated design sizes, every info button uses Kara's crisp outline `(i)`, and all empty states share the boxed `(i)` notice look.

- **1:1 Kara Anim Timeline, Tab-Filtered Customise & Collapsed Bar Dragging.** *Before:* Stage mode hid the `Replay` tab and `Outliner` pill, `Customise` always listed Replay parts on every tab, Anim rows were cramped in bold Oracle with mixed lock icons and clipped `0 s` camera chips, and collapsing the bar hid tools and blocked dragging to the screen edges behind sticky center-snap. *After:* `Replay | Curves | Anim` and `Outliner [N]` stay visible in both modes, `Customise` filters cleanly by active tab with live Anim and Curves part toggles, Anim uses ~36 px rows with Inter labels, aligned icons, outline padlocks, `#side` lane-height slider, bracket-clear ruler ticks, and unclipped `0 s` camera chips, and the collapsed bar keeps all tabs while dragging smoothly to every screen edge.

- **Live 3D Stage FX Browser Inside the FX Drawer.** *Before:* opening the Stage `FX` drawer showed a fake 2D placeholder illustration beside `Live FX filter`, and browsing real effects required a separate popup. *After:* the widened 810 px `FX` drawer pairs `Live FX filter` directly with the real 3D `Stage FX` particle catalog (hover for live in-world 3D particle previews and click to place at the playhead).

- **Flush Asset Browser Tiles & Real Hero Portraits in Audio Convos.** *Before:* Asset Browser prop/character cards rendered thumbnails inside a nested container box, and `Audio -> Convos` rows showed generic letter badges under a single-line summary. *After:* Asset Browser thumbnails sit flush edge-to-edge on their cards, and `Audio -> Convos` matches Kara's split header (`N conversations` / `Adds to Voice at playhead`) with flat 40 px rows and preloaded 22x22 Deadlock hero portraits across the full roster.

### Deadlock Dolly v0.9.0-beta

**0.9.0-beta**

- **Redesigned In-Game Overlay for Replay & Stage, designed by Kara ([@ux-kara](https://github.com/ux-kara)).** *Before:* the legacy in-game rail and timeline bars used static layouts, raw ImGui popups and jumping tooltips, and an empty avatar placeholder on the Replay player selector. *After:* the in-game overlay delivers a complete Replay and Stage redesign with spring-driven drawers and timeline transitions, `Customise` bar toggles, a styled Replay player picker loading 20x20 hero head portraits directly from Deadlock's VPK alongside player names, hero names, and K/D, and statically anchored hover tooltips that never jump or flash across the bottom Anim timeline.

- **Fast Replay-Only Pipeline & Seamless Live-Stream F9 (`Heroes UI`) Playback.** *Before:* entering `F9` dropped the Fast Replay stream and reloaded the raw `.dem`, returning required reloading back, and typing `demo_resume` in console inside `F9` stalled after roughly one second while `DollyReplayServer` remained paused; `Camera -> Fly` also kept a legacy Console-mode `Updates/s` dropdown. *After:* Replay mode runs exclusively on the live Fast Replay stream (removing the classic demo fallback and `Updates/s` control while raising the internal watchdog to 120 Hz); `F9` stays directly on the live stream with Valve's bottom scrubber hidden and all 12 top hero portraits interactive, keeps `P` play/pause and `,`/`.` seeking live inside `F9` without touching the game HUD, and auto-syncs Deadlock console `demo_resume` / `demo_pause` with `DollyReplayServer`.

- **Smooth Single-Frame Timeline Zoom, Preview Bar Sync & Curve Precision.** *Before:* scrolling or holding `Alt + Scroll` on the Replay timeline evaluated the updated start tick against the previous frame's span while preview-bar drags lagged a frame behind, making ruler timestamps, tick lines, and camera chips flash and jump left and right. *After:* timeline zoom, pan, and preview-bar drags update the active span synchronously (with `Alt` key ownership claimed during wheel zoom) before painting the ruler, camera chips, kills, and playhead so zooming stays locked smoothly to the cursor with zero flash or jitter.

Special shoutout and thank you to Kara ([@ux-kara](https://github.com/ux-kara)) for designing the entire 0.9.0-beta in-game Replay and Stage UI overhaul, motion system, customisable timeline, and desktop dialog polish!

### Deadlock Dolly v0.8.36-beta

**0.8.36-beta**

- **Fixed Unsecured Souls Bag, Carried Soul Urn & Child-Attachment Cutouts in Players Layer.** *Before:* exporting the isolated `Players` layer while a hero carried unsecured souls (`holding_gold_neutral.vpcf` -> `soul_container.vmdl`), the Soul Urn (`idol_carry.vpcf` -> `idol_urn.vmdl`), or a child scene-node attachment skipped the attached model while its depth still occluded the hero behind it, punching a circular transparent hole through the hero's back. *After:* `Players` capture traverses `CGameSceneNode.m_pParent` chains, inspects live player-attached `C_OP_RenderModels` particle models, promotes rigid particle `CMDL`s safely into the animatable scene path (including off-screen players resolved via `CGameEntitySystem` during warmup), and captures hanging soul bags, carried urns, and child attachments cleanly with zero cutout holes.

- **Searchable `Souls Bag (Unsecured)` & `Soul Urn (Carried)` Toggles on the FX Tab.** *Before:* unsecured souls bag and carried urn effects appeared on the live FX tab under raw internal paths (`Holding Gold Neutral`, `Idol Carry`), so searching `soul`, `bag`, or `urn` found nothing when trying to hide them. *After:* both Python and `DollyReplayServer` label them clearly as `Souls Bag (Unsecured)` and `Soul Urn (Carried)` under `Player` so editors can search and toggle them on or off live in Fast Replay and exports with clean transparency in both states.

- **Guarded Windows Stat Caches Against Coarse Mtime Ticks.** *Before:* rapid back-to-back file edits within a single coarse Windows filesystem mtime tick could return a stale cached entry from VPK or metadata stat caches. *After:* stat cache keys guard against coarse Windows mtime granularity so same-tick updates invalidate reliably.

### Deadlock Dolly v0.8.35-beta

**0.8.35-beta**

- **Synced Replay Scrubbing, Play & Clip In/Out Controls in Anim & Campaths.** *Before:* scrubbing or pressing `Play` / `Space` in the in-game `Anim` timeline moved the playhead and camera while leaving the match replay frozen, and adjusting Clip Start/End (`In`/`Out`) or timeline duration from `Anim` or `Campaths` was hidden or read-only. *After:* `Anim` syncs the game replay by default in Replay mode (streaming live at 30 Hz on Fast Replay while dragging, preserving `Cam A` lock during synced `Play` / `Space`, and seeking the replay back on loop wrap) with a bottom-gutter `Sync` toggle, live tick readout, right-click ruler menu for Clip In/Out, range export, and timeline length, and draggable `[` / `]` brackets on `Campaths`.

- **Fixed Bright White Hero Halos During Fast Replay Preview & Scrubbing.** *Before:* seeking or scrubbing while paused in Fast Replay left previously released burst particles stacked additively and re-created controlled hero shield/buff particles (such as Celeste and Billy) at frame 0, producing blinding white halos around characters that only disappeared after export warmup. *After:* `DollyReplayServer` tears down fading particles on every seek and fast-forwards re-created controlled particles past their frame-0 spawn burst so paused Fast Replay frames match exports cleanly.

- **Hardened Players & Multi-Layer Exports, In-Place Hideout Transitions & 7.5x Faster Matte Encoding.** *Before:* multi-layer matte exports could drift auto-exposure between black and white passes, finalize layered sidecars too early, ignore `take_range` or full resolution on Players passes, stall `player_pixels` conversion around ~7 FPS, and leave an active replay attached when transitioning in-place into `dl_hideout`. *After:* matte passes lock auto-exposure (`mat_tonemap_force_rate 0`), defer layered sidecar finalization until the final pass, honor full resolution and trimmed `take_range` on Players, use atomic status handshakes and a bit-exact `float16 -> sRGB` LUT (7.5x faster), and cleanly disconnect the active replay before entering `dl_hideout` Stage.

- **Faster Native Export Piping, EXR I/O, Replay Scanning & Runtime Hardening.** *Before:* FFmpeg piping, DX11 readback, EXR scanline writes/reads, VPK asset/provenance scans, thumbnail caching, and large `.dem` packet scans left avoidable overhead, and `RingView` / IPC teardown had edge-case races. *After:* native export adds a 16 MiB FFmpeg pipe buffer, single-`memcpy` readback fast path, bulk buffered EXR writes, and lock-free `video::current_state()` reads; Python accelerates `.dem` scanning (1.7x), VPK/provenance verification (2.6x), EXR reads, and thumbnail caching; and four new TLA+ models harden Fast Replay handoffs, Replay -> Stage transitions, multi-layer matte recovery, and Players capture ring cadence.

### Deadlock Dolly v0.8.34-beta

**0.8.34-beta**

- **Hardened Fast Replay Stream <-> Native F9 Transitions & Look Persistence.** *Before:* switching into Native F9 or returning to Fast Replay Stream reloaded the demo without re-applying session look settings (bringing back snow, outline glow, healthbars, auto-exposure drift, near-player fade, pop-in, or particles), dropped the followed hero and Panel ownership, could race a classic loop jump or leak `DollyReplayServer.exe` on error, and could collide on Windows shared-memory / named-pipe handles (`Local\DollyReplayRing_<pid>`) when switching rapidly while playing. *After:* active look ConVars re-assert automatically across Native F9 handoffs and Fast Stream returns, loop suspension spans the full reload/seek transaction, failures clean up unattached stream helpers without losing the `Return to Fast Stream` path, returning from the F8 rail keeps Panel mode open, followed hero intent carries into Native F9, and `load_replay` pauses before closing while `DollyReplayServer.exe` calls `CreateFileMappingW` directly and retries closing handles cleanly.

- **Protected F9 Input & Fast Stream POV Recording.** *Before:* pressing `F9` while the editor worker was busy or while recording was active could optimistically steal ownership into Game UI, queue a deferred double-toggle behind a reload, or release the camera mid-recording in Classic Replay and Stage modes; Player POV recording on Fast Stream with Game Follow also ignored `speed` and lock-step export pacing. *After:* both native C++ and Python block `F9` / Game UI while busy or recording across Fast Stream, Classic Replay, and Stage (with the rail button disabled), and `play_pov` syncs Fast Stream playback speed and lock-step export cleanly.

- **Fixed In-Place Replay -> Stage Camera Readiness & Journal Cleanup.** *Before:* transitioning in-place from Replay to Stage left a `Mode::Release` command in the native bridge that overrode `editor_stage_mode()`, causing Stage camera entry (`F8`/`F9`/`F10`) to time out waiting for a replay view, and left replay HUD/look journals unflushed while only re-applying no-snow. *After:* `Mode::Release` defers to `editor_stage_mode()` so Stage camera and weather are immediately ready after an in-place transition, replay-only journals flush cleanly before switching to Stage, and all active session look ConVars carry over.

### Deadlock Dolly v0.8.33-beta

**0.8.33-beta**

- **Fixed In-Game UI Lockup When Enabling God Rays & Wave 2 Controls.** *Before:* toggling `God rays` (or Focus Peaking, Zebras, Camera Rigs, Stage Constraints, Hero Take, Ragdoll Settle, Shader Curves, Cut Attach, Pose Library v2, or Replay Lift) returned `None` from the native action dispatcher so the event was never acknowledged, freezing all subsequent in-game UI controls for the rest of the session; God Rays and Viewfinder sliders also snapped back while dragging. *After:* every native action returns an explicit acknowledgement (`True`) so the in-game UI stays responsive after toggling God Rays or any Wave 2 / Stage control, God Rays and Viewfinder sliders track drags smoothly, `Reset Post-FX` clears God Rays too, and DX11 God Rays / Viewfinder passes reset shader and scissor state cleanly.

- **Fixed Desktop Asset Browser Prop Search & Favorite Toggle.** *Before:* typing in the desktop `Scene -> Objects and lights` Asset browser search box edited an unbound `StringVar` so props and characters never filtered, and clicking `☆ Favorite` raised `cannot access local variable 'row'`. *After:* the Asset browser search input shares the catalog query variable and filters immediately on typing, pasting, or clearing, and favoriting props works cleanly from both the tile star and the footer button.

- **Responsive Desktop UI Scaling, Dynamic Asset Browser Grid & Interface Scale Setting.** *Before:* maximizing or resizing Dolly on 1080p, 1440p, or ultrawide monitors kept panels capped at 613/930 px with dead space on the right and bottom, the Asset browser stayed capped at 5 columns and a fixed 400 px height, and there was no manual desktop scale setting or Win32 `WM_GETMINMAXINFO` floor for Windows tiling. *After:* panels and two-column layouts expand smoothly to fill larger and maximized windows, the Asset browser grows both horizontally and vertically to show more prop tiles on screen, a comfortable non-bypassable minimum size (`WM_GETMINMAXINFO`) keeps Windows Snap/Tiling clean without occlusion, and `Settings -> Interface Scale` adds `Auto (Windows DPI)` and `85%–200%` presets with one-click restart.

### Deadlock Dolly v0.8.32-beta

**0.8.32-beta**

- **Native Blender 5.3 Scene Exporter (`.blend`) & Procedural Hero Auto-Rig.** *Before:* Dolly only exported raw camera scripts (`.jsx`, `.usda`) and legacy `.crav` traces, with no direct way to open a lit Deadlock shot and rigged heroes inside Blender. *After:* `Export .blend` in both Stage and Replay modes slices Deadlock's map geometry to your camera frustum, reconstructs Source 2 materials, lightmaps, fog, and lighting for EEVEE 5.3 and Cycles, builds a procedural IK/FK control rig (Foot Roll, Finger Curl, Eye Look-At, IK/FK snap, and embedded Rig UI panel) on every exported hero, and removes the legacy `.crav` backend completely.

- **Live FX Previews & Anim Playback While Paused in Replay Mode.** *Before:* hovering effects in Browse FX, adjusting an FX cue menu, or playing/scrubbing the Anim timeline while a replay was paused showed nothing until the replay resumed. *After:* Dolly steps active preview and paused Anim FX particle handles on the game thread while a replay is paused so FX previews animate live in Replay mode just like Stage mode.

- **Replay Lift Map Entities & Seamless In-Place Stage Transition.** *Before:* lifting a replay span to Stage brought over heroes without nearby Guardians, Walkers, Patrons, Shrines, Troopers, or props, and transitioning in-place from Replay to Stage could fault on a still-armed replay camera or reset `sv_cheats`. *After:* `Lift Replay Span to Stage` captures nearby Guardians, Walkers, Patrons, Shrines, Troopers, and props around the camera and heroes (toggleable in the dialog), and switching into Stage in-place disarms the replay camera and restores `sv_cheats 1` cleanly.

- **Stage Character Curves, Clip Root-Motion Baking & Live FX Cue Previews.** *Before:* editing character motion curves in Stage required manual move keys instead of converting moving VPK clips, and tweaking FX cue offsets lacked an immediate cue-menu preview. *After:* the Curves editor exposes character Move tracks directly, `Bake movement to Move keys` converts clip root motion into editable curves in one Undo step, and opening an FX cue menu previews placement live in the viewport.

### Deadlock Dolly v0.8.31-beta

**0.8.31-beta**

- **True Hero Locomotion Speeds, Uniform Stride Timing & Seamless Animation Loops.** *Before:* Stage locomotion strips relied on uncalibrated raw stride measurements, causing large hero-to-hero run speed mismatches (such as Paige running over 3x faster than Rem), uneven first-step pauses on grounded cycles, slight cardinal drift, and visible loop pops when extending non-seamless clips on the timeline. *After:* cyclic grounded locomotion across all 44 playable heroes now calibrates directly to Deadlock's true in-game movement stats (`scripts/heroes.vdata_c`) for combat runs, out-of-combat sprints, crouch runs, walks, and dashes, with constant linear velocity, zero-drift cardinal snapping, flight-phase bridging, and smooth tail-to-frame-0 seam blending on extended loops.

- **Fixed Lift Replay Span to Stage, In-Game `Ctrl+S` Save & Unified `.dlypack` / `.dolly.json` Import.** *Before:* `Lift Replay Span to Stage` could hang or fail on Fast Replay sessions due to a resume method mismatch and synthetic tick offsets, in-game `Ctrl+S` on unsaved Replay shots could open its Save dialog hidden behind Deadlock, and importing a `.dolly.json` shot pack failed when `.dlypack` was expected. *After:* `Lift Replay Span to Stage` seeks cleanly, reads the post-seek logical tick, and runs capture off the GUI thread with tighter native timeouts; in-game `Ctrl+S` foregrounds the Save dialog with direct `.dlypack` saving, and `Import Shot Pack` seamlessly opens both `.dlypack` and `.dolly.json` files.

- **Fixed Fast Replay Warmup Cleanup & Crash Dump Capture.** *Before:* interrupted or closed Fast Replay warmup sessions could leave orphaned warmup processes, stale temporary directories, or missing diagnostics behind on disk. *After:* replay warmup tracks, terminates, and cleans up stale warmup state reliably on exit and restart with expanded crash-dump capture.

- **Steady Desktop Window Chrome, 144 Hz UI Animations & Reordered Export/Library Surfaces.** *Before:* switching desktop tabs auto-resized the outer window and could smear the top bar on resize, sidebar transitions ran at low tick rates, `RenderLock (.crav)` still cluttered Export screens, and secondary dialogs and library buttons had inconsistent styling. *After:* the desktop window keeps one steady height with non-smearing resize chrome and monitor-native high-refresh animations, `RenderLock (.crav)` is removed from both desktop and in-game Export screens with `Recording` and `Advanced` reordered cleanly, and library, embedded clip, and popout controls share consistent rounded buttons and framing.

### Deadlock Dolly v0.8.30-beta

**0.8.30-beta**

- **Fixed Stock Shadow VPK Repacking & Mid-Session Mod Discovery.** *Before:* while Deadlock was running through Dolly, `discover_mod_vpks()` read Dolly's own temporary `citadel_dolly_<id>/cvar_unlocker` overlay from `gameinfo.gi` and scanned `pak03_dir.vpk` back in as a custom mod, stripping `(Stock)` labels, tagging shadow heroes as `cvar_unlocker`, and invalidating `.mods_sig` mid-session; numeric multi-pack order (`pak02` vs `pak10`) and unpacked loose `.vmdl_c` skin overrides were also mishandled. *After:* Dolly's own `citadel_dolly_*` overlays are always excluded from mod discovery, VPK packs sort numerically (`pak02` before `pak10`), unpacked loose `.vmdl_c` character overrides are discovered and shadowed, and `launcher.py` scopes `pak03_dir.vpk` strictly to carried mod mounts with diagnostics in `session.json` and a contiguous `pak03` placeholder whenever `pak04_dir.vpk` is staged.

- **Automatic Stage Catalog Refresh on Mod & Vanilla Mode Changes.** *Before:* once loaded, the Stage model catalog stayed cached in memory until Dolly restarted, so toggling Vanilla Assets (`skip_game_mods`) or changing installed mods left stale modded badges and `(Stock)` shadow rows in the Library. *After:* `_ensure_vpk_catalog()` tracks the active mod fingerprint and Vanilla Assets setting and refreshes `vpk_models.idx` automatically whenever either changes.

### Deadlock Dolly v0.8.29-beta

**0.8.29-beta**

- **In-Game Return to Fast Stream Prompt & Timeline Pill After Native F9.** *Before:* opening Native F9 switched Dolly out of Fast Replay into classic `.dem` mode with no in-game indicator or return button, so returning to Dolly editing caused every subsequent Play Shot to reload the full replay from tick 0 unless you alt-tabbed to the desktop window. *After:* leaving Native F9 automatically shows a one-shot prompt above the in-game Replay timeline (`Return to Fast Stream` / `Stay`) with zero duplicate header buttons; clicking `Stay` dismisses the prompt into a compact top-right `Native F9` + `Fast Stream` fallback pill.

- **Dynamic `Camera -> Fly` Fast Stream Action & Zero-ABI Wire Sync.** *Before:* the `Camera -> Fly` drawer always showed `Open Native F9` even while already in classic F9 mode, and `DLYLITE1` did not carry classic F9 state into the overlay. *After:* `DLYLITE1` publishes classic F9 / Fast Stream return eligibility in its reserved flag bits (zero shared-memory ABI change), and `Camera -> Fly` flips cleanly to a primary `Return to Fast Stream` button while in classic F9 mode.

### Deadlock Dolly v0.8.28-beta

**0.8.28-beta**

- **Camera Collision Guard, Near Clip, 3D Spline Drag, Modifiers & Multi-Cam Attach Cuts.** *Before:* close-up cameras could clip through hero heads or map walls during flight and playback, spline nodes could only be nudged via numeric fields, and blended multi-cam cuts could not carry per-camera attach targets. *After:* `Camera -> Guides` adds a two-zone torso/head Collision Guard across Flight, Playback, and PiP, a single `Near clip override` slider, direct 3D viewport spline node dragging (`G`/`R`), non-destructive `Handheld` + `Horizon lock` modifiers, and role-bound Attach-Camera paths inside Multi-Cam Cuts (`DLYCUT02`).

- **Inline `Look -> Shaders` Curves, Depth-Occluded God Rays, Viewfinder & Crisp Weather Particles.** *Before:* ReShade uniform values could not be keyframed over a shot, Post-FX lacked volumetric sun shafts and viewfinder focus/clipping aids, and snow flakes showed dark mid-streak bands and hollow bokeh blur while rain darkened bright snow surfaces. *After:* an inline `Look -> Shaders` tab keyframes live ReShade uniforms with playhead-aware key diamonds, `Look -> Post-FX` adds export-safe God Rays alongside non-recorded Focus Peaking & Zebras, and snow/sand/rain shaders render sharp silhouettes with snow-albedo reflection damping.

- **Pose Library v2 & External `.bvh` / `.glb` Mocap Retargeter.** *Before:* saved poses applied full-body overrides with plain text lists and no hero tags, and external Mixamo or Rokoko motion capture could not be imported onto Stage heroes. *After:* Pose Library v2 adds hero tags, partial layer masks (`Full`, `Upper`, `Hands`, `Face`), and cached 96×96 viewport thumbnails, while the offline `.bvh` / `.glb` importer retargets Mixamo, Rokoko, Rigify, and VRM animations onto Deadlock hero skeletons with optional floor foot-lock IK.

- **Desktop `Tools` Tab, Parallel Replay Catalog, Render History & Headless CLI.** *Before:* workflow utilities cluttered the `File` menu, searching highlights across replays meant opening `.dem` files one by one, and batch rendering or recalling past export settings required manual setup. *After:* Dolly adds a segmented `Tools` tab (`Replay Catalog` | `Stage Workflows` | `Render History`) with a multi-core background SQLite `Moment Finder`, 20-take `Render History` with 1-click `Recall Settings`, a trimmed `File` menu, and a headless `--no-ui dolly-render` CLI.

#### Everything Added in v0.8.28-beta

##### Camera Guard, Clip, 3D Spline Editing & Multi-Cam Cuts
- **Two-Zone Camera Collision Guard:** keeps cameras out of map walls, floors, and hero geometry across Free-Camera WASD flight, Shot Playback, and Anim Camera Lock / PiP using separate torso and tight head capsules plus near-clip margin clearance.
- **Single Near Clip Override:** toggle `Near clip override` and dial `Near clip` cleanly inside `Camera -> Guides` for tight close-ups without exposing unnecessary far-clip clutter.
- **Direct 3D Spline Node Dragging (`G` / `R`):** grab and reposition authored camera path nodes directly in the 3D viewport with toggleable guard control.
- **Non-Destructive Camera Modifier Stack:** layer `Handheld` and `Horizon lock` mix sliders cleanly inside `Camera -> Guides` without altering underlying keyframes.
- **Attach-Camera Paths Inside Blended Multi-Cam Cuts (`DLYCUT02`):** bind per-camera role attach targets evaluated in world space before `CameraCut` blend easing and exported cleanly into `.camera-track.json`.

##### Look Shaders, Post-FX, Viewfinder & Weather Particle Fidelity
- **Inline `Look -> Shaders` Tab (ReShade Uniform Curves):** browse live auto-enumerated ReShade uniforms with clean catalog checkboxes, scrub flat slider curves, add/remove single keys with playhead-aware key diamonds (`◇` / `◆`), and step with `Prev key` / `Next key`.
- **Depth-Occluded Crepuscular God Rays:** fast half-resolution radial light shafts (`Intensity`, `Decay`, `Warmth`) driven by the verified depth SRV in `Look -> Post-FX`, compatible with fixed-step video export.
- **Live Focus Peaking & Zebra Viewfinder Overlay:** non-recorded DX11 post-overlay shader highlighting the active focus distance band and clipped highlights in the live viewfinder without polluting recorded frames.
- **Snow, Blizzard, Sandstorm & Rain-on-Snow Fidelity Fixes:** removed cosine mid-streak banding, always-on 18 px DoF halo/hollow bokeh circles, and High-quality snow graying; added a high-albedo snow-ground sheen damper so rain puddles stay glossy on dark asphalt without muddying white snow.

##### Pose Library v2 & External Mocap Retargeting
- **Hero Thumbnail & Partial-Mask Pose Library v2:** upgraded `poses.json` (format 2) with hero tags, partial layer masks (`Full`, `Upper`, `Hands`, `Face`), a `+ Save current pose` workflow, and 96×96 PNG viewport thumbnails cached per pose.
- **External `.bvh` / `.glb` / Mixamo Mocap Retargeter:** pure-stdlib skeletal importer mapping Mixamo, Rokoko, Rigify, and VRM joints onto Deadlock bone hashes with user JSON overrides, rest-pose quaternion delta transfer, and optional IK floor foot-lock pass straight onto the Stage Anim timeline.

##### Desktop `Tools` Tab, Replay Catalog, Render History & Headless CLI
- **Segmented Desktop `Tools` Tab & Trimmed `File` Menu:** consolidates non-file workflows into `Tools` (`Replay Catalog` | `Stage Workflows` | `Render History`) with structured table views, natural card spacing, and a clean 9-item `File` menu; moves `Check Native DOF support` and `Refresh 3D character previews` into `Settings -> Troubleshooting & Recovery`.
- **Cross-Demo Event Indexer & Moment Finder (SQLite `replay_catalog.db`):** indexes `.dem` replay folders in the background across parallel CPU workers with `Cancel Index`, SHA-256 deduplication, <1 ms unchanged-file fast-skip, live streaming results, and 1-click `Jump to Moment`.
- **Render Take History & 1-Click Recall Settings:** stores the last 20 recorded takes in `DemoWorkspace` JSON (codec, FPS, resolution, shutter, passes, and output path) with 1-click `Recall Settings` onto Export and `Reveal Folder`.
- **Headless `dolly-render` CLI:** `--no-ui` command-line subcommand validating shots and `queue.json` batches, emitting structured JSON-lines progress to stdout, and returning stable process exit codes.

### Deadlock Dolly v0.8.27-beta

**0.8.27-beta**

- **Fix Replay Follow Player & Center Player Name Scrubbing on Build 6913.** *Before:* clicking a player name in the center of the Replay timeline or seeking while following a player failed to move the camera to that hero because `FollowTarget` still pinned an older `client.dll` hash and unpaused timeline seeks could be dropped. *After:* `FollowTarget` matches the reviewed Deadlock build 6913 `client.dll` and `SeekReplayTick` runs while unpaused so clicking any player pill or scrubbing the timeline locks smoothly onto the selected hero.

- **Fix Character Voice Lines, Spoken Quotes, Kara Audio Library & Draggable Stage Audio Clips.** *Before:* `+ Library → Audio` showed `0%` spoken VO quotes, could drop the wrong characters' conversation turns due to a C++/Python index mismatch, swallowed clicks on row Play/`+` buttons and Anim bus Solo/Mute/Duck controls, and did not let you drag Voice/SFX clips on the Anim timeline or hear them play back in Stage without a separate Music file. *After:* Deadlock's VO localization suffixes are stripped to recover `94.6%` of spoken quotes (`Mokrill` merged into `Mo & Krill`), Conversation chains match 1-to-1 with Kara tokens/24 px controls and synchronized Hero filters, Voice/SFX timeline clips drag smoothly with Shift-snapping to close speech gaps, and Stage playback mixes Music, Voice, and SFX live with Solo, Mute, and Auto-Duck.

- **Clearer Steam Startup Launch & Diagnostics.** *Before:* launching Deadlock directly without Steam app environment variables could fail during client initialization (`Steam needs to be running`) and report a generic overlay or legacy-console fallback message on clean exit. *After:* Dolly sets `SteamAppId` / `SteamGameId` on direct launches and detects Steam client initialization failures during hideout startup with actionable Steam recovery steps.

### Deadlock Dolly v0.8.26-beta

**0.8.26-beta**

- **Stage Bone Camera & Inline Stage Bone Picker.** *Before:* Stage Mode had no in-game way to ride a placed hero's bone for a set camera segment, and picking arbitrary skeleton joints meant scrolling long dropdown lists. *After:* Unified Studio enables the `Bone` tool on the upper mini-bar (and Quick Search) with a two-column Kara drawer (Hero, `Eyes` / `Weapon` / `Pick bone...`, Duration span readout, `Lock vertical aim`, and 6-DoF offsets) that appends editable bone-following camera keyframes straight onto the Stage camera track, backed by a searchable inline Stage Bone Picker with live 3D joint highlighting.

- **Upgraded Replay-to-Stage Span Lift (`Open in Stage`, Camera Capture & Fast Replay Parity).** *Before:* lifting a replay span only saved a static camera snapshot, required closing and relaunching Stage manually, and did not drive Fast Replay stream sessions or preserve seasonal snow-off settings on transition. *After:* `Lift to Stage` samples moving F9/follow camera views or copies an existing Replay camera path, supports Fast Replay (no-scrub) sessions, displays a Kara loading and one-click `Open in Stage` modal that switches in-place across both Classic (no snow) and winter maps, and automatically targets the followed hero for `Selected` scope.

- **Complete In-Game Kara UI & Runtime Wiring for Camera Rigs, SDF Fog Volumes, Constraints, Live Hero Takes & Ragdoll Settle.** *Before:* the in-game Camera Rig drawer did not dispatch rig builds, Localized SDF Fog Volumes lacked Library/Outliner/Inspector controls and 3D wireframes, Stage Constraints (`DLYCON01`) had no native game-thread solver or inspector UI, and Live Hero Take / Ragdoll Settle had no in-game Rig controls. *After:* all five systems are wired end-to-end into Unified Studio and `DollyNative.dll` — including flush edge-to-edge Camera Rig controls, `+ Library → Lights` Fog Volumes with an Outliner `Fog` badge and full Kara Inspector, game-thread Constraints with row checkboxes and inline Weight keyframe diamonds, and Rig drawer controls for Live Hero Take recording and Ragdoll Pose Settle.

- **Fix Replay Timeline Auto-Follow & Center Player Name Clicks in Fast Replay.** *Before:* scrubbing the built-in Replay timeline in Fast Replay dropped automatic player follow, and clicking the center player name pill after a scrub could be ignored while unpaused or with special characters in player names. *After:* followed timeline scrubs route cleanly through `seek_replay_tick` so participant follow re-attaches after every seek, and clicking the center player name pill settles any active scrub, pauses automatically, and locks onto the selected hero reliably.

### Deadlock Dolly v0.8.25-beta

**0.8.25-beta**

- **Inline Match-ID Replay Fetcher & Animated Replay-to-Stage Span Lift.** *Before:* opening a replay from a match ID meant downloading and extracting `.dem.bz2` archives manually in a browser, and moving a replay fight onto Stage Mode meant rebuilding hero positions and poses by hand. *After:* Replay Home adds an inline `Match ID` + `Fetch` bar on the `Replay Library` header (with SHA-256 verification and read-only extraction), `Freeze Replay Moment to Stage` snapshots a single live beat, and `Lift Replay Span to Stage` (in-game Replay Export drawer and desktop File menu) captures multi-second animated hero Move + Pose bone strips straight into an editable Stage shot.

- **Physical Camera Rigs (In-Game & Desktop) & Full-Scene Stage USD Export.** *Before:* smooth orbits, crane sweeps, and rail tracks had to be hand-keyed frame by frame, and `.usda` export only carried the camera track. *After:* the in-game Camera drawer adds a collapsible `Camera rig` section (plus a simplified desktop dialog) for Rail, Crane, Orbit, and Tripod rigs that compile straight into standard camera keyframes, while `Export Stage USD` outputs complete pure-stdlib Z-up `.usda` scenes with `UsdGeomCamera`, `UsdLux` lights, VPK-annotated props, and `UsdSkel` character animation.

- **Particle 3D Hover Previews, Multi-CP FX (`DLYFX002`) & Localized Fog Volumes.** *Before:* browsing particles meant placing cues blindly, emitters only supported a single static CP1 radius, and fog affected the whole map uniformly. *After:* `Browse FX` spawns an isolated live 3D hover preview without polluting the timeline or undo stack, Stage FX cues support keyframable `CP0-CP3` control-point animation and target binding over additive `DLYFX002`, and localized box/sphere fog volumes add depth-tested DX11 SDF volumetric scattering behind a build-pinned native capability gate.

- **Keyframable Constraints (`DLYCON01`), Live Hero Take Recorder, Ragdoll Pose Settle & Classic Map Reliability.** *Before:* handing props between heroes, blocking locomotion paths, or settling fallen poses had to be keyed manually, and checking `Classic map (no snow)` without cached maps could miss the `Full map` download prompt or lose snow-off ConVars after replay reloads. *After:* Dolly adds cycle-guarded keyframable bone/object constraints with zero-pop 1-Click Prop Hand-Off and Bake-to-Keys (`DLYCON01` + Stage Collab CRDT), a live Play-Hero take recorder with RDP path decimation, a deterministic ragdoll pose settler, and automatic Pre-winter maps setup on check with post-replay snow-off ConVar re-application.

### Deadlock Dolly v0.8.24-beta

**0.8.24-beta**

- **In-Game & Desktop VPK Voice, Conversation & SFX Studio with Multi-Bus Audio.** *Before:* adding hero dialogue, banter, or ability SFX to a Stage shot meant manually extracting VPK files outside Dolly and mixing them into a single audio track with no ducking or separate stems. *After:* `+ Library → Audio` (and the desktop Voice & Sound Studio) indexes Deadlock's stock VPK voicelines, abilities, weapons, and official offline VO scripts with Character › Partner › Convo browsing and spoken-quote search, while the Anim timeline adds auto-collapsing **Music**, **Voice**, **SFX**, and **Face** lanes with unified smooth waveforms, Solo/Mute controls, FFmpeg sidechain auto-ducking, and separate stem export.

- **Opt-In Rhubarb Phoneme Lip-Sync & 6-DoF Webcam Head/Spine Tracking.** *Before:* audio lip-sync relied on simple amplitude jaw motion, and webcam face capture did not drive head roll, 6-DoF head translation, or spine lean. *After:* Face Capture adds an opt-in local MIT Rhubarb phoneme lip-sync backend with optional transcript guidance alongside 6-DoF head roll/XYZ tracking, spine lean, and a live webcam preview.

- **Portable `.dlypack` Shot Bundler, Tokenized Output Paths & Categorized Saves.** *Before:* sharing a Stage shot with custom audio or assets meant zipping files by hand, exports used fixed output names, and timing sidecars were written by default beside rendered clips. *After:* Dolly adds one-click `.dlypack` shot export/import with SHA-256 verification, allowlisted output path templates (`{demo}`, `{match}`, `{shot}`, `{hero}`, `{tick}`, `{pass}`, `{res}`, `{fps}`, `{date}`, `{take}`), categorized shot saves, and opt-in export timing sidecars (off by default).

- **Debounced Shadow-Light Move Refresh.** *Before:* dragging shadow-casting lights in Stage Mode could repeatedly trigger heavy shadow refreshes on every mouse frame. *After:* shadow-light move refreshes debounce smoothly during drags and run decal-shadow sanity checks so lighting adjustments stay responsive.

### Deadlock Dolly v0.8.23-beta

**0.8.23-beta**

- **Support for Deadlock build 6913 (Dec 11 2026 hotfix).** *Before:* launching Replay or Stage mode after Deadlock's build 6913 update stopped with an unsupported game build message because `client.dll` and `engine2.dll` changed. *After:* Dolly updates its client and engine profiles, replay-stream and movie-audio tables, runtime contracts, gameplay-effects filter, particle table, Scene Builder light/shadow pins, and stock provenance for build 6913 (live-verified on build 6913 Stage Midtown) while preserving support for earlier reviewed builds.

- **Fix SSL certificate verification failures in Updater and Steam QR downloads (`CERTIFICATE_VERIFY_FAILED`).** *Before:* on Windows PCs whose local certificate store had not lazily cached newer Sectigo or Let's Encrypt root certificates, **Check for updates**, **Sign in with Steam QR** (pre-winter map DepotDownloader fetch), and other built-in HTTPS downloads failed with `unable to get local issuer certificate`. *After:* Dolly ships the Mozilla CA root bundle (`certifi`) alongside the Windows certificate store with `VERIFY_X509_TRUSTED_FIRST` across the updater, Steam QR helper fetch, build definitions, Source2Viewer, webcam face add-on, and Stage Collab connections so strict TLS verification succeeds reliably on clean Windows systems.

### Deadlock Dolly v0.8.22-beta

**0.8.22-beta**

- **Support for Deadlock build 6912 (Dec 11 2026 hotfix).** *Before:* launching Replay or Stage mode after Deadlock's build 6912 update stopped with an unsupported game build message because `client.dll`, `engine2.dll`, and `server.dll` changed. *After:* Dolly updates its client and engine profiles, replay-stream and movie-audio tables, runtime contracts, gameplay-effects filter, particle table, Scene Builder light/shadow pins, cvar unlocker (`server.dll`), and stock provenance for build 6912 (live-verified on build 6912 Stage Midtown) while preserving support for earlier reviewed builds.

- **Fix intermittent hideout startup crash (`WinError 10054`).** *Before:* running `cvar_unhide` during hideout startup walked ConVar indices past the end of `tier0.dll`'s `CCvar` linked list; whenever the trailing slot held `0xffffffff` instead of zero, Deadlock crashed with an access violation and dropped the console connection (`[WinError 10054]`). *After:* Dolly's `ICvar` adapter bounds-checks `GetConVarData` against the reviewed `CCvar` list layout, skips freed slots cleanly, and rejects non-pointer sentinels so hideout startup completes reliably.

- **Direct VPK stand-idle poses & rig attachment fixes.** *Before:* built-in stand-idle pose presets could drift from current Deadlock hero animations, and `baba`'s offhand prop attached to `hand_R` instead of the nearest hand. *After:* all 56 hero and NPC stand-idle presets are sampled directly from Deadlock's `pak01_dir.vpk` animations, `baba`'s offhand attachment resolves cleanly to `hand_L`, and face expressions use consistent default eye ranges with VPK-audited jaw limits.

### Deadlock Dolly v0.8.21-beta

**0.8.21-beta**

- **Support for Deadlock build 6911 (Dec 11 2026 hotfix).** *Before:* launching Replay or Stage mode after Deadlock's build 6911 update stopped with an unsupported game build message because `client.dll` and `server.dll` changed. *After:* Dolly updates its client profile, runtime contracts, gameplay-effects filter, particle table, Scene Builder light/shadow pins, cvar unlocker (`server.dll`), and stock provenance for build 6911 (live-verified on build 6911 Stage Midtown) while preserving support for earlier reviewed builds.

- **Non-destructive Posed | Bind toggle & animator-only Root bone.** *Before:* switching a character to Bind replaced or hid how the base rig worked, and moving an entire posed character inside Quick Pose without shifting its placed object or clashing with game clips had no dedicated rig root. *After:* the Rig header now switches cleanly between **Posed** and **Bind** (previewing the rest rig without clearing clips, pose edits, IK, expressions, or cloth), and Quick Pose adds an animator-only **Root** bone (X/Y/Z up to ±2048 u, Pitch/Yaw/Roll ±180°, keyframeable on the Anim timeline and untouched by game clips).

- **Limb IK & Pin feet reliability.** *Before:* playing a leg-driving clip silently fought or ignored pinned feet, toggling `Pin feet` could leave a stale UI state for a second or split into two Undo steps, and rapid unpinning blasted redundant bone-bake events. *After:* playing leg-driving clips cleanly own the legs and disable conflicting leg IK controls/diamonds with clear hints until paused or stopped, target quantization eliminates the 1-second UI round-trip hold, untouched unpins skip no-op bone bakes, and every `Pin feet` or `Off` click records as a single Undo step.

- **Camera-Preview PiP zoom restore & viewport control fixes.** *Before:* scrolling to zoom inside the Camera-Preview PiP could briefly flash culled map geometry on the main screen, Alt+Tabbing could break free-camera scroll/movement controls, Play Shot stayed in game control instead of returning to Dolly UI, and placing objects through open non-Library panels could miss collision. *After:* PiP drag and crisp bursts hold the frozen main frame across two confirmed main-camera frames so Source 2 occlusion/PVS flushes cleanly, Alt+Tab cleanly recovers camera scroll and WASD input, holding `Shift + Scroll` during right-mouse viewport fly performs Dolly Zoom, Play Shot returns directly to the Dolly panel when done, placement collision works past non-Library panels, and the Classic map tooltip is tightened to a single line.

### Deadlock Dolly v0.8.20-beta

**0.8.20-beta**

- **Interactive Camera-Preview PiP Monitor.** *Before:* adjusting a shot's framing, lighting, or scene layout from another viewpoint meant jumping back and forth between the main camera and your shot keys to check how the final frame looked. *After:* a floating, draggable, resizable Kara camera-preview window (from the Studio toolbar monitor button, command palette, or Camera drawer) live-previews the cut-assembled Master Shot, any camera track (`Cam A`–`Cam H`), or any saved key with full Weather, Post-FX, aspect matte, and framing guides — supporting Smart Live updates with zero main-viewport flicker, one-click Jump/Swap, and direct right-mouse aim plus scroll-wheel FOV reframing inside the preview with single-step Undo.

- **Instant Weather Startup, Specialized Shaders & Color-Guided Anti-Halo.** *Before:* turning on Weather for the first time in a session could stall while compiling HLSL shaders at runtime, switch presets with visible hitches, and leave soft bright halos where heroes stood in front of dense fog or snow. *After:* all weather shaders precompile at build time into LZ4-compressed DXBC permutations embedded directly in `DollyNative.dll` (zero runtime shader compiles), map-grid and gust-noise prep run asynchronously with a persistent disk cache for ~1.8 s first-frame weather startup and hitch-free preset switching, and color-guided silhouette refinement sharpens hero edges against fog and sky.

- **Boundless Right-Mouse Viewport & PiP Camera Look.** *Before:* orbiting or flying the camera with right-mouse drag hit the edge of the monitor and stopped turning before completing a full rotation. *After:* holding right-mouse in the main viewport or inside the Camera-Preview PiP captures raw mouse deltas for unlimited 360°+ turning while hiding and parking the cursor at the click anchor, then cleanly restoring and unclipping it on release or `Escape`.

### Deadlock Dolly v0.8.19-beta

**0.8.19-beta**

- **Support for Deadlock build 6909 (Dec 10 2026 hotfix).** *Before:* launching Replay or Stage mode after Deadlock's build 6909 update stopped with an unsupported game build message because `client.dll` and `server.dll` changed. *After:* Dolly updates its client profile, runtime contracts, gameplay-effects filter, particle table, Scene Builder light/shadow pins, cvar unlocker (`server.dll`), and stock provenance for build 6909 (live-verified on build 6909 Stage Midtown) while preserving support for earlier reviewed builds.

- **Classic map (no snow) launch option for Replay and Stage.** *Before:* in-progress edits and renders on the winter update had no built-in way to turn off seasonal snow or recover the pre-winter map look without manually running console commands or editing game files. *After:* Launch Setup adds a **Classic map (no snow)** toggle that immediately disables falling snow and snow footsteps (`r_citadel_snow 0`, `citadel_snow_footstep_material_enable 0`) and swaps the winter skybox back to classic dusk inside Dolly's session-only overlay (restored cleanly on exit), plus an optional one-time **Full map** cache of pre-winter build 6899 `dl_midtown.vpk` and `dl_hideout.vpk` (via Steam QR sign-in with pinned DepotDownloader) that hardlinks cleanly on Deadlock's own drive without modifying your Steam install.

- **Renamed the primary sidebar tab to Home.** *Before:* the first navigation tab in the desktop UI was labeled **Replay** even though it houses both Replay and Stage launch setups. *After:* the sidebar tab is now **Home** with a matching outline house icon, and the page title switches cleanly between **Replay & Shots** and **Stage & Shots**.

### Deadlock Dolly v0.8.18-beta

**0.8.18-beta**

- **Refreshed Panorama UI override pack for Deadlock build 6905.** *Before:* launching Replay or Stage mode in Native camera mode on Deadlock build 6905 stopped with `"Deadlock's shader loading UI could not be verified ... Changed stock resource: panorama/layout/hud_hideout.vxml_c, panorama/styles/hud_hideout.vcss_c"` because build 6905 added the holiday `Xmas2026ProgressToast` snippet and styles to `hud_hideout`. *After:* Dolly's Panorama `hud_hideout.xml` override preserves build 6905's stock layout with the new snippet, ships a recompiled `pak02_dir.vpk` pinned to build 6905's stock Panorama hashes, and Replay and Stage launch normally on build 6905.

- **Stock Panorama UI check in `tools/check_game_update.py`.** *Before:* `tools/check_game_update.py` audited DLL profiles, cvar unlocker pins, and native feature pins, but did not check `STOCK_UI_SHA256` or `pak02_dir.vpk` against Deadlock's installed `pak01_dir.vpk`. *After:* `tools/check_game_update.py` verifies the stock Panorama UI hashes and bundled `pak02_dir.vpk` on every game-update audit and reports stock UI drift as a release blocker.

### Deadlock Dolly v0.8.17-beta

**0.8.17-beta**

- **Support for Deadlock build 6905 (Dec 10 2026 seasonal snow update).** *Before:* opening a replay or stage after the build 6905 Deadlock update stopped with an unsupported game build message and disabled Fast Replay Stream, movie audio, gameplay effects filtering, particles, and Scene Builder light normalization, drop shadows, bodygroups, and face morphs. *After:* Dolly launches, seeks via Fast Replay Stream, follows heroes, runs Scene Builder with morphs, bodygroups, and drop shadows, and exports color, depth, EXR, audio, and player layers on build 6905.

- **Updated cvar unlocker and stock editing config for build 6905.** *Before:* the previous cvar unlocker rejected build 6905's updated `server.dll`, and the bundled editing `gameinfo.gi` and video-default provenance predated build 6905. *After:* Dolly ships an updated cvar unlocker matched to build 6905's `server.dll` and unchanged `tier0.dll`, plus updated `gameinfo.gi` and stock provenance while preserving support for earlier reviewed builds.

### Deadlock Dolly v0.8.16-beta

**0.8.16-beta**

- **Native DX11 Post-FX Grading Suite & Live Particle/Ability Effects Filter.** *Before:* shots had no in-engine color grade or lens finishing, and replay particles and ability effects could only be shown or hidden all at once with `r_drawparticles`. *After:* a native DX11 Post-FX suite adds a `.cube` Color LUT, film halation, anamorphic flare, fisheye/Panini lens warp, film grain and vignette per shot, and the Live FX filter lists the effects showing around the current tick so individual particles and abilities can be hidden or soloed live in Replay and Stage, saved with the shot and honored by exports.

- **Smooth Blended Camera Cuts, Keyframed Speed Curves & Shutter-Angle Motion Blur.** *Before:* multi-camera cuts always switched hard, a shot played at one constant speed, and fixed-step exports captured a single sharp frame per output frame. *After:* each cut can blend in from the outgoing camera with Linear, Smooth, Ease in or Ease out timing, a keyframed speed curve ramps shot time between 0.05x and 4x (with export estimates that follow it), and fixed-step exports can accumulate 4x-32x sub-frames at a 90°, 180° or 360° shutter angle for natural motion blur.

- **In-Game In/Out Replay Loop Region & Per-Demo Sidecar Workspace.** *Before:* repeating a moment meant seeking back by hand, and bookmarks and range choices did not follow a replay between sessions. *After:* In and Out marks loop a replay region seamlessly on the Fast Replay Stream and classic playback, can be exported as a range, and each demo keeps its loop, bookmarks and last position in a per-demo workspace with an offer to resume where you left off.

- **Camera Shake Shot Fix, Official Hero Library Names & Framing/Navigation Polish.** *Before:* a shot with camera shake keyframes could time out when selecting saved cameras or playing it, the Library and attach labels showed internal hero codenames such as `astro` or `priest`, the viewport cursor stayed visible during right-mouse fly, and framing guides stopped at 9:16. *After:* keyed-shake shots select, step and play normally, heroes appear under their official names across the Library, attach panel and outliner while codename searches still match, the cursor hides during right-mouse fly, and framing guides add `4:3` and `1:1 Square` mattes.

### Deadlock Dolly v0.8.15-beta

**0.8.15-beta**

- **Seamless Native F9 Handoff, Replay Duration Fix & Function-Key Recovery.** *Before:* clicking Deadlock's native F9 timeline while attached to the Fast Replay Stream jumped into the synthetic stub duration (`5477:19`) and froze playback, changing `Replay duration` in-game stayed visually stuck on `10 seconds`, and function keys (`F7`–`F10`) could stop responding after input transitions until `Backspace` was pressed. *After:* pressing `F9` (`Heroes / game UI`) on a live stream automatically hands off to the real `.dem` at the exact current tick and pause state (preserving `.dolly.json` sidecar bookmarks and notes) with a **Return to Fast Stream** button in Replay Controls, `Replay duration` republishes immediately across both UIs, and `F7`–`F10` input state self-heals across focus and menu transitions.

- **Streamlined Export UI (Creator F9/POV Flow, Unified Stage Card & Desktop Bento) + Clean World & Sky Passes.** *Before:* Export lacked a direct in-game toggle for recording Deadlock's normal F9/POV view, Stage mode split Export across two tabs with disabled Replay-only RenderLock rows, the desktop Export tab stacked eight vertical cards with Recording at the bottom, and World passes baked Lens Rain and ReShade with no isolated Sky pass. *After:* Replay Export offers `Camera path | F9 / POV clip` pills, Stage Export uses one unified two-column card with progressive pass sub-options (`EXR sequence`, `Clean World plate`) and a collapsible `Camera & audio files` disclosure, desktop Export uses a two-column Bento grid keeping Recording above the fold, and `Clean World plate` plus `Sky layer` isolate clean plates and skyboxes.

- **Exposure Pin & Auto-Exposure Lock, Live Dolly Zoom ("Vertigo") & Social 9:16 Safe-Zone Masks.** *Before:* Deadlock's auto-exposure drifted during camera pans, Vertigo zoom required manual counter-keyframing, framing guides lacked vertical-video HUD overlays, and Alt-drag sliders could overshoot or drop modifier state. *After:* `Look -> Scene & FX` adds **Lock auto-exposure** and a journaled **Exposure pin** EV slider, `Camera -> Fly` adds a live **Dolly Zoom (Vertigo)** fly toggle and subject-distance slider, `Camera -> Guides` adds TikTok, Reels, and YouTube Shorts 9:16 safe-zone overlays, and Alt-drag slider bounds and modifier handling are hardened.

- **Refined Weather Particles, Per-Demo Sidecar Workspaces & Inline Replay Controls.** *Before:* DX11 weather precipitation lacked soft organic snow, fine wind-whipped sand grit, and distinct rain/ash/ember shaping, replay bookmarks and notes were transient, and Replay Controls sat detached from the Replay File row. *After:* DX11 weather renders soft feathered snow with close-only bokeh, fine wind-blown sand grit, crisp rain, and sharp ash/embers; per-demo `.dolly.json` sidecars persist bookmarks and notes atomically beside each `.dem`; and the redesigned Replay Controls panel sits inline on the Replay File row.

### Deadlock Dolly v0.8.14-beta

**0.8.14-beta**

- **Default Live Replay Stream Engine (Instant Seeks, Scrubbing, Loops & Entity Filters).** *Before:* jumping to a replay tick used Source 2's `demo_gototick`, taking several seconds per seek, resetting spectator camera state, and offering no live loop regions or entity visibility toggles. *After:* Native Replay mode opens replays through Dolly's local `DollyReplayServer` shared-memory stream by default (falling back automatically to classic `playdemo` on Console mode or unreviewed game builds), delivering ~25–50 ms seeks with preserved freecam/follow state, live timeline scrubbing, AG2 pose and networked SFX/particle rebasing, lock-step export pacing, and a **Replay Controls** window for loop regions, tick stepping, and hiding troopers, neutrals, or soul orbs.

- **Eliminated 1-Tick Backward Player Jump / Stutter in Replay Playback & Exports.** *Before:* during demo playback and fixed-step exports at non-integer multiples of 64 Hz (such as 120 FPS, 60 FPS, 30 FPS, or slow-motion), `engine2.dll`'s `ApplyClockDrift` slammed the client clock backwards by 1 tick every 8–15 frames, causing heroes and interpolated entities to pop backwards for one frame and leap forward on the next (and shifting phase across multi-pass exports). *After:* `DollyNative` installs an optional dynamic guard on `ApplyClockDrift` that suppresses only spurious 1-tick demo backsteps during active playback while delegating seeks, pauses, and real drift untouched.

- **Complete Native Pin Audit in `check_game_update.py` & Players Layer ProRes 4444 Hint.** *Before:* `tools/check_game_update.py` did not verify per-build native feature pins such as `engine.replay_stream`, `ApplyClockDrift`, `bridge_win.cpp` audio/engine hashes, `native_effects_win.hpp`, `native_gameplay_effects_win.hpp`, or `meshsystem.dll` face morphs, and users double-clicking `players.mov` in Windows Media Player hit an unexplained `ap4h` codec error. *After:* `check_game_update.py` audits all native compatibility pin surfaces as release blockers, and the Players layer tooltip and completion log note that `players.mov` is Apple ProRes 4444 (`ap4h`) with alpha for After Effects, Premiere Pro, DaVinci Resolve, Blender, or VLC.

### Deadlock Dolly v0.8.13-beta

**0.8.13-beta**

- **Stage Collab Paused-Viewer Stage FX Fix, Mutual-Follow Cycle Guard & LAN Passcode Hardening.** *Before:* selecting or adding a Stage FX particle while paused in Stage Collab caused followers mirroring the paused timeline to immediately spawn and loop that particle (and unfocused viewers stopped syncing timeline play/pause transitions), two peers following each other simultaneously could lock into a mutual follow cycle, and LAN room passcodes hashed with fast SHA-256. *After:* `set_anim_scrub` keeps Stage FX inactive whenever a mirrored peer is paused while keeping poses and camera scrubbed (and ticks timeline mirroring even while the game window is unfocused), `CollabSession` rejects and breaks mutual follow cycles deterministically, and LAN room passcode authentication uses `hashlib.scrypt` with constant-time comparison.

- **Background Mod-Manager Coexistence Marker for Temporary `gameinfo.gi`.** *Before:* external mod managers inspecting `citadel/gameinfo.gi` while Dolly was launching had no marker distinguishing Dolly's temporary mounted file from a permanent user edit. *After:* Dolly prepends `// EXCLUSIVE_MOD_GAMEINFO: DOLLY` on line 1 of its temporary mounted `gameinfo.gi` while preserving strict SHA-256 verification and exact byte-for-byte original restoration.

- **Linux / Proton Compatibility, Quiet Discord IPC Logging & Proton Guide.** *Before:* scroll-edge fade popups could glitch or steal focus under Wine/Proton, running without a local Discord client spammed repeated tracebacks in logs, and Linux/Proton setup steps were not documented in the user guide. *After:* scroll-edge fade popups automatically disable under Wine/Proton, unavailable Discord IPC logs once cleanly without repeated tracebacks, and `docs/USER_GUIDE.md` adds a Linux/Proton setup section.

### Deadlock Dolly v0.8.12-beta

**0.8.12-beta**

- **Live Stage Mode Multi-User Collab (Cloudflare Relay & LAN Rooms).** *Before:* Stage Mode scenes could only be authored solo on one PC, with no shared room sync, collaborator presence, or read-only workshop hosting. *After:* open `Collab` from the Unified Studio tool strip (or `Stage -> Stage Collab…` on the desktop) to host or join up to 8-person Stage rooms over the hosted Cloudflare Workers relay (`DOLLY-XXXXXX` codes, optional passcode, Windows ISRG Root X2 TLS) or direct LAN WebSocket; placed props, characters, rig poses, lights, weather, sky, and fog sync live via an HLC LWW-CRDT with soft drag locks, per-peer UID lanes, 3D collaborator camera frustums and name pills, `Jump to` / `Summon all`, and host-controlled `Editor` / `Viewer` / `Workshop` permissions.

- **Native 144 FPS True Follow, Per-Player Timelines & Cinematography Sync.** *Before:* following another camera over throttled console teleports jittered, sharing a single timeline meant collaborators overwrote each other's animation and shot cuts, and watching a director's timeline could wrap playheads past 15 s or leave camera Look-At, Rack Focus, and Shake out of sync. *After:* `DLYPER01` ABI 2 drives native frame-rate exponential Follow damping directly in the DX11 runtime (with live director FOV, click-through `Following you` glass pills hiding follower frustums, clean-view / Guides-off mirroring, and zero redundant follower presence echo); each player owns an isolated `tl:<peer>:*` Anim timeline, shot camera set, cuts, and `CinemaSettings` (Look-At, Rack Focus, Shake) that mirror live during True Follow (including camera-only / empty timeline duration & loop settings) and transfer via `Copy to mine` or host `Push timeline to room`.

- **Auto Steam Display Names, Inline Collab Settings & Read-Only Viewer Guards.** *Before:* Collab required manual name entry, had no in-game or desktop settings controls for display name, default passcode, or True Follow timeline mirroring, and read-only Viewers could still trigger upward-drawer or Whisper playback controls. *After:* Dolly auto-detects your Steam `PersonaName` from local Steam config (with live in-room rename and `Use Steam name` toggle), wires inline Collab Settings in both the Kara modal and desktop Collab window (display name, default passcode, `Mirror followed timeline`, and copyable room codes), and enforces strict Viewer read-only and True Follow mirror guards across every Stage, Weather, Look, Export, Cinema, and Whisper control.

- **Midtown Stage Mode Startup Silence & Live-Playtest Outliner / Inspector Fixes.** *Before:* launching Stage Mode on Midtown could exceed Source 2's 512-byte console command buffer and leave Patrons (`Hidden King` / `Archmother`), early crates, and soul-capture chimes active; Hero Outliner rows skipped visibility/rig toggles, light flag edits >= 512 rejected, Inspector `X` failed to deselect props, and background errors could block the native editor. *After:* Stage Mode startup batches economy/NPC silence commands safely under 180 bytes with early crate suppression and a post-spawn NPC sweep, Hero Outliner toggles and high-bit light flags apply reliably, clicking Inspector `X` deselects cleanly, and non-blocking error notices + `collab_command` priority keep the in-game editor responsive.

### Deadlock Dolly v0.8.11-beta

**0.8.11-beta**

- **Compact Unified Studio Upward Drawers & Dead Legacy UI Removal.** *Before:* opening `Weather`, `Look`, `Camera`, or `Export` in Unified Studio covered up to 70% of the viewport with tall accordions, colour pickers dropped over the bottom dock, and an unused pre-Kara classic overlay still lived in the native DLL. *After:* Studio upward drawers use fixed-height Kara handle-bar sub-tabs (`Conditions | Sky & Fog | Ground & Lens` for Weather, `Depth of Field | Scene & FX` for Look, `Shot | Guides | Fly` for Camera, `Capture | Camera & Layers` for Export) capped cleanly in the lower viewport with zero default scroll, inspector-safe side-mounted HSV colour popups, `Stop / restore` / `Console` / `Finish recording` preserved via Quick Search and the tool strip, and ~7,500 lines of unused pre-Kara UI removed (−100 KB native DLL).

- **Camera-Mounted Lights, Pilot Light Mode, Clear Indoors Fog, Sky Tint & Coupled Sun-to-Sky Rotation.** *Before:* lights could not mount to the camera or be flown directly from their own lens, fog bled into roofed interiors, swapped skies had no colour tint, and matching a directional sun to a rotated sky meant dialing both yaw sliders separately. *After:* lights add `Attach to camera` (converting cleanly between world and camera-local space in one Undo step), `Pilot light` viewport mode, and `Natural falloff`; `Weather -> Sky & Fog` adds `Clear indoors` roof-masked fog, an HSV `Tint` swatch for swapped skies, and `Align sky to sun` + `Lock sun to sky` coupled rotation.

- **No Pop-In Visibility Pack, Faster Replay Seeks & Pre-Roll Warmup.** *Before:* distant props and heroes could pop out at long camera ranges, stuck particle effects lingered between takes, and replay seeks could take multiple slow passes or start cold without particle and cloth warmup. *After:* `Look -> Scene & FX` adds `No pop-in (draw distance)` and `Clear stuck effects`, replay seeks use faster `10x` pre-show playback with tighter settle polling and a `Retry seek` action, and shots gain a saved `Pre-roll (s)` warmup setting (`format v23`).

- **DX11 VRAM & Teardown Hardening, Job-Object Subprocesses, Transactional Undo & Signed Windows CI.** *Before:* idle weather render targets stayed allocated in VRAM, swapchain teardown or lens-rain passes could hit a DX11 resource hazard, orphaned FFmpeg/encoder helpers could outlive a crash, and multi-object drags or multi-keyframe scrubs could split into dozens of undo steps. *After:* weather GPU targets reclaim automatically after 120 idle frames while preserving CPU state, DX11 swapchain release and RTV/SRV transitions are hardened, helper processes attach to Windows Job Objects (`KILL_ON_JOB_CLOSE`), multi-object transforms and continuous multi-keyframe drags merge into single Undo transactions, and Windows release binaries are authenticode-signed in CI via Azure Artifact Signing.

### Deadlock Dolly v0.8.10-beta

**0.8.10-beta**

- **Desktop Tab-Switch Disappearance & Blank-Card Fix (`WM_SETREDRAW`).** *Before:* switching sidebar tabs (such as `Look`, `Camera`, `Scene`, or `Export`) sent `WM_SETREDRAW(FALSE)` to the top-level window, clearing `WS_VISIBLE` so DWM dropped layered card surfaces (showing blank `| |` cards) and Tk marked the window `withdrawn` during resize/layout — leaving Dolly invisible in Task Manager's Background Processes. *After:* tab switches no longer toggle `WM_SETREDRAW` on the top-level HWND, refresh retained card sheets cleanly after switching, and are verified directly in `bundle_self_test` across `Export`, `Camera`, and `Look`.

- **Frameless Startup Surface Refresh & Modal Prompt Focus Hardening.** *Before:* initial startup chrome activation could skip repainting retained `WS_EX_LAYERED` child sheets (e.g. under GPU overlays), DWM could short-circuit `255 -> 255` alpha refreshes, and startup modal prompts (such as post-crash `gameinfo.gi` recovery) could hold `grab_set()` behind a frameless or minimized owner. *After:* `WindowChrome.finish()` schedules an immediate startup refresh and watches `<FocusIn>`, `refresh_retained_surface()` nudges `254 -> 255` to force a DWM surface recommit, and modal dialogs restore minimized frameless owners, raise themselves above the main window, and repaint retained surfaces on close.

### Deadlock Dolly v0.8.9-beta

**0.8.9-beta**

- **Hotfix: Native Replay & Stage Startup Crash (`_editor_anim_wave_sequence`).** *Before:* launching a replay or stage session in `0.8.8-beta` failed during startup with `'NativeBridge' object has no attribute '_editor_anim_wave_sequence'` when publishing the high-resolution waveform block. *After:* `NativeBridge` initializes `_editor_anim_wave_sequence` alongside all other seqlocked wire counters so replay and stage sessions start cleanly.

- **Defensive Wire Block Publication & End-to-End Waveform Bridge Coverage.** *Before:* `_publish_block` raised `AttributeError` if any optional wire sequence counter was uninitialized, and waveform tests only verified raw `DLYWAV01` packet packing without exercising `NativeBridge.configure_anim_audio`. *After:* `_publish_block` safely defaults missing sequence counters to `0`, and the test suite verifies full `NativeBridge.configure_anim_audio` publication of both `DLYAUD01` and `DLYWAV01` into the shared mapping.

### Deadlock Dolly v0.8.8-beta

**0.8.8-beta**

- **Desktop Window Recovery, File Menu Dialogs & Direct `.json` Shot Opening.** *Before:* opening `File -> Open shot / scene…` or importing Anim audio could strip the taskbar icon, leave the desktop window blank (showing only card side lines) or hiding on click, and opening a saved `.json` shot directly with `DollyApp.exe` exited with an unrecognized-argument error. *After:* modal `File` menu actions defer cleanly until the popup menu releases, minimized frameless windows finish restoring before native dialogs open and recommit their layered card sheets on map/activation, and `DollyApp.exe` opens a saved `.json` shot passed directly on the command line or via "Open with".

- **Full 48 kHz Stereo Anim Audio & High-Resolution Studio Waveform.** *Before:* Anim timeline audio decoded at 16 kHz speech mono and rendered a 256-bin blocky bar waveform when zoomed in. *After:* compressed audio decodes at 48 kHz 16-bit stereo (and WAV files keep native stereo/rate) with stereo `waveOut` playback, backed by a 2,048-bin Peak + RMS `DLYWAV01` wire page rendering a smooth, gapless mirrored waveform with a cobalt played rim and center axis hairline.

- **Auto-Collapsing Marker Strip & Draggable Downward Marker Pins.** *Before:* timeline markers overlapped ruler timestamps and collided with the top loop-range drag strip (showing the 4-way loop cursor), with right-click immediately deleting them. *After:* markers sit in a dedicated 12 px strip above the ruler that auto-collapses to 0 px when no markers exist, draw as gold downward pins with auto-elided labels and hover/drag hairlines (always taking priority over the loop bar, with no hover tooltips), left-click jumps, drag retimes, and right-click opens a `Jump / Rename… / Delete` menu.

- **Balanced Anim Toolbar, Refined Camera & Cut Cards & Kara-Textured Controls Card.** *Before:* the Anim toolbar's right side was cramped with `(i)` sitting 6 px from the edge, the Camera lane drew pitch black, expanded Cut Cards had top/bottom corner line artifacts and noisy global `FOV`/`DOF`/`Shake` badges, and the `(i)` Controls popup was a plain flat dark box. *After:* toolbar spacing is rebalanced with symmetric 17 px left/right margins, the Camera lane uses a slimmer 16 px differentiated warm-slate tone, expanded Cut Cards show clean inset camera stripes with only thumbnail, name, and time range, and the `(i)` help card uses Kara's embedded atmospheric backdrop and compass watermark with grouped translucent sub-cards and beveled keycaps.

### Deadlock Dolly v0.8.7-beta

**0.8.7-beta**

- **Anim Timeline Audio Track, Beat Sync, Expandable Cuts (`Shift+C`) & Face Cap Trigger.** *Before:* animating to music or dialogue meant scrubbing blind with no waveform, beat grid, or markers, camera cuts stayed collapsed to thin strips, and Face Capture could only be opened from the desktop menu. *After:* the Anim dock adds a compact `M ▾` audio menu (keeping `+0 px` extra height at rest with ruler beat pins and marker flags), `M` drops markers, `Shift+M` opens a 36 px waveform drawer and 18 px Face activity bar with synced playback and optional MP4 audio muxing, `Shift+C` (or `Cam ▾ -> Expanded cuts`) expands cuts in place into 42 px cards with captured camera thumbnails, and the Rig Face drawer adds a live `Face Cap` button.

- **Audio-Driven Lip-Sync & Asymmetric L/R Face Capture.** *Before:* Face Capture required a live iPhone or webcam stream, blended left and right face morphs symmetrically, and overwrote existing body poses when re-recording a take. *After:* an `Audio File` tab generates mouth shapes and natural blinks directly from voice clips (including `"Use timeline"` with negative-offset support), Face Capture adds asymmetric left/right FACS24 deltas (`face_lr`), a 3-2-1 countdown, `Sync with Anim playback`, and body/cloth-preserving range replacement.

- **Cross-Hero Weapon / Prop Equipping & Surface Snapping Polish.** *Before:* equipping another hero's weapon or attaching a placed prop to a character took manual parenting, and ground/surface snapping could leave stale sky hits or hide objects mid-drop. *After:* characters gain a searchable `Give prop / weapon...` popup (including standalone VPK weapons) with one-click `Give to [nearest hero] · Hand R / Hand L / Head`, plus `Left Alt` surface/ground feedback and `Drop to ground` (`End` / `Shift+D`).

- **MP4 Encoder, In-Game Stop Cinematic & Window / Layer Export Fixes.** *Before:* stale `ffmpeg_path` settings or missing FFmpeg on 300/600 FPS takes fell back to Media Foundation and failed with `"MP4 encoder could not start"`, clicking `Play cinematic` disabled the button with no in-game Stop control, raw file pickers or `-topmost` toggles could strip the frameless window's taskbar icon or leave it unclickable, and closing Deadlock during a multi-pass Players/Effects export left queued layer passes firing a startup error. *After:* FFmpeg falls back cleanly from saved path to bundled FFmpeg and system `PATH`, Media Foundation uses a 5-step hardware-to-software H.264 fallback ladder and rejects unsupported 300/600 FPS takes up front with an actionable message, `Play cinematic` turns into an enabled `Stop cinematic` button while playing, all file dialogs and frameless window styles preserve taskbar/input recovery, and game exit cleanly cancels remaining queued layer passes.

### Deadlock Dolly v0.8.6-beta

**0.8.6-beta**

- **Reliable Stage Character Model Streaming (Fixes Missing / Invisible Heroes).** *Before:* placing characters in unmodded Stage mode could stall on a frame-rate-dependent timeout and leave heroes spawning as empty space even though props loaded normally. *After:* character resource streaming uses a wall-clock 15 s deadline with a post-manifest grace window, automatic non-blocking retries, and clear slot diagnostics so heroes load reliably.

- **Live Face Capture Studio (iPhone Live Link Face & Optional Webcam MediaPipe).** *Before:* facial animation had to be keyed manually slider-by-slider with no live performance capture. *After:* open `File -> Face Capture…` for a Kara-styled Face Capture window that auto-detects both Unreal Live Link Face binary UDP (default port `11111`) and OSC streams from an iPhone — or an optional one-click MediaPipe webcam add-on — with One-Euro smoothing, neutral calibration, live channel meters, direct hero streaming, RDP-decimated Anim Pose keyframe recording, and guaranteed socket/camera teardown on close.

- **Anim Timeline Loop Bar Polish & Batch Keyframe / Curve Editor Upgrades.** *Before:* the Anim loop bar sat as a thick solid blue bar above the ruler, multi-key easing and timing edits had to be changed one key at a time, and pasted keys could not target another object. *After:* the loop range renders as clean `[` `]` brackets at rest (revealing a subtle drag handle on hover), multi-select menus add single-undo batch easing (`Smooth` / `Linear` / `Step`), `Timing` tools (`Reverse`, `Space evenly`, `Scale 0.5x–2.0x`), and `Delete N keys`, `Ctrl+Shift+V` pastes onto the selected object, `F9` / `Shift+F9` / `Ctrl+Shift+F9` work in both Anim and Curves, and `,` / `.` step between stops.

- **One-Click 3D Character Preview Refresh & Automated DPI Layout Guards.** *Before:* refreshing 3D standing character previews after changing or removing skin mods required clearing the thumbnail cache folder manually. *After:* `File -> Refresh 3D character previews` clears only character tiles (preserving props, lights, and 2D portraits) and queues a clean live re-render, backed by automated DPI/layout regression checks across 720p–2160p.

### Deadlock Dolly v0.8.5-beta

**0.8.5-beta**

- **Unified Studio In-Game Workspace, Quick Search, In-Game Settings & Rebindable Scene Builder Keys.** *Before:* Scene Builder and the Rig panel lived in separate left-edge slide-outs with no unified outliner, quick search, persistent viewport gizmo settings, or custom Scene Builder keybinds. *After:* Unified Studio docks a collapsible Library shelf, hierarchical Scene Outliner, contextual right-edge Object/Rig inspector, embedded Clip Browser, top tool strip, collapsible Whisper Bar (`T`), Quick Search (`K`), persistent In-Game Settings (`Ctrl+,`) for gizmo/bone sizing and optional 3D Shape Rigs, and full Controls rebinding for Scene Builder hotkeys.

- **3D Character Picker Thumbnails, Full-Roster Cloth Physics & Upgraded Scene Builder Controls.** *Before:* character browser tiles used flat portraits that hid custom VPK skin mods, cloth simulation could leave stuck pins across heroes, Shape Rigs detached during clips or missed clicks, and multi-object editing lacked shared pivot controls. *After:* Library tiles render textured 3D standing previews (showing modded skins) while Anim timeline rows keep crisp 2D hero portraits; cloth physics sweeps the full hero roster cleanly; Shape Rigs track live bones with proportional sizing; and multi-select transforms, drag-to-parent outliner hierarchies, inline renaming, and streamlined Rig Appearance work smoothly.

- **Kara & Deadlock Typography Polish, Readable Informationals & Timeline Refinement.** *Before:* Studio toolbar pills and timeline group headers used plain Inter with corner bleed, `(i)` dots drifted left of their stems, tooltips and the Anim help card lacked visual hierarchy, timeline context menus highlighted full grey rows, and gutter pills/dividers sat unevenly. *After:* Studio toolbar pills and timeline group headers use Deadlock's Oracle Medium typography with underline active tabs, two-tone timecode, pixel-snapped `(i)` icons, bordered tooltips and keycap-chip help cards, clean text-highlight context menus, stroked expand/collapse chevrons, flush-aligned gutter pills, and symmetrical lane dividers.

- **Desktop & Session Reliability Fixes.** *Before:* cancelling a Save Shot dialog could leave the desktop window unclickable or buried behind other windows, switching desktop tabs flickered, desktop Scene cards carried dead bottom whitespace, and the embedded Clip Browser could close unexpectedly during flight, playback, or Alt-Tab. *After:* file dialogs safely restore window focus and input on cancel, tab switches repaint atomically without flicker, desktop Scene cards hug their content with a contextual `Selected object` card, and the embedded Clip Browser stays open across flight, playback, and Alt-Tab.

### Deadlock Dolly v0.8.4-beta

**0.8.4-beta**

- **Support for Deadlock build 6899 (Dec 6 2026 update).** *Before:* opening a replay or stage after the build 6899 Deadlock update stopped with an unsupported game build message and disabled Scene Builder light normalization, drop shadows, and face morphs. *After:* Dolly launches, follows heroes, runs Scene Builder with morphs and drop shadows, and exports color, depth, EXR, and player layers on build 6899.

- **Updated cvar unlocker for build 6899.** *Before:* the previous cvar unlocker rejected build 6899's updated `server.dll` at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6899 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.8.3-beta

**0.8.3-beta**

- **Replay shots with Camera Shake or Look-At now start cleanly.** *Before:* starting replay playback or export with Camera Shake (such as Walk at higher intensity) or Look-At active failed right after effect settling with "The native camera did not match the settled shot start", because the startup check compared the shaken or aimed native view against the raw keyframe pose. *After:* the settled-start check applies the shot's Camera Shake and accounts for Look-At aiming, so shots start smoothly while still rejecting genuine camera drift.

- **Reliable 32-tick replay rate detection when packet indexing falls back.** *Before:* if a replay file's packet index could not be read (such as demos with a zero-tick file header), Dolly's fallback to `demo_info` never ran when `demo_goto` already reported the filename, leaving 32-tick replays on the default 64 ticks/second clock and playing/exporting camera paths at double speed. *After:* packet indexing accepts zero-tick file headers, `Check camera support` queries `demo_info` whenever the index cannot supply a rate, and the detected rate persists across replay reloads.

### Deadlock Dolly v0.8.2-beta

**0.8.2-beta**

- **Volumetric Smoke & Vapor Plumes + Expanded Scene Lighting.** *Before:* atmospheric fog only covered the whole map globally and lights lacked volumetric fog, ortho outer cone, and easy in-place prop swapping. *After:* place up to 16 GPU volumetric smoke/steam/vapor plumes that work even with Weather off, dial volumetric fog and ortho outer cone on Scene lights, swap any placed prop's model without losing its transform or keyframes, rename multi-cam tracks, offset camera Look At targets, and aim hero eye/head Look At toward any object or world point.

- **NLE-Style Replay & Campaths Dock, Collapsible Weather Drawer & Smooth Bone Picker.** *Before:* the Replay and Campaths timelines used a basic thin slider bar, the Weather drawer stacked all sections open with forced scrolling, empty-plot drags in the Curve Editor could hijack Bezier handle grabs, Bone Picker could fail to publish or snap harshly during smoothing, and switching between Stage and Replay silently carried over placed objects. *After:* Replay and Campaths feature an Anim-style NLE ruler (`mm:ss · tick` and seconds), clean vertical kill/death markers with plain-English hover tooltips, blue vertical playhead needle, and mini-map zoom/scroll bar; Weather groups Wind, Precipitation, Ground and haze, Sky and fog, and Lens into a compact left-stacked accordion; Curve Editor handles grab cleanly; Bone Picker publishes reliably with 2-stage gimbal smoothing that tracks without floating away; desktop popups paint dark titlebars immediately and focus on launch; and switching between Stage, Replay, maps, or `.dem` files offers Save & start fresh / Start fresh / Keep scene.

- **Root-Motion Clip Controls, Selected-Bone `G` / `R` Posing & Timeline Right-Click FX.** *Before:* unchecking "In place" in the Rig drawer or Browse Clips did not update active timeline strips, characters with root motion walked away from their gizmo, `G` and `R` viewport transforms paused while the Rig drawer was open, and right-clicking a clip offered no general FX browser or track creation. *After:* Rig and Browse Clips controls edit the active strip live, selection markers/gizmos/`F` focus follow walking characters, `+ Chain` inserts at the playhead in gaps, strip menus add speed controls and a `Seamless` badge, right-clicking clips or clip lanes adds FX and extra FX tracks below the character, and `G`/`R` modal bone and IK transforms work even with the Rig drawer open.

- **Quieter Live Stages, Vanilla Launch Toggle & Crash Diagnostics.** *Before:* Stage mode in Midtown or Hideout could still emit passive souls, pickups, and announcer/hero voicelines, troubleshooting broken map/addon mods required uninstalling them manually, and `engine2.dll` resource-manifest crashes showed a generic error. *After:* Stage mode silences background souls, pickups, midboss timers, and voice chatter cleanly, Launch Setup adds a one-click **Skip game mods (vanilla assets)** toggle, `engine2.dll` read-at-`0x158` crashes show a targeted troubleshooting hint, 32-tick replays warn upfront, and bundled FFmpeg selection gives clear feedback.

### Deadlock Dolly v0.8.0-beta

**0.8.0-beta**

- **Live Scene Builder & Stage Mode without a replay.** *Before:* creating Deadlock cinematics required opening a recorded `.dem` replay and working strictly with whatever happened in that match. *After:* launch directly into live Midtown or Hideout stages, spawn and place any hero, prop, or dynamic light from the VPK catalog with 3D gizmos and Blender-style `G` / `R` / `S` viewport transforms, and direct custom shots from scratch.

- **Full Hero Rigging, Posing, IK, Expressions, Cloth & VPK Clip Chaining.** *Before:* heroes could not be posed, animated, or customized beyond replay playback. *After:* pose any hero with FK bone controls, Limb IK with foot pinning, Quick Poses, Hand presets, Face expression sliders, bodygroup toggles, live secondary cloth physics, and a searchable VPK animation clip browser with live 3D hover preview and automatic crossfade chaining.

- **NLE Animation Timeline, Multi-Camera Cuts & After Effects-Style Curve Editor.** *Before:* only a single replay camera path could be keyframed, with basic value curves and no animation tracks. *After:* sequence clips, poses, moves, light keyframes, Stage FX cues, and reusable multi-camera cut strips on a multi-track NLE timeline with `Ctrl+C`/`V`/`D` clipboard, `Trails` / `Ghosts` / `Bones` overlays, and a fullscreen-expandable (`Shift+` `` ` ``) 2D Bezier Curve Editor for Camera, Move, and Face channels.

- **Cinema Cameras, Real-Time Atmosphere, Lens Rain & Faster Playback.** *Before:* shots lacked built-in camera rigging tools, live atmosphere/lens effects, and seamless stage playback. *After:* use Framing Guides, Look At tracking, rack-focus DOF targets, procedural Camera Shake, real-time fog/atmosphere and GPU Lens Rain, Stage SFX audio export, zero-skip Stage looping playback with `Space`, faster Replay seek settle, and ReShade `Home` key isolation.

### Deadlock Dolly v0.7.77-beta

**0.7.77-beta**

- **Support for Deadlock build 6897 (Dec 4 2026 update).** *Before:* opening a replay after the build 6897 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6897.

- **Updated cvar unlocker for build 6897.** *Before:* the previous cvar unlocker rejected build 6897's updated server and Tier0 binaries at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6897 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.76-beta

**0.7.76-beta**

- **Support for Deadlock build 6895 (Dec 1 2026 update).** *Before:* opening a replay after the build 6895 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6895.

- **Updated cvar unlocker for build 6895.** *Before:* the previous cvar unlocker rejected build 6895's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6895 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.75-beta

**0.7.75-beta**

- **Support for Deadlock build 6894 (Dec 1 2026 update).** *Before:* opening a replay after the build 6894 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6894.

- **Updated cvar unlocker for build 6894.** *Before:* the previous cvar unlocker rejected build 6894's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6894 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.74-beta

**0.7.74-beta**

- **Support for Deadlock build 6891 (Nov 30 2026 update).** *Before:* opening a replay after the build 6891 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6891.

- **Updated cvar unlocker for build 6891.** *Before:* the previous cvar unlocker rejected build 6891's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6891 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.73-beta

**0.7.73-beta**

- **Support for Deadlock build 6890 (Nov 30 2026 update).** *Before:* opening a replay after the build 6890 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6890.

- **Updated cvar unlocker for build 6890.** *Before:* the previous cvar unlocker rejected build 6890's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6890 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.72-beta

**0.7.72-beta**

- **Support for Deadlock build 6889 (Nov 29 2026 update).** *Before:* opening a replay after the build 6889 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6889.

- **Updated cvar unlocker for build 6889.** *Before:* the previous cvar unlocker rejected build 6889's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6889 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.71-beta

**0.7.71-beta**

- **Locally compiled launcher bootloader, trimmed runtime modules, and clearer antivirus update guidance.** *Before:* `Dolly.exe` and `DollyApp.exe` used PyInstaller's stock prebuilt bootloader, bundled unused stdlib/packaging modules, and showed a raw `[Errno 22] Invalid argument` error when Windows Security blocked an executable during self-update. *After:* Windows builds use a locally compiled MSVC bootloader with `--noupx`, exclude unused stdlib/packaging modules, and explain how to recover when antivirus blocks an update file.

- **Updated `github.com/klauspost/compress` to v1.18.7 in `DollyReplayTracks.exe` (CVE-2026-63209).** *Before:* the replay-tracks helper pulled in `klauspost/compress` v1.18.6 indirectly through `s2replay` (flagged by Dependabot alert #2, though the vulnerable S2 dictionary encoder path was not called). *After:* `DollyReplayTracks.exe` is built against v1.18.7 with updated module checksums and third-party notices.

### Deadlock Dolly v0.7.70-beta

**0.7.70-beta**

- **Support for Deadlock build 6883 (Nov 28 2026 update).** *Before:* opening a replay after the build 6883 Deadlock update stopped with an unsupported game build message and the 6882 cvar unlocker rejected the updated server binary. *After:* Dolly supports build 6883 with a reviewed client profile and an updated cvar unlocker (`v0.5.2-dolly-build-6883`) while keeping support for earlier reviewed builds.

- **Fixed Native DOF and Citadel DOF on Deadlock builds 6866–6883.** *Before:* applying Native DOF or Citadel DOF in Native camera mode failed immediately with a setting unavailable/clamped error after build 6866 moved `tier0.dll`'s cvar setter address, and rain-density seek relief was silently skipped. *After:* Dolly binds Season-2 cvar types directly from the reviewed game profile so Native DOF, Citadel DOF, and seek relief work across builds 6866–6883.

- **Clearer DOF fault diagnostics and retail shader logging.** *Before:* native DOF faults collapsed every cvar failure into one generic message, dropped the fault error on follow-up frames, and logged missing retail `slang.dll` as a warning right before the error. *After:* native faults name the exact setting and reason, preserve the fault snapshot in exported diagnostics, and log missing retail shader compilers at info level as expected behavior.

### Deadlock Dolly v0.7.69-beta

**0.7.69-beta**

- **Support for Deadlock build 6882 (Nov 27 2026 update).** *Before:* opening a replay after the build 6882 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6882.

- **Updated cvar unlocker for build 6882.** *Before:* the previous cvar unlocker rejected build 6882's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6882 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.68-beta

**0.7.68-beta**

- **Support for Deadlock build 6880 (Nov 27 2026 update).** *Before:* opening a replay after the build 6880 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6880.

- **Updated cvar unlocker for build 6880.** *Before:* the previous cvar unlocker rejected build 6880's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6880 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.67-beta

**0.7.67-beta**

- **Support for Deadlock build 6877 (Nov 27 2026 update).** *Before:* opening a replay after the build 6877 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6877.

- **Updated cvar unlocker for build 6877.** *Before:* the previous cvar unlocker rejected build 6877's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6877 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.66-beta

**0.7.66-beta**

- **Restored the cleaner 0.7.63-beta falling rain and removed ground splash rings.** *Before:* 0.7.64-beta made falling rain overly dense and bright, and stamped repeating circular splash droplets across wet surfaces. *After:* falling rain returns to the natural, unobtrusive 0.7.63-beta look and ground splash rings are removed, while keeping wet-ground sheen, puddles and puddle ripples.

- **Video exports respect the shot's Standard or High weather quality.** *Before:* fixed-step video exports always forced High weather quality even when the shot was set to Standard. *After:* exports follow the shot's chosen Standard or High weather quality while keeping full-resolution raymarching.

### Deadlock Dolly v0.7.64-beta

**0.7.64-beta**

- **Support for Deadlock build 6875 (Nov 26 2026 update).** *Before:* opening a replay after the build 6875 Deadlock update stopped with an unsupported game build message and rejected the server binary at startup. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6875 with an updated cvar unlocker.

- **Denser, better-lit rain with splashes, puddles, ripples and wet ground, plus finer blowing sand.** *Before:* rain read thinly over dry streets without splashes or puddles, and sandstorms looked like soft drifting dots rather than wind-driven grains. *After:* rain adds wet-ground sheen, puddles, splash rings and ripples alongside denser, better-lit streaks, and sandstorms render finer blowing sand grains.

- **Per-shot Standard and High weather quality switch.** *Before:* weather always rendered at one fixed detail level with no way to choose higher preview detail per shot. *After:* both the in-game Scene drawer and the desktop Scene page include a Standard/High weather quality switch saved per shot, while video exports always render at High quality.

- **Solomon's chess pieces leave tracks in snow, sand and ash.** *Before:* only heroes left trails in ground cover while Solomon's sliding chess pieces glided across snow, sand and ash without leaving a mark. *After:* when Hero tracks is enabled, Solomon's chess pieces carve clean, narrow drag tracks across snow, sand and ash, stop marking while airborne, and vanish whenever Hero tracks is turned off.

### Deadlock Dolly v0.7.63-beta

**0.7.63-beta**

- **Support for Deadlock build 6873 (Nov 26 2026 updates).** *Before:* opening a replay after the November 26 Deadlock updates stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6873 (and build 6872).

- **Updated cvar unlocker for build 6873.** *Before:* the previous cvar unlocker rejected build 6873's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6873 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.62-beta

**0.7.62-beta**

- **Seeking to the start of a replay no longer crashes Deadlock.** *Before:* dragging Dolly's replay timeline to the left edge or stepping back past the start sent `demo_gototick 0`, which triggers a Deadlock engine access violation when reconstructing full packet 1. *After:* Dolly clamps replay seeks to tick 1 — the first recorded packet in Deadlock replays — so scrubbing, stepping, rewinding, and tick-0 shots never send `demo_gototick 0`.

- **In-game Replay timeline starts at tick 1.** *Before:* the in-game Replay scrubber allowed dragging down to tick 0. *After:* the Replay scrubber starts at tick 1 so dragging to the beginning of a match lands cleanly on the first seekable tick.

### Deadlock Dolly v0.7.61-beta

**0.7.61-beta**

- **Support for Deadlock build 6871.** *Before:* opening a replay after the November 26 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6871.

- **Session-only Debug view dropdown in Look.** *Before:* switching to albedo, normals, roughness, wireframe, visibility grid or particle overlays meant entering console commands by hand and resetting them yourself. *After:* pick a **Debug view** on the desktop **Look** page or in the in-game **Look** drawer to inspect views cleanly for the current session; it is never saved to your shots or preferences. Visibility grid and Particle overlays make the game and exports very slow, so Dolly pauses them while seeking and turns them back on once the shot is in position.

### Deadlock Dolly v0.7.60-beta

**0.7.60-beta**

- **Your replay speed stays where you set it.** *Before:* after playing a camera path, seeking or finishing a recording, the replay went back to 1x and you had to set your speed again. *After:* Dolly keeps the speed you chose through playback, seeks and recordings, and only returns the game to 1x when the session closes.

- **Zooming a held shot no longer changes the previous camera.** *Before:* keeping the camera still for a holding shot, moving the replay on and zooming in for the next camera also changed the previous camera's zoom. *After:* that zoom only goes into the next camera you capture; zooming while you're on a saved camera's moment still edits that camera.

- **Clearer in-game status messages.** *Before:* some in-game status lines ended in a question mark, such as "Letting replay effects settle before the shot?". *After:* they end with a period or three dots as intended.

### Deadlock Dolly v0.7.59-beta

**0.7.59-beta**

- **Older Dolly versions read your preferences again.** *Before:* after using 0.7.58, opening an older copy of Dolly showed "Unsupported Dolly settings version: 12" and started with default shortcuts. *After:* Dolly saves your preferences in a format every version can read.

- **Your 0.7.58 preferences carry over.** *Before:* 0.7.58 kept the replay list's sort inside your preferences file. *After:* the first time 0.7.59 opens, your shortcuts, folders and other settings are kept as they are, and the replay list still remembers its sort.

### Deadlock Dolly v0.7.58-beta

**0.7.58-beta**

- **New Track camera curve.** *Before:* Smooth and Spline could swing the camera wide or make it loop when two cameras were close together but far apart in time. *After:* pick **Track** under **Interpolation** for a smooth rail through your cameras that never loops or goes backwards; camera timing only changes the speed along it. Every camera is still reached at its time. Smooth stays the default, and existing shots play exactly as before.

- **Fixed-step exports with game audio work again.** *Before:* exporting with game audio on the latest Deadlock update stopped with "This Dolly native build does not support fixed-step audio". *After:* fixed-step exports record the game audio in sync again.

- **Escape opens Deadlock's menu from the camera.** *Before:* once the editor was hidden, Escape did nothing, so leaving the game meant switching to the game UI first. *After:* press **Escape** while flying the camera to open Deadlock's own menu; press **Escape** again or click **Resume** to go straight back to the same camera.

- **The replay library remembers its sort.** *Before:* the replay list went back to sorting by name every time Dolly opened. *After:* it starts with the newest replays first and keeps whichever sort you choose.

### Deadlock Dolly v0.7.57-beta

**0.7.57-beta**

- **Snow, sand and ash settle on the map.** *Before:* the Scene tab's snow, sand and ash covered the ground as a thin, even layer. *After:* the cover is thick and shaped by the map: it banks up smoothly against walls and into corners, fills steps, builds into drifts over a shot and creeps in under shelter from the upwind side. Rain storms leave puddles with reflections.

- **Heroes leave tracks.** *Before:* heroes walked over snow, sand and ash without marking it. *After:* turn on **Hero tracks** under **Scene → Coating**: heroes cut tracks into the cover that fill back in over time. The tracks fade out when a hero jumps and pick up again where they land. There is no record step: Dolly reads the hero paths from the replay in the background when you open it, so tracks show anywhere in the replay, even on parts you have not played.

- **Kick-up behind running heroes.** *Before:* nothing rose from the ground when heroes ran through snow or sand. *After:* a soft, low cloud trails behind running heroes, including from a camera following them.

- **Snow lands on heroes and troopers.** *Before:* characters stood on top of the cover. *After:* they stand in it and catch the falling snow, sand or ash, with no pale ring around them.

- **Finer falling snow, sand and ash.** *Before:* falling particles were similar-sized streaks. *After:* most are fine specks, with fewer big flakes or grains, closer to real snowfall and blowing sand.

- **Smoother weather.** *Before:* the first Play with weather could stall while shaders compiled, and close-ups were costly. *After:* shaders compile in the background, and close-ups cost about a third less at 1440p and above. Blizzard is still demanding, so expect a lower frame rate on slower PCs; frame-accurate exports render at full quality.

### Deadlock Dolly v0.7.56-beta

**0.7.56-beta**

- **Works with the November 24 Deadlock update.** *Before:* after the November 24 Deadlock update, Dolly refused to start a replay because the new game build had not been reviewed. *After:* Dolly supports the new build again, including the native camera, Follow, gameplay effects, particles, Players exports and recorded game audio.

- **Updated cvar unlocker for the new game build.** *Before:* the previous cvar unlocker rejected the updated game server at startup. *After:* Dolly ships an updated cvar unlocker matched to the new build while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.55-beta

**0.7.55-beta**

- **Slow exports no longer stop partway.** *Before:* a frame-accurate recording, especially at high frame rates with depth, could stop with "Frame-accurate export writer exceeded the capture wait budget" after a brief disk or encoder slowdown. *After:* the recording waits for the writer as long as it is still making progress, and only stops if it makes no progress for 10 seconds.

- **See how big a take is before you record.** *Before:* there was no way to tell that 600 FPS at 0.25x renders thousands of frames and can take a long time. *After:* the in-game Export drawer and the desktop Recording card show the frames and video length, and how long the take should take once a similar take has finished.

- **Recording progress.** *Before:* a long fixed-step take showed only a frame count and could look frozen. *After:* the Export drawer, the Recording card and the status line show frames done out of the total and the time left.

### Deadlock Dolly v0.7.54-beta

**0.7.54-beta**

- **Weather drawn by Dolly in a new Scene tab.** *Before:* snow and rain were game particle presets that only followed the camera. *After:* the new **Scene** tab (in game and on the desktop) adds rain storms, snow, blizzards, sandstorms, dust haze, ground fog and ash, with wind that flows through the streets and around heroes, drifting haze and wet or snowy ground. It is saved with the shot and looks the same in playback, scrubbing and export.

- **Rain on the lens.** *Before:* there was no way to put water on the camera. *After:* turn on **Rain on the lens** under **Scene → Lens** during a rain storm: drops land on the glass, run down and leave streaks, stop landing under roofs, and come out the same every time you render the shot. Amount, drop size, slide, trails, refraction and softness are adjustable.

- **Effects layer stays clean with ReShade.** *Before:* with ReShade effects on, the Effects layer's transparency could come out wrong. *After:* the Effects layer is recorded without ReShade so its transparency is exact, while the Color take keeps your ReShade look.

### Deadlock Dolly v0.7.53-beta

**0.7.53-beta**

- **Works with the November 23 Deadlock update.** *Before:* after the November 23 Deadlock update (build 6865), Dolly refused to start a replay because the new game build had not been reviewed. *After:* Dolly supports build 6865 again, including the native camera, Follow, gameplay effects, and particles.

- **Updated cvar unlocker for the new game build.** *Before:* the previous cvar unlocker rejected build 6865's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6865 while keeping support for earlier reviewed builds.

### Deadlock Dolly v0.7.52-beta

**0.7.52-beta**

- **Escape closes the picker first.** *Before:* pressing Escape in the in-game Bone Picker or Object Picker closed the picker and also left the Dolly panel. *After:* the first Escape only closes the picker, and the next one closes the panel as usual.

- **Slow playback speeds in every speed menu.** *Before:* the curve editor dropdown and the compact panel only offered 0.25x to 4x. *After:* they offer 0.05x and 0.1x too, like the other speed menus.

- **Closing Dolly while it is busy.** *Before:* closing while other work was running could stack two "Save changes?" prompts, pressing Cancel could still close Dolly, and a close could be ignored. *After:* there is one prompt, Cancel keeps Dolly open, and the close finishes once the other work is done.

- **In-game actions are no longer dropped.** *Before:* an action used in the game while Dolly was reading from it could show an error and be lost, and a Bone Picker left open when the connection dropped blocked Connect and Stop until the game closed. *After:* the action runs on the next tick and the Bone Picker is cancelled when the connection is lost.

### Deadlock Dolly v0.7.51-beta

**0.7.51-beta**

- **The camera keeps going through a base cinematic.** *Before:* when the game zoomed its own view during a late base fight, Dolly's native camera shut off and playback could not be resumed, which looked like a crash. *After:* Dolly keeps its camera running through those frames.

- **A blocked cvar unlocker is explained.** *Before:* when Windows security blocked or removed Dolly's cvar unlocker, the game closed at startup and Dolly only quoted "Unable to create interface Source2ServerConfig001". *After:* Dolly says that Windows blocked or removed the file, shows the Windows error, and names what to allow, for example Smart App Control.

- **Diagnostics include crash dumps after a restart.** *Before:* exporting diagnostics right after reopening Dolly left out the game's crash dumps until a replay was launched again. *After:* the export finds them from the saved game location.

### Deadlock Dolly v0.7.50-beta

**0.7.50-beta**

- **Takes are never cut short under their real name.** *Before:* a take was written straight to its final filename, so a game crash mid-take left a broken video that looked finished, a long .mp4 take was deleted when FFmpeg needed more than two minutes to finish it, and an FFmpeg that stopped responding could hang Cancel or Finish forever. *After:* a take records as name.partial.mp4 and gets its real name only when it finishes, Dolly waits as long as FFmpeg keeps making progress and keeps the file if it gives up, and Cancel or Finish ends a stuck FFmpeg within about 30 seconds.

- **Auto picks an encoder that works.** *Before:* Auto always chose the graphics card's hardware encoder, even when that encoder could not run, and long or high frame rate RenderLock camera exports always timed out. *After:* Auto test-encodes the hardware encoder once in the background and falls back to the Windows encoder if it fails, and camera exports only time out when frames stop arriving.

- **Settings and game files stay put.** *Before:* a preference such as Discord or DLSS changed while Dolly was saving a launch or ReShade change could be silently undone, a settings file briefly locked by antivirus or OneDrive at startup reset to defaults, and a second Dolly window's recovery could undo the game files of a session that was still launching. *After:* every change keeps the others, briefly locked files are retried, and recovery leaves a launching or running game alone.

- **Console and window fixes.** *Before:* Connect could start while the previous playback was still shutting down and mix its commands into the new connection, starting a recording un-maximized a maximized game window, and the game's assert dialog was missed when its buttons had shortcut letters. *After:* Connect waits for playback to finish, the game window keeps its size, and the assert dialog is handled.

### Deadlock Dolly v0.7.49-beta

**0.7.49-beta**

- **Attach here keeps your view.** *Before:* Attach here moved the camera back to the offsets stored on the camera, so attaching from a new spot needed a separate Snap first, a camera too far from the player failed with only a timeout, and changing view or pressing Stop while attached could leave the camera half attached with the desktop editor locked. *After:* Attach here attaches the camera exactly where it is, so you can detach, fly somewhere else and attach to the same bone again in one click. The Snap button is gone, Dolly says at once when the camera is too far away, Previous and Next view ask you to detach first, and Stop detaches.

- **Steadier bone cameras.** *Before:* at frame rates around 45 to 110 fps, including 60 fps fixed-step takes, an attached camera could overshoot and hang off the player for up to 12 frames when the player stopped, landed or turned hard, turning sideways at the straight up or down limit rewrote the camera's pitch offset, and heroes with long model paths failed their skin check. *After:* the camera follows those moves from the next frame while late-tick correction keeps working, which halves the frames drawn noticeably off the player in a 60 fps take, the pitch offset changes only when you move the camera up or down, and long model paths are read in full.

- **In-game editor buttons and keys.** *Before:* the in-game Export .crav and Cancel camera export buttons never reached Dolly, the framing guide hotkey fired while typing in a Dolly text field, and clicking the curve graph threw away a value you had typed but not applied. *After:* both export buttons work, typing no longer toggles the guide, and the typed value is applied when you click the graph.

- **Takes and recovery.** *Before:* a Player POV take could play at whatever export speed was set after it started, the replay tick-rate question could open over another dialog during an in-game capture, one replay dated before 1970 broke the whole replay list, Launch hideout from the startup controls ignored your launch options, and a free camera that failed its checks after arming left the replay controls hidden. *After:* takes keep the speed they started with, the question waits its turn, the list loads, your launch options are used, and the replay controls come back.

### Deadlock Dolly v0.7.48-beta

**0.7.48-beta**

- **Self-recorded demos say what is wrong.** *Before:* a demo made with the in-game "record" command opened in Dolly with every hero and model frozen in place, with nothing to explain why. *After:* Dolly recognises that kind of demo before it starts Deadlock and tells you how to record it again with SourceTV (tv_enable 1, load the map, tv_record and tv_stoprecord), which plays and seeks normally.

- **No more replay that closes when you seek.** *Before:* moving backward in a "record" demo ended the replay inside Deadlock and left Dolly showing seek and repair errors. *After:* those demos are stopped at the start, so a session no longer reaches that point; match replays and SourceTV recordings are unchanged.

### Deadlock Dolly v0.7.47-beta

**0.7.47-beta**

- **Bone cameras hold their framing.** *Before:* a camera attached to a bone or weapon could lock straight down and rewrite its own pitch offset whenever the player looked above the horizon, the scene jumped about twice a second while the replay played, and turning came in small jerks. *After:* offsets change only when you move the camera, the view stops at straight up or down instead of tipping over, the scene stays steady, and turns are smooth.

- **Recordings are not lost by accident.** *Before:* closing Dolly or pressing Disconnect during a take left it half finished, pressing Finish early on a layered take still ran every remaining pass, and a real-time take that lost frames only showed an error. *After:* Dolly asks whether to finish, discard or keep recording, an early Finish skips the remaining passes, and Dolly offers to turn on fixed-step and record again.

- **Sessions recover on their own.** *Before:* after the game closed or a recorder failed mid-take, every later Record was refused until Dolly restarted, pressing Play replay in a running session disabled Record, Connect could fail until the game was closed, and one failed restore could raise an endless run of error boxes. *After:* Record, Connect and the session state come back by themselves and the error is shown once.

- **In-game editor and timeline.** *Before:* some shots made every in-game button stop responding, a click or the end of a drag was occasionally ignored, a new camera could be missing from the Shot timeline, Replace selected turned an attached camera into a free one and dropped its blend, and Undo after an attached flight stepped back a tiny amount. *After:* the buttons keep working, clicks register, new cameras show at once, Replace keeps the attachment and blend, and one flight is one Undo.

### Deadlock Dolly v0.7.46-beta

**0.7.46-beta**

- **Takes finish on their own, and Stop keeps them.** *Before:* a take could stay open after its shot ended until you pressed Stop recording, and pressing Stop in the middle of a frame-accurate or FFmpeg recording could throw the whole take away with "Export lost frames and was discarded". *After:* a take closes as soon as its shot ends, and Stop saves every frame recorded so far.

- **Sturdier Players exports.** *Before:* after one Players export, hiding your own body in first person stopped working until Deadlock restarted, a nearly full C: drive could fail a good take, and running out of memory could crash the game. *After:* hiding keeps working, the take no longer depends on a diagnostic file, exports run faster, and a memory shortage stops the take with a clear message.

- **Updates that finish.** *Before:* a downloaded update left waiting for over an hour could be deleted so that "Update now" kept failing, a read-only file could make every update roll back, and the message could blame Deadlock when another Dolly window was the cause. *After:* the download is kept, read-only files are handled, and Dolly names the real reason.

- **In-game panel and shot names.** *Before:* after the desktop app stalled for a couple of seconds, the in-game panel and free camera stayed off until you pressed F8, and shot names in other alphabets or with emoji got scrambled in the suggested filename. *After:* the panel comes back on its own and names are kept as typed. When Deadlock stops because its own files are damaged, Dolly now shows the game's reason and the Steam repair steps.

### Deadlock Dolly v0.7.45-beta

**0.7.45-beta**

- **Much faster camera exports.** *Before:* exporting a long camera move to After Effects or USD could take several seconds, and grew slower with every keyframe. *After:* the same export finishes almost instantly, with exactly the same camera data.

- **Shot names keep their letters in USD files.** *Before:* a shot named in Cyrillic, Japanese or with emoji showed up as question marks in the exported USD camera. *After:* the name is saved exactly as you typed it.

### Deadlock Dolly v0.7.44-beta

**0.7.44-beta**

- **Works with the November 18 Deadlock update.** *Before:* after the update, Dolly refused to start a replay because the new game build had not been reviewed. *After:* Dolly supports the new build again, including the camera, Follow, exports with Depth and Players, and replay audio.

- **Problem reports show why the game closed.** *Before:* if Deadlock closed by itself while starting, the exported diagnostics did not include what the game printed, unless NVIDIA DLSS was turned on. *After:* every session keeps the game's own console log for diagnostics, and Dolly keeps only the logs from your 8 most recent sessions.

### Deadlock Dolly v0.7.43-beta

**0.7.43-beta**

- **The game HUD comes back.** *Before:* pausing and resuming during a shot, a failed POV finish, or a failed Follow pick could leave Deadlock's HUD hidden until the game restarted, and the HUD could show up in a recording. *After:* Dolly puts your HUD back every time and keeps it out of shots that hide it.

- **Faster close after the game exits.** *Before:* with ReShade on, or after a crash while recording, closing Dolly could hang for 5 to 15 seconds. *After:* Dolly closes right away.

- **Sturdier exports.** *Before:* folder names in other alphabets could turn export errors into crashes, long layer exports could time out and leave a broken video, and a failed Finish could leave the game recording audio. *After:* these finish cleanly or report a clear error.

- **Fewer false failures.** *Before:* one slow console reply could stop startup or a shot's replay reload, and Bank edits did nothing on a camera with a roll curve. *After:* Dolly keeps waiting, and Bank edits apply.

### Deadlock Dolly v0.7.42-beta

**0.7.42-beta**

- **Dolly always finishes closing.** *Before:* if Deadlock's `gameinfo.gi` was changed by another program during a session, closing Dolly could get stuck retrying and never exit. *After:* Dolly closes, and asks what to do about the changed file the next time it opens.

- **No false "changed outside Dolly" prompt with two Dolly windows.** *Before:* if you closed one Dolly while the game ran, opened another, and started a replay right as the game closed, Dolly could wrongly report that another program had changed `gameinfo.gi`. *After:* both clean up one at a time, so this cannot happen.

- **Safer updates.** *Before:* an update that turned an app file into a folder could not be undone if it failed, and the reverse change could not install at all. *After:* both install and roll back cleanly.

### Deadlock Dolly v0.7.41-beta

**0.7.41-beta**

- **No more leftover folders in the game directory.** *Before:* every Dolly session left a `citadel_dolly_...` folder behind in Deadlock's game folder. *After:* the folder is removed when the game closes, and old leftovers are cleared the next time you launch a replay. Folders holding your own files are still kept.

- **Closing Dolly never skips the save prompt.** *Before:* if stopping playback failed while you were closing Dolly, it could exit without asking to save your shot. *After:* it always asks first.

- **Updates recover on their own.** *Before:* a failed update could block Dolly from opening with "another update may be in progress", and each failed download left a large folder behind. *After:* Dolly opens normally when its files are intact, and failed downloads clean up after themselves.

- **Your settings and mods survive more edge cases.** *Before:* a settings file that could not be read once could be replaced by defaults, and a mod file named with an upper-case `.VPK` made Dolly skip all your mods. *After:* the old settings are kept as a backup copy, and those mods load.

### Deadlock Dolly v0.7.40-beta

**0.7.40-beta**

- **The save-graphics prompt only lists what you changed.** *Before:* after changing a graphics setting in-game, Dolly's prompt also listed settings you never touched (render scale, DLSS preset, FSR sharpness), and saving stored your resolution and window mode in the profile too. *After:* it lists and saves only the settings you really changed.

- **Game files are put back even if Dolly crashes.** *Before:* if Dolly crashed or was force-closed while Deadlock was open, its temporary game files stayed until you opened Dolly again. *After:* a small background helper puts everything back as soon as that game closes.

- **Unpacked low-settings mods stay out.** *Before:* a post-processing or effects mod installed as loose files could still load in a Dolly session. *After:* it is left out, the same as packed ones. Skin, sound and animation mods still load.

### Deadlock Dolly v0.7.39-beta

**0.7.39-beta**

- **Your game config comes back even after a crash.** *Before:* if Dolly or the game crashed while starting, Dolly's temporary `gameinfo.gi` could stay in place until your next launch through Dolly. *After:* Dolly puts your original back as soon as it opens again (never while Deadlock is still running).

- **No more stuck launches after a mod manager or Steam check.** *Before:* if something else changed `gameinfo.gi` during a Dolly session, every later launch was blocked. *After:* Dolly asks whether to put your original back or keep the current file.

- **More mods load.** *Before:* sound and animation mods, Deadworks mods and mods in custom folders were left out, and a broken disabled mod in Grimoire or another Deadlock Mod Manager profile could drop all your mods. *After:* they load like skins do. Low-settings and effect packs that change how the game looks are still left out.

- **Graphics profiles hold more.** *Before:* a Dolly graphics profile only kept quality settings. *After:* it also keeps DLSS/upscaler, resolution, refresh rate and window mode, and if you change graphics in-game during a Dolly session, Dolly offers to save them when the game closes. Your normal Deadlock settings are never changed.

### Deadlock Dolly v0.7.38-beta

**0.7.38-beta**

- **Finished recordings stay finished.** *Before:* if the game's screen was lost or its resolution changed right after you stopped a recording, Dolly could report the recording as failed while keeping the video, or throw away a finished camera export. *After:* a recording that finished stays completed with its files.

- **Cleaner cleanup after the game closes.** *Before:* when the game closed, two cleanups could run at the same moment and occasionally lose the saved exit result. *After:* they run one after the other.

### Deadlock Dolly v0.7.37-beta

**0.7.37-beta**

- **Faster cleanup when the game closes.** *Before:* if Deadlock closed or crashed while Dolly was opening the paused camera, Dolly could wait up to about 16 seconds before cleaning up. *After:* Dolly notices the game has exited on its next check and cleans up right away.

- **More of Dolly checked together.** *Before:* camera release, Players capture restore and recording shutdown were each checked on their own. *After:* added checks confirm they hold together, including that closing asks a recording to stop before letting go of it.

### Deadlock Dolly v0.7.36-beta

**0.7.36-beta**

- **Recording stop is consistent.** *Before:* stopping or cancelling right as a recording finished could leave the video on disk while Dolly said it was discarded, or delete colour but keep depth. *After:* Dolly makes the stop decision once, so the reported result always matches the files.

- **Steadier camera handoff.** *Before:* a momentarily busy camera status could fail a shot or a release, and a rare overlapping game callback could write the camera after release. *After:* Dolly keeps waiting through busy reads, and only one game callback drives the camera at a time.

### Deadlock Dolly v0.7.35-beta

**0.7.35-beta**

- **RenderLock camera export.** *Before:* camera source exports offered After Effects and USD. *After:* export a recorded camera path and replay identity as one .crav file for RenderLock, without encoding video.

- **Camera export controls.** *Before:* RenderLock camera export was unavailable in Dolly. *After:* export or cancel from Camera Source on the desktop or in-game drawer, with checks for complete capture and an unchanged replay.

### Deadlock Dolly v0.7.34-beta

**0.7.34-beta**

- **Safer shutdown.** *Before:* a background connection heartbeat could try to write after its shared connection had closed. *After:* closing waits for an active heartbeat write to finish before releasing the connection.

- **Stronger regression coverage.** *Before:* several camera, capture and connection handoffs lacked dedicated automated checks. *After:* added checks cover those handoffs and guard against the shutdown race returning.

### Deadlock Dolly v0.7.33-beta

**0.7.33-beta**

- **Camera editing after Bone Picker.** *Before:* selecting a bone could leave camera deletion blocked without an obvious way back. *After:* Campaths offers Cancel Bone Picker or Detach preview when needed, then makes camera editing available again.

- **Steadier Follow framing.** *Before:* brief crouch blends could dip the Follow camera and return it to its chosen position. *After:* Follow keeps the same pivot through stance changes and restores the original settings when stopped.

- **Follow stays steady in POV exports.** *Before:* recording Follow through Player POV could disable its slide correction and move the camera away from the hero. *After:* the correction stays active during game-owned POV recordings.

- **Community video tutorial.** *Before:* the README did not link a video walkthrough. *After:* it links EsteemFPS's Dolly tutorial, with thanks in the contributor credits.

### Deadlock Dolly v0.7.31-beta

**0.7.31-beta**

- **Skin mods restored.** *Before:* a replay-folder link could cause Dolly to skip the entire skin-mod folder. *After:* skin mods load alongside linked replay storage again.

- **Focused mod checks.** *Before:* replay-storage folders participated in asset inspection. *After:* Dolly skips replay storage while retaining checks for unreadable packs and links in mod content.

### Deadlock Dolly v0.7.30-beta

**0.7.30-beta**

- **Reliable dropdown choices.** *Before:* a roster refresh or disabled control could accept an old popup row. *After:* selections require the same visible list and an enabled control.

- **Smoother camera deletion.** *Before:* deleting the first camera could jump interpolated effects to an earlier value. *After:* effects retain their evaluated value at the new start.

- **Consistent transition timing.** *Before:* replay-rate correction moved camera keys without scaling arrival blends. *After:* both scale together, and invalid changes leave the shot intact.

- **Clearer paired take audits.** *Before:* conflicting color and depth frame counts could pass validation. *After:* Dolly reports disagreements while preserving the finished recording and its frames.

### Deadlock Dolly v0.7.29-beta

**0.7.29-beta**

- **Reliable optional metadata.** *Before:* corrupt update completion metadata could block reuse, and nested UI-art JSON could escape fallback. *After:* Dolly bounds both reads and contains parser failures through normal skip or flat-colour paths.

- **Safer inspection and diagnostics.** *Before:* mixed-skin allowance could hide incomplete inspection, and growing dumps could exceed their read budget. *After:* failed inspections remain refusals and dump reads enforce their cap.

- **Honest source-launch results.** *Before:* an informational log failure could report failure after the editor started. *After:* the source launcher preserves the admitted PID while retaining pre-launch errors.

### Deadlock Dolly v0.7.28-beta

**0.7.28-beta**

- **Reliable shot opening.** *Before:* a valid shot could be rejected or receive an incorrect migration notice after Dolly read the file twice. *After:* the shot and its source version come from the same bounded read.

- **Consistent build definitions.** *Before:* concurrent startup reads and a definitions refresh could expose empty or outdated support data. *After:* Dolly serializes publication and keeps completed refreshes and withdrawals intact.

- **Stronger take audits.** *Before:* malformed camera data could abort an audit, and missing or empty video evidence could receive an OK result. *After:* Dolly reports those problems, bounds camera reads and continues the remaining checks.

### Deadlock Dolly v0.7.27-beta

**0.7.27-beta**

- **Safer recording recovery.** *Before:* a failed stop or unreadable recorder report could restore runtime overrides while a recording remained active. *After:* Dolly retains timing, render scale, POV and retry ownership until terminal telemetry or confirmed process exit.

- **Bounded update validation.** *Before:* a growing or deeply nested update manifest could escape normal validation. *After:* Dolly bounds the actual read and skips invalid staged manifests through the normal validation path.

- **Reliable updater cleanup.** *Before:* ambiguous journals could authorize workspace deletion, and locked temporary files could hide the original write error. *After:* Dolly retains uncertain recovery files, tolerates malformed legacy records and preserves the primary write failure.

### Deadlock Dolly v0.7.26-beta

**0.7.26-beta**

- **Reliable audio cleanup results.** *Before:* a locked temporary audio file could make a saved recording appear to fail or obscure the original stop error. *After:* Dolly preserves the recording result and logs temporary files that could not be removed.

- **Correct reused voice selection.** *Before:* a later use of the same voice key could hide an earlier segment that overlapped the selected window. *After:* Dolly keeps the key when any observed lifetime overlaps and handles reordered start/stop records conservatively.

- **Complete resource inventory.** *Before:* resources stored entirely in a VPK entry's preload data could be omitted from listings and material-presence checks. *After:* Dolly includes those readable entries while continuing to skip empty entries and enforce duplicate and count limits.

### Deadlock Dolly v0.7.25-beta

**0.7.25-beta**

- **Safer audio cancellation.** *Before:* an unconfirmed audio stop could discard captured WAV files, and repeated cancellation could send another stop command. *After:* Dolly keeps the files until stopping is acknowledged and avoids repeated stop commands after confirmation.

- **Resilient audio timing checks.** *Before:* oversized or deeply nested timing maps could escape normal validation. *After:* Dolly bounds the read and reports malformed timing data through the normal alignment error path.

- **Reliable capture results.** *Before:* an optional preview check or Players status-file error could obscure a completed recording or its original failure. *After:* Dolly preserves the completed result or primary failure and cancellation outcome when those secondary operations fail.

- **Recoverable layer submission.** *Before:* a rejected queue submission could lose pending layer work. *After:* Dolly retains the work for retry when rejection is confirmed, while holding uncertain submissions to avoid duplicate work.

### Deadlock Dolly v0.7.24-beta

**0.7.24-beta**

- **Independent camera edits.** *Before:* saved camera keys could share mutable values with earlier edits. *After:* committing an edit keeps its camera keys independent.

- **Safer recording cleanup.** *Before:* a connection loss could leave source audio running, and recording startup or cleanup errors could hide the original failure. *After:* Dolly requests audio stop after the video grace period, retires refused recording workers, and preserves the original error and earlier completed video.

- **More resilient Players exports.** *Before:* valid timing data from longer takes could be rejected, and an unavailable audit folder could disrupt completed status. *After:* Dolly accepts larger timing records within a bounded read budget and retains completed status when the optional folder audit fails.

- **Reliable definitions fallback.** *Before:* deeply nested definitions could escape normal validation and interrupt startup or refresh. *After:* Dolly reports the validation error, falls back to bundled definitions on first load, and retains active definitions after a rejected refresh.

### Deadlock Dolly v0.7.23-beta

**0.7.23-beta**

- **More reliable Players exports.** *Before:* complex moments in a replay could exhaust capture slots and interrupt the player layer. *After:* Dolly reuses completed, verified draw slots so busy scenes can continue capturing safely.

- **Prompt capture failure recovery.** *Before:* a failed player layer could linger in Recording while waiting for a timeout. *After:* Dolly reports the failure promptly and begins cleanup as soon as the outstanding capture work finishes.

- **Accurate export results.** *Before:* finishing cleanup could label a failed player capture as completed. *After:* the export remains marked failed, incomplete output is rejected, and settings are restored before another capture starts.

### Deadlock Dolly v0.7.22-beta

**0.7.22-beta**

- **Safer playback retries.** *Before:* a failed background worker start could leave cleanup or the next connection attempt stuck on a worker that never started. *After:* Dolly clears the refused worker and releases its connection or playback ownership so cleanup and retry can proceed.

- **Preserved read-only configuration.** *Before:* a failed configuration replacement could leave the original file writable. *After:* Dolly attempts to restore its original permissions while preserving the replacement error if restoration also fails.

- **More reliable recording audits.** *Before:* invalid color frame counts could pass an audit, and malformed audit files could escape normal error reporting. *After:* invalid counts become findings, audit reads are bounded, and deeply nested input is reported as unreadable.

### Deadlock Dolly v0.7.21-beta

**0.7.21-beta**

- **Frame-accurate export by default.** *Before:* recording could run in real time and miss frames when capture could not keep up. *After:* fixed-step export is enabled by default, allowing the shot to render more slowly while preserving its frames.

- **Clear failures for incomplete takes.** *Before:* missed captures could produce a shortened video that appeared successfully saved. *After:* fixed-step capture stops on queue timeouts, and fixed-step or FFmpeg takes with detected frame loss are rejected instead of saved as complete.

- **Accurate finishing duration.** *Before:* the displayed duration could omit frames written during final cleanup. *After:* the duration includes the final frames written by FFmpeg.

### Deadlock Dolly v0.7.20-beta

**0.7.20-beta**

- **More resilient recording cleanup.** *Before:* an audio stop error could prevent video and effect cleanup, and pending video could be overlooked. *After:* Dolly retains pending-video intent and attempts later cleanup independently. Native failures can still prevent a recording from finishing.

- **Safer graphics profile errors.** *Before:* deeply nested graphics profile files could escape normal error reporting. *After:* Dolly reports the read error and leaves the original file untouched.

- **Replay loading failure reporting.** *Before:* deeply nested replay-helper data could leave the reader showing a loading state. *After:* the reader reports a failure while still rejecting results from an older replay.

### Deadlock Dolly v0.7.19-beta

**0.7.19-beta**

- **Clearer recording errors.** *Before:* a recording failure could show only FFmpeg's final summary and hide the earlier diagnostic. *After:* Dolly keeps the first diagnostic and labels paired color/depth failures more clearly. This improves reporting; it does not fix the underlying NVIDIA encoder failure.

- **Safer saves and support reports.** *Before:* temporary-file cleanup could hide a save error, and a competing support report could be overwritten. *After:* saves retain their original result and support reports preserve existing files. Saving an unchanged shot also avoids an extra history copy.

- **More reliable recording preparation.** *Before:* ignored game timing commands or a failed recording worker start could leave preparation in an incorrect state. *After:* timing changes require readback and worker startup failures release their provisional files for retry.

- **Stronger startup checks.** *Before:* replaced game files could reuse stale cached data, and deeply nested configuration files could escape normal error handling. *After:* cache entries track file identity and stay within their retention budget, while nesting failures use the normal recovery and discovery paths.

### Deadlock Dolly v0.7.18-beta

**0.7.18-beta**

- **Safer reconstructed audio.** *Before:* a silent stereo channel could spoil voice fitting. *After:* either channel can stay silent while fitting produces finite audio, and invalid samples are rejected.

- **More reliable audio conversion.** *Before:* bundled library settings or an inaccessible custom encoder path could interrupt audio preparation. *After:* asset converters use the external-program environment and encoder lookup can fall back to an available copy.

- **Clearer extraction failures.** *Before:* cleanup of a failed sound could hide its original error and stop later assets. *After:* extraction retains the original failure, attempts the remaining sounds and reports partial results. Filtered voice logs also preserve a competing output file.

- **Lean export preparation.** *Before:* voice-log parsing, WAV hashing and camera marker lookup made avoidable copies. *After:* these steps read incrementally or iterate adjacent frames without those extra copies.

### Deadlock Dolly v0.7.17-beta

**0.7.17-beta**

- **Spatial effect masking.** *Before:* the bundled ColorMask selected effects by hue or brightness. *After:* CanvasMask can blend an existing effect chain through geometric gradients, with optional depth controls. Place its Before and After techniques around the effects you want to mask.

- **Three distinct stylized looks.** *Before:* ASCII character rendering, kaleidoscope mirroring and recursive spiral effects needed separate shader downloads. *After:* ASCII, CShade | KinoMirror and Droste are included with their required headers and original notices.

- **Keep your existing setup.** *Before:* trying these four effects required adding their dependencies manually. *After:* they are packaged with Dolly and start disabled in the F11 menu. Existing presets and a working selected ReShade DLL are preserved; no replacement DLL or game-folder ReShade installation is required.

- **Checked Color output.** *Before:* these candidates had only offline compile results. *After:* all four also produced bounded 720p Color captures through Dolly with normal cleanup. Performance at larger export sizes, long recordings and every setting or combination remain for further testing.

### Deadlock Dolly v0.7.16-beta

**0.7.16-beta**

- **Capture shortcuts recover cleanly.** *Before:* a capture shortcut could remain unavailable after its worker failed to start. *After:* refused starts restore the controls while accepted workers retain ownership until they finish.

- **More reliable movie audio.** *Before:* bundled runtime library settings could interfere with audio conversion. *After:* both movie-audio conversion steps use the external-program environment.

- **Safer fades and previews.** *Before:* failed Windows drawing setup could retain resources, and invalid preview coordinates or fade buffers could reach drawing. *After:* failed setup cleans up its resources, fade rows stay within their viewport, and invalid drawing inputs are rejected.

- **More robust asset discovery.** *Before:* duplicate matching archive resources could be accepted and an inaccessible viewer candidate could stop discovery. *After:* ambiguous resources are rejected and viewer discovery continues past inaccessible candidates.

### Deadlock Dolly v0.7.15-beta

**0.7.15-beta**

- **Eleven more ReShade effects.** *Before:* the bundled library focused on color controls. *After:* choose CinematicDOF, AdaptiveFog, DepthHaze, Vignette, AspectRatioSuite, HexLensFlare, Oilify, Halftone, Comic, CRT_Lottes and ColorMask in the existing ReShade menu.

- **Cinematic looks with your own presets.** *Before:* these depth, haze, selective-mask and stylized effects needed separate setup. *After:* the curated bundle includes required dependencies, source records and original notices. New effects start disabled and existing presets remain yours. CinematicDOF has independent focus controls; it does not follow Dolly's focus animation.

- **Stricter still and depth validation.** *Before:* malformed pixels, overflowed camera comparisons, invalid normals options or EXR offsets into metadata could be accepted. *After:* these unsupported values are rejected while valid still, camera and depth data retain their normal behavior.

- **Less repeated camera compilation work.** *Before:* attached shots repeatedly scanned earlier keys, and an inaccessible FFmpeg path could escape optional-tool lookup. *After:* compilation walks sorted keys once, and path inspection errors retain normal unavailable/fallback handling. This changes compile work, not game rendering speed.

### Deadlock Dolly v0.7.14-beta

**0.7.14-beta**

- **Clear scene controls.** *Before:* glow, health bars and near-player opacity used action buttons, and the opacity fix had no off switch. *After:* matching checkboxes show Dolly's choices, the opacity fix restores the original fade values when switched off, and Clear stuck effects remains a button.

- **Safer still exports.** *Before:* cleanup could remove unexpected intermediate-folder content, and selected Players frames had incomplete format checks. *After:* Dolly preserves unknown files and checks the selected frame before writing the still; terminal cleanup failures report leftovers without hiding a saved output.

- **More reliable replay editing.** *Before:* a replacement bridge could lose its first attach result, free-camera shots built unused attach intervals, and destroyed scroll widgets could retain callbacks. *After:* attach results follow their bridge, free-camera shots skip unused work, and scroll callbacks follow widget ownership.

- **Stronger failure handling.** *Before:* early bridge cleanup errors could strand other cleanup, provisional media initialization could retain a mapping, huge numeric preferences could bypass normal fallback, and unreadable mod entries could be overlooked. *After:* remaining bridge cleanup still runs, provisional mappings close explicitly, invalid preferences use normal fallback, and unchecked mod entries are refused in the default mode.

### Deadlock Dolly v0.7.13-beta

**0.7.13-beta**

- **Retryable layer operations.** *Before:* a refused layer operation could lose its pending work or scene restoration. *After:* Dolly retains that work for a later attempt when the operation queue refuses it.

- **Clear worker startup failures.** *Before:* a replay reader or update worker that could not start could leave a reading or busy status behind. *After:* Dolly reports the startup failure, and update actions can be retried explicitly.

- **Safer file checks.** *Before:* malformed camera bundles, depth channel descriptors or crash dumps could pass incomplete checks, and unreadable take files could interrupt an audit. *After:* Dolly rejects unsupported data more precisely and reports file-access failures in take audits.

- **More reliable cleanup and history.** *Before:* a cleanup failure could hide the original result or prevent other cleanup attempts, and resetting shot history made a redundant project copy. *After:* scratch and ReShade cleanup preserve the primary result, while history reset reuses its private saved snapshot.

### Deadlock Dolly v0.7.12-beta

**0.7.12-beta**

- **Cleaner failed connections.** *Before:* a failure configuring a new console connection could leave its socket open until later cleanup. *After:* Dolly closes the unpublished socket when setup fails.

- **Retryable operation startup.** *Before:* a failed operation-start notification could leave the interface busy and block retries. *After:* Dolly releases the reservation and preserves the original error so another operation can be submitted.

- **Clear camera export results.** *Before:* failure to remove a temporary camera-export file could hide the original error or report failure after a successful save. *After:* Dolly preserves the export result when temporary-file cleanup fails.

### Deadlock Dolly v0.7.11-beta

**0.7.11-beta**

- **Bounded compatibility-cache reads.** *Before:* Dolly could read an oversized compatibility cache fully before rejecting it. *After:* reads stop just beyond the existing size limit, and oversized caches remain rejected.

- **Quieter paused-memory monitoring.** *Before:* Dolly continued sampling memory after showing a warning for a paused replay. *After:* monitoring stops for that episode and rearms when playback, the game process or the replay position changes.

- **More resilient launch cleanup.** *Before:* a failure restoring one temporary handle flag could prevent restoring the other. *After:* Dolly attempts both restorations even if one fails.

### Deadlock Dolly v0.7.10-beta

**0.7.10-beta**

- **Clear Players export results.** *Before:* a locked temporary movie could hide an export error or cancellation. *After:* Dolly preserves the original result and attempts cleanup of both temporary movies.

- **Safer still-image saves.** *Before:* overlapping still-image saves shared a temporary file, and a failed save could leave it behind. *After:* each save uses its own temporary file and replaces the image only after the PNG is complete.

- **Retryable ReShade preset setup.** *Before:* an interrupted first-time preset write could leave an incomplete preset that blocked a retry. *After:* Dolly finishes each preset before installing it and preserves existing user edits.

### Deadlock Dolly v0.7.8-beta

**0.7.8-beta**

- **Latest Deadlock update.** *Before:* game build 6860 was not recognized by Dolly's reviewed camera and replay compatibility checks. *After:* updated profiles support the new build while retaining earlier reviewed builds.

- **Editing-session startup.** *Before:* the updated game server no longer matched the bundled unlocker. *After:* the rebuilt unlocker supports the new server; a local replay check passed startup, four exact seeks and settings restoration.

### Deadlock Dolly v0.7.7-beta

**0.7.7-beta**

- **Players export recovery.** *Before:* a busy game console could block the stop request after a failed Players export or leave restoration pending after a brief timeout. *After:* Dolly requests an owned capture stop first, then retries replay verification before restoring settings, preserving raw captures and saved values when recovery cannot be confirmed.

- **Reliable settings errors.** *Before:* an error removing a temporary settings file could hide the original save failure. *After:* Dolly preserves the original result so a cleanup problem does not replace the useful error.

- **Safer update preparation.** *Before:* malformed cached update metadata could interrupt the search for a usable update. *After:* Dolly rejects invalid metadata consistently and can continue checking other prepared updates.

### Deadlock Dolly v0.7.6-beta

**0.7.6-beta**

- **Ranked Beta Season 2 compatibility.** *Before:* the new game build was refused by Dolly's camera and editing checks. *After:* reviewed compatibility data and a rebuilt unlocker support the new Season 2 update and build 6858 hotfix while retaining the existing ownership and restoration checks.

- **Follow and depth-of-field controls.** *Before:* the game's changed setting types prevented Dolly from recognizing supported camera controls. *After:* Dolly uses the reviewed Season 2 types and preserves the older build checks.

- **Replay seek safeguards.** *Before:* changed setting types could leave temporary render relief unavailable during seeks. *After:* Dolly recognizes the reviewed new types and restores each original value afterward.

### Deadlock Dolly v0.7.5-beta

**0.7.5-beta**

- **Players exports recognize normal capture progress.** *Before:* replay queries could time out and stop a Players export even while capture was progressing normally. *After:* Dolly recognizes progress from its active capture and avoids redundant replay queries, retaining ownership, freshness and hang checks.

- **Safer configuration writes.** *Before:* a file-mode failure could occur after new configuration bytes were published, and a cleanup access error could hide the original write result. *After:* Dolly prepares the requested mode before replacement and preserves the original result when temporary-file cleanup encounters an access error.

- **Complete backups of invalid settings.** *Before:* an interrupted settings backup could leave a partial file with a completed-backup name. *After:* Dolly publishes the backup only after the entire original has been copied and synced, and refuses to overwrite an existing backup.

### Deadlock Dolly v0.7.4-beta

**0.7.4-beta**

- **Natural aiming zoom in Follow.** *Before:* the Follow override could combine its aimed lens with the weapon's own zoom, producing extreme magnification. *After:* Follow applies weapon zoom once with default or custom offsets and restores the original camera settings when stopped.

- **Players exports tolerate capture backpressure.** *Before:* an export could stop when capture became busy during a replay query, even while frame writing continued. *After:* Dolly rechecks owned capture progress after the delayed reply, allowing progressing exports to continue while retaining the normal identity and hang checks.

### Deadlock Dolly v0.7.3-beta

**0.7.3-beta**

- **Support for the latest Deadlock update.** *Before:* build 6851 was rejected by the camera, Follow and editing compatibility gates. *After:* reviewed client mappings and a rebuilt exact-build unlocker admit the new update while retaining existing build and ownership checks.

- **Safer update recovery.** *Before:* interrupted rollback could consume an original backup, and startup cleanup could race an active update. *After:* Dolly retains backups for retry and shares the updater lock through startup handoff. Existing settings, layouts and authored shots stay outside the update payload.

- **Retryable session cleanup.** *Before:* a late file could make final cleanup fail after its ownership marker was removed, blocking later recovery. *After:* a returning removal failure restores the marker so recovery can preserve the new file and retry safely. The released player-switch repair is retained.

### Deadlock Dolly v0.7.1-beta

## 0.7.2-beta

- Let stock hero-camera transitions finish when switching timeline players, then restore the selected paused tick.
- Preserve playback speed and retain cancellation, replay/player identity and camera-readiness checks.

**0.7.1-beta**

- **Patched packaging dependency.** *Before:* the Windows bundle included setuptools 84.0.0, affected by a low-severity legacy installer path-escape issue. *After:* Dolly includes setuptools 84.1.0, which rejects invalid namespace package paths.

- **Fresh beta download.** *Before:* existing downloads still carried the affected dependency. *After:* the rebuilt package includes the fix and retains build 6849 compatibility and the existing camera, recording and audio behavior.

### Deadlock Dolly v0.7.0-beta

**0.7.0-beta**

- **Dolly enters beta.** *Before:* releases carried the alpha label. *After:* the beta series starts at 0.7.0-beta, with future updates numbered 0.7.1-beta, 0.7.2-beta and onward. This package retains the audio alignment fixes from 0.6.97-alpha.

- **Support for the latest game update.** *Before:* build 6849 was rejected by Dolly's compatibility checks. *After:* reviewed client profiles support the updated camera, startup, Follow and effects paths.

### Deadlock Dolly v0.6.97-alpha

**0.6.97-alpha**

- **Game audio stays with the shot.** *Before:* fixed-step exports could play sounds late because audio included preparation and skipped frames. *After:* Dolly removes that extra audio and follows the recorded frames, including slow-motion takes.

- **Safer audio recovery.** *Before:* incomplete audio could be padded and attached without verifying its timing against the video. *After:* Dolly checks the alignment and keeps the original audio and silent video if it cannot verify the soundtrack.

# Changes

Release history. Each section describes its own version; controls and limits
may have changed since then. Use the [current documentation](README.md) for
setup and operation.

## 0.6.96-alpha

- **Follow player selection.** *Before:* a camera switch could make Dolly reject a valid player with a replay-changed error. *After:* Dolly settles the replay and checks the player again before starting Follow.

- **Keep the chosen replay moment.** *Before:* the spectator switch could advance a paused replay during Follow setup. *After:* Dolly returns to the selected tick before applying the camera rig, while retaining cancellation and player-identity checks.

## 0.6.95-alpha

- **Support for Deadlock build 6848.** *Before:* the latest update was blocked by Dolly's compatibility checks. *After:* reviewed game definitions and a rebuilt unlocker support the updated game.

- **Replay integrations kept current.** *Before:* the update moved code and data used by camera, Follow and replay protections. *After:* those integrations use the reviewed build 6848 locations while retaining startup and restoration checks.

## 0.6.94-alpha

- **Automatic pacing for Players.** *Before:* temporary GPU or storage delays could stop a high-FPS Players export. *After:* Dolly waits for capture progress while keeping the selected output FPS, so slower hardware can take longer to finish.

- **Safer export cleanup.** *Before:* Dolly could try to restore the replay UI while Players was still finishing its writes, causing console timeouts or pending restoration. *After:* capture finishes before replay settings are restored, with clearer progress and storage error messages.

## 0.6.93-alpha

- **Support for Deadlock build 6844.** *Before:* the latest game update was blocked by Dolly's compatibility checks. *After:* reviewed game definitions and a rebuilt unlocker support the updated game.

- **Replay integrations kept current.** *Before:* the update moved code and data used by camera, Follow and replay protections. *After:* those integrations use the reviewed build 6844 locations while retaining startup and restoration checks.

## 0.6.92-alpha

- **Support for Deadlock build 6842.** *Before:* the latest game update was blocked by Dolly's compatibility checks. *After:* reviewed game definitions and a rebuilt unlocker support the updated game.

- **Replay integrations kept current.** *Before:* the update moved code and data used by camera, Follow and replay protections. *After:* those integrations use the reviewed build 6842 locations while retaining startup and restoration checks.

## 0.6.91-alpha

- **Earlier shader tracking for Players.** *Before:* character shaders created while Dolly verified startup could be missed by Players capture. *After:* shader tracking starts before those waits, while the reviewed capture checks remain in place.

- **Clearer Players diagnostics.** *Before:* support reports could omit pixel coverage or show samples from an earlier take. *After:* diagnostics retain bounded RGB and alpha coverage and tag capture reports with their request, helping investigate blank layers without sharing a video.

## 0.6.90-alpha

- **Support for Deadlock build 6839.** *Before:* the latest game patch was blocked by Dolly's compatibility checks. *After:* reviewed game definitions and a rebuilt unlocker restore support for the current build.

- **Replay protections kept current.** *Before:* the patch moved code and data used by Dolly's camera, Follow controls and minimap protection. *After:* those integrations are updated, with live startup and four exact replay seeks verified in the tested replay.

## 0.6.89-alpha

- **Support for Deadlock build 6837.** *Before:* the latest game updates were blocked by Dolly's compatibility checks. *After:* reviewed game definitions and a rebuilt unlocker restore support for the current build.

- **Replay protections kept current.** *Before:* the updates moved code and data used by Dolly's camera, Follow controls and minimap protection. *After:* those integrations are updated, with live startup and four exact replay seeks verified in the tested replay.

## 0.6.88-alpha

- **Support for Deadlock build 6835.** *Before:* the latest game patch was blocked by Dolly's compatibility checks. *After:* reviewed game definitions and a rebuilt unlocker restore support for the updated game.

- **Replay protection kept current.** *Before:* the patch moved code used by Dolly's camera, Follow controls and minimap protection. *After:* those integrations are updated, with live startup and four exact replay seeks verified in the tested replay.

## 0.6.87-alpha

- **Support for the latest Deadlock update.** *Before:* the October 30 patches prevented Dolly from starting. *After:* updated compatibility checks and a rebuilt unlocker restore support for game build 6833.

- **Startup after repeated updates.** *Before:* several game updates in a row could make Dolly reject unchanged game configuration. *After:* Dolly retains more verified patch history while continuing to reject invalid configuration.

- **Reliable replay jumps.** *Before:* incomplete minimap updates could crash Deadlock during certain replay seeks. *After:* the minimap guard works with the current patch; live startup and four exact replay seeks passed in the tested replay.

## 0.6.86-alpha

- **More reliable replay seeking.** *Before:* jumping to certain parts of a current, otherwise playable replay could crash Deadlock. *After:* Dolly's Native driver guards incomplete minimap updates so affected jumps can finish without changing the replay.

- **Clearer crash details.** *Before:* a seek crash could suggest that the replay was old or damaged without confirming the cause. *After:* Dolly keeps your shot available and shows diagnostic guidance with the replay and game build details.

## 0.6.85-alpha

- **Players stay in sync.** *Before:* a Players export could stop when no players were visible, even with plenty of free storage. *After:* empty views keep their transparent frames, and capture waits for a free frame buffer while preserving the shot timing.

- **More reliable high-FPS exports.** *Before:* longer render work or a game UI warning could interrupt an export or leave restoration pending. *After:* fixed-step exports allow rendering time to finish, and console replies stay readable so preparation and restoration can complete.

- **Save Path during background work.** *Before:* desktop and in-game Save could do nothing while Dolly was busy. *After:* Save preserves the visible path, keeps any newer edits marked as unsaved, and records useful diagnostics if saving fails.

- **Reliable replay startup.** *Before:* Dolly could remain waiting for preload on the current game build. *After:* startup reads the verified hideout state correctly and continues through the normal replay checks.

## 0.6.84-alpha

- **Audio export with content mods.** *Before:* both fixed-step audio options could stop before recording with a movie-audio path error when content mods were installed. *After:* Dolly verifies the complete launched configuration so game and reconstructed audio can start with those mods enabled, while retaining session and cleanup safeguards.

- **Complete drawer padding.** *Before:* drawer scrollbars could cut off labels, shortcuts and buttons. *After:* scrolling keeps complete rows with clear space beside the scrollbar.

- **Smoother tab animations.** *Before:* text appeared too early, brightness jumped and interrupted transitions felt uneven. *After:* tabs follow Kara's intended hover, opening and closing motion, with smooth fading and stable drawer sizes and edges. Reduce motion remains available.

- **Complete desktop lettering.** *Before:* the bottoms of letters such as y, p, g and j could be clipped in desktop headings and stickers. *After:* Dolly gives the same font shapes enough room to display their tails at different display scales, without changing the game's font files.

Full details: [0.6.84 release notes](releases/RELEASE_NOTES_0.6.84-alpha.md).

## 0.6.83-alpha

- **Optional NVIDIA DLSS support.** *Before:* Dolly's redirected game output could hide NVIDIA DLSS in Deadlock's Video settings. *After:* an opt-in Settings switch makes the game's DLSS controls available for previews and Color recordings. Turn it off before a new launch to use standard output capture again.
- **Retained launch diagnostics.** *Before:* dropping all redirected streams to enable DLSS lost useful game error output. *After:* DLSS startup retains stderr, an engine console file, received console text and native-hook diagnostics. Support exports keep startup and recent output; stdout-only messages before engine logging begins remain unavailable.
- **Quiet Windows builds.** *Before:* automated UI checks could open windows over the desktop. *After:* build commands keep all checks on a verified private desktop, retaining their logs and exit status.

Full details: [0.6.83 release notes](releases/RELEASE_NOTES_0.6.83-alpha.md).

## 0.6.82-alpha

- Integrate Kara's desktop redesign and in-game top rail with Dolly's current replay, camera, attachment, curve and export controls. Keep per-camera vertical-aim lock, the current export options and the handoff's animation pace. Escape closes drawers before returning to flight; F8 toggles the full editor.
- Group **Seek camera**, **Replace selected** and **Save Path** in Campaths, with matching spacing. Paused saved-camera seeks can reconstruct the next recorded replay packet while holding the final camera and effects; playback and export retain their shot-range checks.
- Restore clickable scene joint circles in the Bone Picker with blue fills and contrasting rings. Keep the upper overview/attached-preview switcher and remove the duplicate lower button.
- Report a game exit that races with a startup console timeout or disconnect, and distinguish older crash dumps from files written after the current session started. Native startup errors suggest closing overlays such as U.GG and comparing Console mode, without automatically relaunching.

Full details: [0.6.82 release notes](releases/RELEASE_NOTES_0.6.82-alpha.md) and [redesigned interface guide](IN_GAME_EDITOR.md).

## 0.6.81-alpha

- Add a per-camera **Lock vertical aim** option for Bone and Weapon attachments, based on [@ExoCalibra's contribution](https://github.com/cravvnn/deadlock-dolly/commit/f8e23dbdb811ccf76e51f88f72e8ff6086d317ed). Existing cameras leave it off.
- Keep newly snapped attachment framing together as the player moves and changes aim, and allow exact position offsets beyond the small slider range. Existing attached cameras retain their original behavior until snapped again.
- Move attached-preview flight relative to the displayed camera view, based on [@ExoCalibra's PR #29](https://github.com/cravvnn/deadlock-dolly/pull/29).
- Recover a verified forward seek that settles one tick short, based on [@SamuelCurrid's PR #28](https://github.com/cravvnn/deadlock-dolly/pull/28). Require an exact tick unless the engine reported a full-packet floor.
- Correct a reported small forward-seek overshoot before Players capture, filter repeated known console warnings without hiding raw diagnostics, and keep Players still captures within the native clock limit.

Full details: [0.6.81 release notes](releases/RELEASE_NOTES_0.6.81-alpha.md).

## 0.6.80-alpha

- Offer an experimental, opt-in repair for completed replays with duplicated incomplete spawn-group loads and a later completed manifest update. It changes only the matching manifest flags, verifies the replay index, and leaves the original untouched. One previously crashing replay was tested successfully; other repaired copies still require testing in Deadlock.
- Report a same-build replay crash without assuming that the recording is incomplete; suggest a direct game comparison and the experimental copy when applicable.
- Convert compressed SDR video and ProRes alpha masters to limited-range Rec. 709 and write matching color information. Keep lossless RGB and numerical depth data on their existing paths.
- Accept FFmpeg MOV color recordings and explicitly signal the range for H.264 via FFmpeg Media Foundation.

Full details: [0.6.80 release notes](releases/RELEASE_NOTES_0.6.80-alpha.md).

## 0.6.79-alpha

- Add reviewed support for Deadlock build 6821: relocate the camera, replay, preload, Follow, observer schema and attachment contracts while retaining exact module, code and named-type checks.
- Rebuild the command unlocker for the new server interface and retain earlier reviewed pairs, secure-mode refusal and owned shutdown. The current pair passes 737 compiled build-pair/interface checks and the earlier unlocker rejects it.
- Refresh the named death-effect controller and particle wrappers. Preserve normal campath filtering, Player POV effects, Discord presence and Players scratch-drive backpressure.

Full details: [0.6.79 release notes](releases/RELEASE_NOTES_0.6.79-alpha.md).

## 0.6.78-alpha

- Add optional Discord Rich Presence for editing, previewing, exporting and Players processing, with a session timer and links to Dolly and the editing community. The Windows editor uses local IPC without account tokens or a new runtime dependency.
- Add a saved Settings switch, background reconnects, bounded requests and shutdown cleanup. Presence shares fixed activity phrases and camera counts; replay names, project names and paths remain private. Bundle self-tests do not publish activity.
- Correct the build 6819 death-effect controller address so selected-player damage and death grading is filtered while Dolly owns a normal campath or free camera. Player POV and the game-owned replay view keep their normal effects.
- Verify the named controller object before installing the effect filter; stale event-queue addresses now stop camera admission instead of silently leaving death effects enabled.
- Keep Players layer exports running when the scratch drive briefly falls behind: the fixed-step capture now waits for the ordered writer instead of rejecting the frame and reporting "missed shot frames". A real timeout names the scratch drive, and stills keep using the aligned settled frame.

Full details: [0.6.78 release notes](releases/RELEASE_NOTES_0.6.78-alpha.md) and [Discord Rich Presence](DISCORD_PRESENCE.md).

## 0.6.77-alpha

- Support Deadlock updates without always rebuilding Dolly: reviewed build definitions are published on GitHub and fetched in the background, covering the native camera hook, module pins, replay/ConVar layouts and the editing-configuration pins. Published entries are additive and fail closed, so existing builds keep their release-reviewed data. A `server.dll` change still needs a release because the bundled cvar unlocker is built from that exact binary.
- Report published support in **Check game build**, cache the accepted file beside `Dolly.exe`, and document the maintainer publish step in [published build definitions](DEFINITIONS.md).
- Keep Players layer exports running when the scratch drive briefly falls behind: the fixed-step capture now waits for the ordered writer instead of rejecting the frame and reporting "missed shot frames", and a real timeout names the scratch drive.

Full details: [0.6.77 release notes](releases/RELEASE_NOTES_0.6.77-alpha.md).

## 0.6.76-alpha

- Fix the desktop Bone Picker entry point: starting a first bone camera or opening the picker from the desktop now supplies the required editor publication callback instead of raising `start_attached_view() missing ... 'publish'`.
- Name the blocking game process when Dolly refuses to launch: PID, executable path, Windows session and visible window, plus whether it belongs to a different installation than the one selected in Dolly.
- Keep the 0.6.75 stuck-effect cleanup, 0.6.74 mixed skin-pack loading and the 0.6.73 audio/campath/6819 fixes.

Full details: [0.6.76 release notes](releases/RELEASE_NOTES_0.6.76-alpha.md).

## 0.6.75-alpha

- Clear stuck replay effects from the in-game Scene appearance card. The renamed **Clear stuck effects** button now removes ragdolls, decals, screen post-processing and Violet's ink constructs left behind when changing replay frames, instead of only ragdolls.
- Keep the 0.6.74 mixed skin-pack loading and the 0.6.73 audio-level, campath timeline and 6819 camera/roster fixes.

Full details: [0.6.75 release notes](releases/RELEASE_NOTES_0.6.75-alpha.md).

## 0.6.74-alpha

- Load mixed skin packs automatically when the mount contains reviewed model, map, material, animation, scene or audio content, instead of skipping the whole pack because it also includes UI or post-processing files. Pure UI/render packs remain blocked; the explicit mixed-pack setting remains for packs with no recognized skin content.
- Keep the 0.6.73 audio-level preservation, campath timeline fit and 6819 camera/roster fixes.

Full details: [0.6.74 release notes](releases/RELEASE_NOTES_0.6.74-alpha.md).

## 0.6.73-alpha

- Add an explicit Settings opt-in for mixed mod packs, so a skin pack that also contains UI, shader or post-processing files can be loaded instead of being skipped as a whole.
- Preserve the active profile's reviewed audio levels in Dolly's isolated editing configuration instead of starting from game-default volume.
- Fit the campath timeline to the authored camera range so a longer effect track cannot leave an empty tail that looks like an extra camera after playback or recording.
- Keep the 6819 compatibility, native roster, camera, follow, seek and confetti fixes from 0.6.72.

Full details: [0.6.73 release notes](releases/RELEASE_NOTES_0.6.73-alpha.md).

## 0.6.72-alpha

- Update exact camera, preload, follow, schema, confetti and unlocker compatibility through Deadlock build 6819.
- Keep the 6814/6815/6817 anchors, the native attach/bones roster fix, and the 6812/6813 follow, seek and non-ASCII-path fixes in this build.

Full details: [0.6.72 release notes](releases/RELEASE_NOTES_0.6.72-alpha.md).

## 0.6.71-alpha

- Update exact camera, preload, follow, schema, confetti and unlocker compatibility through Deadlock build 6817, including the 6814/6815 anchors in the same release.
- Fix the native player roster for 6817 so attach/bones can select players; it now uses the reviewed entity-list global and an identity-chunk fallback.
- Keep the 6812/6813 follow, seek and non-ASCII-path fixes in this build.

Full details: [0.6.71 release notes](releases/RELEASE_NOTES_0.6.71-alpha.md).

## 0.6.70-alpha

- Refuse to seek a replay recorded before Deadlock build 6801. Those replays crash the current game during a far seek, so Dolly now stops before sending the seek and asks for a replay recorded on 6812 or 6813 instead.
- If the game still exits just as the console socket drops during a seek, wait briefly for the process and report the real crash exit code and crash dump location instead of "The console is disconnected."

Full details: [0.6.70 release notes](releases/RELEASE_NOTES_0.6.70-alpha.md).

## 0.6.69-alpha

- Fix replay player following on Deadlock 6813: correct the follow controller, entity-list and vtable anchors, and use the verified live player identity when the attach roster is empty.
- Explain an early pre-spawn tick instead of reporting a misleading controller change: scrub forward to the match start, then select the player again.
- Decode console text with the active Windows code page when it is not UTF-8, so the USRLOCAL settings check works when Dolly or the Windows profile lives under a non-ASCII (for example Cyrillic) folder.

Full details: [0.6.69 release notes](releases/RELEASE_NOTES_0.6.69-alpha.md).

## 0.6.68-alpha

- Support Deadlock build 6813: exact client profile, runtime contracts and unlocker shim. The reviewed camera, preload, follow-target and confetti anchors are unchanged from 6812, so the hotfix carries the existing review forward.
- Report a Deadlock crash as a crash instead of "The console is disconnected": the error now names the game's exit code and says the replay may be incompatible with the installed build.
- Include the newest crash dump's faulting module, offset and read address in that error, so the fault is visible without exporting diagnostics first.

Full details: [0.6.68 release notes](releases/RELEASE_NOTES_0.6.68-alpha.md).

## 0.6.67-alpha

- Update exact camera, preload, replay-camera, unlocker and confetti compatibility through Deadlock build 6812; retain earlier reviewed profiles.
- Refuse video encoders the configured FFmpeg does not provide, before the replay is reloaded; restore the game if a recorder fails after a fixed-step take armed.
- Keep the color take's container for every layer take, white matte, matte combine and take audit; lossless FFV1 layered exports no longer fail with "must end in .mkv".
- Add one Format choice (MP4, MKV, MOV) for the color and layer takes, with automatic extension correction and an encoder that switches to Auto when the combination is invalid.
- Retry one transient console reply timeout during native playback instead of stopping the whole export; two consecutive misses still stop the shot.
- Retry a refused raw Players frame for a short bounded window instead of rejecting the whole take on a brief disk stall.
- Name the faulting module, offset and access address from the newest crash dump in exported diagnostics.

Full details: [0.6.67 release notes](releases/RELEASE_NOTES_0.6.67-alpha.md).

## 0.6.66-alpha

- Carry installed skin, model, map and audio mod mounts into the editing session again, with Dolly's verified editing configuration still supplying the session's settings.
- Skip render and interface overrides by inspecting each mount's content: Panorama/UI, shaders, particles, effects, `cfg` startup files, other material overrides and unreadable or linked mounts.
- Name every skipped mount and its reason in the session log and `session.json`; keep Dolly's unlocker mount ahead of mod mounts and restore the exact original gameinfo on exit.

Full details: [0.6.66 release notes](releases/RELEASE_NOTES_0.6.66-alpha.md).

## 0.6.65-alpha

- Remove Deadlock's own assertion report folder (`cvar_unlocker/rpt`) with the temporary session instead of leaving a mount that blocked every later launch.
- Preserve any other unrecognised file without blocking the next launch; the ownership marker stays so a later cleanup still recognises the mount.
- Wait up to two minutes for a shot's replay reload, matching the initial replay load, and say the replay is still loading.
- Record hidden render CVARs without a graphics warning; real mismatches still warn.
- List temporary-mount entry names in the exported diagnostics report.

Full details: [0.6.65 release notes](releases/RELEASE_NOTES_0.6.65-alpha.md).

## 0.6.64-alpha

- Update exact camera and server-unlocker compatibility through the Nurse Harrow build 6807 hotfix; retain earlier reviewed profiles.
- Use verified stock graphics defaults and separate per-session config folders; exclude normal-play ConVars, startup scripts and addon mounts. Named Dolly graphics profiles apply privately.
- Confirm the live settings root and user-config guard before replay loading.
- Collect engine-recorded game audio from the same owned editing session and preserve unrelated files during audio cleanup.
- Preserve unknown files during failed-launch cleanup; retain old graphics-journal recovery.
- Skip the early-development notice only in Dolly's temporary session; retain automatic intro continuation, hero announcements and same-session startup rechecking.
- Route Console Legacy through manual Startup controls; qualify its configuration dependencies separately from native camera support.

Full details: [0.6.64 release notes](releases/RELEASE_NOTES_0.6.64-alpha.md).

## 0.6.63-alpha

- **Check Native Depth of Field before use.** *Before:* Native DOF support was harder to diagnose, and the support check could miss a newly selected game folder. *After:* Dolly checks the installed shader and material indexes, explains missing or unreadable files, and offers a local support report from the selected install.

- **Pause shots more reliably.** *Before:* Pausing a fixed-step shot could make Dolly mistake an ordinary render sample for a replay jump and stop the export. *After:* Dolly checks fresh paused views and the stable replay clock against the position recorded before its Pause command. Real timeline jumps and changed replays still stop the shot.

- **Recover interrupted exports.** *Before:* A failed shot could leave Players capture armed, and stopping could discard its last eligible image. *After:* Dolly waits for the matching capture to stop, retains an image already prepared for that stop, and reports the original failure with restoration status. Completed takes and Players scratch data are kept; uncertain recovery remains pending.

- **Keep error dialogs visible.** *Before:* An error could open outside the monitor or leave the wrong window enabled behind a Save dialog. *After:* Dolly keeps error controls on the owner's monitor, restores a minimized owner, and preserves the correct modal ownership and keyboard focus.

Full details: [0.6.63 release notes](releases/RELEASE_NOTES_0.6.63-alpha.md).

## 0.6.62-alpha

- **Players layer preflight.** *Before:* 120 FPS at 0.1x could create an empty
  Players folder after the capture missed shot frames. *After:* Dolly rejects
  engine clocks above 600 Hz before recording, removes empty layer folders on a
  failed capture, and points to a lower Video FPS or an Export speed closer to 1x.
- **Application Control guidance.** *Before:* WinError 4551 looked like a generic
  native-helper failure. *After:* Dolly names Windows Smart App Control or an
  Application Control policy and explains the unblock/allow steps.
- **Hidden reconstructed-audio helper windows.** *Before:* Reconstructed audio
  launched Source2Viewer and FFmpeg once per sound asset, and each child opened a
  console window. *After:* Both child processes use `CREATE_NO_WINDOW`, so a busy
  export no longer looks like it is spawning cmd.exe continuously.

Full details: [0.6.62 release notes](releases/RELEASE_NOTES_0.6.62-alpha.md).

## 0.6.61-alpha

- **Deadlock 6796 support.** *Before:* Build 6796 was outside the reviewed client
  profile, so Native launch and the cvar unlocker could not start. *After:* The
  client profile, Follow anchor, runtime contract and unlocker hash accept 6796;
  engine2, tier0 and soundsystem are unchanged. Camera, unlocker, fixed-step
  game audio and reconstructed audio were validated on the updated build.
- **Timeline seeking keeps Game Follow.** *Before:* Scrubbing the replay with a
  stock F9 Game Follow active released the rig and re-entered the native camera
  at the pre-seek pose. *After:* The stock follow survives the seek and keeps the
  selected hero instead of snapping back.
- **Clearer native-helper load failures.** *Before:* A missing or blocked helper
  only reported a generic load error. *After:* The launch failure includes the
  helper path and the underlying Windows error.
- **Players layer preflight.** *Before:* 120 FPS at 0.1x could create an empty
  Players folder after the capture missed shot frames. *After:* Dolly rejects
  engine clocks above 600 Hz before recording, removes empty layer folders on a
  failed capture, and points to a lower Video FPS or an Export speed closer to 1x.
- **Application Control guidance.** *Before:* WinError 4551 looked like a generic
  native-helper failure. *After:* Dolly names Windows Smart App Control or an
  Application Control policy and explains the unblock/allow steps.
- **No manual reconstructed-audio setup.** *Before:* Reconstructed audio
  required users to install Source2Viewer-CLI and set an environment variable.
  *After:* The first reconstructed export offers a one-time download, verifies
  the official CLI by SHA-256, and caches it automatically.
- **Fixed-step audio.** *Before:* Game and reconstructed audio required
  real-time capture, so slow-motion exports were silent or had to be muxed by
  hand. *After:* Fixed-step Color takes use the engine's frame-locked WAV
  recorder, with its clock split from the slow-motion video, so 0.25x/0.5x  exports keep the selected speed and reconstructed audio is fitted on replay
  time. Extra layer takes remain silent.

Full details: [0.6.61 release notes](releases/RELEASE_NOTES_0.6.61-alpha.md).

## 0.6.60-alpha

- Add optional After Effects JSX and USD camera exports, based on @SamuelCurrid's
  [PR #25](https://github.com/cravvnn/deadlock-dolly/pull/25), with recorded camera
  motion for camera paths, attached cameras and Player POV.
- Require complete camera coverage matched to the finished recording. Protect
  existing camera files, bound optional metadata collection and keep valid video
  when a camera export fails. Run camera conversion on the operation worker.
- Adapt the existing calibrated depth camera bundle for both exporters, preserving
  depth reconstruction and reporting the stable external-camera projection policy.
  Preserve the 0.6.59 replay-seek and Players viewport fixes.

Full details: [0.6.60 release notes](releases/RELEASE_NOTES_0.6.60-alpha.md).

## 0.6.59-alpha

- Use the completed replay's verified packet boundaries for absolute and relative
  replay seeks, choosing a recorded tick in the requested direction and reporting
  any adjustment. Preserve exact targets when available and existing fallback,
  replay-identity, cancellation and paused-state checks.
- Let a new replay seek retire the previous Stop flag while still honoring
  cancellation during the new operation.
- Map the Players capture's active viewport across its exported canvas when the
  scene allocation is larger than the rendered region. Preserve the original
  draw, depth-based scenery occlusion and material data; reject unsupported or
  changing viewports instead of silently exporting a misframed image.

Full details: [0.6.59 release notes](releases/RELEASE_NOTES_0.6.59-alpha.md).

## 0.6.58-alpha

- Accept bounded temporal projection jitter for paired depth while preserving
  the actual camera projection and existing invalid/conflicting-sample checks.
- Retain depth-readback failure details and distinguish frame-pairing mismatches.
- Include current native arithmetic hardening, Steam discovery and interrupted
  plugin-cleanup fixes in the Windows package.
- Refresh the README demo, contributor credits, current guides and portable
  documentation links; preserve older clients' release-highlight format.

## 0.6.57-alpha

- Build and tooling release; no app behaviour changes on Windows.
- Refresh the pinned FFmpeg archive: the previous dated autobuild was pruned
  upstream, so a fresh checkout or hosted build failed with HTTP 404 while
  preparing the bundled encoder. Same 8.1 LGPL line, shared libraries, encoder
  set and notices.
- Fix the hosted Windows workflow: its temporary files no longer go through the
  runner's 8.3 path alias, the native campaths smoke check measures the frame it
  actually renders instead of a fixed 1080, and the C++ parity gate probes the
  available compiler instead of assuming it can build.

## 0.6.56-alpha

- Seek to the selected saved camera from the Replay timeline using its exact
  authored time and full saved view. Previously the middle Seek here button
  sought the current replay tick and retained the current view.
- Label that Replay action **Seek camera**. Keep Campaths **Seek here** at the
  shot cursor and the replay slider, typed tick and event-marker seeks at their
  selected replay ticks.
- Bind saved-camera requests to the camera-list revision, validate selection
  and active-operation guards, and capture the shot snapshot before queuing.
  Support the selected camera even when browsing another camera-list page.
- Cover the actual in-game button and native event guards, plus exact saved-time
  and immutable-target dispatch, with regressions that fail when the old routing
  or wrong queued target is restored.

Full details: [0.6.56 release notes](releases/RELEASE_NOTES_0.6.56-alpha.md).

## 0.6.55-alpha

- Restore player selection through Dolly's replay timeline on Deadlock builds
  6793/6794 using reviewed target and observer-service contracts.
- Restore the guarded Follow slide correction for the current game build so
  slide start/stop no longer pulls the camera toward the map origin. Keep older
  reviewed profiles and active-session ownership checks intact.
- Read update highlights from the published version heading as well as a bold
  version line; retain the existing update approval and asset checks.
- Record live-capture validation of the paired depth camera mapping and sampled
  reconstructed normals. Existing depth/EXR exports and offline normals
  groundwork remain the scope; no Normals capture option is added.
- Release graphics-panel test objects on their creating thread, preventing a
  later worker from collecting Tk state during the source regression suite.

Full details: [0.6.55 release notes](releases/RELEASE_NOTES_0.6.55-alpha.md).

## 0.6.54-alpha

- Keep verifying a running map/shader preload instead of ending it on a fixed
  120-second deadline. The wait extends while the reviewed preload job or its
  scheduled flag is still live, or new work arrives, and stops after 120 seconds
  of silence or at a 15-minute ceiling. Every extension is reported in the status
  and recorded with the last batch under `preload_extensions`.
- Raise `PreloadUnavailableError` for a stalled or ceiling-limited preload, as the
  never-started intro already did, so the desktop offers its existing
  "load without the preload check" choice instead of a dialog with no way forward.
  Startup waits now raise `StartupTimeout`, a `RuntimeError` subclass.
- Write a per-frame camera file beside every paired depth take, record it in the
  take audit, and document the stored conventions in `docs/CAMERA_BUNDLE.md`.
  Cancelled or failed takes keep no camera file.
- Grey out the float EXR sequence control in both editors until the depth master
  is on, so the tick can no longer be accepted in-game and then dropped.
- Add the depth normal reconstruction and the float EXR reader as internal
  groundwork; no capture option exposes them yet.

## 0.6.53-alpha

- Add saved XYZ arrival/departure handles to desktop and in-game Position curves: Auto,
  Flat, Linked and Broken, with numeric slopes and fixed-time handles.
- Apply authored handles only in Smooth; preserve them while Linear or Spline
  is selected. Keep old shots' automatic interpolation and native path format.
- Preserve handle intent through shot history, save/reopen, Update view,
  recapture and tick-rate conversion. Authored handles use project format 12.
- Fit desktop graphs to the first captured cameras and reveal later values
  outside the current range, preserving valid time zoom and panning.
- Use compact round handles and muted stems on both editors. Handle display
  length does not change the saved slope; each gesture remains one Undo step.
- Preview the in-game path and camera markers while dragging graph keys or XYZ
  handles. Keep the current viewpoint; release saves one edit and cancel restores
  the saved path. Desktop graph values follow the temporary drag.
- Keep key and handle drags working after a quick second click. Double-clicking
  empty graph space still fits the curve.
- Level the live camera with R: it returns the paused camera you are composing
  to a level horizon and the shot's normal aspect and zoom. The reset is
  view-only, so saved cameras, the project and Undo stay untouched. R was
  previously unbound; Replace keeps its Ctrl+Alt+R chord.
- End recordings with the shot instead of the hold after it. A take that plays an
  authored path kept capturing while the finished camera was held, so every
  exported video ended with seconds of still frame. The held endpoint is now
  dropped for every path take, matching the paired depth and POV takes.
- Silence the game's replay pause/resume cue. *Before:* every pause and resume
  played Deadlock's own replay cue, which is constant while composing with the
  pause key and has no game setting that turns it off. *After:* Dolly declines
  voices for a moment around its own pause and resume commands. Only Dolly
  sessions arm it, the window closes by itself, and no game setting or file is
  touched.

- Support Deadlock build 6793. Every reviewed game module was re-derived for the new
  build: camera anchors and curve data, the particle table, the editing baseline and the
  console unlocker, whose server patch is rebuilt for the new build. The native bridge,
  sound capture and preload verification accept it, and Dolly reports the new build as
  reviewed instead of asking for an update.
- Follow is held back on build 6793. Its camera rig needs a live check of whether the new
  build changed the stock aim slide, so Follow reports "not reviewed for this game update"
  and stays off until it is re-reviewed. The rest of the replay editor is unaffected; its
  capability data was re-reviewed so hiding the game HUD, including the hero health
  panel, keeps working.

Full details: [0.6.53 release notes](releases/RELEASE_NOTES_0.6.53-alpha.md).

## 0.6.52-alpha

- **Timeline height follows the view.** *Before:* saved tall layouts could leave empty space inside and below the player timeline, while its regular controls had little bottom padding. *After:* Replay and Campaths fit their controls with consistent padding, Curves grows for its graphs, and the timeline sits a small distance above the bottom of the screen while keeping its custom width. Arrange panels allows temporary positioning before it returns to the bottom dock.
- **Graph editing with room to breathe.** *Before:* key tooltips inherited the plot's zero padding, and Escape could close Dolly while cancelling an adjustment. *After:* padded tooltips explain the controls, right-click cancels an active graph or numeric adjustment, and holding Alt aligns a dragged value with a nearby neighboring camera without changing its time.
- **Dolly's loading notice.** *Before:* the shader-loading message looked separate from the editor. *After:* a Dolly-branded Panorama card sits at the top center of the loading screen, with no duplicate native popup, while retaining the same automatic replay-loading behavior.
- **Readable in-game dropdowns.** *Before:* fractional playback speeds and the full recording source could be clipped by dropdown arrows or narrow Export cards. *After:* speed controls reserve room for their text and arrows, and Export cards reflow to keep source names readable.
- **Keep camera curves in view.** *Before:* newly added cameras could retain an old graph range, short paths could leave unused timeline space, and dragging a value beyond the plot could hide its key. *After:* changed camera ranges fit the full path, positive subsecond durations keep their actual end, and accepted values expand the graph when needed. **Fit all** resets the in-game curve view without changing camera values.
- **Clearer tab selection.** A complete rounded outline sits close to each desktop tab and fades between selections while pages open immediately. Fast clicks blend from the outlines already visible; startup waits for the sidebar layout before showing the outline.
- **Precision scrolling at page edges.** Small wheel inputs move in single pixels and reverse immediately at the top and bottom, without accumulating outward scroll input.
- **All desktop tools available.** Camera, Look and the shot timeline no longer require a Full editor switch. Older saved reduced-mode preferences keep working without hiding those tools.
- **Player following through replay seeks.** The Replay timeline's player selector keeps the chosen participant through seeking and tick steps, resolving their current hero after the replay settles. **Fly camera** returns to a fixed view; unavailable heroes produce a status message instead of a guessed target.
- **Replay startup and aligned cards.** New in-game sessions open the bottom timeline on Replay. Neighboring cards share a row height across the main panel's tabs, with normal control spacing and scrolling when needed.

- **One Controls page.** *Before:* shortcut editing lived inside Settings with separate key, modifier and mouse-button selectors. *After:* a dedicated sidebar page has searchable actions, one press-and-review recorder, visible conflicts, and Clear/Reset for each action. Existing saved shortcuts carry over.
- **Smoother desktop navigation.** *Before:* nested graph scrollers placed several rails together, repeated resize events resampled unchanged curves, and focused dropdowns could pick up a square background. *After:* Camera uses one outer content scroller, wheel and resize work is coalesced, and focused controls and scrollbar thumbs follow the rounded matte theme.

- **Corner layout defaults.** *Before:* Campaths started near the lower left and the main panel was centered. *After:* fresh/reset layouts place them in the upper left and upper right with clearance for ReShade's startup banner; saved custom layouts stay in control.
- **Recoverable layout saves.** *Before:* interrupted writes could damage the layout file. *After:* completed changes save through checked temporary files with a validated backup, and layout preferences stay outside the app folder across updates.
- **Camera curves in one workspace.** *Before:* the desktop graphs were split and there was no shared in-game curve workspace. *After:* both editors organize Position, Rotation and Framing together, with **Stack graphs** for aligned plots and **Show original** for a faded snapshot behind current edits. Inline axis buttons replace the cramped dropdowns where space allows.
- **Clearer graph controls.** *Before:* Compare and Show Before described different kinds of comparison, and Fit could discard an unfinished keyboard edit. *After:* **Stack graphs**, **Show original**, **Update original** and the fit controls name their separate jobs; fitting the graph completes a valid numeric edit and leaves saved camera values intact.
- **Repeat attached-camera takes at another duration.** *Before:* recording a single attached camera added an endpoint to the shot and hid the duration selector. *After:* the endpoint belongs only to the take; the camera and its Undo history stay intact, and the next take can use a different duration.
- **Check replay continuity when pausing.** *Before:* the playback monitor rejected every backward native tick, including a settling paused view. *After:* a suspicious tick at the pause transition is checked against the independent replay clock; actual seeks, invalid views and replay changes still stop playback.
- **Matte panels and quieter controls.** *Before:* the replay could show through panel backgrounds. *After:* opaque graphite surfaces, softer text and mint selections keep the editor readable, using the approved preview colours in both editors.

Built on the in-game UI rework contributed by
[@tbhtho](https://github.com/tbhtho) in [PR #20](https://github.com/cravvnn/deadlock-dolly/pull/20).

Full details: [0.6.52 release notes](releases/RELEASE_NOTES_0.6.52-alpha.md).

## 0.6.51-alpha

- **Choose when to update.** *Before:* opening Dolly or leaving it idle could download and install updates automatically. *After:* from this version, release checks run inside the desktop app and every update requires **Update now** before a package downloads or installs.
- **A clear update notice.** *Before:* updates used a startup window or a small sidebar control. *After:* a mint-outlined notice shows your installed and available versions; **Later** leaves a header reminder without scheduling a restart.
- **Read release highlights inside Dolly.** *Before:* **What's changed** opened a browser. *After:* it smoothly expands the publisher's short Before/After notes inside the update notice, with a separate full-release link.

Thanks to [@Hesykhia](https://github.com/Hesykhia) for the update-control feedback.

Full details: [0.6.51 release notes](releases/RELEASE_NOTES_0.6.51-alpha.md).

## 0.6.50-alpha

- **Visible recording controls.** *Before:* a paused replay could leave the recorder open while Finish recording was only available on Export. *After:* Finish recording stays visible on every editor tab, with a saving status during finalization.
- **Safe camera clearing.** *Before:* Clear All could appear available while recording and raise a misleading playback error. *After:* camera edits stay locked until the take finishes, and queued Clear requests keep the cameras intact without an error popup.

Full details: [0.6.50 release notes](releases/RELEASE_NOTES_0.6.50-alpha.md).

## 0.6.49-alpha

- **Deadlock build 6785 support.** *Before:* the October 14 game update was outside the reviewed compatibility profiles. *After:* Dolly recognizes the updated game.
- **Replay preparation tolerates a brief pause delay.** *Before:* effect settling could be rejected while the replay pause was still reaching the camera view. *After:* Dolly waits within the existing time limit for a stable view at the exact shot start, then checks it again before recording. Incorrect starting ticks and cancelled preparation still block recording.
- **Refreshed in-game UI, contributed by [@tbhtho](https://github.com/tbhtho).** *Before:* the editor used its older panel layout. *After:* dedicated Camera, Follow, Bone Picker, Look and Export tabs sit alongside a compact Campaths list and replay timeline with player kill/death markers.
- **Saved layouts and complete F8 hiding.** *Before:* hiding Dolly could leave panels on screen. *After:* F8 hides/restores all three panels while keeping guides and the grid available. Main and Campaths headers are always draggable; **Layout > Arrange panels** enables resizing and timeline placement.
- **Optional pause after capture.** *Before:* Capture paused playback. *After:* in-game Capture keeps it running by default, with a remembered **Pause after capture** checkbox beside Resume/Pause for the previous behavior.
- **Safer player selection.** *Before:* selecting a hero could produce an availability error. *After:* the timeline moves freecam near an available player; absent or settling targets show a status notice without moving the camera. The hideout shader-loading notice also has clearer wording, spacing and placement.

Full details: [0.6.49 release notes](releases/RELEASE_NOTES_0.6.49-alpha.md).

## 0.6.48-alpha

- **Replay effects settle before camera-path shots.** *Before:* seeking could pile up fresh flashes and glow on a hero as an export started. *After:* Dolly plays two seconds of normal replay before the authored start, pauses at the same start tick, and records the shot without seeking again. The saved camera path, export speed and FPS are preserved; Stop cancels preparation.
- **Camera-path Color exports start on the authored frame.** Setup frames are excluded using the same native frame admission already used by layered exports.

## 0.6.45-alpha

- **Reliable export startup.** *Before:* switching away from Deadlock or using Dolly's desktop controls could block the first recording frame and produce a misleading DirectX 11 error. *After:* recording starts from available game frames even when another window has focus.
- **Clearer recording errors.** *Before:* a timeout waiting for the first frame looked like missing DirectX 11. *After:* the message explains the frame timeout and suggests restoring the game window, retrying, and exporting diagnostics if it persists.

## 0.6.44-alpha

- **Bone Picker works with skin/model mods.** *Before:* a hero whose model is replaced by a mod (a renamed model resource in the same folder) failed with "The selected model resource could not be verified" and listed no joints. *After:* a renamed same-folder model is accepted, so the skeleton and bones resolve; a genuinely different model is still rejected.
- **The Bone Picker no longer dead-ends.** *Before:* a transient paused-editor ownership change showed "Paused editor ownership changed. Cancel and reopen Bone Picker." and the picker stayed stuck. *After:* it waits and retries, and an empty catalog states the real resolver reason.
- **Launching recovers when the game exits early.** *Before:* a game that fataled during startup surfaced a raw "[WinError 10054] An existing connection was forcibly closed by the remote host". *After:* the console drop is retried and the game's exit is reported, so you can relaunch immediately.
- **Saved shots reopen cleanly.** *Before:* a session that ended without Stop / restore left a pending replay-UI/HUD journal, so every later launch warned "restoration remains pending". *After:* a pending restore whose game process is gone is cleared automatically.

## 0.6.43-alpha

- **Correct crash guidance for unplayable replays.** *Before:* a replay that fataled Deadlock while it loaded always got "Try the latest replay recorded on this build", even when it was recorded on the installed build. *After:* Dolly compares the replay's recorded build with the installed build (read from the game console) and only blames a build mismatch when there is one; otherwise it points at the recording itself. The installed build is also recorded in diagnostics.

## 0.6.42-alpha

- **Dolly can be closed after the game is closed.** *Before:* closing Deadlock from its own window and then closing Dolly showed "Launch the local replay from Dolly first" and left Dolly stuck open. *After:* Dolly closes cleanly, while still restoring its temporary game changes and removing its temporary plugin files.

## 0.6.41-alpha

- **You can see Dolly updating.** *Before:* installing an update closed the editor and replaced files with no window, then the relaunch briefly painted a window, which looked like random flashing. *After:* one steady "Updating Dolly" window stays on screen through install, verification and relaunch, and shows the failure inline instead of a separate pop-up.
- **A failed Players/Depth export no longer freezes Dolly.** *Before:* requesting a Players and a Depth layer together with too little disk space could leave the main window unresponsive and the error behind the game. *After:* one dialog, a clickable window, and a clean state; a preflight failure no longer runs recording recovery.
- **Clearer Players disk-space message.** Now names the shortfall and that the Players layer stores every frame uncompressed.

## 0.6.40-alpha

- **The replay intro before you edit is much shorter.** *Before:* after loading a replay, Dolly waited for the recording's own match-intro camera at normal speed, about ten seconds every time you prepared a shot. *After:* that intro plays at speed through the ordinary replay path and normal speed is restored before the editor opens. Nothing is seeked or skipped.
- **Less repeated work when opening and preparing a session.** *Before:* the large game module was re-read and re-verified for every check, and the replay-camera check was rebuilt each time. *After:* verification is cached and the replay-camera check is reused for the session.
- **Clearer startup timeouts.** *Before:* a timed-out startup step said only that it timed out. *After:* the message names how long it waited and points at diagnostics.
- **Lighter idle while paused.** *Before:* the paused-replay memory watchdog sampled the game several times a second. *After:* it samples every few seconds.

## 0.6.39-alpha

- **Large exports wait as long as the encoder does.** *Before:* the desktop wait for finalization gave up after 30 seconds, so a big or drop-heavy take could report "The video recorder is still finishing" while the MP4 was still being written. *After:* the wait matches the native encoder's own 120-second finalization budget.
- **Export diagnostics no longer fails on an existing archive.** *Before:* reusing the prefilled `dolly-diagnostics.zip` name while the previous archive was still open raised a raw `[Errno 13] Permission denied`. *After:* Dolly picks a free numbered filename and never overwrites an archive you still have open.

## 0.6.38-alpha

- **Startup survives the developer console flood.** *Before:* on a `-dev` build the engine's hidden-cvar dump could delay the `hideconsole` check past its window, and Dolly aborted with "This game build did not confirm hideconsole" before the replay opened. *After:* an unconfirmed console check is treated as unknown, not rejected, so startup continues.
- **Console availability checks report unknown instead of false.** *Before:* a probe that could not be completed looked the same as an explicit "unknown command". *After:* only an explicit rejection counts as missing; an unconfirmed check no longer blocks hideout readiness, replay recovery, camera support or the console toggle.

## 0.6.37-alpha

- Support Deadlock build 6774 with reviewed client profiles and an updated exact-build unlocker.
- Recover confirmed replay seeks that stop up to four ticks late, retaining one correction, cancellation, the existing deadline and exact-target verification.

## 0.6.36 alpha - Fresh package version for the October 9 update

**0.6.36-alpha**

- **Distinct update version.** *Before:* the 6769 compatibility package reused the already-published 0.6.35 version. *After:* the package and updater identify this build as 0.6.36-alpha. It includes the same reviewed 6769 compatibility, hero mappings, Hyperline handling and FFmpeg fixes.

Full details: [0.6.36 release notes](releases/RELEASE_NOTES_0.6.36-alpha.md).

## 0.6.35 alpha - October 9 update compatibility

**0.6.35-alpha**

- **October 9 update support (6769).** *Before:* Dolly refused the updated game modules. *After:* reviewed compatibility profiles and a rebuilt unlocker allow replay startup and camera editing on 6769.
- **Current hero names and portraits.** *Before:* Baba, Solomon and Rat King were missing from Dolly's hero mappings. *After:* their names and portrait paths match the installed game assets.
- **Hyperline mounts survive editor startup.** *Before:* Dolly's temporary editing configuration could omit Hyperline content mounts. *After:* those mounts are carried into the editing session, with verified configuration replacement and recovery.
- **Hidden FFmpeg output steps.** *Before:* still assembly, Players/layer encoding, audio muxing and depth previews could open console windows or inherit the editor's DLL search path. *After:* these FFmpeg steps run hidden in a clean environment.

Full details: [0.6.35 release notes](releases/RELEASE_NOTES_0.6.35-alpha.md).

## 0.6.34 alpha - Native Depth of Field without the game's shader compiler

**0.6.34-alpha**

- **Native Depth of Field works on installs that showed the black checkerboard.** *Before:* applying Native DOF forced the game to recompile its DOF shader, which fails on many installs, so the engine drew its magenta/black error material over the view. *After:* Dolly skips that forced recompile and the engine renders Native DOF from the shader it already ships, so the effect works and the checkerboard is gone.

Full details: [0.6.34 release notes](releases/RELEASE_NOTES_0.6.34-alpha.md).

## 0.6.33 alpha - October 8 hotfix (6766)

**0.6.33-alpha**

- **Works with the October 8 Deadlock hotfix (6766).** *Before:* the updated client changed `client.dll` and `server.dll`, and Dolly refused the build so the replay editor would not start. *After:* native camera, replay startup, Game Follow and Players/Depth work on 6766, and the bundled cvar unlocker is rebuilt for the new server.
- **A Players layer export no longer leaves a stuck command window.** *Before:* starting a Players layer export could pop up a command window that stayed open, and the encoder could fail if it picked up the wrong libraries. *After:* the bundled encoder runs hidden in its own clean environment and reports a clear error instead of leaving a window open.

Full details: [0.6.33 release notes](releases/RELEASE_NOTES_0.6.33-alpha.md).

## 0.6.32 alpha - The health/ability panel restores after editing

**0.6.32-alpha**

- **The health/ability panel restores after editing.** *Before:* after Stop, Dolly could report the health panel as "pending" and leave the ability panel hidden until you re-selected a hero. *After:* Dolly reads the player-pawn predicate straight from the reviewed pawn vtable, so the panel restores on Stop.

Full details: [0.6.32 release notes](releases/RELEASE_NOTES_0.6.32-alpha.md).

## 0.6.31 alpha - October 8 hotfix (6765) and follow-camera export without the replay HUD

**0.6.31-alpha**

- **Works with the October 8 Deadlock hotfix (6765).** *Before:* the updated client changed `client.dll` and `server.dll`, and Dolly refused the build so the replay editor would not start. *After:* native camera, replay startup, Game Follow and Players/Depth work on 6765, and the bundled cvar unlocker is rebuilt for the new server.
- **Export a follow camera without turning on the replay HUD.** *Before:* recording a Player POV (follow camera) required pressing F9 and selecting a hero, and starting the export stopped the Game Follow and brought the replay HUD back. *After:* pick a hero with Game Follow (the replay HUD stays hidden) and record or export straight away â€” the follow keeps running while you record.
- **Busier fights no longer break a Players capture.** *Before:* a Players layer capture failed with "failed player layer exceeded 64 draws per image; incomplete output rejected" when a frame contained more than 64 player draws. *After:* the per-image budget is doubled to 128 draws, so crowded moments capture completely.

Full details: [0.6.31 release notes](releases/RELEASE_NOTES_0.6.31-alpha.md).

## 0.6.30 alpha - High-resolution stills and a Players fix for the October 7 builds

**0.6.30-alpha**

- **High-resolution stills (plate + players matte + depth).** New: capture a high-resolution still of the paused view from the in-game panel or the desktop Export tab. It records the color plate, a players-only matte and a depth pass; the capture resolution ceiling is raised to 8K.
- **Players capture works on the October 7 builds.** *Before:* the reviewed scene-system vtable was pinned to the wrong address on 6757/6759 and the 6762/6763 hotfixes, so a Players capture could not resolve the scene. *After:* the CSceneSystem vtable is corrected and Players capture resolves.
- **Clearer message when a camera is captured before the shot start.** *Before:* capturing a view with the replay positioned before the shot's start failed with "Camera keyframes timestamps must be nonnegative". *After:* Dolly explains the replay is before the shot's start and how to fix it.
- **The held health panel is surfaced.** *Before:* a health/ability panel that could not be restored after Stop produced no prompt. *After:* Dolly shows the "Restore the game health panel" guidance for every camera backend.

Full details: [0.6.30 release notes](releases/RELEASE_NOTES_0.6.30-alpha.md).

## 0.6.29 alpha - More reliable automatic updates

**0.6.29-alpha**

- **Automatic updates are more reliable.** *Before:* on some installs the update failed with "[WinError 5] Access is denied" while replacing a file, so the update never finished (your previous files were kept). *After:* Dolly clears a read-only attribute left by ZIP extraction, retries the file move briefly, and if Windows still blocks it, explains what to do (move Dolly out of a protected folder such as Downloads, or allow it in Controlled Folder Access) instead of just failing.

Full details: [0.6.29 release notes](releases/RELEASE_NOTES_0.6.29-alpha.md).

## 0.6.28 alpha - Support for the October 7 Deadlock hotfix (6763)

**0.6.28-alpha**

- **Works with the October 7 Deadlock hotfix (6763).** *Before:* the updated client changed `client.dll`, and Dolly refused the build so the replay editor would not start. *After:* native camera, replay startup, Game Follow, the health panel and Players/Depth work on 6763, and the bundled cvar unlocker is rebuilt for the new server.

Full details: [0.6.28 release notes](releases/RELEASE_NOTES_0.6.28-alpha.md).

## 0.6.27 alpha - Support for the October 7 Deadlock update (6762)

**0.6.27-alpha**

- **Works with the October 7 Deadlock update (6762).** *Before:* the updated client changed `client.dll`, and Dolly refused the build so the replay editor would not start. *After:* native camera, replay startup, Game Follow, the health panel and Players/Depth work on 6762, and the bundled cvar unlocker is rebuilt for the new server.
- **Citadel Depth of Field keeps working after a Native DOF problem.** *Before:* once Native DOF failed on a game install, every depth-of-field control (including Citadel DOF) was blocked and errored. *After:* only the Native DOF pass is held back, and Citadel DOF plus the rest of the editor keep working.
- **Dolly no longer freezes on a repeated error.** *Before:* a repeated failure (for example moving a DOF slider after a Native DOF error) could stack error dialogs and leave Dolly needing a hard close. *After:* Dolly shows one clear message and stays responsive.
- **The Native DOF checkerboard guard is more reliable.** *Before:* the guard depended on the exact engine wording for a failed shader compiler, so some installs could still show the magenta/black checkerboard. *After:* the guard recognizes the failure regardless of wording and leaves Native DOF off with an explanation.

Full details: [0.6.27 release notes](releases/RELEASE_NOTES_0.6.27-alpha.md).

## 0.6.26 alpha - Citadel DOF stays usable and error popups stop stacking

**0.6.26-alpha**

- **Citadel Depth of Field keeps working after a Native DOF problem.** *Before:* once Native DOF failed on a game install, every depth-of-field control (including Citadel DOF) was blocked and errored. *After:* only the Native DOF pass is held back, and Citadel DOF plus the rest of the editor keep working.
- **Dolly no longer freezes on a repeated error.** *Before:* a repeated failure (for example moving a DOF slider after a Native DOF error) could stack error dialogs and leave Dolly needing a hard close. *After:* Dolly shows one clear message and stays responsive.
- **The Native DOF checkerboard guard is more reliable.** *Before:* the guard depended on the exact engine wording for a failed shader compiler, so some installs could still show the magenta/black checkerboard. *After:* the guard recognizes the failure regardless of wording and leaves Native DOF off with an explanation.

Full details: [0.6.26 release notes](releases/RELEASE_NOTES_0.6.26-alpha.md).

## 0.6.25 alpha - October 6 Deadlock updates and health-panel hardening

**0.6.25-alpha**

- **Works with the October 6 Deadlock updates (6757 and 6759).** *Before:* both October 6 game patches changed the client and server, and Dolly refused the updated client. *After:* native camera, replay startup, Game Follow, the health panel and Players/Depth work on 6757 and 6759, and the console unlocker is rebuilt for each server. Reconstructed clip audio stays disabled until its soundsystem review lands.
- **Deleting the first camera now starts the shot there.** *Before:* removing the leading camera left the shot anchored to the old start, so a front-end mistake could not be corrected. *After:* the shot rebases onto the new first camera, effects shift with it, and Undo restores the original start.
- **Export and F9 no longer stall on the health panel.** *Before:* a stale player-predicate value made the health-panel handoff retry for five seconds, so F9 was slow and exports were blocked with a pending-restoration error. *After:* the predicate is corrected, the handoff fails fast instead of retrying, and a cosmetic panel can no longer block export.

Full details: [0.6.25 release notes](releases/RELEASE_NOTES_0.6.25-alpha.md).

## 0.6.24 alpha - Playback no longer dead-ends on health-panel restoration

**0.6.24-alpha**

- **Playback continues when the game's health panel cannot be verified.** *Before:* on a game build whose spectator player context could not be verified, the hidden own-health panel stayed pending and Play refused with "Previous settings still need restoration" with no way past it. *After:* playback proceeds with the panel left safely hidden, and the panel is restored on a later verified hero view.

Full details: [0.6.24 release notes](releases/RELEASE_NOTES_0.6.24-alpha.md).

## 0.6.23 alpha - Native DOF guard against the checkerboard crash

**0.6.23-alpha**

- **Native DOF no longer shows the checkerboard or crashes when the game's vfx compiler is missing.** *Before:* enabling Native Depth of Field (`r_dof_override`) on a game install whose vfx shader compiler could not load made the engine render its magenta/black error material and could crash Deadlock. *After:* Dolly detects the failure before applying the pass, leaves Native DOF off for the session, and tells you to verify the game files; Native DOF still works normally on healthy installs.

Full details: [0.6.23 release notes](releases/RELEASE_NOTES_0.6.23-alpha.md).

## 0.6.22 alpha - Vendor-aware encoder, camera feel and clean recordings

**0.6.22-alpha**

- **Auto encoder picks your GPU's encoder.** *Before:* Auto always chose NVIDIA NVENC, so AMD and Intel users' recordings failed even though their cards support hardware encoding. *After:* Dolly detects the installed GPU and picks NVIDIA NVENC, AMD AMF or Intel Quick Sync automatically, falls back safely on unknown hardware, and shows the chosen encoder in the recording status.
- **Camera feel chooser.** *Before:* the free-camera mouse speed was a small number box hidden in the keybinds tab, and high-DPI mice made the camera spin. *After:* Settings has a Camera feel card with a slider and Very slow / Slow / Normal / Fast / Very fast presets, kept in sync with the keybinds field.
- **No more debug overlays over recordings.** *Before:* every Dolly session showed Deadlock's faint client-status logo mark and the match ID / server CPU debug text, even with the HUD hidden. *After:* both are hidden for the whole Dolly session, in the editor and while recording, and the rest of the replay HUD still works normally.

Full details: [0.6.22 release notes](releases/RELEASE_NOTES_0.6.22-alpha.md).

## 0.6.21 alpha - Support for the October 5 Deadlock build (6753)

**0.6.21-alpha**

- **Works with the new game build.** *Before:* Dolly could not attach to the October 5 Deadlock update. *After:* startup, the unlocker, replay loading, camera editing and Players/audio work on build 6753.
- **Rebuilt unlocker and updated module support.** *Before:* the console unlocker and the Players/audio module pins matched the previous server and engine builds. *After:* the unlocker is rebuilt for the new server, and the new scene, sound and renderer builds are recognized.

Full details: [0.6.21 release notes](releases/RELEASE_NOTES_0.6.21-alpha.md).

## 0.6.20 alpha - Smoother desktop and in-game UI

**0.6.20-alpha**

- **Smoother desktop editor.** *Before:* dropdowns, sliders and scrolling could feel sticky even while idle. *After:* the interface stays quiet when nothing is happening and redraws only when something changes.
- **Smooth page scrolling.** *Before:* precision touchpads and high-resolution wheels dropped scroll steps. *After:* scrolling accumulates those small movements into consistent motion.
- **Zoom and pan the in-game Shot timeline.** *Before:* a timeline with many cameras was crowded and hard to work with. *After:* the mouse wheel zooms around the pointer, right-drag pans, and Alt+drag still retimes a camera tick.
- **No more panel flicker.** *Before:* moving the mouse quickly over the in-game panel could make it blink off and back. *After:* the overlay no longer skips a frame during fast mouse movement.
- **Paused camera retired.** *Before:* the desktop Paused camera button duplicated features the game now provides. *After:* it is gone from the Camera tab and File menu.

Full details: [0.6.20 release notes](releases/RELEASE_NOTES_0.6.20-alpha.md).

## 0.6.19 alpha - Timeline scrubbing and the smooth default

**0.6.19-alpha**

- **Scrub the Shot timeline without grabbing a camera.** *Before:* a press near a camera mark started moving it, so scrubbing was hard on a busy track. *After:* a plain drag always scrubs; hold **Alt** and drag a mark to retime that view, with the mark highlighted and its arrival time shown.
- **Smooth is the default curve again.** *Before:* new shots and captures started on spline. *After:* they start on smooth, and spline is one click away in the new **Path curve** selector in the Camera tab header; saved shots keep the curve they were saved with.

Full details: [0.6.19 release notes](releases/RELEASE_NOTES_0.6.19-alpha.md).

## 0.6.18 alpha - ReShade effect library setup

**0.6.18-alpha**

- **ReShade finds its shaders automatically.** *Before:* ReShade's menu could report no effect files and stay pointed at the game folder, so Dolly's bundled effects never loaded. *After:* Dolly registers the bundled shaders and any shader folder kept next to the selected runtime, so they load on the next ReShade start.
- **No more silent failure.** *Before:* Dolly could still say the shader library was ready while ReShade found nothing. *After:* it reports when no library was found, and **Browse FX library...** points at any other folder.

Full details: [0.6.18 release notes](releases/RELEASE_NOTES_0.6.18-alpha.md).

## 0.6.17 alpha - In-game camera editing, framing guide and spline motion

**0.6.17-alpha**

- **Edit camera views in the overlay list.** *Before:* retiming or adjusting a view meant switching back to the desktop. *After:* change a camera's time and bank directly in the in-game camera list, with edits streaming while you drag.
- **Drag camera ticks on the Shot timeline.** *Before:* retiming a shot meant typing times or nudging step by step. *After:* drag camera markers along the overlay timeline to place views where you want them.
- **Framing guide on a hotkey.** *Before:* nothing helped you check thirds or centering while composing. *After:* a clean thirds/cross grid toggles in the panel (Alt+G by default), and Escape closes the panel like F8.
- **Spline camera motion, now the default.** *Before:* moves could feel mechanical, and rotation channels could flatten against a key. *After:* a smooth spline runs through your keys by default, for new captures and for shots saved before this update; deliberate Linear choices stay Linear.
- **ReShade FX library recovery.** *Before:* if ReShade could not find its effect folder, its menu asked you to fix it and Dolly offered no way to. *After:* the bundled shaders and a shader folder beside the selected runtime are registered automatically, **Browse FX library...** covers anything else, and a missing library is reported instead of claiming it is ready.

Full details: [0.6.17 release notes](releases/RELEASE_NOTES_0.6.17-alpha.md).

## 0.6.15 alpha - Session lifecycle maintenance

**0.6.15-alpha**

- **Session maintenance.** *Before:* Launching, configuration recovery and cleanup shared tightly connected code. *After:* These responsibilities are separated and regression-tested, preserving the existing editing workflow.
- **Windows cleanup checks.** *Before:* A linked-folder safety test could be skipped without Windows symlink privileges. *After:* It also runs with a Windows junction, checking that cleanup leaves linked files untouched.

Full details: [0.6.15 release notes](releases/RELEASE_NOTES_0.6.15-alpha.md).

## 0.6.14 alpha - Editor maintenance

**0.6.14-alpha**

- **Familiar controls, easier upkeep.** *Before:* Shared controls and editor actions were maintained in several large, connected files. *After:* They have clearer shared owners, while your layouts, shortcuts, camera tools and saved settings stay the same.
- **In-game tools kept together.** *Before:* Panel and Bone Picker drawing shared a file with the graphics hook lifecycle. *After:* Their presentation is separated, with the existing input, resizing and cleanup behavior retained and checked against the previous version.

Full details: [0.6.14 release notes](releases/RELEASE_NOTES_0.6.14-alpha.md).

## 0.6.13 alpha - Mods load with Dolly again

**0.6.13-alpha**

- **Mods load with Dolly again.** *Before:* launching through Dolly replaced `gameinfo.gi` with Dolly's own configuration and dropped every mod mount, so skin and HUD mods were missing for the whole session. *After:* Dolly carries your installed mod mounts (Deadlock Mod Manager, Grimoire or a manual setup) into its temporary configuration, and your original file is still restored exactly on exit.
- **Uncompiled HUD files are still caught early.** *Before:* a stale loose Panorama file inside a mounted mod folder could crash the game before Dolly connected. *After:* Dolly names the exact file and refuses before changing anything.

Full details: [0.6.13 release notes](releases/RELEASE_NOTES_0.6.13-alpha.md).

## 0.6.12 alpha - F9 startup, panel timing and display scaling

**0.6.12-alpha**

- **F9 replay controls return after startup.** *Before:* Dolly could pause while Deadlock's opening sequence still hid the replay timeline and hero controls. *After:* Startup waits for the game's HUD transition to finish before pausing, so F9 can show the controls immediately.
- **A cleaner startup.** *Before:* Closing the startup console or resetting the editor while loading could open Dolly's panel too early. *After:* The panel stays closed until camera support is verified, while recovery shortcuts remain available.
- **The in-game panel scales correctly.** *Before:* Different rendering and window sizes could clip or misplace parts of the panel. *After:* Dolly scales its drawing and clipping to the actual render surface, keeping the panel correctly positioned without changing your resolution.

Full details: [0.6.12 release notes](releases/RELEASE_NOTES_0.6.12-alpha.md).

## 0.6.11 alpha â€” Replay graphics profiles, capture fixes and compatibility hardening

**0.6.11-alpha**

- **Choose recording graphics for Dolly sessions.** *Before:* Changing between gameplay and recording quality required manual settings changes. *After:* Save, import, preview and select named graphics profiles, with the actual previous settings backed up and restored after the game exits.
- **More reliable camera startup and editor recovery.** *Before:* Console camera startup could stall on an unnecessary refresh, and returning to the editor could hide the original readiness failure behind an obsolete instruction. *After:* Dolly first checks camera response, guides safe health-panel restoration and retains actionable readiness errors without prematurely closing the console.
- **Players capture and complete Depth exports.** *Before:* The current game's Players producer could be rejected, and automatically completed Depth takes could skip final output work or lose pending timing restoration. *After:* A reviewed scene/renderer profile fixes producer selection; export completion and verified restoration finish through the normal workflow. Players remains alpha with known appearance limits.
- **Stronger compatibility and release checks.** *Before:* Optional feature failures could block independent camera functionality, compatibility facts were duplicated, and source archives omitted native files. *After:* Feature failures are better isolated, reviewed definitions are generated consistently, and complete source packages are checked with a clean local build.

Full overnight changes, usage and validation limits: [0.6.11 release notes](releases/RELEASE_NOTES_0.6.11-alpha.md).

## 0.6.10 alpha â€” Game Follow and shot playback on build 6745

**0.6.10-alpha**

- **Game Follow reads the current player view correctly.** *Before:* selecting a hero could fail with "observer services object type differs (got null)." *After:* Dolly uses the verified observer-services field for build 6745 while retaining its player and replay checks.
- **Fix the health-panel check that blocked shot playback.** *Before:* the same outdated field left health-panel restoration pending, and starting a shot reported "Previous settings still need restoration." *After:* the check uses the current game layout so a valid hero view can finish restoration and unblock playback.

## 0.6.9 alpha â€” Deadlock build 6745, audio restored

**0.6.9-alpha**

- **Support for the newest Deadlock update.** *Before:* after Deadlock updated to build 6745, Dolly refused the new build. *After:* the native camera, automatic replay loading, Game Follow, particles, the damage/death filter and the cvar unlocker are reviewed for build 6745.
- **Game audio works again on the current build.** *Before:* clip audio was disabled after the soundsystem changed. *After:* the reviewed audio hooks are relocated and enabled for the current soundsystem.
- **Renderer diagnostics follow the current renderer.** *Before:* the optional renderer-pressure diagnostics stopped on the newer renderer. *After:* the reviewed layout is mapped for the current rendersystemdx11.

## 0.6.8 alpha â€” Game Follow for every hero

**0.6.8-alpha**

- **Game Follow works for every hero again.** *Before:* starting Game Follow on some heroes (for example Chrono/Paradox or Rat King) stopped with "observer object type differs" because their selected pawn uses the reviewed familiar/clone pawn class. *After:* the whole reviewed pawn family is accepted, so Follow attaches to those heroes too.
- **Clearer Game Follow errors.** *Before:* every object mismatch reported the same sentence. *After:* the message names the failing object (controller, pawn, services or selected player) and the observed class, so a genuine build mismatch is actionable.

## 0.6.7 alpha â€” Deadlock build 6742 and clean damage/death effects

**0.6.7-alpha**

- **Support for the newest Deadlock update.** *Before:* after Deadlock updated to build 6742, Dolly refused the new build. *After:* the native camera, automatic replay loading, Game Follow and health verification, the particle engine and the cvar unlocker are reviewed and enabled for build 6742.
- **Particles and clean damage/death effects on 6742.** *Before:* particle effects could be unavailable, and selecting a hero could carry their death grayscale and red damage vignette into Dolly's camera on the new build. *After:* effects render normally and the selected-player damage/death overlays stay out of Dolly's camera while it owns the view.

## 0.6.6 alpha â€” particle effects return and the F9 handoff keeps the replay UI

**0.6.6-alpha**

- **Particle effects show again on the current Deadlock build.** *Before:* effects like confetti could stop appearing after Deadlock updated to build 6731. *After:* they render normally again.
- **F9 keeps the replay controls available when the health display cannot be verified.** *Before:* pressing F9 could leave you without the replay timeline, HUD or cursor when the game view could not be checked. *After:* the replay UI and cursor return so you can pick a hero, and only the health display that cannot be verified stays safely hidden until it can be shown.

## 0.6.5 alpha â€” F9 stays reliable when the game view cannot be verified

**0.6.5-alpha**

- **F9 no longer stops on an unverifiable stock hero handoff.** *Before:* returning to the game with F9 could show "Saved spectator hero handoff remains pending" or a health-HUD camera error when the game's own spectator view was not a settled gameplay camera, for example while a replay target change was still settling. *After:* the replay UI and cursor return normally, the health panel stays safely hidden, and the saved hero is restored on a later handoff once a valid hero view exists. No HUD reveal is forced and original settings are retained.

## 0.6.4 alpha â€” Player lists, the replay timeline and the newest Deadlock update

**0.6.4-alpha**

- **Support for the newest Deadlock update.** *Before:* after Deadlock updated again, Dolly refused the new build and asked for a newer release. *After:* the native camera, automatic replay loading and the cvar unlocker are reviewed and enabled for Deadlock build 6731 (Steam build 25658155).
- **Bone Picker and Game Follow read player IDs again.** *Before:* the player list came up empty, so those cameras could not select a hero on the new build. *After:* the reviewed spectator-to-player chain is relocated for build 6731 and both cameras resolve the selected player again.
- **F9 brings the replay timeline back.** *Before:* pressing F9 returned the camera to the game but the demo overlay stayed hidden, so the timeline could not be scrubbed. *After:* F9 reopens Deadlock's replay UI and mouse cursor, and Stop still restores your original settings.

## 0.6.3 alpha â€” Sessions keep going through Deadlock's own assertion dialogs

**0.6.3-alpha**

- **No frozen session when Deadlock shows its own assertion dialog.** *Before:* the game's development build could stop behind a modal assertion window while a replay loaded or exited, which looked like Dolly had broken. *After:* Dolly quietly chooses the dialog's ignore action for its own launched game, and the session continues. The assertion text still reaches the game console and the session's stdout log.
- **Native depth of field checks the engine's shader support.** *Before:* the engine's native depth-of-field pass could use the missing-texture fallback when its shaders were disabled or stale. *After:* Dolly verifies the shader setting when native depth of field is first used, reloads the depth-of-field shaders when it must change that setting, restores the setting when you disconnect, and warns you when the game itself cannot compile the effect (which shows as a magenta/black checkerboard).
- **Support for the October 1 Deadlock update.** *Before:* after Deadlock updated, Dolly refused the new build and asked for a newer release. *After:* the native camera, automatic replay loading and the cvar unlocker are reviewed and enabled for Deadlock build 6728 (Steam build 25658155).

## 0.6.2 alpha â€” Launch recovery for protected gameinfo files and stale local UI files

**0.6.2-alpha**

- **Launch when `gameinfo.gi` is read-only.** *Before:* Steam verification or a modding guide could mark the file read-only, and Dolly's launch failed with "Access is denied" before the game started. *After:* Dolly swaps the file in place and restores the original bytes with the read-only attribute intact.
- **Launch after a Deadlock update with local UI files.** *Before:* the editing configuration still mounted retired addon paths, so a stale loose file such as an old HUD `hud.xml` could crash the updated game during startup, before Dolly could connect. *After:* the editing configuration matches the official mount list, and a launch names any uncompiled Panorama files still in the game folder instead of only reporting an exit code.

## 0.6.1 alpha â€” Anchored camera markers and a startup fallback for a missing preload

**0.6.1-alpha**

- **Steady saved-camera markers.** *Before:* camera boxes could deform and drift as framing, aspect or lens changed. *After:* markers keep the same anchored position and a consistent shape at any view, including path preview.
- **Startup when Deadlock's intro never appears.** *Before:* if the game never ran its hideout intro, no map/shader preload could start, Dolly waited out the full timeout and no replay loaded. *After:* Dolly stops the automatic check early, explains what happened and offers to load the selected replay without the preload check; the game session stays open.

## 0.6.0 alpha â€” In-game camera editing, Undo/Redo and current Deadlock support

**0.6.0-alpha**

- **Edit and recover cameras in-game.** *Before:* managing saved cameras meant returning to the desktop, and accidental edits were harder to recover. *After:* select, double-click to view, delete, Undo and Redo from Dolly's in-game camera list, with shared desktop history.
- **Keep the framing you captured.** *Before:* a custom lens could change after replay recovery even when camera coordinates matched. *After:* new captures retain lens metadata through playback, save/reopen and shot history.
- **Updated replay and camera controls.** *Before:* recent game updates could leave player lists empty or block a Follow-to-Bone handoff. *After:* reviewed build 6726 support restores the tested player lists and lets paused Follow transfer directly into Bone Picker.
- **Cleaner views and complete recordings.** *Before:* health-bar controls could be unavailable, repeated replay-clock values could create capture gaps, and adding audio could lose the final frame. *After:* updated health controls, corrected real-time frame admission and video-preserving audio muxing address those cases.

### Camera editing and history

The CAMERA tab now includes a selectable list of saved cameras. A single click
selects for editing without moving the view; a double-click jumps to that camera.
Delete removes only the selected camera. Undo brings it back, and Redo reapplies
the deletion. Desktop and in-game editing share shot history, including camera,
lens, attachment and effect data. New edits invalidate the redo branch; save/reopen
and dirty-state behavior are covered by regression checks.

Use Ctrl+Z to undo and Ctrl+Y or Ctrl+Shift+Z to redo while Dolly's panel is open.
History is for shot edits, not replay transport or external game configuration.
Playback, recording and active picker operations retain their editing guards.

### Framing, Follow and Bone cameras

Captured views now store lens information instead of relying on whatever lens
the game chooses after a replay restart. That information follows the shot through
preview, path interpolation, save/reopen and Undo/Redo. Existing shots remain
loadable, but an older custom-lens shot may need recapture to gain this metadata.

The recent Game Follow workflow remains in its own FOLLOW tab: choose a hero,
follow their aim, and adjust distance, shoulder and height. Right-click resets
the sliders, and the HUD option controls whether the native game UI is visible.
Follow and Bone are separate modes. Paused Follow can now hand directly into
Bone Picker without requiring Restore rig first. These changes build on the
Follow motion and HUD work shipped in the preceding releases.

Regular camera paths still hold their final view on completion. Explicit F9 or
Stop / restore uses the spectator handoff. Stop retains the selected slow replay
speed, and error dialogs once again request the standard Windows error sound.

### Deadlock updates, local demos and restoration

Reviewed native and Python compatibility profiles cover Deadlock build 6726
(Steam build 25639407). Unknown builds remain blocked. Automatic startup retains
the normal hideout, unlocker, preload and replay-camera handoff checks.

Player discovery was updated for the tested local `tv_record` replay, restoring
the Follow and Bone player lists. The editing session uses the reviewed editing
configuration while preserving the user's original `gameinfo.gi` byte-for-byte.
Separate video settings and autoexec files are not blanket-reset.

Read-only module verification now handles Windows' documented transient module
snapshot error with a bounded retry. Other failures still stop verification and
report the Windows error code. HUD restoration continues to require a verified
handoff rather than exposing an unsafe player panel.

### Look controls and particles

The floating health-bar toggle uses the current health-panel controls and restores
the saved values. The tilted hero health/ability panel remains a separate HUD
concern. Look-control readbacks and rollback handling were strengthened.

All eight particle presets and the tested quality-setting combinations looked
normal locally. Native DOF, Citadel DOF, Native DOF with Confetti and final effect
disable were visually checked. The reported black/purple checkerboard was not
reproduced on the affected user's exact installation or GPU; this release does
not claim a universal particle-material fix or reset users' graphics presets.

Glow remains available, but enabling it does not force outlines when the game
does not consider them eligible. Its visual effect was inconclusive in the
comparison scene and is not presented as a verified visual improvement.

### Video, audio and export fixes

Real-time capture no longer rejects an otherwise valid rendered frame solely
because the replay clock repeats. Fixed-step capture, backward-time rejection
and completed-path endpoint handling keep their separate safeguards. Genuine
missed timing slots are still counted; the fix does not invent replacement frames.

Adding game audio no longer uses a shortest-stream cutoff that could remove
the last video frame. Audio coverage checks still reject incomplete source audio.
The final three-second Color/audio test retained all 180 frames, reported zero
missed slots, preserved identical video pixels and timestamps through muxing,
and was visually accepted as smooth with aligned sound.

Color, World, Depth, Effects and Players were checked with bounded two-frame
takes. Players coverage and alpha output were inspected. These short checks do
not certify long recordings, every hero combination, every GPU or 4K performance.
Fixed-step bundled audio remains unsupported; use real-time audio recording and
export silent fixed-step layers separately.

### Validation and upgrade notes

The candidate passed 1,628 Python tests (16 skipped), 25 native tests, a relocated
portable-app startup check, and updater installation/rollback checks. Clean test
sessions restored original runtime/configuration state. The README, user-guide
introduction and quick-start documents now describe the current workflows.

Download the Windows x64 ZIP, extract the entire package and launch Dolly.exe.
Keep `_internal` beside it. Preserve shots and pending recovery backups when
upgrading. This remains an alpha for local replay editing; keep `-insecure` in
Deadlock's launch options while using Dolly. The repeated intro during shot
preparation stays visible until a true skip has been verified.

## 0.5.46 alpha â€” Automatic take validation and a complete source export

- Finished layered exports are validated automatically: Dolly checks the take
  folder for missing or zero-frame depth output, incomplete manifests, missing
  masters and decoded-audit mismatches, and logs either a clear pass or the
  exact problem. The check is read-only and never changes the export result.
- The source export now rejects an incomplete manifest: every shipped
  `dolly/*.py`, test, tool and packaging file must be listed, and the missing
  `tests/test_layer_modes.py` was restored to the archive.

## 0.5.45 alpha â€” Deadlock update 2026-09-25 (build 6701) compatibility

- The native camera accepts the 2026-09-25 Deadlock update: the client was
  re-reviewed offline, every reviewed camera function is unchanged, and the
  native bridge recognizes the new build by hash and signature.
- Automatic startup preload verification was re-reviewed for the new client.
  All reviewed code spans are byte-identical to the previous build, and one
  bounded live session confirmed the paused native editor, native camera
  recovery cycles and a clean exit with exact configuration restoration.
- The editing configuration review is refreshed for the new client hash, so
  one-click startup continues to work after the update.

## 0.5.44 alpha â€” Stability hardening and crash diagnostics

- Dolly now warns when a paused replay keeps committing memory, so a long
  paused edit can be saved and the session restarted before the engine runs
  out of memory.
- A console read failure now fails the affected request immediately with a
  clear reason instead of making later commands time out for their full
  duration.
- The interface keeps updating after an unexpected UI-callback error, and a
  burst of log messages can no longer grow the event queue without bound.
- If Deadlock is already running when Dolly fails to attach, closing the game
  still restores the original configuration automatically. Empty take folders
  and updater temporaries are cleaned up when a step fails.
- Cancelled layered exports finish cleanly instead of raising a confusing
  "lost the recording options" error after the run was torn down.
- A one-time runtime renderer check records the active renderer and warns when a
  native session is not actually DirectX 11.
- Added a read-only take validator: `python -m dolly.export_audit <folder>`
  flags zero-frame depth output (the missing/ALWAYS signature), incomplete
  manifests, missing masters and decoded-audit frame/timestamp failures.

## 0.5.43 alpha â€” Camera recovery and DOF controls

- Return to the editor after native camera release or an attach failure without
  getting stuck behind repeated camera-unavailable errors. Recovery clears only
  the live attach preview and preserves saved cameras and bone settings.
- Right-click values in either in-game Looks DOF card to restore Dolly defaults.
- Citadel DOF now starts with a usable aperture when none is authored. Switching
  DOF modes prevents range overrides from masking Citadel blur, preserves saved
  range curves, and keeps the shared master switch enabled for the active mode.

## 0.5.40 alpha â€” Copy error details from error dialogs

- Error dialogs now include a **Copy error details** button next to **OK**. One
  click copies the Dolly version, the failed operation and the exact error text,
  ready to paste into a support message instead of retaking screenshots.
- The dialog keeps its previous message-box layout and behavior; unused, nothing
  changes. Startup failures that occur before the editor window exists still use
  the original dialog.

## 0.5.39 alpha â€” Automatic hideout and verified preload startup

- Dolly advances the initial click-to-continue screen automatically, verifies
  that dashboard map/shader preloading has started and completed, then opens
  the selected demo through the existing replay and camera safeguards.
- Startup progress explains the preload stage. Missing evidence, unsupported
  game builds and timeouts cannot silently mark preloading complete.
- Hands-off startup passed local Native and Console tests. Users should let
  Dolly finish loading the hideout and demo without manually navigating menus
  or loading a replay. No frame-time or crash-rate improvement is claimed.

## 0.5.37 alpha â€” Select DirectX 11 for the Native editor

- Native replay launches now explicitly select DirectX 11. Previously a game
  using Vulkan could load the replay but time out waiting for the DX11 panel.
  The renderer flag applies to Dolly's local replay process; saved graphics
  settings are not edited. Console-backend launch behavior is unchanged.
- Verified locally: a Vulkan launch reproduced the reported panel timeout;
  the fixed launcher selected DX11 and opened the paused editor with input ready.
  This does not address unrelated memory-exhaustion or depth-export failures.

## 0.5.34 alpha â€” Crash reports that explain themselves

- Deadlock crash dumps are now included with diagnostics. Before, a crash wrote
  its dump beside the game executable, but the support ZIP searched only the
  game folder, so reports arrived without the dump. The newest dumps are now
  found and attached automatically.
- A crash while a replay is loading now reports the exit code in decimal and
  hex and explains that the replay may be one this game build cannot
  reconstruct, instead of only saying the game closed. The selected replay's
  map and recorded build are named when its header could be read.
- Diagnostics include the selected replay's header: recorded map, game build,
  patch version, demo version, and server/client names.
- Known limit: moving player-layer takes at 120 FPS with 1x export speed can
  miss shot frames on a busy machine. Dolly refuses the take instead of writing
  a bad layer; retry at a lower FPS or at 0.5x export speed.

## 0.5.33 alpha â€” Selecting a ReShade runtime works immediately

- Selecting a runtime DLL now takes effect immediately: the card remembers the
  path, so the next session can enable it automatically, and the status names
  the one remaining step (launch a replay, then press Enable ReShade). Before,
  browsing filled only the text box â€” the path was never saved, the status
  stayed "Choose a runtime DLL", and Enable stayed greyed until a live replay,
  which made a perfectly good DLL look rejected.
- **Enable ReShade** is pressable as soon as a valid runtime is selected, even
  before launching; pressing it without a session explains that a DirectX 11
  replay is required.
- Reported by a user whose runtime was not recognized: 0.5.32 shipped the
  diagnostics below, but the path was still only remembered after a successful
  enable, so the card never acknowledged the selection.

## 0.5.32 alpha â€” ReShade runtime diagnostics

- The ReShade card now says why a selected runtime cannot be used. When the
  saved DLL is gone â€” moved, cleaned, quarantined, or replaced with the folder
  it lived in â€” Dolly names the missing path and states that it never moves or
  deletes the runtime. Before, the card only said "Choose the 64-bit ReShade
  runtime DLL", which read as if Dolly had removed it.
- A runtime kept inside the Dolly folder is refused with instructions to move
  it somewhere of its own (for example `Documents\Dolly-ReShade`) and select it
  again: a portable update replaces the Dolly folder, so a DLL inside it can
  disappear between versions even though Dolly itself never touches it.
- Reported by a user whose runtime stopped being recognized after updating.

## 0.5.31 alpha â€” Play a shot that starts at a recorded-packet boundary

- **Play shot no longer fails when the first camera tick sits one tick after
  the replay's recorded packet.** Reported with a 45-minute replay: a camera
  captured at tick 52121 (one past the paused position) made Play wait 15
  seconds and abort with "the renderer has not confirmed a paused replay view",
  on both attempts. The engine's paused skip had reported "Demo Skipping ...
  from full packet 49921" and settled at tick 52120, one tick short of the
  request, while Dolly's renderer gate demanded a tick at or after the target
  and could never confirm.
- A skipped seek now nudges playback across the recorded-packet boundary once
  (resume then pause) and re-requires the exact tick. If the tick is still
  unreachable, Dolly starts at the recorded tick one frame earlier, holds the
  first camera over that instant and says so, instead of failing the whole
  playback. The renderer gate now only proves a fresh paused rendered view; the
  exact tick stays enforced by the console settle policy, and transport
  hiccups during reconstruction are retried inside the existing 15-second
  budget without swallowing identity errors.
- A seek that still cannot settle now names the tick the replay reached before
  reporting the renderer detail, so a stuck replay is distinguishable from a
  window that is not rendering.

## 0.5.30 alpha â€” Depth and layer exports at 4K

- Depth exports now work when the game renders the scene below the window size.
  With upscaling or resolution scaling enabled, the game's scene target is
  smaller than the recording (for example 2560x1440 for a 3840x2160 window);
  the scene selector used to require the recording size, skipped every frame
  and ended the take with `Recording ended before any game frame was captured`.
  The selector now verifies the reviewed scene target at its own resolution and
  captures the paired depth data at that size.
- The depth manifest records both sizes: `width`/`height` are the depth
  master's own resolution, and the new `color_width`/`color_height` fields are
  the paired color video's, so a compositor knows to scale. The depth preview
  keeps its matching half-resolution stream.
- The depth encoder starts with the first verified depth frame, so its raw
  input size follows the scene target instead of assuming the color size.
- A depth take that still captures nothing says so and names the scene it
  observed: the error reports the recording size, the verified scene size and
  the reason a reviewed target was rejected (for example multisampling or an
  unusable depth view).
- The scene selector keeps its failure-closed rules: within one frame the
  largest reviewed target wins, a smaller reviewed target cannot replace the
  chosen scene, and two different targets of the same size stay ambiguous.
- Reported case: a 3840x2160 depth take skipped every rendered frame
  (`scene-skip=256`). Every verified depth take so far ran at 2560x1440; the
  4K take now captures depth at the game's internal scene resolution with the
  color recording unchanged. Live 4K verification in the game remains
  outstanding.

## 0.5.29 alpha â€” Confetti rain and player POV export

- Add **confetti rain driven by the game's native particle engine**. Enable it
  in the Export tab or the in-game card, choose a spawn height between 100 and
  1500 units, and optionally have pieces despawn when they touch the ground.
  The camera-following volume uses Dolly's own packaged effect assets and
  leaves the game's files unchanged.
- Add **Player POV** export. Choose the game's spectator view, pause at the
  desired start, then record a bounded POV take with the shared export settings
  without replacing the shot's authored camera path. Color and paired depth
  takes are both supported.
- Fix the rain vanishing on longer shots. The replay clock's sub-frame wobble
  no longer resets the effects, so the rain stays continuous through pauses,
  seeks, and long camera moves.
- Double the close rain coverage (depth and width) at the same particle
  density, and widen the high-altitude volume so long camera paths stay filled
  with rain. All effects are released when a take ends or Stop is pressed.
- Verified in local replays: continuous rain across three stationary cycles
  and a long moving path, pause/resume, ground-contact mode, and one bounded
  5-second color+depth camera-path export with no lingering particles.
- Thanks to s34532 for the native confetti rain implementation.

## 0.5.28 alpha â€” Editing configuration and in-game camera reset

- Launch with Dolly's reviewed editing gameinfo so competitive framing and
  rendering overrides do not carry into replay editing. Back up the user's
  original bytes and restore them after unlocker initialization, with existing
  exit/crash recovery and external-change protection retained.
- Verify the editing configuration against the installed game build. After a
  game update, Dolly needs a matching reviewed editing configuration before
  launching; separate autoexec and saved video settings remain unchanged.
- Add **Reset camera path** to the in-game Camera card. Confirm **Reset here**
  to replace the camera views with the current view and replay start tick while
  keeping lens and depth-of-field tracks. The confirmation stays inside the game.
- Verified one local replay session with the supplied competitive configuration:
  aspect and model-detail overrides reset, the user-triggered native reset event
  preserved the current pose and DOF track, and exact configuration/preferences
  restoration and temporary deployment cleanup passed.

## 0.5.26 alpha â€” More complete player-layer exports

- Player-layer capture matches character parts to the data actually submitted
  for rendering, rather than data being prepared for a later frame. Recycled
  instance slots and mismatched ownership are rejected instead of silently
  producing missing or incorrect parts.
- Preserve the first selected character pass and supported material passes
  without a depth attachment. Start shader discovery before replay loading.
- Increase the shared player capture limit from 24 to 64 rendering passes per
  image. All detected player heroes remain eligible; exceeding the limit now
  rejects the incomplete output with an explicit error.
- Ownership checks copy 36 bytes per pass instead of entire multi-megabyte
  buffers. Captures retain exact identity and record validation.
- Check player-layer length limits before starting the color recording, and
  retain small capture reports in diagnostic ZIPs after game cleanup.
- Verified bounded local Rem and Seven captures, including automatic player
  detection and Seven alpha MOV encoding. Full moving-shot validation, the
  original user replays, and Rem's summoned companions remain follow-up work.

## 0.5.25 alpha â€” Hero bone cameras and attachment recovery

- Head and right-hand camera selection, replay playback and detach were checked
  on Holliday, Abrams, Rem, Yamato, Mo and Krill, Drifter, Lash, Graves, Wraith,
  Calico, Vindicta and Warden. Other heroes and bones remain experimental.
- Bone cameras resolve skeleton names from the selected hero's own model resource,
  including models with generated cloth joints. Other models' nearby name tables
  can no longer be selected by the old pointer walk. Model and pose-buffer changes
  are checked before applying the camera. Entity handles are rechecked so a
  recycled entity cannot silently replace the selected target.
- Eyes attachment no longer performs optional bone discovery. Native heartbeat
  monitoring remains responsive independently of model discovery work.
- Detach restores a usable free camera after an attachment failure. Failed camera
  entry clears stale ownership, and an explicit retry refreshes target resolution.
- Read skeleton count fields at their actual 32-bit width so adjacent bytes no
  longer cause intermittent valid-model rejection.
- Fixed a buffer overread in bone-name decoding. Diagnostic exports now include
  attachment selection, roster and bone catalog details.

## 0.5.24 alpha â€” One camera workspace and precise replay stepping

- In-game Camera combines replay playback, camera selection, a marked shot
  timeline, Seek here and path guides. The separate Replay tab and Between
  cameras card are removed; desktop replay management remains unchanged.
- Choose 1, 2, 5, 10 or 25 ticks, then step backward or forward while the
  current camera stays fixed and the panel stays open. The actual replay tick
  is shown. If a requested tick is absent from the recording, stepping uses
  the nearest recorded tick in that direction and reports the actual movement.

## 0.5.23 alpha â€” In-between shot editing and shared UI

- In-game **Camera > Between cameras** adds a shot-time slider and **Seek here**.
  Choose a time, then seek once to apply the replay time and complete shot view.
- Desktop **Seek replay** and in-game **Seek here** use the native pose when
  available, including rotation curves and framing, after the replay settles.
  The console backend retains its existing guarded fallback. Native seeking
  waits for fresh paused render frames before requesting console confirmation,
  avoiding requests lost during replay reconstruction.
- Both interfaces share dark cards, mint actions and compact attachment
  controls, with extra rotation and transition settings available on demand.

- Source transitions can ease into a saved camera over an adjustable duration,
  ending at its key time. Zero keeps the existing cut behavior. Both desktop
  and in-game Camera controls expose the setting.
- Shot-only and fixed-step recording drain their last pending frame even when
  the replay clock stops advancing at the shot endpoint.
- Weapon and named-bone selection reject reduced skeletons and incomplete name
  lists instead of silently treating their indices as render bones. Unverified
  rigs can be unavailable; Eyes remains the fallback.
- Body hiding rejects mixed instance batches and invalid identity offsets;
  incomplete hero draw coverage remains under investigation.

### Rotation framing curve and a scrollable inspector

- The desktop **FRAMING CURVE** card is now **FRAMING CURVES**: an editable
  **rotation** graph for **Pitch**, **Yaw** and **Roll** sits above the
  aspect-ratio graph. Dragging a point writes a per-camera override for that
  channel, the dashed line keeps the authored camera motion visible, hollow
  points mark cameras without an override, and **Reset** clears the channel's
  overrides. Saved shots keep the overrides, and preview, console playback and
  native playback apply them exactly like authored angles.
- Both graphs share one timeline: the mouse wheel zooms around the pointer,
  a right-drag pans, and a double-click returns to the whole shot, so a
  rotation move and the framing change at the same moment line up at any zoom.
- The Cameras inspector scrolls, so the camera-source, DOF and path cards stay
  reachable on smaller windows instead of falling below the bottom.

## 0.5.22 alpha â€” Layer takes stay independent

- Recording a World layer first hides the skinned objects, and the players
  capture never reset those flags: it armed against a scene with no characters,
  sealed no frames, and a failed take could leave the game showing only the
  world. The players capture now restores every scene class before it arms, and
  Stop / restore always shows the classes again; a failed restore raises instead
  of passing silently.
- Verified live by reproducing that order exactly: with the World hiding applied
  first, the players capture sealed 57 frames and encoded its alpha master.

## 0.5.21 alpha â€” Players-only layer export

- The **Players** layer records real players plus their weapons, attachments and
  carried objects, with NPCs and creeps left out, while the untouched world still
  occludes them and the layer keeps real coverage alpha in one fixed-step pass.
  The native bridge classifies every scene object's owner through the scene graph
  (scene object -> scene node -> owner pawn) with the game's live schema and
  records exactly the draws those objects produce.
- Supports the current September 17 client builds: the update re-tagged character
  input layouts and moved the draw/submit timing, so the capture pairs draws
  through the identity-buffer binding, accepts a one-frame submit lag, and
  validates every recorded draw against its owner's record read back from the
  GPU -- a draw whose record moved is dropped instead of trusted.
- A take that ends early (a replay returning to the hideout) or a stop request
  finishes the capture with the frames it already sealed instead of waiting out
  its whole budget.
- Verified live on the current build: a 57-frame fixed-step take captured 16-24
  validated draws per frame, previews show both players with their equipment and
  no world, and the native and Python suites pass (16/16 and 1157 tests).
- Re-verified against the September 18 client hotfix (Steam buildid 25379491):
  the pinned client, engine and tier0 modules are unchanged, so the reviewed
  17b profile still reports the build as supported and a fresh live take
  captured and encoded cleanly.

## 0.5.20 alpha â€” September 17 game compatibility

- Adds the reviewed compatibility profile for the September 17 client builds
  (buildids 25376188 and the 25379260 hotfix, client `d1ee16fcâ€¦`). Engine modules
  (engine2, tier0, scenesystem, rendersystemdx11) are unchanged between the two
  builds, and the scanner reports the game as supported. Capture, playback and
  export were re-verified live on the current build.
- The players-only layer export implementation is included but not enabled yet:
  the game update moved the render-side draw records its selection gates read, so
  the **Players layer** option stays disabled until those gates are re-derived and
  verified live. The world and effects layers are unchanged. Per-player (single
  pawn) selection is not part of this release.
- The ownership capture itself remains in the native bridge: it selects the exact
  draws produced by scene objects owned by player pawns, so a layer contains real
  players and their equipment (weapons, attachments and carried objects) while
  NPCs and creeps stay out, the world stays in the scene so scenery occlusion is
  preserved, and real coverage alpha arrives in one fixed-step pass. The research
  path behind it was proven end-to-end with ownership-verified, alpha-exact MOV
  proofs across 96, 192 and 256-frame fixed-step takes for several heroes,
  including the largest and smallest skeletons and an attachment-carrying phasing
  hero, with every captured frame paired against the color take's authored
  timeline.
- Verification behind this release: the capture is part of the native bridge
  binary (16/16 native tests) and the full Python suite passes (1156 tests).

## 0.5.18 alpha â€” Replay tick-rate alignment

- Replay-timed cameras now use the open replay's own tick rate from its
  `CDemoFileInfo`. Matchmaking replays are recorded at 32 ticks/second as well
  as 64; a 32-tick replay used to be treated as 64, so a shot's cameras arrived
  at the wrong replay moments. Reported case: a shot at 0.1x playback whose last
  camera missed the action it framed because the replay reached only half the
  authored ticks.
- A new shot adopts the detected rate. A saved shot that disagrees is offered a
  one-step retime when the replay is checked or opened, and **Retime to replay**
  in shot timing does it at any time. A capture that would mix two clocks is
  refused with instructions instead of writing a camera against the wrong one.
- Playback of a mismatched shot warns in the status line, and diagnostics report
  the detected replay tick rate.

## 0.5.17 alpha â€” Depth takes skip transition frames

- A depth take now skips presented frames that have no verified scene pass yet
  â€” for example a cleared scene target or a full-viewport `ALWAYS` depth write
  during a loading/transition frame â€” instead of failing on the first frame
  with `scene result=missing why=depth function=ALWAYS`. The skip is bounded
  and stops at the first captured frame; any scene failure after that still
  stops the take closed. Reported case: a 1920x1080 60 FPS take failed on its
  first frame (`frames_written=0`).
- Zero-frame diagnostics now include the transition-frame skip count
  (`scene-skip=` in the capture summary).

## 0.5.16 alpha â€” Depth guard and encoder diagnostics

- Keep a verified scene-depth frame when a full-viewport `EQUAL` depth write
  targets the chosen scene texture. An EQUAL test with writes can only store
  the depth value it compared against, so the exported depth cannot change;
  the frame stays ready with its verified calibration. A frame with no
  supported main pass still fails closed. This addresses the reported
  `why=depth function=EQUAL` depth-take rejection.
- Name the failing FFmpeg write stage (color pipe, depth sequence or depth
  pipe) and append a bounded tail of that process's stderr to the media error,
  so a stopped take keeps its cause after the temporary FFmpeg logs are
  removed during cleanup.
- Keep the Citadel glow choice across replay resets: the toggle remembers the
  disabled state and re-asserts it after the recovery that recording
  preparation performs, so a take started with glow off stays off.

## 0.5.15 alpha â€” September 16 Deadlock build support

- Support the September 16, 2026 Deadlock client (`client.dll`
  `472dad57â€¦`): refresh the reviewed compatibility profile, the bundled manifest
  and the generated native profile table, and rebuild the native helper against
  it. `server.dll` changed too; `scenesystem.dll`, `rendersystemdx11.dll`,
  `tier0.dll`, `engine2.dll` and `gameinfo.gi` are unchanged by this update.
- Re-verify the reviewed camera path on the new client: the main-view setup
  prologue, the sole caller, the `CViewRender` vtable, the globals pointer and
  the aspect source all re-resolve, the relocated-call list is unchanged in
  shape, and every view and field offset is identical; only addresses moved.
- Keep the reviewed `globals+0x30` clock fallback for the new client until a
  render-fraction observation is recorded for it, matching the rule that a
  clock-field review is never inherited across client hashes.

## 0.5.14 alpha â€” Package privacy and depth diagnostics

- Build the Windows package from an explicit file list that never includes
  runtime `logs/`, demos, recordings or staged update folders, so a folder that
  was run in place cannot distribute session journals; the source export already
  enforced the same rule.
- Name the observed depth comparison in the scene-depth rejection diagnostic
  (for example `why=depth function=LESS`), so a failed depth take identifies the
  offending pass from its own message instead of only reporting "depth function".

## 0.5.13 alpha â€” Safe health-bar toggle

- Restore the health-bar toggle to the two live-verified switches
  (`citadel_healthbars_enabled` and `citadel_unit_status_use_new`), written one
  command at a time. Writing `citadel_unit_status_enabled 0` or
  `citadel_hud_objective_health_enabled 0` while a replay renders hung the game
  with a DX11 device error (Windows logged an Application Hang and Dolly then
  reported that the build did not accept the switches), so those master
  switches are never touched. Exact prior values are still snapshotted and
  restored on the next press.

## 0.5.12 alpha â€” In-folder updates and smoother recovery

- Keep update downloads, staging and backups in a `.dolly-update-*` folder
  inside the Dolly folder instead of beside it; the next launch removes the
  folder once the update completes or rolls back safely, including legacy
  folders that older releases staged next to the installation.
- Reuse an already-downloaded verified package when an update is deferred or
  retried, so the same release is not downloaded again.
- Back up and replace a locally modified managed application file (for example
  a hand-built native DLL) instead of refusing the update; a failed startup
  check still restores it through rollback.

## 0.5.11 alpha â€” Live replay speed and health-bar master

- Make **Playback speed** apply immediately: changing it in-game or on the
  desktop updates the replay's demo timescale while a replay is playing or
  paused, so heavy-effect shots can be reviewed in slow motion without
  restarting. Stop / restore still returns a Dolly-owned speed to 1Ã—, and the
  update rate still requires a stopped shot.
- Rework the health-bar button as **Toggle health bars**, a master hide/restore
  for unit, HUD and objective bars (`citadel_unit_status_enabled`,
  `citadel_healthbars_enabled`, `citadel_hud_objective_health_enabled`). It
  snapshots the exact prior values, verifies the readback and restores them on
  the next press. The old style switches are no longer touched and bar glow
  stays with **Toggle Citadel glow**.

## 0.5.10 alpha â€” Citadel controls

- Add in-game Camera-tab buttons under Clear ragdolls: **Toggle Citadel glow**
  (boss/player/trooper glow switches plus health-bar glow), **Healthbar
  Toggle** (health bars and the new unit-status mode) and **Near player
  opacity fix** (full opacity on the near-player camera fades). Each toggle
  reads the current value before flipping.
- Rename the native DOF card to **Native Depth of Field** and add a **Citadel
  Depth of Field** card to the in-game Lens tab: an Enable DOF switch
  (`r_citadel_depthoffield_enable` with `r_depth_of_field`) and sensor-size
  and focus-distance sliders on the engine's documented bounds (0.5â€“3, 0â€“10000
  with a logarithmic focus scale).
- Mirror the Citadel DOF card on the desktop Camera tab. Sliders author the
  shot at the playhead and apply it through the existing paused preview, so
  values save to Effects and play back through the native effect binder.
- Keep ReShade depth effects working while the game is online. ReShade pauses
  its add-on events and depth detection after it sees network traffic; Dolly
  now publishes its own verified scene depth from its Present path instead of
  the gated event, so MXAO and similar shaders keep working without renaming
  the game executable. While events are paused, capture waits and the ReShade
  status explains why instead of stopping the runtime.

## 0.5.9 alpha â€” Export flow wording and launcher notes

- Clarify the layered export flow in the Export panel: the color video records
  first, ticked passes are extra takes that follow automatically, and the
  status line announces that handoff. Refresh the user guide's export section
  and its availability notes.
- Put the **In-game capture** switch on the Library page beside **Open replay
  in Dolly** as well as the Cameras toolbar, so it no longer requires the Full
  editor switch.
- Clarify launch-safety wording: Dolly refuses to launch or connect unless it
  started the game process itself and always passes `-dev -insecure -console`.
  The `-insecure` launch-option advice protects the temporary plugin-mount
  window, not a supported way to attach to a manually launched game.

## 0.5.8 alpha â€” Export fixes, ReShade depth and crash dumps

- Keep each new export take beside the take tree instead of nesting it inside
  the previous take folder, and log the alpha master path when a layer combine
  finishes.
- Collapse duplicate and stale bundled ReShade search paths so the effect list
  stops showing each bundled shader several times.
- Publish the verified scene depth to ReShade's `DEPTH` semantic while its
  runtime is active, so depth-based effects such as MXAO can work. The bundled
  presets set the reversed-projection definitions.
- Compact the native scene observation history per target instead of dropping
  the oldest events when the per-frame budget fills, keep the frame's verified
  calibration when a supported scene pass has no per-view constants instead of
  failing the take, and report the rejection reason, last event and scene
  target count for the frame being captured rather than a stale reason.
- Include the newest Deadlock breakpad minidumps in exported diagnostics.

## 0.5.7 alpha â€” Wireframe-matched controls and manual builds

- Match the desktop and in-game panels to the wireframe layout.
- Keep Windows builds manual and fix updater handling for short install paths.

## 0.5.6 alpha â€” Embedded updates and launcher-first desktop

- Show the startup update check from Dolly.exe itself.
- Move the desktop to the launcher-first layout with Camera, Lens and Export
  panels.

## 0.5.5 alpha â€” Depth master, layer takes and verified updates

- Record an optional paired depth master beside the color video: a 10-bit
  ProRes `.mov`, an optional float EXR sequence and a normalized preview video.
- Record isolated world, players and effects layer takes. Players and effects
  use black and white matte passes combined into an RGBA alpha master.
- Add verified public-release updates that preserve settings, shots and
  external tool paths.
- Fix scroll-wheel framing anchoring and show a dialog when a background take
  fails.

## 0.5.4 alpha â€” Recorded-shot metadata and stability

- Write `<video>.shot.json` next to a recording that contains a native shot:
  exact first/last encoded frame, replay time, fps, fixed-step flag and frame
  counts. Purely additive metadata; the video is untouched.
- Wait for the recorder to report recording before a prepared native shot
  starts, and stop cleanly on timeout, cancellation or a terminal state.
- Bundle a locally built cvar unlocker that removes its two owned commands on
  Disconnect and fixes SDK interface-storage clearing; the normal-quit access
  violation is removed. MIT notice, patches and provenance are included.
- Add the tested live-depth ownership contract (default-off) ahead of the
  opt-in depth export.

## 0.5.3 alpha â€” Compatibility scanner and game-update profiles

- Add `native/profiles/manifest.json` as the single source of truth for
  accepted `client.dll`, `engine2.dll` and `tier0.dll` hashes, shared by the
  Python launcher, the native bridge and the packaging tests.
- Add `dolly/compatibility.py`: every launch hashes the installed modules and
  classifies the build as supported, incomplete or unsupported, with the
  observed hash, the reviewed date and a newer-than-reviewed hint. No network
  access and no pip dependency at runtime.
- Report an unrecognized build through `_verified_native` before any game file
  or process is touched, and add a **Check game build** action to the Advanced
  launch dialog.
- Add `native/src/dolly_compat_generated.hpp` (generated profile table) and an
  AOB wildcard fallback in the native bridge. Exact SHA-256 matches stay the
  fast path. A signature match must be unique, all camera symbols must
  re-derive (caller, CViewRender RTTI vtable, SetGlobals pointer, aspect-source
  interface) and the reviewed prologue must survive, or the build stays blocked.
- Add reviewed support for the September 11 `client.dll`. Main view setup,
  caller, vtable, globals and engine-client pointer all relocated by consistent
  deltas with byte-identical view field offsets; `engine2.dll` and `tier0.dll`
  are unchanged.
- Add `tools/generate_profile.py` (the packer): it locates every client symbol
  from the installed binaries, carries forward engine/tier0/effects, writes a
  reviewed profile, refreshes the manifest and emits the native header.
- Add portable wildcard-scanner tests and compatibility scanner tests. Retain
  the camera hook, interpolation, recording and ReShade behavior.

## 0.5.2 alpha â€” 120 FPS recording

- Added 120 FPS alongside 30/60 in Export, command transport and the native encoder.
- Added 120 FPS cadence, protocol, controller and Windows MP4 metadata regressions.
- Corrected Export help text: returning to desktop controls does not finish recording.
- Retains the 0.5.1 recording handoff fix and existing camera/ReShade integration.
- Depth, hero-only and world-only exports require further renderer integration and are not shipped in this build.

## 0.5.1 alpha â€” Recording handoff

- Recording follows the verified native session, independently of manual camera input.
- Transient camera readiness changes and returning to desktop controls no longer finish an active MP4.
- Finish recording saves the file; disconnect and expired session heartbeat retain automatic finalization. Resizing still finishes recording.
- Added a Windows Present/encoder regression for camera handoffs and focus changes.
- Camera movement, interpolation and ReShade API remain unchanged.

## 0.5.0 alpha â€” MP4 and ReShade

- Real-time, video-only H.264 MP4 capture at 30/60 FPS and current SDR game resolution.
- Bounded GPU/CPU queues, encoder worker, missed-slot reporting, exclusive output creation and finalization on stop/focus loss.
- In-game recording controls; desktop output path, frame rate and bitrate.
- Optional ReShade manual runtime, color effects, clean capture before its UI, and configurable F11 menu access.
- ReShade loading runs outside the camera worker; configuration stays outside the game.
- REPLAY home heading. Camera hook, interpolation and timing remain unchanged.
- Fixed-step rendering, audio, depth-dependent ReShade shaders and separate layer export are not included.

## 0.4.8 alpha â€” Recorded packets and frozen native preview

- Read a bounded, cached index of completed Source 2 packet records. Native
  shot starts between packets explicitly seek the next indexed packet and
  retain the existing exact pause/tick checks. Unknown, incomplete or changing
  files keep strict seeking. Tick-zero behavior remains unchanged.
- Evaluate camera and effects at the actual start on the saved timeline and
  report the skipped fraction. Reject starts beyond the authored shot end.
- Prepare frozen native previews directly from confirmed paused render
  telemetry, with no same-tick seek or console position calibration.
- Retain at most 120 view observations outside playback too, using the same
  monotonic clock as input/graphics diagnostics. No additional game reads.
- Document the camera-cache consistency lead, optional ReShade integration
  and Stage 3 export design. The native DLL/hook is unchanged; the renderer
  slowdown and overflow are not fixed here. General legacy calibration remains
  strict, and deterministic export still needs preroll for sparse recordings.

## 0.4.7 alpha â€” Paused flight return and replay names

- Closing F8 on a paused held/completed camera requests the acknowledged Flight
  handoff. It no longer claims movement input while manual flight is inactive.
  Active paths and frozen previews keep playing; busy transitions keep the panel.
- Wait for two fresh, stable paused views before positioning the spectator at a
  finished shot. Delayed pause acknowledgement no longer uses a stale running
  tick as its baseline. A later replay change still blocks the handoff.
- Match custom replay names with or without their final .dem suffix throughout
  startup and native playback, preserving dots. Other suffixes cannot alias the
  selected replay. The reported tv_record-specific rejection is not reproduced.
- Timestamp bounded input and graphics observations using one monotonic clock,
  retaining them after game closure for comparison with future slowdowns.
- The supplied particle/material DLLs match the earlier crash dump. They do not
  establish a safe renderer fix; severe slowdown and buffer overflow remain
  unresolved. Camera interpolation and render-time evaluation are unchanged.

## 0.4.6 alpha â€” Startup mouse handoff and source cleanup

- Apply the same explicit game HUD/cursor handoff on first flight and F9 return,
  preserving the pre-edit values for Stop / restore.
- Reconcile cursor confinement when the first camera view becomes ready, from
  the control worker. Preserve held movement and accumulated mouse input.
- Add optional raw-mouse/cursor diagnostics and distinguish guide/panel drawing
  time from time spent inside the original game Present call.
- Format owned C++ sources consistently with a pinned formatter, protected
  token/literal checks and an idempotence check. Vendor sources stay unchanged.
- The reported DX11 vertex-buffer overflow remains unresolved. No renderer
  allocation limit, camera interpolation or playback clock is changed.

## 0.4.5 alpha â€” Path guides, playback controls and range DOF

- Add numbered, projected camera guides and the authored spline in paused
  flight. Highlight the selected camera and hide guides during playback,
  console use, the game UI and loss of focus. F8 toggles Show path guides.
- Share in-game playback speed and Updates / s with the desktop controls.
  Native camera/effects still update at render cadence.
- Clear dropdown commit highlighting while preserving text editing and focus.
- Add synchronized r_dof_override_ranges and the related override controls,
  with four-value keys/restoration and a Range DOF preset.
- Include a readable/JSON supported-camera-cvar list in the portable package.
- Keep the established camera clock, interpolation and paused flight behavior.
  Expanded in-game curves remain Stage 2; export remains Stage 3.

## 0.4.4 alpha â€” Windows build correction

- Write BOM-bearing cleanup test fixtures explicitly as UTF-8 and compare the
  helper's normalized Windows path, including temporary folders with 8.3 names.
- Wait for the test cleanup helper to exit before removing its temporary
  directory. Application behavior and the native DLL are unchanged.

## 0.4.4 alpha â€” Session cleanup and crash diagnostics

- Remove generated plugin folders after the game exits, including when Dolly
  closes first. A background helper waits on the exact launched process and
  exits after cleanup; it does not load plugins or start another game.
- Retry cleanup for restored sessions and marked leftovers from older portable
  folders. Preserve current game search paths, external edits, unknown files,
  links, diagnostic logs and recovery backups.
- Add bounded, read-only DX11 retirement-queue and overlay observations to
  diagnostics. Retain the latest samples when the game exits or crashes.
  Unknown renderer builds skip the private probe without disabling the camera.
- Add sustained graphics-resource lifetime checks to the Windows build gate.
- The reported DX11 vertex-buffer overflow is still unresolved. Camera paths,
  render timing, paused movement and mouse handling are unchanged.

## 0.4.3 alpha â€” HUD visibility and overlay input

- Returning from F9 hides both the replay controls and the character HUD.
  Opening F9 shows them again with game mouse interaction. Stop restores the
  original HUD/cursor values.
- Read original UI settings once and apply each return transition once,
  removing repeated console writes during flight entry.
- Keep Win32 mouse-capture/cursor changes out of the Present input queue.
  Hidden Dolly panels no longer receive mouse releases intended for Deadlock.
- Preserve the existing native camera interpolation and frame-synced effects.

## 0.4.2 alpha â€” Replay UI, capture and restart fixes

- F9 explicitly shows the replay HUD and releases the game cursor. Returning
  hides the replay controls before native flight takes over. Unsupported
  console commands are no longer mistaken for confirmed capabilities.
- F7 returns from the console to the previous UI. F8 returns to Dolly's panel.
  Alt-tab preserves input ownership; Stop restores the original HUD/cursor.
- Capture while replay time advances keeps the in-game keypress pose and tick.
  Desktop capture waits for a fresh paused rendered view. Both leave the
  replay paused, and capture after P restores native manual movement.
- Restart shots beginning at tick 0 when the replay explicitly identifies
  tick 1 as its first seekable packet. Camera and effect time start at the
  corresponding fraction of a second; saved keyframes are unchanged.
- Keep native path interpolation, frame timing and DOF evaluation unchanged.

## 0.4.1 alpha â€” Native editor startup and controls

- Wait for the paused replay view, DX11 panel and native input before entering
  flight, including when the launcher is in the foreground. A failed entry
  keeps the panel's console, Stop and retry actions live.
- Preserve held-key state when switching input ownership, preventing repeated
  F7/F8 toggles from one press or duplicate input messages.
- Match the in-game panel to the desktop palette with proportional text,
  grouped controls, a prominent capture action and a compact header.
- Select Replay timing by default and disable interval spacing until Timed
  shot is selected. Capture still uses the native press-time pose and tick.
- Keep the source packaging independent of local authoring context files.

## 0.4.0 alpha â€” Stage 1 connected editing

- Fix the Windows build's startup-test path comparison for short TEMP names
  such as RUNNER~1. The test checks the resolved, quoted replay path and keeps
  unlocker-before-replay ordering checks. Application behavior is unchanged.
- Add Home, Replays and Keybinds pages while retaining Dolly's existing style,
  camera/effect editing and supplied logo.
- Add one-click Play replay: connect to the launched process, require rendered
  pre-replay readiness and unlocker registration, confirm cvar_unhide once,
  then load the selected demo, pause it and enter native editing. Retain manual
  startup actions under Troubleshooting and provide cancellation/progress.
- Add saved action bindings, keyboard/mouse assignment, conflict checks,
  movement speed and mouse sensitivity. Migrate prior capture preferences;
  reserve F7 for console access. Validate additive display launch options while
  retaining -dev -insecure -console and the managed startup sequence.
- Add native paused movement and mouse look in the rendered camera callback,
  avoiding repeated console position writes and paused spectator-height
  calibration. Capture from the native event's displayed pose; taking a key
  does not stop manual flight.
- Add a DX11 in-game panel sharing the desktop project: capture/replace, saved
  views, replay and path controls, movement speed and input-mode switching.
  F8 opens the panel, F9 returns to the original game UI, F10 enters flight,
  and F7 gives the console input ownership before typing begins.
- Add input focus/lifecycle handling, event acknowledgment, retained camera
  poses during relative seek and explicit release before replay seeks.
  Preserve existing authored path interpolation and native DOF phase behavior.
- Introduce native bridge ABI 3. Build and extract a complete matching Windows
  package; earlier helper/editor combinations are not compatible.
- Include a Stage 1 manual test checklist. The new Windows/Deadlock workflow
  and ReShade coexistence remain unverified in the Linux development environment.
  In-world path markers, expanded in-game curves, video export and separate
  depth/world/hero/effect passes remain later stages and are not included.

## 0.3.13 alpha â€” complete September 9 module compatibility

- Add the supplied engine2.dll and tier0.dll builds to the reviewed fingerprints.
  Existing reviewed modules remain supported; unknown binaries remain blocked.
- Verify engine mapped sections differ only in debug metadata. Verify 3,530
  saved tier0 instructions, including the full typed setter, and inspect the
  current lookup/data-accessor ABI and unchanged interface slots.
- Report all mismatching game module names together in the launcher.
- Keep native camera and DOF timing, movement and interpolation unchanged.
- Distribute a complete source package, including native DOF sources/tests;
  this update does not depend on applying earlier incremental ZIPs.

## 0.3.12 alpha â€” September 9 client compatibility

- Support the reviewed September 9 client.dll alongside the September 7 build.
- Verify both complete camera functions against the previous disassembly: only
  six original calls moved to relocated helpers. Verify the relocated aspect
  helper retains its instructions and absolute import/data targets.
- Keep native camera/DOF timing, interpolation, offsets and ABI 2 unchanged.
- Keep exact engine2.dll and tier0.dll checks; unknown builds still stop before
  game configuration is modified. See GAME_UPDATES.md for update guidance.

## 0.3.11 alpha â€” native DOF curves

- Compile seven verified DOF controls with the camera path; evaluate them at
  the same main-view phase using typed native setters and immediate readback.
- Support fixed values, smooth/linear numeric curves, stepped switches and
  restore overrides. Reject unsupported native effect tracks before playback.
- Keep final camera/DOF held together until Play or Stop. Restore native effect
  snapshots on release, fault or expired editor heartbeat.
- Add tier0 fingerprint/interface checks and bridge ABI 2. Rebuild the complete
  Windows package; old editor/helper combinations are rejected.
- Add parser/parity, transport, replay lifecycle and native callback regressions.
  Camera clock/curve math, manual paused movement and unlocker startup remain.

## 0.3.10 alpha â€” restart a finished native shot

- Keep an unsettled final spectator handoff as a held view, not a failed shot.
- Play and Stop release the old native override with acknowledgement before
  seeking or restoring settings; neither requires that frozen spectator to
  converge. Reset stale position calibration on explicit release.
- Preserve strict handoff checks for competing manual camera writers.
- Add repeated-play, pause/stop and failed-release regressions.
- Native DLL, render callback, interpolation and paused movement are unchanged.

## 0.3.9 alpha â€” Windows native connection build fix

- Fix the confirmed Windows-only test/startup error: Python looked up
  `InterlockedExchange` as a kernel32 DLL export, which was unavailable.
  Export and call three compiled atomic wrappers from DollyNative.dll instead.
  Keep atomic memory barriers and shared-memory ABI 1.
- Verify the helper hash, x64 DLL format and protocol before using its exports;
  report incomplete or mixed-version packages clearly. Loading the helper in
  the editor does not call its game factory or install camera hooks.
- Require the atomic exports in the Windows packaging check. Retain and extend
  the real Windows named-memory test; add portable binding/error regressions
  and C++ atomic return-value/high-bit checks.
- Show a bounded test-log tail in Actions when Python regressions fail, while
  keeping the complete diagnostic artifact and stopping the build on failure.
- Camera paths, native timing, hook locations, manual paused movement, unlocker
  sequence and game compatibility fingerprints are unchanged from 0.3.8.

## 0.3.8 alpha â€” experimental native main-view camera

- Add a Native (experimental) camera driver selected before launch. Evaluate
  the complete saved path in the game's main-view callback, after normal camera
  setup and before the view matrices. XYZ, rotation and aspect zoom no longer
  rely on repeated console camera commands during native shot playback.
- Use the verified fractional game clock for replay shots and a high-resolution
  elapsed clock for frozen previews. Preserve existing spline shapes, shortest
  rotation, zoom interpolation and exact endpoints. The optional external
  smoothing filter remains available with the Console driver.
- Support only the exact client.dll and engine2.dll builds supplied for this
  investigation. Fingerprints, function bytes and view identity are checked
  before camera ownership. A game update requires a verified native profile;
  Console remains selectable before launch. No Valve DLL is distributed.
- Arm the native path before demo_resume. Hold the last view while verifying
  that the underlying spectator camera has caught up before releasing control.
  Manual paused flight, capture, preview and position calibration are unchanged.
- Keep the unlocker-before-replay startup, -dev/-insecure requirements and
  recoverable game configuration. Stop overriding if the editor disappears,
  the replay changes, the view is unsupported or replay time jumps.
- Add native telemetry, shared-memory protocol checks, C++/Python curve parity
  tests and a Windows callback smoke test to the executable build workflow.
  DOF and other effect cvars still use console updates at sampled native phase.
- Native helper cross-compiles for Windows x64. Actual game rendering,
  responsiveness and visual smoothness remain unverified pending user testing;
  this is an experimental alpha, not a demonstrated jitter-free release.

## 0.3.7 alpha â€” experimental shared playback smoothing

- Add Off, Light, Balanced and Strong smoothing under Shot playback. Balanced
  is the default for each editor session; the choice is not saved in settings
  or project files. Choose before Play shot; a running shot keeps its choice.
- Smooth the shared playback time over real-time windows of 0/80/160/280 ms.
  Steady motion adds approximately 0/40/80/140 ms of camera delay relative to
  replay action. Position, rotation, aspect and DOF/cvar tracks evaluate
  together on the authored path; Step tracks remain discrete.
- Let the filtered camera finish smoothly at the endpoint. Off retains the
  0.3.6 command sequence and endpoint fix. This update is cumulative for 0.3.5
  users; manual paused-camera movement, preview and capture remain unchanged.
- Add filter, playback and GUI regression coverage and smoothing diagnostics.
  Native improvement is not yet verified; compare the same 0.1-speed, 120 Hz
  shot with Off, Balanced and Strong before publishing. The console filter
  cannot guarantee smooth delivery inside Deadlock's renderer.

## 0.3.6 alpha â€” smooth the last fraction of path playback

- Remove a forced final-key jump when the replay reaches the end tick before
  the continuous camera clock reaches the final key. Complete both before
  normal pause/HUD restoration, with a bounded wait for the remaining camera
  movement. The supplied 0.3.5 recording showed about a fourfold final yaw step.
- Preserve the exact final camera/framing values and stop on a failed finish,
  cancellation, replay identity change or an externally initiated large seek.
- Keep paused-camera preparation, movement, focus handling and the verified
  0.3.5 seek correction unchanged. The low paused-update average in diagnostics
  includes idle time and does not establish slow active movement after Alt-Tab.
- Keep the authored position/rotation/framing curves and normal playback clock.
  This change targets the measured endpoint bump; it does not establish a fix
  for all mid-path renderer or recording judder. Native verification is pending.

## 0.3.5 alpha â€” recover from a paused refresh landing two ticks late

- Correct the 0.3.4 paused-controls startup failure seen in all five supplied
  attempts. The backward refresh succeeded, but its forward return stopped two
  ticks late, preventing original-view restoration and all manual translation.
- After three unchanged observations one or two ticks past a seek target,
  reassert pause, confirm the replay and position, and retry that exact target
  once. From the overshoot this is a backward seek. Keep the original polling
  deadline and require six exact target readings across a further pause.
- Ignore transient ahead readings; do not retry large or alternating offsets.
  Cancellation, changed demos and unexpected movement during confirmation stop
  recovery. A failed retry or weak camera response still blocks camera controls.
- Preserve correction evidence in diagnostics, including the original samples,
  observed overshoot and requested target. Keep 0.3.4's high-resolution motion
  clock and the existing camera paths, bindings, logo and Windows build recipe.
- Add transport-level regression tests for the observed seek behavior, original
  view restoration, saved-camera switching and movement in both directions on
  every axis. Native 0.3.5 behavior still needs a rebuilt Windows EXE and game test.

## 0.3.4 alpha â€” paused camera recovery and precise rotation timing

- Use the high-resolution performance clock for every camera movement,
  replay-clock sample and frame deadline. Windows Python 3.12's coarse clock
  produced repeated poses followed by 15/16 ms steps in the supplied EXE log,
  even with the high-resolution wait timer enabled.
- Refresh paused camera state with one adjacent-tick seek and a verified
  return to the original tick. Preserve the captured or selected camera view,
  then require the existing direct XYZ movement and return check. A same-tick
  seek alone did not reset the weak spectator response in the diagnostics.
- Allow one such recovery for a failed position check after normal Play/Seek.
  Cancellation, changed demos and lens errors do not trigger retries. A camera
  that still moves only partway remains blocked; correction bounds are retained.
- Let the first Capture after an external replay seek measure the new view.
  Retire stale paused-movement preparation and require fresh calibration before
  further manual movement. Reject a replay changing during the capture itself.
- Export motion-clock implementation/resolution and both refresh seeks in
  diagnostics. Retain authored path/rotation/framing interpolation and the
  previous Windows build-test corrections. Native 0.3.4 verification is pending.

## 0.3.3 alpha â€” build fix 1

- Correct six test failures caused by Windows expanding temporary-directory
  short names such as `RUNNER~1` into their canonical long paths. Continue
  checking the complete expected log paths and replay command.
- Exercise separator rejection without trying to create filenames containing
  quotes or control characters that Windows forbids. Keep real-file command
  checks for semicolons and plus signs; also cover carriage return and NUL.
- Pass all 460 local tests. A separate filesystem-assumption reproduction
  fails with the original six failures/one error and passes all seven repaired
  cases. This is a Linux simulation, not a completed Windows executable build.
- Change four test files and two documentation files only. Retain the existing
  Windows test/build/icon/GUI gates, executable version, application and assets.

## 0.3.3 alpha â€” executable packaging

- Add a Windows x64 PyInstaller recipe for direct `Dolly.exe` startup, with
  embedded supplied logo, version resources and bundled Python/Tcl/Tk.
- Keep portable logs and recovery journals beside the executable; resolve
  bundled resources separately. Own windowed startup logging in the same
  process, avoiding a recursive Python bootstrap or an extra console window.
- Isolate the external game's DLL search environment from the frozen runtime.
- Add File-menu recovery and `Dolly.exe --recover`, using existing recovery guards.
- Add a Windows Actions build with source regressions, PE/icon verification,
  and actual relocated bundle/editor smoke checks before producing ZIPs.
- Organize the source for GitHub with a concise README, user/build guides,
  explicit source archive list and ignored runtime/build data.
- Keep 0.3.2 camera timing, curves, paused movement and bindings. The native
  Windows build is prepared but was not executed in the Linux authoring workspace.

## 0.3.2 alpha

- Replace tick-edge camera-clock snaps with gradual phase correction shared by
  position, rotation, aspect and cvar curves. Retain bounded prediction and
  explicitly apply the final key when the replay reaches the shot end.
- Wait for repeated exact seek-tick observations before and after reasserting
  pause. A transient adjacent tick no longer causes the observed start failure.
- Refresh the current replay tick before paused camera preparation, retaining
  the visible pose captured before that refresh. Require a direct XYZ response
  and verified return; reject a weak paused response before continuous flight.
- Read back visible position periodically during paths and manual movement.
  Stop sustained large drift rather than accumulating an unseen camera target.
  Preserve independent startup calibration and bounded frame traces in exports.
- Use a dedicated high-resolution Windows frame timer when available, with
  bounded cancellation and normal event-wait fallback.
- Preserve saved shot timing/curves, capture bindings, logo, startup repair and
  the dev/insecure launcher. Pass 441 automated tests. Native Deadlock
  verification remains pending.

## 0.3.1 alpha

- Fix the reported Windows `Permission denied` error opening Dolly_startup.log.
  End the batch launcher's log redirection before starting the Python bootstrap,
  so it can open the output file and pass its handle to the hidden editor.
- Keep bootstrap launch errors recorded with a best-effort append after handle
  cleanup; retain the visible console error if the log is genuinely unwritable.
- Add regression coverage for both batch interpreter branches and log-write
  failure. Extend the existing error test to verify persistence.
- Retain 0.3.0 camera controls, saved shots, bindings, framing and supplied logo.
- Pass 407 automated tests. The full native Windows launch needs a local retry.

## 0.3.0 alpha

- Add a nonmodal Paused camera panel for switching saved views at the current
  replay moment. Apply camera pose, aspect and cvar-track values without seeking
  to the camera's authored arrival time or resuming the replay.
- Add manual camera movement independent of replay time, with GUI movement
  buttons and optional Windows in-game keyboard flight. WASD follows the camera,
  Space/Ctrl changes world-Z height, arrow keys turn, Shift boosts translation
  fourfold and Escape ends flight. Expose move and turn speeds in the panel.
- Check the selected replay and fixed tick before and after camera updates;
  stop if the tick changes or its state becomes unreadable. Reuse the paused
  position calibration rather than running it for every motion sample.
- Keep one camera writer and bounded movement steps after console stalls.
  Clear held GUI input on focus loss and suppress held game keys when enabling,
  returning to the game or replacing its process. Observe input without hooks
  or changing the user's game bindings.
- Cancel initial calibration when the panel closes or Stop controls is used;
  a pending console reply may finish before cancellation takes effect.
- Preserve the capture/replace workflow, automatic aspect restoration,
  `r_aspectratio` framing graph, supplied icon and dev/insecure launcher.
- Use keyboard look in this implementation. HLAE's native mouse and render
  hooks are documented as reference work, not copied as Deadlock offsets.
- Pass 405 automated tests, including simulated flight, input, pending-console
  ownership and GUI lifecycle checks. Native Deadlock verification is pending.

## 0.2.2 alpha

- Use the exact reattached film-reel image, preserving the source bytes.
- Encode every Windows ICO size as a 32-bit DIB with a complete AND mask,
  avoiding PNG-frame parsing problems in older Tk 8.6 Windows icon readers.
- Set the root window icon explicitly and the future-dialog default; only
  fall back to PNG if the Windows ICO fails, avoiding competing icon setters.
- Launch the GUI with the validated interpreter and CREATE_NO_WINDOW so the
  batch/Python console does not retain a separate taskbar button. Keep startup
  logging and show a Windows error dialog on GUI or logger initialization failure.
- Retain all camera, framing, capture-binding and saved-preference behavior.
- Pass 329 tests, including icon-format and console-free startup regressions.


## 0.2.1 alpha

- Add a saved Capture binding dialog for keyboard keys, Mouse4, Mouse5 and
  MiddleMouse, with optional required Ctrl/Alt/Shift modifiers. Ctrl+Alt+K
  remains the default; bare mouse buttons also work with movement modifiers.
- Store the binding per user outside the extracted program folder. Keep the
  enable switch off on startup. Validate settings and save atomically; preserve
  malformed settings before explicitly replacing them.
- Observe the selected input through Windows key-state polling without
  consuming game input. Require a fresh main-key press, suppress repeats and
  held-on-enable/focus-return captures, and scope capture to the launched game.
- Discard queued capture events after disabling or changing the binding, and
  retain busy/playback/modal guards.
- Apply the supplied logo as the window/dialog and taskbar icon, with a light
  backing for contrast, multiple Windows icon sizes and a PNG fallback.
  Keep an unchanged copy of the source artwork.
- Report unexpected input-listener shutdown in the status/log and uncheck the
  capture switch instead of leaving an apparently enabled but stopped listener.
- Retain all 0.2.0 framing, camera-path and development-launcher behavior.
- Pass 315 automated tests. Verify the changed toolbar/dialog in 10 actual Tk
  views at two DPI settings, including saved binding reload.


## 0.2.0 alpha

- Replace degree-based FOV control with `r_aspectratio` framing. Camera frames
  write the aspect ratio; capture and preview read it back. The old Camera FOV
  and Spectator FOV controls are no longer queried or written.
- Add a framing graph with camera selection, vertical value dragging, keyboard
  adjustments and a visible normal-aspect reference. Framing has its own Smooth,
  Linear or Step interpolation. Smooth uses a shape-preserving cubic curve that
  does not overshoot between key values. The graph uses a fixed 0.5â€“4.0 editing
  range; these are editor limits, not established native cvar limits.
- Default normal framing to 16:9, with presets and a custom standard. Capture
  keeps an explicit positive override. Automatic 0 resolves to the launched
  game's visible client aspect, or the shot's normal aspect if unavailable,
  and records the source. Zero is never a curve endpoint. Stop restores the
  exact original `r_aspectratio`, including automatic 0.
- Save version-2 projects with aspect keys, the normal aspect and framing
  interpolation. Import version-1 camera poses, timing and other tracks without
  recapture, retaining old FOV values as inactive metadata. Imported framing
  starts at 16:9 and must be authored again; no FOV-to-aspect conversion is guessed.
  Reject the former Camera FOV/Spectator FOV controls and duplicate aspect
  tracks at playback validation.
- Redesign the desktop interface around Session, Cameras and Camera variables.
  Keep capture actions, camera list, framing graph, selected-camera controls and
  path overview in fixed panels with a persistent compact playback bar. Move
  raw coordinates/timing to a separate dialog, remove whole-page horizontal
  scrolling and hide the activity log by default.
- Preserve paused position calibration, replay-synchronized playback, automatic
  HUD handling, native DOF tracks and the existing development-only launcher.
- Treat a normal game exit as Game closed instead of a startup failure.
- Pass 261 automated tests and render the actual Tk editor in 24 views covering
  compact/large windows, two DPI settings and the auxiliary dialogs.

The user verified the visible effect of `r_aspectratio` in freecam and requested
this replacement after the previous FOV controls failed to change that view.
That establishes the control's usefulness in the reported game session; it does
not establish an equivalent FOV-degree conversion or validate this release's
full animated transition. See VALIDATION.md for the release's checks and limits.

## 0.1.6 alpha

- Allow up to 12 bounded position-correction passes while checking progress,
  including holding an unchanged command so the camera can settle. This avoids
  the previous three-pass cutoff rejecting a preview whose horizontal position
  was still approaching the requested view.
- Accept a meaningful height response followed by a verified return to the
  requested position. The temporary height probe no longer requires the engine
  to move exactly one unit for every unit commanded.
- Apply the selected view's lens settings before measuring its position
  correction, and read back the selected FOV cvar. This includes FOV values
  changed with **Update view** in the editor.
- Keep the last successfully verified correction as the starting estimate after
  a failed check. Every subsequent Preview, Seek replay, or Play shot still
  verifies the position before completing its positioning step.
- Include the full requested preview frame, FOV and action error/status in
  diagnostics. Saved keyframes need no coordinate edits or recapture.

The user's 0.1.5 diagnostics show that the editor saved and sent the requested
75-to-40 FOV change. The reported errors came from the position check: one
horizontal residual decreased from -5.8 to -4.2 to -3.1 units before the old
attempt limit rejected it, with height already within 0.2 units. Another height
probe moved 11.3 units for a 16-unit command and returned to the requested
position, but the old response test rejected it. These checks are corrected;
the resulting preview behavior still needs confirmation in Deadlock. The
position correction remains a measurement at the initial view, reused during
playback; this does not establish correct compensation for every animated
camera-offset or lens setting throughout a shot.

The complete suite passes **215 tests**, including seven new preview-response
regressions and a UI edit-to-preview FOV regression.

## 0.1.5 alpha

- Measure the position difference between a requested camera view and the
  game's `spec_pos` readback while the replay is paused. Compensate outgoing
  XYZ coordinates for a stable measured offset and verify the corrected view
  before Preview, Seek replay, or Play shot completes its positioning step.
- Check height response with a brief camera movement so that a fixed-height
  camera cannot pass simply because its starting position happens to match.
  Use bounded checks and correction attempts; inconsistent or unreadable
  positions stop playback before `demo_resume` instead of using a guessed offset.
- Reuse the verified correction for all updates in that shot, retaining one
  camera/status round trip per playback update. Check it again on each preview,
  seek, or play action and reset it when the game connection changes.
- Preserve saved keyframes and captured freecam coordinates. Existing shots
  need no manual height adjustment or recapture.
- Include camera-position requests, readbacks, correction and verification
  results in diagnostic exports to make further game-specific issues traceable.
- Add 16 camera-position regressions. The complete suite passes 207 tests.

The user's readback changed from `240.1 3816.2 421.3` to
`239.0 3815.0 478.7` after sending the exact reported `spec_goto` command: a
57.4-unit height increase with unchanged pitch and yaw, plus a small horizontal
shift. This confirms a position round-trip mismatch; it does not establish a
universal fixed offset or its native engine cause. The correction measures the
current session instead of hardcoding that observed value. This release still
requires in-game validation of the corrected camera height.

## 0.1.4 alpha

- Make **Play shot** start at zero every time, seek to the first captured replay
  tick, apply the camera/lens/cvar settings, then resume the demo in the same
  ordered command batch. Normal replay playback is the default. The old frozen
  mode remains available explicitly as **Frozen preview**.
- Automatically set `citadel_hud_visible 0` before playback and `1` afterward,
  including pause, stop, startup failure and playback error. If exposed, hide
  the replay controls too and restore their prior setting. Keep failed cleanup
  pending for retry after reconnecting. Automatic hiding can be disabled.
- Temporarily set the supported `engine_no_focus_sleep` to zero during a shot
  and restore its previous value afterward to avoid background-window throttling.
- Reduce playback to one acknowledged camera/status round trip per update in
  builds with the confirmed live status format. Send console delimiters and
  commands together in one socket write. Never queue unbounded camera updates.
- Estimate fractional replay ticks for smoother slow motion, capped at one tick
  ahead of the latest acknowledged position. Hold at that boundary if ticks stop;
  reset immediately on a reported rewind. The HUD remains hidden until the actual
  replay reaches the path end. This is not render-frame synchronization.
- Preserve continuous equivalent yaw/roll output across +/-180 degrees instead
  of introducing a numeric wrap jump into camera commands.
- Export the last playback project, selected speed/mode, and measured command
  rates/latency. Keep only the latest camera command/response in the diagnostic
  dictionary instead of retaining a new coordinate-named entry every update.

The user's 0.1.3 diagnostics confirm live ticks and all existing camera support
checks. They also show Frozen mode on every recorded play, variable console
cadence, and a roughly 4-second shot taking 40 real seconds, consistent with 0.1x.
Sampled video frames show stepped camera movement during a paused scene. These
fixes address identified software issues. Subsequent user feedback reports mostly
smoother paths and working replay playback, with a remaining camera-height
mismatch addressed in 0.1.5. Native camera update cadence can remain a limit of
this command-driven backend.

## 0.1.3 alpha

- Fix step 5 rejecting the actual `demo_info` metadata response. Replay identity
  and total duration are now parsed separately from the current playback tick.
  `playback_ticks` is never used as the live clock.
- Query bare `demo_goto` for current playback position. Timed captures, camera
  previews and frozen playback can also use verified replay metadata without a
  live tick. Replay-timed captures, seeking and normal playback require one.
- Make freecam capture the main workflow: Start path here, Add camera here and
  Replace selected camera. Timed shots default to three seconds between views
  and smooth spline interpolation. Existing coordinates and timing settings are
  collapsed; FOV, bank and arrival time stay visible.
- Add optional Ctrl+Alt+K capture while the launched game has foreground focus.
  The shortcut skips busy operations, path playback and modal dialogs. Capture
  works from a paused or playing replay and leaves it paused for the snapshot.
- Preserve an existing path on failed or canceled capture. Replacing a selected
  view retains its timestamp. Play path restarts at zero when the selected time
  is at the end of the path.
- Add metadata, live tick, capture workflow and shortcut regression coverage.
  The complete suite passes 162 tests.

The user's 0.1.2 export confirms unlocker completion for 626 commands and 2,896
cvars before replay loading. The new live-tick query, visible camera controls
and native Windows shortcut still require a local game test.

## 0.1.2 alpha

- Correct initialization order: game launch opens the pre-lobby/hideout without
  `+playdemo`. The editor exposes Connect, Initialize unlocker in hideout, Load
  replay and Check camera support as separate ordered steps.
- Require both cvar_unhide completion summaries before enabling replay loading.
  Wait for their actual completion messages, including delayed output after the
  echo acknowledgment, up to the initialization request deadline.
  Checking camera support no longer executes cvar_unhide after the demo loads.
- Use Netconsole by default, matching the successful connection in the user's
  0.1.1 diagnostics. Keep VConsole selectable for separate testing.
- Treat missing unlocker output as an unconfirmed result, not proof of a missing
  DLL. Retain bounded raw console history to expose delayed or unrelated output.
- Include recent sessions in diagnostic exports and record game exit codes/times
  in new journals. A later successful launch no longer hides older launch logs.
- Preserve -dev/-insecure and gameinfo backup/restoration. Initialization restores
  the original gameinfo on disk before the selected replay is dispatched.

The first recorded 0.1.1 failure was the Steam-running check, before process
creation. A later VConsole process was created, but its exit details were absent
from the attached diagnostic ZIP; the reported game crash is not yet diagnosed.
Netconsole echo was successful, while version and cvar_unhide returned empty.
The corrected startup order and actual camera effects still need a local test.

## 0.1.1 alpha

- Fix the launcher rejecting installations whose executable is `deadlock.exe`.
  The user's explicitly selected supported executable is retained. Folder and
  Steam discovery support both `deadlock.exe` and older `citadel.exe` layouts.
- Update running-game checks to recognize both names, including the recovery
  and pre-launch checks. Required `-dev -insecure` launch options remain enforced.
- Report missing executable, gameinfo and server files more precisely.
- Retain launch inputs and the error in diagnostics even when startup fails
  before a session is created. Background UI failures now reach the disk log.

The reported 0.1.0 failure occurred during installation validation, before any
game process was started or any game configuration was modified. Use the same
selected `deadlock.exe` and replay paths in 0.1.1. A non-C: Steam library is valid.

This fix does not establish Windows game startup, unlocker compatibility, or
visible camera behavior. Those remain first-run checks described in README.md.

## 0.1.0 alpha

Initial camera-path editor, replay controller, console transport, cvar tracks,
development launcher and recoverable unlocker mount.

### Unreleased — reviewed runtime hardening

- **Independent camera edits and complete media cleanup.** *Before:* committed keys could share mutable objects, and a retired media session could omit source-audio cleanup. *After:* camera keys are copied together and audio is stopped after the existing disconnect grace.

- **Safer Players error cleanup.** *Before:* a refused monitor thread or locked partial file could interrupt cleanup or replace the encoding error. *After:* refused workers are retired and locked leftovers preserve the original error.

- **Reliable metadata handling.** *Before:* valid larger sidecars could block Players, while diagnostic-folder or deeply nested definitions errors could escape their fallback. *After:* sidecar reads accept current timing data within a bounded budget, and those optional failures stay contained.
