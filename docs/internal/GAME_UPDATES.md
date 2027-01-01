# Deadlock updates and Dolly

Maintainer reference. The current review procedure comes first; the later
build-specific sections preserve historical evidence and pending checks at
the time of each review. For setup and checking your installed build, use the
[troubleshooting guide](../TROUBLESHOOTING.md) and [current documentation](../README.md).

## Update check coverage (`tools/check_game_update.py`)

Run `py -3.12 tools/check_game_update.py --game-dir <Deadlock>` before and after
updating profiles for a new Deadlock build. In addition to the reviewed module
hashes in `native/profiles/manifest.json`, `definitions.json`, the `server.dll`
cvar unlocker pin, and `dolly_confetti.cpp`, it audits every per-build native
feature surface as a release blocker (exit code `1` if any surface is `STALE` or
`ERROR`):

- `engine2.dll`: `engine.replay_stream` profile + generated `dolly_replay_stream_generated.hpp` + PE `read_header_fn` proof bytes; `native_clock_drift_win.hpp` dynamic `ApplyClockDrift` locator (`.rdata`/`.text`/chained `.pdata`); `bridge_win.cpp` engine layout and movie-audio hashes.
- `soundsystem.dll`: `dolly_sound_compat_generated.hpp` and `bridge_win.cpp` sound capture pins.
- `tier0.dll`: `native_effects_win.hpp` / `bridge_win.cpp` CVar setter pins.
- `client.dll`: `dolly_confetti.cpp` `kBuilds`, `native_gameplay_effects_win.hpp`, and `dolly_scene_sandbox_runtime_win.cpp` `kClientNormalizers` (light normalizer + street drop shadows).
- `meshsystem.dll`: `dolly_scene_sandbox_runtime_win.cpp` `kMeshSystemSha256s` (MRPH face morphs).

When `engine2.dll` changes, carry and re-verify `engine.replay_stream` in the
new `native/profiles/deadlock-*-complete.json`, re-run
`tools/generate_compatibility.py`, and confirm `check_game_update.py` returns
`0` before building a release.

## January 1 build 6969 review

Build 6969 (VersionDate Jan 01 2027 15:20:04, SourceRevision 11376277, Steam
buildid 27844057) updates `server.dll` (`c53f992d...`) and Steam depot
manifests (`1422451: 6166240966214110159`, `1422452: 9084221938837036865`,
`1422456: 2950091206387472957`). `client.dll` (`a4342879...`), `engine2.dll`
(`fd3cca1b...`), `tier0.dll` (`f5567818...`), `soundsystem.dll` (`b456ff18...`),
`scenesystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `panorama.dll`, `particles.dll`, `filesystem_stdio.dll`, all
stock cfg/gameinfo files, `cfg/video_defaults_0..3.txt` +
`cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) remain
byte-identical to build 6968.

Added build 6969's reviewed Steam depot triple to
`assets/editing/stock-provenance.json`, `assets/editing/profile.json`, and
`definitions.json`, verified offline across all 22 feature surfaces via
`tools/check_game_update.py --require-compiled`, and live-verified across both
Replay and Stage (`dl_hideout`) sessions. Native mode continues using Dolly's
built-in `tier0.dll` CCvar unhide directly without touching `server.dll`.

## December 30 build 6968 review

Build 6968 (VersionDate Dec 30 2026 17:09:16) updates `client.dll`
(`a4342879...`, `SizeOfImage` `0x466a000`, file size `62466200`) and
`server.dll` (`3b8164ad...`, `SizeOfImage` `0x4c25000`). `engine2.dll`
(`fd3cca1b...`), `tier0.dll` (`f5567818...`), `soundsystem.dll` (`b456ff18...`),
`scenesystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`, all stock cfg/gameinfo files,
`cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and Stock Panorama UI
(`pak01_dir.vpk`) remain byte-identical to build 6965.

All reviewed `client.dll` RVAs were relocated and verified offline against
retail build 6968 via `tools/generate_compatibility.py --verify-game-dir`:
camera wrapper `0x1ae95d0`, matrix `0x1ae2fd0` (call site `0x1ae2fee`),
producer `0x68ddb0`, aspect helper `0x23a2d10`, replay clock globals
`0x3602210` (fallback `0x3601e40`), all 17 RTTI vtables (`CViewRender`
`0x28fc450`, `C_CitadelPlayerPawn` `0x28e67c0`), all 57 contract spans
(retaining `HUD_TAKEOVER_COUNT` `0x29c`, `MINIMAP_UPDATE` `0x1f7b9c0` len
`6420`, and `PLAYER_DATA_PREDICATE_SLOT` `0xae0`), schema record
`C_BasePlayerPawn.m_pObserverServices` (`0x355f0b0`, offset `0xe98`, getters
`0x8cc1a0`/`0x8cc1c0`), all 10 Follow anchor spans (`composition` `0x69e3a0`,
`blend` `0x6b52b0`, `blend_caller` `0x69e5cc`), `AttachRuntime`
(`INITIALIZER` `0x225f2c0` + `0x30` = `0x225f2f0`, `ENTITY_VTABLE` `0x2d5da60`,
`ENTITY_GLOBAL` `0x421c588`), `GameplayEffects` (`controller` `0x351b680`,
`weight` `0x95c460`, `option` `0x6726a0`), `CLightObjectDesc::Normalize`
(`0x23AAB00`) + street drop shadows (`0x6F3030`/`0x6F2850`), and
`dolly_confetti.cpp` (`manager` `0x18ad410`, `create` `0xcee690`). Native mode
uses built-in `tier0.dll` CCvar unhide directly without the legacy `server.dll`
unlocker.

## December 25 build 6965 review

Build 6965 (VersionDate Dec 25 2026 13:07:41, SourceRevision 11368517, Steam
buildid 27678042) updates `client.dll` (`e1afea21...`, `SizeOfImage`
`0x4663000`, file size `62451352`) and `server.dll` (`ca17da04...`,
`SizeOfImage` `0x4c1e000`) plus Steam depot manifests (`1422451:
8004249513334903122`, `1422452: 6143024604142022584`, `1422456:
2076790546099613716`). `engine2.dll` (`fd3cca1b...`), `tier0.dll`
(`f5567818...`), `soundsystem.dll` (`b456ff18...`), `scenesystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`, all stock cfg/gameinfo files, `cfg/video_defaults_0..3.txt`
+ `cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) remain
byte-identical to builds 6960, 6961, and 6962.

All reviewed `client.dll` RVAs were relocated against the retained 6915 image
by aligned `.pdata` function mapping with masked whole-span verification:
camera wrapper `0x1ae67f0`, matrix `0x1ae01f0` (call site `0x1ae020e`),
producer `0x68ddb0`, aspect helper `0x239ff20`, replay clock globals
`0x35fef10` (fallback `0x35feb40`), all 17 RTTI vtables (`CViewRender`
`0x28fa450`, `C_CitadelPlayerPawn` `0x28e47c0`), all 57 contract spans
(retaining `HUD_TAKEOVER_COUNT` `0x29c`, `MINIMAP_UPDATE` `0x1f78bd0` len
`6420`, and `PLAYER_DATA_PREDICATE_SLOT` `0xae0`), all 10 Follow anchor spans
(`composition` `0x69e3b0`, `blend` `0x6b52c0`, `blend_caller` `0x69e5dc`),
`GameplayEffects` (`controller` `0x3518400`, `weight` `0x959710`, `option`
`0x6726a0`), `CLightObjectDesc::Normalize` (`0x23A7D10`) + street drop shadows
(`0x6F3040`/`0x6F2860`), and `dolly_confetti.cpp` (`manager` `0x18aa630`,
`create` `0xceb940`).

The bundled static-CRT cvar unlocker (`third_party/cvar_unlocker/`) was rebuilt
and promoted with `unlocker-build-6965.patch` (retaining build 6962 and earlier
support) for the exact 6965 `server.dll` / `tier0.dll` pair
(`CCitadelGameConfiguration (+8)` table `0x2d1fcb8`;
`Connect`/`Disconnect`/`GetTickInterval` slots `0xa94df4`/`0xa94e00`/`0xa90070`,
complete bodies `0xa8ac20`/`0xa8aca0`/`0xa90070` masked-equal to 6915). Three
compiled CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`,
`pair_tests` against real 6965/6915 DLLs), 6962 predecessor mutant rejection,
and the PE static-CRT/export/18-symbol `tier0.dll` import audit passed.

## December 25 build 6962 review

Build 6962 (VersionDate Dec 25 2026 05:08:03, SourceRevision 11368286, Steam
buildid 27671643) updates `client.dll` (`1091679e...`, `SizeOfImage`
`0x4662000`, file size `62450840`) and `server.dll` (`cf9e8cf4...`,
`SizeOfImage` `0x4c1d000`) plus Steam depot manifests (`1422451:
5514159854712584837`, `1422452: 7060891809469639163`, `1422456:
6681546696027654235`). `engine2.dll` (`fd3cca1b...`), `tier0.dll`
(`f5567818...`), `soundsystem.dll` (`b456ff18...`), `scenesystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`, all stock cfg/gameinfo files, `cfg/video_defaults_0..3.txt`
+ `cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) remain
byte-identical to builds 6960 and 6961.

All reviewed `client.dll` RVAs (camera wrapper/matrix/producer, aspect scaling,
replay clock globals, all 17 RTTI vtables, all 57 contract spans retaining
`HUD_TAKEOVER_COUNT` `0x29c`, `MINIMAP_UPDATE` `0x1f78b30` len `6420`, and
`PLAYER_DATA_PREDICATE_SLOT` `0xae0`, all 10 Follow anchor spans,
`GameplayEffects`, `CLightObjectDesc::Normalize` + street drop shadows, and
`dolly_confetti.cpp`) match build 6961 and were re-verified against the retained
6915 image.

The bundled static-CRT cvar unlocker (`third_party/cvar_unlocker/`) was rebuilt
and promoted with `unlocker-build-6962.patch` (retaining build 6961 support) for
the exact 6962 `server.dll` / `tier0.dll` pair (`CCitadelGameConfiguration (+8)`
table `0x2d1ec10`; `Connect`/`Disconnect`/`GetTickInterval` slots
`0xa94e84`/`0xa94e90`/`0xa90100`, complete bodies `0xa8acb0`/`0xa8ad30`/`0xa90100`
masked-equal to 6915). Three compiled CTest suites (`shutdown_lifecycle_tests`,
`cvar_adapter_tests`, `pair_tests` against real 6962/6915 DLLs), 6961
predecessor mutant rejection, and the PE static-CRT/export/18-symbol `tier0.dll`
import audit passed.

## December 25 build 6961 review

Build 6961 (VersionDate Dec 25 2026 02:01:00, SourceRevision 11368259, Steam
buildid 27669078) updates two reviewed binaries — `client.dll` (`e65c0eff...`,
`SizeOfImage` `0x4662000`, file size `62450840`) and `server.dll`
(`3f267357...`, `SizeOfImage` `0x4c1d000`) — plus Steam depot manifests
(`1422451: 8392536394774613306`, `1422452: 8558363048436779417`,
`1422456: 3423891962021575667`). `engine2.dll` (`fd3cca1b...`), `tier0.dll`
(`f5567818...`), `soundsystem.dll` (`b456ff18...`), `scenesystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`, all stock cfg/gameinfo files (including `gameinfo.gi`
and `steam_input_manifest.vdf`), `cfg/video_defaults_0..3.txt` +
`cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) are
byte-identical to build 6960.

The 6961 `client.dll` was relocated against the retained 6915 image by aligned
`.pdata` function mapping with masked whole-span verification: camera wrapper
`0x1ae6660`, matrix `0x1ae0060` (call site `0x1ae007e`), producer `0x68dcc0`,
aspect helper `0x239fe80` (`original_call_rva` `0x68df4b`,
`aspect_source_call_rva` `0x68df27`, `aspect_source_interface_pointer_rva`
`0x40d5810`, `scale_constant_rva` `0x2764690`), replay clock globals
`0x35fde90` / fallback `0x35fdac0`, all 17 RTTI vtables (`PLAYER_PAWN_VTABLE`
`0x28e37e0`), all 57 contract spans (`HUD_TAKEOVER_COUNT` `0x29c`,
`MINIMAP_UPDATE` `0x1f78b30` len `6420`, `PLAYER_DATA_PREDICATE_SLOT` `0xae0`),
`m_pObserverServices` (`+0xe98` via `0x355ada0` and getters
`0x8ca870`/`0x8ca890`), all 10 Follow anchor spans (`composition` `0x69e2c0`,
`blend` `0x6b51d0`, `blend_caller` `0x69e4ec`), `GameplayEffects` (`0x3517380`,
`0x959590`, `0x968c85`, `0x6725b0`, `0x6da0ef`), `CLightObjectDesc::Normalize`
(`0x23a7c70`) + street drop-shadow pair (`0x6f2f50`/`0x6f2770`),
`dolly_confetti.cpp` (`0x18aa4a0`/`0xceb7c0`), and `FogVolumeProfile`.

The bundled static-CRT cvar unlocker (`third_party/cvar_unlocker/`) was rebuilt
and promoted with `unlocker-build-6961.patch` for the exact 6961 `server.dll` /
`tier0.dll` pair (`CCitadelGameConfiguration (+8)` table `0x2d1ebf0`;
`Connect`/`Disconnect`/`GetTickInterval` slots `0xa94ee4`/`0xa94ef0`/`0xa90160`,
complete bodies `0xa8ad10`/`0xa8ad90`/`0xa90160` masked-equal to 6915). Three
compiled CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`,
`pair_tests` against real 6961/6915 DLLs), 6960 predecessor mutant rejection,
and the PE static-CRT/export/18-symbol `tier0.dll` import audit passed.

## December 24 build 6960 review

Build 6960 (VersionDate Dec 24 2026 16:07:06, SourceRevision 11368011, Steam
buildid 27661533) updates two reviewed binaries — `client.dll` (`1774b659...`,
`SizeOfImage` `0x4662000`, file size `62450328`) and `server.dll`
(`501ae26f...`, `SizeOfImage` `0x4c1e000`) — plus Steam depot manifests
(`1422451: 7292707733112047740`, `1422452: 1582575078834905477`,
`1422456: 2209709753476771011`). `engine2.dll` (`fd3cca1b...`), `tier0.dll`
(`f5567818...`), `soundsystem.dll` (`b456ff18...`), `scenesystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`, all stock cfg/gameinfo files (including `gameinfo.gi`
and `steam_input_manifest.vdf`), `cfg/video_defaults_0..3.txt` +
`cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) are
byte-identical to build 6959.

Build 6960 inserted one virtual method at `+0x730` on `C_BasePlayerPawn` /
`C_CitadelPlayerPawn` / `C_CitadelObserverPawn`, shifting
`FollowTarget.PLAYER_DATA_PREDICATE_SLOT` by `+8` from `0xad8` to `0xae0`
(confirmed across `C_CitadelPlayerPawn` `+0xae0` -> `0x426600`,
`C_CitadelObserverPawn` `+0xae0` -> `0x5e63a0`, and the single `0xd8 -> 0xe0`
displacement delta inside Follow anchor spans `[1]`, `[2]`, and `[6]`). All
earlier slots (`+0x4e0`, `+0x4e8`, `+0x500`) remain unchanged.

The 6960 `client.dll` was relocated against the retained 6915 image by aligned
`.pdata` function mapping with masked whole-span verification: camera wrapper
`0x1ae6480`, matrix `0x1adfe80` (call site `0x1adfe9e`), producer `0x68dae0`,
aspect helper `0x239fca0` (`original_call_rva` `0x68dd6b`,
`aspect_source_call_rva` `0x68dd47`, `aspect_source_interface_pointer_rva`
`0x40d5790`, `scale_constant_rva` `0x2764690`), replay clock globals
`0x35fde90` / fallback `0x35fdac0`, all 17 RTTI vtables (`PLAYER_PAWN_VTABLE`
`0x28e3810`), all 57 contract spans (`HUD_TAKEOVER_COUNT` `0x29c`,
`MINIMAP_UPDATE` `0x1f78950` len `6420`), `m_pObserverServices` (`+0xe98` via
`0x355ad90` and getters `0x8ca690`/`0x8ca6b0`), all 10 Follow anchor spans
(`composition` `0x69e0e0`, `blend` `0x6b4ff0`, `blend_caller` `0x69e30c`),
`GameplayEffects` (`0x3517370`, `0x9593b0`, `0x968aa5`, `0x6723d0`, `0x6d9f0f`),
`CLightObjectDesc::Normalize` (`0x23a7a90`) + street drop-shadow pair
(`0x6f2d70`/`0x6f2590`), `dolly_confetti.cpp` (`0x18aa2c0`/`0xceb5e0`), and
`FogVolumeProfile`.

The bundled static-CRT cvar unlocker (`third_party/cvar_unlocker/`) was rebuilt
and promoted with `unlocker-build-6960.patch` for the exact 6960 `server.dll` /
`tier0.dll` pair (`CCitadelGameConfiguration (+8)` table `0x2d1ec10`;
`Connect`/`Disconnect`/`GetTickInterval` slots `0xa94c34`/`0xa94c40`/`0xa8feb0`,
complete bodies `0xa8aa60`/`0xa8aae0`/`0xa8feb0` masked-equal to 6915). Three
compiled CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`,
`pair_tests` against real 6960/6915 DLLs), 6959 predecessor mutant rejection,
and the PE static-CRT/export/18-symbol `tier0.dll` import audit passed.

## December 24 build 6959 review

Build 6959 (VersionDate Dec 24 2026 14:54:05, SourceRevision 11367892, Steam
buildid 27660441) updates two reviewed binaries — `client.dll` (`8e218d0f...`,
`SizeOfImage` `0x4659000`, file size `62418072`) and `server.dll`
(`08a7f8b3...`, `SizeOfImage` `0x4c12000`) — plus Steam depot manifests
(`1422451: 20835784251474702`, `1422452: 2297073505434996131`,
`1422456: 1882305166174614441`). `engine2.dll` (`fd3cca1b...`), `tier0.dll`
(`f5567818...`), `soundsystem.dll` (`b456ff18...`), `scenesystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`, all stock cfg/gameinfo files (including `gameinfo.gi`
and `steam_input_manifest.vdf`), `cfg/video_defaults_0..3.txt` +
`cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) are
byte-identical to build 6957.

The 6959 `client.dll` was relocated against the retained 6915 image by aligned
`.pdata` function mapping with masked whole-span verification: camera wrapper
`0x1ae2090`, matrix `0x1adba90` (call site `0x1adbaae`), producer `0x68dac0`,
aspect helper `0x239b8a0` (`original_call_rva` `0x68dd4b`,
`aspect_source_call_rva` `0x68dd27`, `aspect_source_interface_pointer_rva`
`0x40cc890`, `scale_constant_rva` `0x27606f0`), replay clock globals
`0x35f7890` / fallback `0x35f74c0`, all 17 RTTI vtables (`PLAYER_PAWN_VTABLE`
`0x28df790`), all 57 contract spans (`HUD_TAKEOVER_COUNT` `0x29c`,
`MINIMAP_UPDATE` `0x1f74550` len `6420`), `m_pObserverServices` (`+0xe98` via
`0x3554760` and getters `0x8c62a0`/`0x8c62c0`), all 10 Follow anchor spans
(`composition` `0x69e0c0`, `blend` `0x6b4fd0`, `blend_caller` `0x69e2ec`),
`GameplayEffects` (`0x3510d10`, `0x954fc0`, `0x9646b5`, `0x6723b0`, `0x6d9eef`),
`CLightObjectDesc::Normalize` (`0x23a3690`) + street drop-shadow pair
(`0x6f2d50`/`0x6f2570`), `dolly_confetti.cpp` (`0x18a5ed0`/`0xce71f0`), and
`FogVolumeProfile`.

The bundled static-CRT cvar unlocker (`third_party/cvar_unlocker/`) was rebuilt
and promoted with `unlocker-build-6959.patch` for the exact 6959 `server.dll` /
`tier0.dll` pair (`CCitadelGameConfiguration (+8)` table `0x2d1ab68`;
`Connect`/`Disconnect`/`GetTickInterval` slots `0xa93d34`/`0xa93d40`/`0xa8f3d0`,
complete bodies `0xa89f80`/`0xa8a000`/`0xa8f3d0` masked-equal to 6915). Three
compiled CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`,
`pair_tests` against real 6959/6915 DLLs), 6954 predecessor mutant rejection,
and the PE static-CRT/export/18-symbol `tier0.dll` import audit passed.

## December 24 build 6957 review

Build 6957 (VersionDate Dec 24 2026 07:47:15, SourceRevision 11367257, Steam
buildid 27653490) updates only content depot `1422456`
(`5950701031500009465`, five files: `pak01_298.vpk`, `pak01_305.vpk`,
`pak01_327.vpk`, `pak01_dir.vpk`, and `steam.inf`). Depots `1422451`
(`4230388310256769098`) and `1422452` (`6710886294249966469`), all reviewed
binaries (`client.dll` `a90c0374...`, `server.dll` `6430c0a7...`, bundled
static-CRT cvar unlocker, `engine2.dll`, `tier0.dll`, `soundsystem.dll`,
`scenesystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`), all stock cfg/gameinfo files
(including `gameinfo.gi` and `steam_input_manifest.vdf`),
`cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and Stock Panorama UI
are byte-identical to build 6956.

`assets/editing/stock-provenance.json` (`58/64` reviewed depots) and
`assets/editing/profile.json` (`stock_gameinfo_depot`
`1422456_5950701031500009465`) were synced to build 6957 so installations
admit directly via `reviewed_installed_depots` even when `depotcache` does not
retain the manifest beside the Steam library.

Verification on Deadlock build 6957:
- `tools/check_game_update.py` passed (`0` changed/stale/error across all
  reviewed modules, unlocker target, confetti table, native feature pins, and
  stock Panorama UI).
- `tools/check_release_notes.py`, `tools/check_tla.py`, and Python contract,
  install, runtime, and owner suites passed; `stock_provenance.verify()`
  confirmed `basis='reviewed_installed_depots'` with empty `steam_roots`.
- Live Stage Midtown (`dl_midtown`) and Fast Replay (`155670384.dem`, seek tick
  `12800`, 12-player roster, Apply & unpaused Game Follow `hud_visible=0.0`,
  `pcm-sample-map-v1`) passed with clean quit, `0` leftover processes, and
  byte-exact `gameinfo.gi` restoration.

## December 24 build 6956 review

Build 6956 (VersionDate Dec 24 2026 00:37:54, SourceRevision 11367165, Steam
buildid 27646213) updates one reviewed binary — `client.dll` (`a90c0374...`,
`SizeOfImage` `0x4659000`, file size `62418072`) — and the Steam depot
manifests (`1422451: 4230388310256769098`, `1422452: 6710886294249966469`,
`1422456: 8200704377376618391`). `server.dll` (`6430c0a7...`, bundled static-CRT
cvar unlocker unchanged), `engine2.dll` (`fd3cca1b...`), `tier0.dll`
(`f5567818...`), `soundsystem.dll` (`b456ff18...`), `scenesystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`, all stock cfg/gameinfo files (including `gameinfo.gi`
and `steam_input_manifest.vdf`), `cfg/video_defaults_0..3.txt` +
`cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) are
byte-identical to build 6954.

The 6956 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1ae20b0`, matrix `0x1adbab0` (call site `0x1adbace`), producer
`0x68dae0`, aspect helper `0x239b920` (`original_call_rva` `0x68dd6b`,
`aspect_source_call_rva` `0x68dd47`, `aspect_source_interface_pointer_rva`
`0x40cc890`, `scale_constant_rva` `0x27606f0`), globals pointer `0x35f7890`
(via `CSource2Client` vtable `0x2d8fc48` slot 11 `SetGlobals` `0x1a4b610`), and
the unique named `m_pObserverServices` record (`0x3554740`; getters
`0x8c62c0`/`0x8c62e0`, still `0xe98`) were verified.
`ReplayCamera.HUD_TAKEOVER_COUNT` remains `0x29c` across all four HUD spans.
All 17 named RTTI vtables, `Preload.MANAGER` (`0x34f1700`),
`Preload.INTRO_GLOBAL` (`0x40ed6c0`), Follow ConVar refs (`ENABLED_REF`
`0x3a5d030`, `REFS` `0x3a5d040..0x3a5d140`, `FOLLOW_AIM_REF` `0x3a5cd80`),
`OWN_HEALTH_REF` (`0x40ed408` via `citadel_hud_hide_own_health`), and all 10
Follow anchor spans (`composition` `0x69e0e0`, `blend` `0x6b4ff0`,
`blend_caller` `0x69e30c`, `PLAYER_PAWN_VTABLE` `0x28df7b0`) were verified.
Minimap contracts (`MINIMAP_UPDATE` `0x1f74570` len `6420`,
`MINIMAP_RANGE_READ` `0x1f747e3`, `MINIMAP_CALLERS`
`0x1f5b0d0`/`0x1f5b178`/`0x1f5b7d4`), `AttachRuntime.INITIALIZER` (`0x2257ed0`,
`ENTITY_GLOBAL` `0x420ce08`), gameplay-effects filter (`0x3510ce0`, `0x954fe0`,
`0x9646d5`, `0x6723d0`, `0x6d9f0f`), confetti particle table (manager
`0x18a5ef0`, create `0xce7210`, release `0xd1f4d0`, destroy `0xd1f670`,
set_control_point `0xce7b70`, set_color `0xd10660`), Scene Sandbox light/shadow
normalizers (`0x23A3710`, `0x6F2D70`, `0x6F2590`), and the fog volume profile
pin were relocated and verified. `assets/editing/stock-provenance.json`
(`57/64` reviewed depots) and `assets/editing/profile.json` were synced to
build 6956.

Verification on Deadlock build 6956:
- `tools/generate_compatibility.py --write --verify-game-dir` and
  `tools/check_game_update.py` passed (`0` changed/stale/error across all
  reviewed modules, unlocker target, confetti table, native feature pins, and
  stock Panorama UI).
- `tools/build_native.py` (full native CTest suite), `tools/check_tla.py`,
  `tools/check_release_notes.py`, and Python regression suites (`266` tests)
  passed.
- Live Stage Midtown (`dl_midtown`): `unlocker_ready=True`, hidden CVar query
  OK (`citadel_hud_visible=1.0`, `sv_cheats=1.0`), advancing frames
  (`7159 -> 7199`), `camera_core`/`camera_effects`/`follow_anchor`/`confetti`
  ready, `movie_audio_marker='pcm-sample-map-v1'`, Scene Sandbox
  `world_ready=True` (`last_error=0`, `ticks=7199`), Native Camera arm
  (`7204 -> 7216`), release (`7217 -> 7228`), clean quit, byte-exact
  `gameinfo.gi` restoration, `0` leftover processes.
- Live Fast Replay (`155670384.dem`): `unlocker_ready=True`, `fast=True`,
  advancing frames (`7670 -> 7700`), seek to tick `12800` (`tick=12819`), all
  capabilities & confetti ready, `movie_audio_marker='pcm-sample-map-v1'`,
  12-player live roster, Apply Game Follow (`follow_active=True`,
  `hud_visible=0.0`) and unpaused Follow (`8179 -> 8207`, `hud_visible=0.0`),
  clean quit, byte-exact `gameinfo.gi` restoration, `0` leftover processes.

## December 23 build 6954 review

Build 6954 (VersionDate Dec 23 2026 19:37:36, SourceRevision 11367024, Steam
buildid 27641796) updates two reviewed binaries — `client.dll` (`48a9f41a...`,
`SizeOfImage` `0x4659000`, file size `62415512`) and `server.dll`
(`6430c0a7...`, `SizeOfImage` grew `+0x1000` from `0x4c11000` to `0x4c12000`) —
and the Steam depot manifests (`1422451: 9142163868519433140`,
`1422452: 2167552903202505439`, `1422456: 3569011924848345544`). `engine2.dll`
(`fd3cca1b...`), `tier0.dll` (`f5567818...`), `soundsystem.dll` (`b456ff18...`),
`scenesystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`, all stock cfg/gameinfo files
(including `gameinfo.gi` and `steam_input_manifest.vdf`),
`cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and Stock Panorama UI
(`pak01_dir.vpk`) are byte-identical to build 6953.

The 6954 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1ae1d30`, matrix `0x1adb730` (call site `0x1adb74e`), producer
`0x68d800`, aspect helper `0x239b2a0` (`original_call_rva` `0x68da8b`,
`aspect_source_call_rva` `0x68da67`, `aspect_source_interface_pointer_rva`
`0x40cc890`, `scale_constant_rva` `0x27606f0`), globals pointer `0x35f7910`
(via `CSource2Client` vtable `0x2d8f8a8` slot 11 `SetGlobals` `0x1a4b290`), and
the unique named `m_pObserverServices` record (`0x3554830`; getters
`0x8c6210`/`0x8c6230`, still `0xe98`) were verified.
`ReplayCamera.HUD_TAKEOVER_COUNT` remains `0x29c` across all four HUD spans.
All 17 named RTTI vtables, `Preload.MANAGER` (`0x34f17c0`),
`Preload.INTRO_GLOBAL` (`0x40ed6b0`), Follow ConVar refs (`ENABLED_REF`
`0x3a5d030`, `REFS` `0x3a5d040..0x3a5d140`, `FOLLOW_AIM_REF` `0x3a5cd80`),
`OWN_HEALTH_REF` (`0x40ed3f8` via `citadel_hud_hide_own_health`), and all 10
Follow anchor spans (`composition` `0x69e050`, `blend` `0x6b4f60`,
`blend_caller` `0x69e27c`, `PLAYER_PAWN_VTABLE` `0x28df7b0`) were verified.
Minimap contracts (`MINIMAP_UPDATE` `0x1f73ef0` len `6420`,
`MINIMAP_RANGE_READ` `0x1f74163`, `MINIMAP_CALLERS`
`0x1f5aa50`/`0x1f5aaf8`/`0x1f5b154`), `AttachRuntime.INITIALIZER` (`0x2257850`,
`ENTITY_GLOBAL` `0x420cde8`), gameplay-effects filter (`0x3510dd0`, `0x954f20`,
`0x964615`, `0x672340`, `0x6d9e7f`), confetti particle table (manager
`0x18a5b70`, create `0xce7150`, release `0xd1f410`, destroy `0xd1f5b0`,
set_control_point `0xce7ab0`, set_color `0xd105a0`), Scene Sandbox light/shadow
normalizers (`0x23A3090`, `0x6F2CE0`, `0x6F2500`), and the fog volume profile
pin were relocated and verified.

The 6954 `server.dll` (`0x4c12000`) relocated its unique RTTI
`CCitadelGameConfiguration` secondary (+8) vtable to `0x2d19bb8` with slots
`0xa93764`/`0xa93770`/`0xa8ee00` and all three complete `.pdata` method bodies
(`0xa899b0` len 59, `0xa89a30` len 56, `0xa8ee00` len 298) masked-equal against
6915. The static-CRT cvar unlocker (`server.dll` sha256 `497fd6a4...`, `320512`
bytes) was rebuilt for exact build 6954 `server.dll` + unchanged 6938–6953
`tier0.dll` (preserving builds 6938/6940/6942/6947/6950/6953 alongside 6954,
`kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking) and passed
all 3 unlocker CTest suites, 6953 predecessor-mutant rejection, and PE
export/import/Tier0 audits. `assets/editing/stock-provenance.json` (`56/64`
reviewed depots) and `assets/editing/profile.json` were synced to build 6954.

Verification on Deadlock build 6954:
- `tools/generate_compatibility.py --write --verify-game-dir` and
  `tools/check_game_update.py` passed (`0` changed/stale/error across all
  reviewed modules, unlocker target, confetti table, native feature pins, and
  stock Panorama UI).
- `tools/build_native.py` (full native CTest suite), `tools/check_tla.py`, and
  Python regression suites (`221` tests across `test_reviewed_runtime`,
  `test_reviewed_owners`, `test_fast_replay`, `test_fog_volumes`,
  `test_stage_mode`, `test_hud_ownership`, `test_core_native`,
  `test_core_install`, `test_startup_audit_boundaries`) passed.
- Live Stage Midtown (`dl_midtown`): `unlocker_ready=True`, hidden CVar query
  OK (`citadel_hud_visible=1.0`, `sv_cheats=1.0`), advancing frames
  (`6698 -> 6747`), `camera_core`/`camera_effects`/`follow_anchor`/`confetti`
  ready, `movie_audio_marker='pcm-sample-map-v1'`, Scene Sandbox
  `world_ready=True` (`last_error=0`, `ticks=6746`), Native Camera arm
  (`6752 -> 6762`), release (`6763 -> 6771`), clean quit, byte-exact
  `gameinfo.gi` restoration, `0` leftover processes.
- Live Fast Replay (`155670384.dem`): `unlocker_ready=True`, `fast=True`,
  advancing frames (`7723 -> 7756`), seek to tick `12800` (`tick=12824`), all
  capabilities & confetti ready, `movie_audio_marker='pcm-sample-map-v1'`,
  12-player live roster, Apply Game Follow (`follow_active=True`,
  `hud_visible=0.0`) and unpaused Follow (`8098 -> 8128`, `hud_visible=0.0`),
  clean quit, byte-exact `gameinfo.gi` restoration, `0` leftover processes.

## December 23 build 6953 review

Build 6953 (VersionDate Dec 23 2026 16:44:36, SourceRevision 11366756, Steam
buildid 27638866) updates two reviewed binaries — `client.dll` (`92bef55f...`,
`SizeOfImage` grew `+0x1000` from `0x4658000` to `0x4659000`, file size
`62415000`) and `server.dll` (`d9535e4a...`, `SizeOfImage` `0x4c11000`) — and
the Steam depot manifests (`1422451: 7439792347749895680`,
`1422452: 8729118876084358188`, `1422456: 9112142954161554648`). `engine2.dll`
(`fd3cca1b...`), `tier0.dll` (`f5567818...`), `soundsystem.dll` (`b456ff18...`),
`scenesystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`, all stock cfg/gameinfo files
(including `gameinfo.gi` and `steam_input_manifest.vdf`),
`cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and Stock Panorama UI
(`pak01_dir.vpk`) are byte-identical to build 6950.

The 6953 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1ae1be0`, matrix `0x1adb5e0` (call site `0x1adb5fe`), producer
`0x68d820`, aspect helper `0x239b150` (`original_call_rva` `0x68daab`,
`aspect_source_call_rva` `0x68da87`, `aspect_source_interface_pointer_rva`
`0x40cc910`, `scale_constant_rva` `0x27606f0`), globals pointer `0x35f7990`
(via `CSource2Client` vtable `0x2d8f8d8` slot 11 `SetGlobals` `0x1a4b140`), and
the unique named `m_pObserverServices` record (`0x3554830`; getters
`0x8c6230`/`0x8c6250`, still `0xe98`) were verified.
`ReplayCamera.HUD_TAKEOVER_COUNT` remains `0x29c` across all four HUD spans.
All 17 named RTTI vtables, `Preload.MANAGER` (`0x34f17c0`),
`Preload.INTRO_GLOBAL` (`0x40ed730`), Follow ConVar refs (`ENABLED_REF`
`0x3a5d0b0`, `REFS` `0x3a5d0c0..0x3a5d1c0`, `FOLLOW_AIM_REF` `0x3a5ce00`),
`OWN_HEALTH_REF` (`0x40ed478` via `citadel_hud_hide_own_health`), and all 10
Follow anchor spans (`composition` `0x69e070`, `blend` `0x6b4f80`,
`blend_caller` `0x69e29c`, `PLAYER_PAWN_VTABLE` `0x28df7d0`) were verified.
Minimap contracts (`MINIMAP_UPDATE` `0x1f73da0` len `6420`,
`MINIMAP_RANGE_READ` `0x1f74013`, `MINIMAP_CALLERS`
`0x1f5a900`/`0x1f5a9a8`/`0x1f5b004`), `AttachRuntime.INITIALIZER` (`0x2257700`,
`ENTITY_GLOBAL` `0x420ce68`), gameplay-effects filter (`0x3510dd0`, `0x954f40`,
`0x964635`, `0x672360`, `0x6d9e9f`), confetti particle table (manager
`0x18a5a20`, create `0xce7170`, release `0xd1f430`, destroy `0xd1f5d0`,
set_control_point `0xce7ad0`, set_color `0xd105c0`), Scene Sandbox light/shadow
normalizers (`0x23A2F40`, `0x6F2D00`, `0x6F2520`), and the fog volume profile
pin were relocated and verified.

The 6953 `server.dll` (`0x4c11000`) relocated its unique RTTI
`CCitadelGameConfiguration` secondary (+8) vtable to `0x2d19b28` with slots
`0xa937a4`/`0xa937b0`/`0xa8ee40` and all three complete `.pdata` method bodies
(`0xa899f0` len 59, `0xa89a70` len 56, `0xa8ee40` len 298) masked-equal against
6915. The static-CRT cvar unlocker (`server.dll` sha256 `014e9484...`, `320512`
bytes) was rebuilt for exact build 6953 `server.dll` + unchanged 6938–6950
`tier0.dll` (preserving builds 6938/6940/6942/6947/6950 alongside 6953,
`kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking) and passed
all 3 unlocker CTest suites, 6950 predecessor-mutant rejection, and PE
export/import/Tier0 audits. `assets/editing/stock-provenance.json` (`55/64`
reviewed depots) and `assets/editing/profile.json` were synced to build 6953.

Verification on Deadlock build 6953:
- `tools/generate_compatibility.py --write --verify-game-dir` and
  `tools/check_game_update.py` passed (`0` changed/stale/error across all
  reviewed modules, unlocker target, confetti table, native feature pins, and
  stock Panorama UI).
- `tools/build_native.py` (`89/89` CTests), `tools/check_tla.py`, and Python
  regression suites (`221` tests across `test_reviewed_runtime`,
  `test_reviewed_owners`, `test_fast_replay`, `test_fog_volumes`,
  `test_stage_mode`, `test_hud_ownership`, `test_core_native`,
  `test_core_install`, `test_startup_audit_boundaries`) passed.
- Live Stage Midtown (`dl_midtown`): `unlocker_ready=True`, hidden CVar query
  OK (`citadel_hud_visible`, `sv_cheats`), advancing frames (`4973 -> 5123`),
  `camera_core`/`camera_effects`/`follow_anchor`/`confetti` ready,
  `movie_audio_marker='pcm-sample-map-v1'`, Scene Sandbox `world_ready=True`
  (`last_error=0`, `ticks=5122`), Native Camera arm (`5130 -> 5132`), HDR tap
  probe, release (`5138 -> 5139`), clean quit, byte-exact `gameinfo.gi`
  restoration, `0` leftover processes.
- Live Fast Replay (`155670384.dem`): `unlocker_ready=True`, `fast=True`,
  advancing frames (`5555 -> 5633`, tick `698`), all capabilities & confetti
  ready, `movie_audio_marker='pcm-sample-map-v1'`, 12-player roster, Apply
  Follow succeeded (controller `1`), unpause tick advance (`698 -> 791`),
  re-pause (`792`), exact timeline scrub (`792 -> 1432`), clean quit,
  byte-exact `gameinfo.gi` restoration, `0` leftover processes.

## December 23 build 6950 review

Build 6950 (VersionDate Dec 23 2026 07:04:47, SourceRevision 11365336, Steam
buildid 27627554) updates two reviewed binaries — `client.dll` (`d6d5642f...`,
`SizeOfImage` grew `+0x3000` from `0x4655000` to `0x4658000`, file size
`62413976`) and `server.dll` (`1853e339...`, `SizeOfImage` grew `+0x6000` from
`0x4c0c000` to `0x4c12000`) — and the Steam depot manifests
(`1422451: 2917669648512753126`, `1422452: 1997301396755930637`,
`1422456: 4952442153760487652`). `engine2.dll` (`fd3cca1b...`), `tier0.dll`
(`f5567818...`), `soundsystem.dll` (`b456ff18...`), `scenesystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`, all stock cfg/gameinfo files (including `gameinfo.gi`
and `steam_input_manifest.vdf`), `cfg/video_defaults_0..3.txt` +
`cfg/video_version.txt`, and Stock Panorama UI (`pak01_dir.vpk`) are
byte-identical to build 6947.

The 6950 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1ae1780`, matrix `0x1adb180` (call site `0x1adb19e`), producer
`0x68d3c0`, aspect helper `0x239acf0` (`original_call_rva` `0x68d64b`,
`aspect_source_call_rva` `0x68d627`, `aspect_source_interface_pointer_rva`
`0x40cb910`, `scale_constant_rva` `0x275f6f0`), globals pointer `0x35f6990`
(via `CSource2Client` vtable `0x2d8e8c8` slot 11 `SetGlobals` `0x1a4ace0`), and
the unique named `m_pObserverServices` record (`0x3553870`; getters
`0x8c5dd0`/`0x8c5df0`, still `0xe98`) were verified.
`ReplayCamera.HUD_TAKEOVER_COUNT` remains `0x29c` across all four HUD spans.
All 17 named RTTI vtables, `Preload.MANAGER` (`0x34f0800`),
`Preload.INTRO_GLOBAL` (`0x40ec730`), Follow ConVar refs (`ENABLED_REF`
`0x3a5c090`, `REFS` `0x3a5c0a0..0x3a5c1a0`, `FOLLOW_AIM_REF` `0x3a5bde0`),
`OWN_HEALTH_REF` (`0x40ec478` via `citadel_hud_hide_own_health`), and all 10
Follow anchor spans (`composition` `0x69dc10`, `blend` `0x6b4b20`,
`blend_caller` `0x69de3c`, `PLAYER_PAWN_VTABLE` `0x28de7c0`) were verified.
Minimap contracts (`MINIMAP_UPDATE` `0x1f73940` len `6420`,
`MINIMAP_RANGE_READ` `0x1f73bb3`, `MINIMAP_CALLERS`
`0x1f5a4a0`/`0x1f5a548`/`0x1f5aba4`), `AttachRuntime.INITIALIZER` (`0x22572a0`,
`ENTITY_GLOBAL` `0x420be68`), gameplay-effects filter (`0x350fe10`, `0x954ae0`,
`0x9641d5`, `0x671f00`, `0x6d9a3f`), confetti particle table (manager
`0x18a55c0`, create `0xce6d10`, release `0xd1efd0`, destroy `0xd1f170`,
set_control_point `0xce7670`, set_color `0xd10160`), Scene Sandbox light/shadow
normalizers (`0x23A2AE0`, `0x6F28A0`, `0x6F20C0`), and the fog volume profile
pin were relocated and verified.

The 6950 `server.dll` (`0x4c12000`) relocated its unique RTTI
`CCitadelGameConfiguration` secondary (+8) vtable to `0x2d18b08` with slots
`0xa92e24`/`0xa92e30`/`0xa8e4c0` and all three complete `.pdata` method bodies
(`0xa89070` len 59, `0xa890f0` len 56, `0xa8e4c0` len 298) masked-equal against
6915. The static-CRT cvar unlocker (`server.dll` sha256 `fb48af2d...`, `320000`
bytes) was rebuilt for exact build 6950 `server.dll` + unchanged 6938–6947
`tier0.dll` (preserving builds 6938/6940/6942/6947 alongside 6950,
`kSlots6938`, and `DollySafeGetConVarData` slot-43 bounds checking) and passed
all 3 unlocker CTest suites, 6947 predecessor-mutant rejection, and PE
export/import/Tier0 audits. `assets/editing/stock-provenance.json` (`54/64`
reviewed depots) and `assets/editing/profile.json` were synced to build 6950.

Verification on Deadlock build 6950:
- `tools/generate_compatibility.py --write --verify-game-dir` and
  `tools/check_game_update.py` passed (`0` changed/stale/error across all
  reviewed modules, unlocker target, confetti table, native feature pins, and
  stock Panorama UI).
- `tools/build_native.py` (`89/89` CTests), `tools/check_tla.py`, and Python
  regression suites (`test_reviewed_runtime`, `test_reviewed_owners`,
  `test_fast_replay`, `test_fog_volumes`, `test_stage_mode`,
  `test_hud_ownership`, `test_core_native`, `test_core_install`) passed.
- Live Stage Midtown (`dl_midtown`): `unlocker_ready=True`, hidden cvars
  accessible (`citadel_hud_visible`, `sv_cheats`), native frames advancing,
  `camera_core`/`camera_effects`/`follow_anchor`/`confetti` all `ready`,
  `pcm-sample-map-v1` movie-audio marker present, Scene Sandbox
  `world_ready=True` (`last_error=0`), Native Camera arm/release and HDR EXR
  tap armed cleanly, clean exit, exact `gameinfo.gi` restoration, zero leftover
  processes.
- Live Fast Replay (`155670384.dem`): `unlocker_ready=True`, `fast=True`,
  12-player roster loaded, Apply Follow succeeded, unpause (`687 -> 783`),
  re-pause, and exact timeline scrub (`784 -> 1424`) succeeded, clean exit,
  exact `gameinfo.gi` restoration, zero leftover processes.

## December 22 build 6947 review

Build 6947 (VersionDate Dec 22 2026 20:33:17, SourceRevision 11365052, Steam
buildid 27616629) updates two reviewed binaries — `client.dll` (`1a023557...`,
`SizeOfImage` grew `+0x1000` from `0x4654000` to `0x4655000`, file size
`62402712`) and `server.dll` (`70984c5e...`, same `SizeOfImage` `0x4c0c000`) —
plus one stock cfg file (`game/citadel/cfg/steam_input_manifest.vdf`, `15285` ->
`15340` bytes, `sha1 d8c561f8...`, adding `Item5` Steam Input binding) and the
Steam depot manifests (`1422451: 8083985404691832165`,
`1422452: 512434324541401346`, `1422456: 4981386795756741727`). `engine2.dll`
(`fd3cca1b...`), `tier0.dll` (`f5567818...`), `soundsystem.dll` (`b456ff18...`),
`scenesystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`, stock `gameinfo.gi` (`sha1
4035ec91...`), `cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and
Stock Panorama UI (`pak01_dir.vpk`) are byte-identical to build 6942.

The 6947 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1ae01c0`, matrix `0x1ad9bc0` (call site `0x1ad9bde`), producer
`0x68be40`, aspect helper `0x2399730` (`original_call_rva` `0x68c0cb`,
`aspect_source_call_rva` `0x68c0a7`, `aspect_source_interface_pointer_rva`
`0x40c9490`, `scale_constant_rva` `0x275e6c0`), globals pointer `0x35f4990`
(via `CSource2Client` vtable `0x2d8cab8` slot 11 `SetGlobals` `0x1a49720`), and
the unique named `m_pObserverServices` record (`0x3551850`; getters
`0x8c4850`/`0x8c4870`, still `0xe98`) were verified.
`ReplayCamera.HUD_TAKEOVER_COUNT` remains `0x29c` across all four HUD spans
(`0x1cde430`, `0x1d12227`, `0x1cdab90`, `0x1cec310`). All 17 named RTTI vtables,
`Preload.MANAGER` (`0x34ee7e0` via `0x66e7d0`), `Preload.INTRO_GLOBAL`
(`0x40ea2b0`, `rip_reference` `0x1cd4073`), Follow ConVar refs (`ENABLED_REF`
`0x3a59bc0`, `REFS` `0x3a59bd0..0x3a59cd0`, `FOLLOW_AIM_REF` `0x3a59910`),
`OWN_HEALTH_REF` (`0x40e9ff8` via `citadel_hud_hide_own_health` registration
`0x1d9d20` and callback `0x1cfe360`), and all 10 Follow anchor spans (`0x69c690`,
`0x6a8b50`, ..., `blend_caller` `0x69c8bc`, `PLAYER_PAWN_VTABLE` `0x28dc9c0`)
were verified. Minimap contracts (`MINIMAP_UPDATE` `0x1f72380` len `6420`,
`MINIMAP_RANGE_READ` `0x1f725f3`, `MINIMAP_CALLERS`
`0x1f58ee0`/`0x1f58f88`/`0x1f595e4`, `MINIMAP_INIT` `0x1f5c240`),
`AttachRuntime.INITIALIZER` (`0x2255ce0`, `ENTITY_GLOBAL` `0x42099e8`),
gameplay-effects filter (`0x350ddf0`, `0x953570`, `0x962c65`, `0x670980`,
`0x6d84bf`), confetti particle table (manager `0x18a4000`, create `0xce57a0`,
release `0xd1da60`, destroy `0xd1dc00`, set_control_point `0xce6100`, set_color
`0xd0ebf0`), Scene Sandbox light/shadow normalizers (`0x23A1520`, `0x6F1320`,
`0x6F0B40`), and the fog volume profile pin were relocated and verified.

The 6947 `server.dll` (`0x4c0c000`) relocated its unique RTTI
`CCitadelGameConfiguration` secondary (+8) vtable to `0x2d15248` with slots
`0xa91324`/`0xa91330`/`0xa8c9c0` and all three complete `.pdata` method bodies
(`0xa87570` len 59, `0xa875f0` len 56, `0xa8c9c0` len 298) masked-equal against
6915. The static-CRT cvar unlocker (`server.dll` sha256 `8bbe97dd...`, `320000`
bytes) was rebuilt for exact build 6947 `server.dll` + unchanged 6938/6940/6942
`tier0.dll` (preserving builds 6938/6940/6942 alongside 6947, `kSlots6938`, and
`DollySafeGetConVarData` slot-43 bounds checking) and passed all 3 unlocker
CTest suites, 6942 predecessor-mutant rejection, and PE export/import/Tier0
audits. `assets/editing/cfg/steam_input_manifest.vdf`, `cfg-manifest.json`,
`stock-provenance.json` (`53/64` reviewed depots), and `profile.json` were
synced to build 6947.

Offline and live verification on build 6947 passed: `generate_compatibility.py
--verify-game-dir` and `check_game_update.py` exit `0`; `DollyNative.dll`
rebuilt with 89/89 native CTests passing; TLA+ checks and 8 isolated Python
suites passed; live Stage Midtown (`unlocker_ready=True`, hidden cvars queried
without crash, all native capabilities ready, `pcm-sample-map-v1`, Scene Sandbox
`world_ready=True`/`last_error=0`, Native Camera arm/release, clean exit,
byte-exact `gameinfo.gi` restoration) and live Fast Replay (`fast=True`,
12-player roster, Apply Follow `id=1`, unpause `693 -> 786`, exact scrub
`787 -> 1427`, `pcm-sample-map-v1`, clean exit, exact `gameinfo.gi` restoration)
both passed with zero leftover processes.

## December 22 build 6942 review

Build 6942 (VersionDate Dec 22 2026 16:10:08, SourceRevision 11364592, Steam
buildid 27611886) updates four reviewed binaries: `client.dll` (`6e6ebc46...`,
same `SizeOfImage` `0x4654000`, file size `62400152`), `engine2.dll`
(`fd3cca1b...`, same `SizeOfImage` `0x907000`), `soundsystem.dll` (`b456ff18...`,
`SizeOfImage` grew from `0x6c0000` to `0x6c1000`, first audio update since build
6905), `server.dll` (`c8f5dd38...`, same `SizeOfImage` `0x4c0c000`), and Steam
depot manifests (`1422451: 852884229411860437`,
`1422452: 8919382337987260665`, `1422456: 2299950959433328922`). `tier0.dll`
(`f5567818...`), `scenesystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`, stock `gameinfo.gi` (`sha1
4035ec91...`), `cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and
Stock Panorama UI (`pak01_dir.vpk`) are byte-identical to builds 6938/6940.

The 6942 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: every
reviewed `.text` function below `~0xf00000` kept its build 6940 RVA while every
reviewed `.text` function above `~0x1000000` shifted uniformly `+0x70`. Camera
wrapper `0x1adfa70`, matrix `0x1ad9470`, producer `0x68bd70`, globals pointer
`0x35f3990`, and the unique named `m_pObserverServices` record (`0x3550890`;
getters `0x8c46e0`/`0x8c4700`, still `0xe98`) were verified.
`ReplayCamera.HUD_TAKEOVER_COUNT` remains `0x29c` across all four HUD spans
(`0x1cddce0`, `0x1d11ad7`, `0x1cda440`, `0x1cebbc0`). All 17 named RTTI vtables,
`Preload.MANAGER` (`0x34ed870`), Follow ConVar refs (`ENABLED_REF` `0x3a58ba0`,
`REFS` `0x3a58bb0..0x3a58cb0`, `FOLLOW_AIM_REF` `0x3a588f0`), `OWN_HEALTH_REF`
(`0x40e8ff8`), and all 10 Follow anchor spans (`0x69c5c0`, `0x6a8a80`, ...,
`PLAYER_PAWN_VTABLE` `0x28db980`) kept their 6940 RVAs and were verified.
Minimap contracts (`MINIMAP_UPDATE` `0x1f71b90` len `6420`, `MINIMAP_RANGE_READ`
`0x1f71e03`, `MINIMAP_CALLERS` `0x1f586f0`/`0x1f58798`/`0x1f58df4`,
`MINIMAP_INIT` `0x1f5ba50`), `AttachRuntime.INITIALIZER` (`0x22554f0`),
gameplay-effects filter (`0x350ce40`, `0x953400`, `0x962af5`, `0x6708b0`,
`0x6d83ef`), confetti particle table (manager `0x18a38b0`, create `0xce5040`,
release `0xd1d300`, destroy `0xd1d4a0`, set_control_point `0xce59a0`, set_color
`0xd0e490`), Scene Sandbox light/shadow normalizers (`0x23A0D30`, `0x6F1250`,
`0x6F0A70`), and the fog volume profile pin were relocated and verified.

The 6942 `engine2.dll` (`0x907000`) retains every reviewed primary RTTI vtable
(`CEngineClient` `0x4e4820`, `CDemoPlayer` `0x4d9ed8`, `CDemoFile` `0x4da030`,
`CNetworkClientService` `0x521de8`), all 12 accessors, globals, `EngineLayout`
(`kEngine6938Layout`), `engine.replay_stream` (`CDiskDemoBuffer` `0x528238`,
`CRealMemoryDemoBuffer` `0x5282b8`, `read_header_fn` `0x2c950` 1604-byte
masked-equal body and 89 proof bytes, `CDemoPlayer` slot 24 `0x2c790`),
`CMovieRecorder` tables/getters (`0x4f8bd0`/`0x4f8c60`, `host_framerate`
`0x8b5fc8`, `recorder` `0x5bb750`, `float_accessor` `0x3b8f0`, getters
`0xfdac0`/`0xfdad0`/`0xff8cc`), and dynamic `ApplyClockDrift` (`0x67010`) at
their exact build 6938 RVAs.

The 6942 `soundsystem.dll` (`0x6c1000`) was audited against the retained
6905/6915 binary: all five audio owners (`voice_start` `0x96180`, `voice_stop`
`0x98370`, `voice_map_remove` `0x7bc40`, `vmix_start` `0x1a58a0` `+0x700`,
`event_name` `0x1bdbc0` `+0x6e0`) passed unique full `.pdata` masked-equality
checks, and all five RIP-relative voice-table loads agree 5/5 on `0x658fc0`
(`+0x40` from 6905's `0x658f80`). `soundsystem-2026-12-22-6942.json`,
`dolly_sound_compat_generated.hpp`, and `bridge_win.cpp` (`exact_sound_profile`
and `install_movie_audio`) were updated and verified offline by running
`sound_compat_tests` directly against the real 6942 `soundsystem.dll` `.text`
section in both exact and fallback modes.

The 6942 `server.dll` (`0x4c0c000`) relocated its unique RTTI
`CCitadelGameConfiguration` secondary (+8) vtable to `0x2d15288` with slots
`0xa911b4`/`0xa911c0`/`0xa8c850` and all three complete `.pdata` method bodies
(`0xa87400` len 59, `0xa87480` len 56, `0xa8c850` len 298) masked-equal against
6915. The static-CRT cvar unlocker (`server.dll` sha256 `8e4e91aa...`, `320000`
bytes) was rebuilt for exact build 6942 `server.dll` + unchanged 6938/6940
`tier0.dll` (keeping builds 6938 and 6940 accepted alongside 6942, `kSlots6938`,
and `DollySafeGetConVarData` bounds checking) and passed all 3 unlocker CTest
suites, 6940 predecessor-mutant rejection, and PE export/import/Tier0 audits.

Offline and live verification on build 6942 passed: `generate_compatibility.py
--verify-game-dir` and `check_game_update.py` exit `0`; `DollyNative.dll`
rebuilt with 89/89 native CTests passing (plus real 6942 `soundsystem.dll`
snapshot verification in `sound_compat_tests`); targeted Python suites and TLA+
checks passed; live Stage Midtown verified `unlocker_ready=True`, hidden CVar
queries via `cvar_unhide`, advancing frames (`5550 -> 5701`),
`camera_core`/`camera_effects`/`follow_anchor`/`confetti` ready,
`movie_audio_marker='pcm-sample-map-v1'` confirming the new build 6942
`engine2.dll` + `soundsystem.dll` audio pairing, Scene Sandbox
`world_ready=True` (`last_error=0`, `ticks=5700`), Native Camera arm/release,
DX11 HDR tap probe, clean quit (`code 0`), and byte-exact `gameinfo.gi`
restoration; live Fast Replay (`155670384.dem`) verified `unlocker_ready=True`,
`fast=True`, `movie_audio_marker='pcm-sample-map-v1'`, attach schema offsets,
12-player roster, Apply Follow (`id=1`), unpause (`tick 706 -> 799`), pause,
exact timeline scrub (`799 -> 1439`), byte-exact `gameinfo.gi` restoration, and
zero leftover processes or overlays.

## December 22 build 6940 review

Build 6940 (VersionDate Dec 22 2026 14:56:05, SourceRevision 11364394, Steam
buildid 27610422) is a same-day hotfix over build 6938 that changes only
`client.dll` (`ef72c5bc...`, same `SizeOfImage` `0x4654000` and file size
`62399640`), `server.dll` (`5d996fe0...`, same `SizeOfImage` `0x4c0c000`), and
Steam depot manifests (`1422451: 5936813801939626496`,
`1422452: 593318517575333914`, `1422456: 7259343730404154553`). `engine2.dll`
(`065580e4...`), `tier0.dll` (`f5567818...`), `scenesystem.dll`,
`soundsystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`, stock `gameinfo.gi` (`sha1
4035ec91...`), `cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and
Stock Panorama UI (`pak01_dir.vpk`) are byte-identical to build 6938.

The 6940 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1adfa00`, matrix `0x1ad9400`, producer `0x68bd70`, globals pointer
`0x35f3990`, and the unique named `m_pObserverServices` record (`0x3550890`;
getters `0x8c46e0`/`0x8c4700`, still `0xe98`) were verified.
`ReplayCamera.HUD_TAKEOVER_COUNT` remains `0x29c` across all four HUD spans
(`0x1cddc70`, `0x1d11a67`, `0x1cda3d0`, `0x1cebb50`). All Follow ConVar refs
shifted uniformly `+0x10` (`ENABLED_REF` `0x3a58ba0`, `REFS`
`0x3a58bb0..0x3a58cb0`, `FOLLOW_AIM_REF` `0x3a588f0`), while `OWN_HEALTH_REF`
(`0x40e8ff8`), `Preload.MANAGER` (`0x34ed870`), and all 10 Follow anchor spans
(`0x69c5c0`, `0x6a8a80`, ..., `PLAYER_PAWN_VTABLE` `0x28db980`) were verified.
Minimap contracts (`MINIMAP_UPDATE` `0x1f71b20` len `6420`, `MINIMAP_RANGE_READ`
`0x1f71d93`, `MINIMAP_CALLERS` `0x1f58680`/`0x1f58728`/`0x1f58d84`,
`MINIMAP_INIT` `0x1f5b9e0`), `AttachRuntime.INITIALIZER` (`0x2255480`),
gameplay-effects filter (`0x350ce40`, `0x953400`, `0x962af5`, `0x6708b0`,
`0x6d83ef`), confetti particle table (manager `0x18a3840`, create `0xce5040`,
release `0xd1d300`, destroy `0xd1d4a0`, set_control_point `0xce59a0`, set_color
`0xd0e490`), Scene Sandbox light/shadow normalizers (`0x23A0CC0`, `0x6F1250`,
`0x6F0A70`), and the fog volume profile pin were relocated and verified.

The 6940 `server.dll` (`0x4c0c000`) relocated its unique RTTI
`CCitadelGameConfiguration` secondary (+8) vtable to `0x2d152a8` with slots
`0xa91184`/`0xa91190`/`0xa8c820` and all three complete `.pdata` method bodies
(`0xa873d0` len 59, `0xa87450` len 56, `0xa8c820` len 298) masked-equal against
6915. The static-CRT cvar unlocker (`server.dll` sha256 `fa219700...`) was
rebuilt for exact build 6940 `server.dll` + unchanged 6938 `tier0.dll` (keeping
build 6938 accepted alongside 6940, `kSlots6938`, and `DollySafeGetConVarData`
bounds checking) and passed all 3 unlocker CTest suites, 6938 predecessor-mutant
rejection, and PE export/import/Tier0 audits.

Offline and live verification on build 6940 passed: `generate_compatibility.py
--verify-game-dir` and `check_game_update.py` exit `0`; `DollyNative.dll`
rebuilt with 89/89 native CTests passing; targeted Python suites and TLA+
checks passed; live Stage Midtown verified `unlocker_ready=True`, hidden CVar
queries via `cvar_unhide`, advancing frames (`1883 -> 2035`),
`camera_core`/`camera_effects`/`follow_anchor`/`confetti` ready, Scene Sandbox
`world_ready=True` (`last_error=0`), Native Camera arm/release, DX11 HDR tap
probe, and byte-exact `gameinfo.gi` restoration; live Fast Replay
(`155670384.dem`) verified `unlocker_ready=True`, `fast=True`, attach schema
offsets, 12-player roster, Apply Follow (`id=1`), unpause (`tick 691 -> 787`),
pause, exact timeline scrub (`788 -> 1428`), byte-exact `gameinfo.gi`
restoration, and zero leftover processes or overlays.

## December 22 build 6938 review

Build 6938 (VersionDate Dec 22 2026 13:49:40, SourceRevision 11364116, Steam
buildid 27609124) changes `client.dll` (`d51d3ae1...`, `SizeOfImage`
`0x4654000`), `engine2.dll` (`065580e4...`, `SizeOfImage` `0x907000`),
`tier0.dll` (`f5567818...`, `SizeOfImage` `0x3fa000`), `server.dll`
(`fe5914a7...`, `SizeOfImage` `0x4c0c000`), and Steam depot manifests
(`1422451: 6585545587731455956`, `1422452: 5115419359913453902`,
`1422456: 5737470665681114394`). All other reviewed binaries (`scenesystem.dll`,
`soundsystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`), stock `gameinfo.gi` (`sha1
4035ec91...`), `cfg/video_defaults_0..3.txt` + `cfg/video_version.txt`, and
Stock Panorama UI (`pak01_dir.vpk`) are byte-identical to build 6915.

The 6938 `client.dll` was relocated directly against the retained 6915 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1adf9f0`, matrix `0x1ad93f0`, producer `0x68bd70`, globals pointer
`0x35f3990`, and the unique named `m_pObserverServices` record (`0x3550880`;
getters `0x8c46d0`/`0x8c46f0`, still `0xe98`) were verified. One client struct
offset changed: `ReplayCamera.HUD_TAKEOVER_COUNT` shifted from `0x284` to
`0x29c`, independently confirmed across all four HUD code spans (`0x1cddc60`,
`0x1d11a57`, `0x1cda3c0`, `0x1cebb40`). All other camera, preload (`MANAGER`
`0x34ed870`), Follow capability (`ENABLED_REF` `0x3a58b90`, `OWN_HEALTH_REF`
`0x40e8ff8`), Follow anchor (`PLAYER_PAWN_VTABLE` `0x28db910`, all 10 spans),
FollowTarget predicates, attach, and minimap contracts (`MINIMAP_UPDATE`
`0x1f71b10` grew `+117` bytes to `6420` with matching epilogue and unchanged
`+0x273` `MINIMAP_RANGE_READ` bytes; `MINIMAP_INIT` `0x1f5b9d0` with 36 rebased
switch-table RVAs; `MINIMAP_CALLERS` `0x1f58670`/`0x1f58718`/`0x1f58d74`) were
relocated and verified. Gameplay-effects filter (`0x350ce30`, `0x9533f0`,
`0x962ae5`, `0x6708b0`, `0x6d83ef`), confetti particle table (manager
`0x18a3830`, create `0xce5030`, release `0xd1d2f0`, destroy `0xd1d490`,
set_control_point `0xce5990`, set_color `0xd0e480`), Scene Sandbox light/shadow
normalizers (`0x23A0CB0`, `0x6F1250`, `0x6F0A70`), and the fog volume profile
pin were relocated and verified.

`engine2.dll` was relocated against the retained 6915 image (same `SizeOfImage`
`0x907000`). Primary vtables (`CEngineClient` `0x4e4820`, `CDemoPlayer`
`0x4d9ed8`, `CDemoFile` `0x4da030`) and `EngineLayout` (`{0x5ba440, 0x4d9ed8,
0x4e4820, 0x2d450, 0x73190, 0x34c30, 0x28b30, 0x34c70, 0x731e0}`) stayed at
their 6915 RVAs while `CNetworkClientService` moved (`0x521dc8 -> 0x521de8`,
`network_service_get_tick` `0x1d6260`). For `engine.replay_stream`,
`CDiskDemoBuffer`/`CRealMemoryDemoBuffer` relocated to `0x528238`/`0x5282b8`,
`read_header_fn` stayed `0x2c950` (1604-byte masked-equal; all 89 `+0x30` proof
bytes identical), and `CDemoPlayer` slot 24 (`0x2c790`) kept its offsets.
`CMovieRecorder` primary/audio tables moved to `0x4f8bd0`/`0x4f8c60`,
`host_framerate` moved back to `0x8b5fc8` (`recorder` `0x5bb750`,
`float_accessor` `0x3b8f0`), and framerate/frame/time getters moved to
`0xfdad0`/`0xfdac0`/`0xff8cc`. Dynamic `ApplyClockDrift` (`0x67010`) remained
`ok`.

`tier0.dll` (`f5567818...`, same `SizeOfImage` `0x3fa000`) kept `CCvar` vtable
`0x313208` while shifting all 46 `CCvar` slots uniformly by `+0x20` (captured
in `third_party/cvar_unlocker/cvar_slots_6938.inc`). `CCvar::GetConVarData`
(slot 41, `0x6c650 -> 0x6c670`, 191 bytes masked-equal) preserves the exact
`CUtlLinkedList` layout (`+0x48` total, `+0x4a` capacity `& 0x7fff`, `+0x50`
16-byte nodes), confirming `DollySafeGetConVarData` requires no structural
changes. The native effects CVar setter moved `+0x310` to `0x210020` (633 bytes
masked-equal; `find` `0x6c730`, `data` `0x6c670`).

The 6938 `server.dll` grew to `0x4c0c000`; its unique RTTI
`CCitadelGameConfiguration` secondary (+8) vtable relocated to `0x2d15298` with
slots `0xa91064`/`0xa91070`/`0xa8c700` and all three complete `.pdata` method
bodies (`0xa872b0` len 59, `0xa87330` len 56, `0xa8c700` len 298) verified
masked-equal against 6915. The static-CRT cvar unlocker (`server.dll` sha256
`8a546e29...`) was rebuilt for exact build 6938 `server.dll` + `tier0.dll`
(`kSlots6938` + `DollySafeGetConVarData` bounds checking) and passed all 3
unlocker CTest suites, predecessor-mutant rejection, and PE export/import/Tier0
audits.

Offline and live verification on build 6938 passed: `generate_compatibility.py
--verify-game-dir` and `check_game_update.py` exit `0`; `DollyNative.dll` built
cleanly with 89/89 native CTests passing; all TLA+ models/mutants and targeted
Python regression suites passed; live Stage Midtown verified
`unlocker_ready=True`, hidden CVar queries via `cvar_unhide`, advancing frames,
`camera_core`/`camera_effects`/`follow_anchor`/`confetti` ready, Scene Sandbox
`world_ready=True` (`last_error=0`), Native Camera arm/release, DX11 HDR tap
hooks installed, clean exit `0`, and byte-exact `gameinfo.gi` restoration; live
Fast Replay (`155670384.dem`) verified `unlocker_ready=True`, `fast=True`,
attach schema offsets, 12-player roster, Apply Follow (`id=1`), unpause
(`tick 681 -> 777`), pause, exact timeline scrub (`778 -> 1418`), byte-exact
`gameinfo.gi` restoration, and zero leftover processes or overlays.

## December 19 build 6915 review

Build 6915 (VersionDate Dec 19 2026 19:37:55, SourceRevision 11359682) changes
only `client.dll` (`aec678c4...`, `SizeOfImage` `0x447e000`), `engine2.dll`
(`3047f41b...`, `SizeOfImage` `0x907000`), `server.dll` (`d111f9d4...`,
`SizeOfImage` `0x49f4000`), and Steam depot manifests
(`1422451: 5747585942312099412`, `1422452: 6624644101827509527`,
`1422456: 1585402751034808190`). All other reviewed binaries (`tier0.dll`,
`scenesystem.dll`, `soundsystem.dll`, `resourcesystem.dll`,
`rendersystemdx11.dll`, `meshsystem.dll`, `filesystem_stdio.dll`), stock
`gameinfo.gi` (`sha1 4035ec91...`), `cfg/video_defaults_0..3.txt`, and Stock
Panorama UI (`pak01_dir.vpk`) are byte-identical to build 6913.

The 6915 client was relocated directly against the retained 6913 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1a43060`, matrix `0x1a3ca60`, producer `0x5f8190`, globals pointer
`0x34cace0`, and the unique named `m_pObserverServices` record (`0x3427d00`;
getters `0x82b450`/`0x82b470`, still `0xe98`) were verified. All client
camera/preload/follow/attach/minimap contracts (minimap span `0x1ecfd30` with
2 image-base-relative `.data` table displacements shifted `-0xfe0`, minimap
initializer `0x1eb9e70` with 36 rebased self-relative switch-table RVAs) and
Follow anchor spans (`PLAYER_PAWN_VTABLE` `0x27e72c0`) were relocated with
masked verification, and every FollowTarget predicate was re-proven as its
named vtable slot. Gameplay-effects filter (`0x33e4380`, `0x8b8e80`,
`0x8c8225`, `0x5dde30`, `0x64595f`), confetti particle table (create
`0xc499d0`), and Scene Builder light/shadow normalizers (`0x22FE8F0`,
`0x65E7C0`, `0x65DFE0`) were relocated and verified.

`engine2.dll` was relocated against the retained 6913 image (same image size
`0x907000`). Primary vtables (`CEngineClient` `0x4e4820`, `CDemoPlayer`
`0x4d9ed8`, `CDemoFile` `0x4da030`) kept their 6913 RVAs while
`CNetworkClientService` moved (`0x521e18 -> 0x521dc8`); all twelve named slot
accessors were re-proven by slot plus masked whole body, and `EngineLayout`
retains `{0x5ba440, 0x4d9ed8, 0x4e4820, 0x2d450, 0x73190, 0x34c30, 0x28b30,
0x34c70, 0x731e0}`. For `engine.replay_stream`,
`CDiskDemoBuffer`/`CRealMemoryDemoBuffer` relocated to `0x5281f8`/`0x528278`
(seven slots masked-equal), `read_header_fn` stayed `0x2c950` (whole-function
1604-byte masked-equal; all 89 `+0x30` proof bytes identical), and
`CDemoPlayer` slot 24 (`0x2c790`) keeps `+0x1ec/+0x1f0/+0x1f8/+0x1fc`. Both
`CMovieRecorder` tables moved and swapped order (`0x4f8bf0`/`0x4f8c80`),
`host_framerate` moved `-0x20` to `0x8b5fa8` (updated in
`dolly_sound_capture_win.cpp` recorder lookup too), `recorder` (`0x5bb750`) and
`float_accessor` (`0x3b8f0`) stayed unchanged, and framerate/frame/time getters
shifted `+0x20` (`0xfdd80`/`0xfdd70`/`0xffb7c`).

The 6915 `server.dll` grew to `0x49f4000`; its unique RTTI
`CCitadelGameConfiguration` secondary vtable relocated to `0x2be8be0` with
slots `0x9c3c44`/`0x9c3c50`/`0x9c8580` (`+0xb10`), and all three complete
`.pdata` method bodies (`0x9c46c0` len 59, `0x9c4740` len 56, `0x9c8580` len
298) verified masked-equal against 6913. The static-CRT cvar unlocker was
rebuilt (`1424` pair/table checks, 3 CTest suites, predecessor-mutant
rejection, PE export/import/Tier0 audit passed) retaining
`DollySafeGetConVarData` slot-43 bounds checking.

Offline-verified (`tools/generate_compatibility.py --verify-game-dir`,
`tools/check_game_update.py`, unlocker CTests, native CTests, 212 Python
contract/tooling/compat tests) and live-verified on build 6915 Stage Midtown
(`unlocker_ready=True`, `r_citadel_snow=0.0`, native bridge frames advancing
`3021 -> 3029`, `camera_core`/`camera_effects`/`follow_anchor`/`confetti`
ready, Native Camera armed and released cleanly, Scene Sandbox
`world_ready=True` with `last_error=0`, clean quit, exact `gameinfo.gi`
restoration with zero new leftover overlays) and Fast Replay (`12`-hero
roster, `Apply follow` + unpause, bottom player picker, and timeline scrub).

## December 11 build 6913 review

Build 6913 (VersionDate Dec 11 2026 20:14:24, BuildID 27334807) changes only
`client.dll` (`64f021e1...`, `SizeOfImage` `0x447f000`), `engine2.dll`
(`35d9a994...`, `SizeOfImage` `0x907000`), and Steam depot manifests
(`1422451: 2454236862519780123`, `1422452: 6710630114592030012`,
`1422456: 1374172348917426071`). `server.dll` (`283a9509...`), all other
reviewed binaries (`tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`), stock `gameinfo.gi`, `cfg/video_defaults_0..3.txt`,
and Stock Panorama UI (`pak01_dir.vpk`) are byte-identical to build 6912.

The 6913 client was relocated directly against the retained 6912 image by
aligned `.pdata` function mapping with masked whole-span verification: camera
wrapper `0x1a432b0`, matrix `0x1a3ccb0`, producer `0x5f85b0`, globals pointer
`0x34cbce0`, and the unique named `m_pObserverServices` record (`0x3428ca0`;
getters `0x82b690`/`0x82b6b0`, still `0xe98`) were verified. All client
camera/preload/follow/attach/minimap contracts (minimap initializer `0x1eba0c0`
with 36 rebased self-relative switch-table RVAs) and Follow anchor spans were
relocated with masked verification, and every FollowTarget predicate was
re-proven as its named vtable slot. Gameplay-effects filter (`0x33e5380`,
`0x8b90c0`, `0x8c8465`, `0x5de070`, `0x645b9f`), confetti particle table
(create `0xc49c10`), and Scene Builder light/shadow normalizers (`0x22FEB40`,
`0x65EA00`, `0x65E220`) were relocated and verified.

`engine2.dll` was relocated against the retained 6912 image (same image size
`0x907000`). All four named vtables (`CEngineClient` `0x4e4820`, `CDemoPlayer`
`0x4d9ed8`, `CDemoFile` `0x4da030`, `CNetworkClientService` `0x521e18`) and all
globals kept their 6912 RVAs while code accessors shifted by `0`/`-0x10`; all
twelve named slot accessors were re-proven by slot plus masked whole body. The
new `EngineLayout` is `{0x5ba440, 0x4d9ed8, 0x4e4820, 0x2d450, 0x73190,
0x34c30, 0x28b30, 0x34c70, 0x731e0}`. For `engine.replay_stream`,
`CDiskDemoBuffer`/`CRealMemoryDemoBuffer` kept `0x528248`/`0x5282c8` (seven
slots masked-equal), `read_header_fn` relocated to `0x2c950` (masked-equal
apart from 21 rebased jump-table RVAs; all 89 `+0x30` proof bytes identical),
and `CDemoPlayer` slot 24 (`0x2c790`) keeps `+0x1ec/+0x1f0/+0x1f8/+0x1fc`. Both
`CMovieRecorder` tables (`0x4f8ca8`/`0x4f8c50`), `host_framerate` (`0x8b5fc8`),
and recorder (`0x5bb750`) kept their 6912 RVAs, while the framerate/frame/time
getters and ConVar float accessor shifted `-0x10` (`0xfdd60`/`0xfdd50`/`0xffb5c`,
`0x3b8f0`). Because `server.dll` is byte-identical to build 6912, the cvar
unlocker pin is unchanged.

Offline-verified (`tools/generate_compatibility.py --verify-game-dir`,
`tools/check_game_update.py`, native CTests, TLA+ models/mutants) and
live-verified on build 6913 Stage Midtown (`unlocker_ready=True`,
`r_citadel_snow=0.0`, native bridge frames advancing `7188 -> 7424 -> 7432`,
`camera_core`/`camera_effects`/`follow_anchor`/`confetti` ready, Native Camera
armed and released cleanly, Scene Sandbox `world_ready=True` with
`last_error=0`, clean quit, exact `gameinfo.gi` restoration with zero new
leftover overlays).

## December 11 build 6912 review

Build 6912 (VersionDate Dec 11 2026 15:30:39, BuildID 27330758) changes only
`client.dll` (`38989611...`, `SizeOfImage` `0x447f000`), `engine2.dll`
(`eabdb5dd...`, `SizeOfImage` `0x907000`), `server.dll` (`283a9509...`), and
Steam depot manifests (`1422451: 9124335252375476361`,
`1422452: 3137941280295824074`, `1422456: 8191908533236768133`). All other
reviewed binaries (`tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll`,
`filesystem_stdio.dll`), stock `gameinfo.gi`, `cfg/video_defaults_0..3.txt`,
and Stock Panorama UI (`pak01_dir.vpk`) are byte-identical to build 6911.

The 6912 client gains one `.pdata` function, so relocation aligned the 6911 and
6912 function tables (99.8% of functions matched by length/prologue) before
mapping; most code moved by `+0x1e0`/`+0x330`, and several `.rdata` RTTI tables
moved by `+0x8`/`+0x10` (re-found by RTTI name and COL offset with slot
cross-checks). Camera wrapper `0x1a43140`, matrix `0x1a3cb40`, producer
`0x5f8390`, globals pointer `0x34cbce0`, and the `m_pObserverServices` record
(`0x3428cb0`; getters `0x82b520`/`0x82b540`, still `0xe98`) were verified. All
client camera/preload/follow/attach/minimap contracts and Follow anchor spans
were relocated with masked whole-span verification, and every FollowTarget
predicate was re-proven as its named vtable slot. Gameplay-effects filter
(`0x33e5380`, `0x8b8f50`, `0x8c82f5`, `0x5de030`, `0x645a2f`), confetti
particle table (create `0xc49aa0`), and Scene Builder light/shadow normalizers
(`0x22FE9D0`, `0x65E890`, `0x65E0B0`) were relocated and verified.

`engine2.dll` was relocated against the retained 6905 image (same image size).
The demo pointer `0x5ba440`, the `CDemoPlayer`/`CDemoFile` tables, and the
globals did not move. `CEngineClient` (`0x4e4818` -> `0x4e4820`) and
`CNetworkClientService` (`0x521db0` -> `0x521e18`) tables moved, and all twelve
named slot accessors were re-proven by slot plus masked whole body. The new
`EngineLayout` is `{0x5ba440, 0x4d9ed8, 0x4e4820, 0x2d460, 0x731a0, 0x34c40,
0x28b30, 0x34c80, 0x731f0}`. For `engine.replay_stream`, the
`CDiskDemoBuffer`/`CRealMemoryDemoBuffer` tables are `0x528248`/`0x5282c8`
(seven slots masked-equal) and `read_header_fn` is `0x2c960` (masked-equal
apart from 21 rebased jump-table RVAs; the 89 `+0x30` proof bytes are
identical). The read-queue consumer at `CDemoPlayer` slot 24 is unchanged, and
the restructured playback-start routine still resets `+0x1f8` and writes
end_tick `+0x224`. Both `CMovieRecorder` tables moved and swapped order
(`0x4f8ca8`/`0x4f8c50`). The framerate/frame/time getters are now
`0xfdd70`/`0xfdd60`/`0xffb6c` and the ConVar float accessor is `0x3b900`;
host_framerate `0x8b5fc8` and the recorder `0x5bb750` did not move.

The 6912 `server.dll` `.text`/`.data`/`.pdata`/`.reloc` sections are
byte-identical to 6911. Only seven debug-directory/PDB identity bytes and the PE
timestamp changed, so the `CCitadelGameConfiguration` secondary vtable
(`0x2be7b20`; slots `0x9c3134`/`0x9c3140`/`0x9c7a70`) is unchanged. The unlocker
was rebuilt for the new server hash (`1415` pair checks plus rejection by the
6911 predecessor mutant) and also wraps `ICvar` slot 43 (`GetConVarData`) with
`DollySafeGetConVarData` to bounds-check the reviewed `tier6897` `CCvar`
`CUtlLinkedList` (`+0x48` total elements, `+0x4a` capacity, `+0x50` 16-byte
nodes), skip freed slots cleanly, and reject non-pointer sentinels
(`0xffffffff`), eliminating the intermittent `cvar_unhide` access violation
during hideout startup.

Offline-verified (`tools/generate_compatibility.py --verify-game-dir`,
`tools/check_game_update.py`, unlocker CTests, native CTests) and live-verified
on build 6912 Stage Midtown (`cvar_unhide` confirmed 682 concommands / 2999
cvars, `r_citadel_snow=0`, native bridge frames advancing, Native Camera armed,
Scene Sandbox `world_ready=True`, clean quit, exact `gameinfo.gi` restoration
with zero leftover overlays).

## December 11 build 6911 review

Build 6911 (VersionDate Dec 11 2026 13:26:19, BuildID 27328434) changes only
`client.dll` (`2b603027...`, `SizeOfImage` `0x447f000`), `server.dll`
(`1aa13a6c...`), and Steam depot manifests (`1422451: 518281377341039658`,
`1422452: 3317997350695604752`, `1422456: 8747552687363977775`). All other
reviewed binaries (`engine2.dll`, `tier0.dll`, `scenesystem.dll`,
`soundsystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`), stock `gameinfo.gi`,
`cfg/video_defaults_0..3.txt`, and Stock Panorama UI (`pak01_dir.vpk`) are
byte-identical to build 6909. The 6911 client keeps the 6909 section layout and
`.pdata` function count; code moved by `0`/`+0x30`/`+0x70` while `.rdata`/`.data`
layout (globals, named RTTI vtables, `m_pObserverServices` record `0x3428ca0`)
is unchanged. All client camera/preload/follow/attach/minimap contracts and
Follow anchor spans were relocated by `.pdata` function-index mapping with
masked whole-span verification (minimap span `0x1eb9c20` additionally verified
with 36 self-relative switch-table RVAs shifted by `+0x70`), and both
`m_pObserverServices` getters (`0x82b340`/`0x82b360`, `0xe98`) are unchanged.
Gameplay-effects filter (`0x33e5380`, `0x8b8d70`, `0x8c8115`, `0x5dde50`,
`0x64584f`), confetti particle table (create `0xc498c0`), and Scene Builder
light/shadow normalizers (`0x22FE6A0`, `0x65E6B0`, `0x65DED0`) were relocated
and verified. The 6911 `server.dll` code/data/exception/relocation sections are
byte-identical to 6909, so the `CCitadelGameConfiguration` secondary vtable
(`0x2be7b20`; slots `0x9c3134`/`0x9c3140`/`0x9c7a70`) is unchanged; the unlocker
was rebuilt for the new server hash (`1406` pair checks + 6909 predecessor
mutant rejection). Verified offline (`tools/generate_compatibility.py
--verify-game-dir`, `tools/check_game_update.py`, unlocker CTests, native
CTests) and verified live in a headless Stage Midtown session on build 6911
with clean `gameinfo.gi` and overlay restoration.

## December 10 build 6909 review

Build 6909 (VersionDate Dec 10 2026 16:54:00, BuildID 27303976) changes only
`client.dll` (`9e03e0fb...`, `SizeOfImage` `0x447f000`), `server.dll`
(`1e9955f8...`), and Steam depot manifests (`1422451: 2308712362721088948`,
`1422452: 8834558424161985686`, `1422456: 7274119581562751609`). All other
reviewed binaries (`engine2.dll`, `tier0.dll`, `scenesystem.dll`,
`soundsystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`meshsystem.dll`, `filesystem_stdio.dll`), stock `gameinfo.gi`,
`cfg/video_defaults_0..3.txt`, and Stock Panorama UI (`pak01_dir.vpk` /
`pak02_dir.vpk`) are byte-identical to build 6905. All client camera/preload/
follow/attach/minimap contracts, named `m_pObserverServices` schema record and
getters (`0xe98`), gameplay-effects filter (`0x33e5380`, `0x8b8d40`,
`0x8c80e5`, `0x5dde50`, `0x64581f`), confetti particle table, Scene Builder
light/shadow normalizers (`0x22FE630`, `0x65E680`, `0x65DEA0`), and the exact
6909 `server.dll` `CCitadelGameConfiguration` secondary vtable (`0x2be7b20`;
slots `0x9c3134`/`0x9c3140`/`0x9c7a70`) were relocated and verified offline
(`tools/generate_compatibility.py --verify-game-dir`, `tools/check_game_update.py`,
unlocker `1397` pair checks + 6905 predecessor mutant rejection, and native
CTests) and verified live in a headless Stage Midtown session on build 6909
with clean `gameinfo.gi` and overlay restoration.

## December 10 build 6905 review

Build 6905 (VersionDate Dec 10 2026, seasonal snow update) changes `client.dll`,
`server.dll`, `engine2.dll`, `scenesystem.dll`, `soundsystem.dll`,
`rendersystemdx11.dll`, `meshsystem.dll`, stock `game/citadel/gameinfo.gi`
(adding `"phys_cull_internal_mesh_contacts" "1"`), `cfg/video_defaults_0..3.txt`
inside `pak01_dir.vpk`, and the Steam depot manifests (`1422451`, `1422452`,
`1422456`); `tier0.dll`, `resourcesystem.dll`, `filesystem_stdio.dll` and
`deadlock.exe` are byte-identical to build 6899. The retained 6897 `client.dll`
was reviewed directly against build 6905 (`SizeOfImage` `0x447f000`): 112 of 126
reviewed owner regions relocated by exact masked comparison and 1 8-byte leaf
(`0x606c70 -> 0x5dbc90`) by independent matched caller reference; 10 owners
differed only in the MSVC `_Init_thread_epoch` TLS slot offset (`0x68 -> 0x70`,
plus one unrelated enum immediate `4 -> 5` in `0x1b1e090 -> 0x1b3fe40`); the
`CHudMinimap` initializer relocated (`0x1e906f0 -> 0x1eb9b30`, `+0x29440`, 34
jump-table entries shifted by the exact delta, plus one `_Init_thread_epoch`
`0x68 -> 0x70`); `Preload.CLIENT_CODE_SPANS[6]` matched its exact-masked prefix
(`0x1c1e810 -> 0x1c36400`, `+0x25..+0x8a`); and the gameplay screen-option call
site relocated inside unwind fragment #3 (`0x6457bf`, proven by `0x66ddb8aa` +
call `0x5dde40`). All Dolly-consumed schema offsets (`m_pObserverServices`
`+0xe98`, `m_eGameState` `+0x74`, attach fields) are unchanged, and the
confetti/particle `kBuilds` row (`create 0xc49810`) was derived and verified.

Supporting DLLs were reviewed directly against the retained 6897 binaries with
zero unresolved proofs: `engine2.dll` grew to `0x907000` with all 12 reviewed
functions, globals, movie-audio layout (`kEngine6905Layout` + `build6905` movie
tables/accessors `0x4f8bb0`/`0x8b5fc8`/`0x5bb750`/`0x4f8c40`/`0x3bb80`,
`0xfdfb0`, `0xffdac`/`0xfdfa0`), `replay_stream` (`CDiskDemoBuffer` `0x5281e8`,
`CRealMemoryDemoBuffer` `0x528268`, `read_header_fn` `0x2cb40` with exact proof
bytes and verified `read_queue` consumers), and dynamic `ApplyClockDrift`
relocated cleanly; `soundsystem.dll` kept all 5 hook RVAs while relocating
`voice_table` (`0x658fa0 -> 0x658f80`); `scenesystem.dll` shifted `.text`
(`+0xb0`/`+0xf0`/`+0x100`) and `.data` (`+0x40`) with `CSceneSystem` vtable
unchanged (`0x61e808`), producer `0x5ca20..0x5da9a`, and a new `SceneSystemLayout`
row in `dolly_scene_sandbox_runtime_win.cpp` covering lights, barn lights,
bodygroups, and face morphs; `rendersystemdx11.dll` kept its preload vtable
(`0x3f8b18`) and query (`0x5bc10`); and `meshsystem.dll` (`0901b78f...`) kept
byte-identical flex alloc/count bodies (`0x266e5`/`0x39f60`) and `MeshSystem001`
vtable (`0x157968`, slot 19 `0x285b0`). Scene Sandbox client pins relocated to
`CLightObjectDesc::Normalize` `0x22fe5b0` and drop-shadow helpers
`0x65e620` / `0x65de40`. The exact-server unlocker was rebuilt against the new
6905 `server.dll` paired with unchanged 6897/6899 `tier0.dll` (`0x2be7b70`;
slots `0x9c3174`/`0x9c3180`/`0x9c7ab0`, adjustor spacing `0xc`), passing 3
compiled suites and 1388 actual-function checks; the 6899 predecessor refuses
the new pair. Offline verification only; no live game run was executed for this
update.

## December 6 build 6899 review

Build 6899 (VersionDate Dec 06 2026) changes `client.dll`, `server.dll`,
`engine2.dll`, `scenesystem.dll`, `soundsystem.dll`, `resourcesystem.dll`,
`rendersystemdx11.dll`, `filesystem_stdio.dll`, `meshsystem.dll` and the
Steam depot manifests; `tier0.dll` is byte-identical to build 6897, and the
stock cfg, video and UI payloads Dolly checks are unchanged. The retained 6897
`client.dll` was reviewed directly against build 6899 (`SizeOfImage`
`0x4434000`): all 126 reviewed owner regions, all 10 Follow anchor spans and
all client contract spans relocated by exact masked comparison, named vtables
by RTTI, data globals by agreeing relocated RIP consumers, and pdata-less
predicate leaves by their owning vtable slots. The `CHudMinimap` initializer
kept its RVA (`0x1e906f0`, delta `+0x0`, 1341 instructions, 34 jump-table
entries unchanged) and `AttachRuntime.ENTITY_GLOBAL` / `Preload.RESOURCE_GLOBAL`
relocated (`0x400cff0 -> 0x400d000` and `0x40906e0 -> 0x4090700`); all
Dolly-consumed schema offsets (`m_pObserverServices` `+0xe98`, `m_eGameState`
`+0x74`, attach fields) and the confetti/particle `kBuilds` row are unchanged.
All seven supporting DLLs were reviewed directly against the retained 6897
binaries with zero unresolved proofs: `tier0.dll` is byte-identical,
`scenesystem.dll`, `soundsystem.dll`, `resourcesystem.dll`,
`rendersystemdx11.dll` and `filesystem_stdio.dll` kept byte-identical `.text`,
`.data` and `.pdata` sections (only PE header timestamps and 7-byte `.rdata`
debug metadata changed), and `engine2.dll` kept every reviewed vtable,
function RVA, global and movie-audio layout identical to build 6897. The
exact-server unlocker was rebuilt against the new 6899 `server.dll` paired
with the unchanged 6897/6899 `tier0.dll` (`0x2bc5d78`, re-resolved from the
retained 6897 image by unique whole-unwind-family matches of all three
Config001 methods and a unique 24-entry `.rdata` table; slots
`0x9bed34`/`0x9bed40`/`0x9c2f70`, adjustor spacing `0xc`; Tier0 CCvar table
`0x313208` and all 14 adapter slots unchanged), passing 3 compiled suites and
1380 actual-function pair/table checks; the 6897 predecessor refuses the new
pair.

One bounded local check passed on build 6899 (`workflow_passed: true`, elapsed
272.5 s) for startup (`editing_ready`), Scene Sandbox runtime readiness
(`available: true`, `world_ready: true`, `last_error: 0`), Follow capabilities,
four exact seeks (`581`, `5000`, `581`, `64964`) with seek-relief restore,
camera poses and moving path playback (`z_span=24.00`), a 60-frame Color and
paired Depth/EXR take with full decode, a 60-frame Players POV export with full
encode/decode, and Visibility grid activation and restore to Normal, with
normal exit (`exit_code: 0`), deployment and native runtime removed, zero
configuration changes after cleanup, and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or
driver.

Scene sandbox build 6899 pins (`dolly_scene_sandbox_runtime_win.cpp`):
`CLightObjectDesc::Normalize` (`0x22d43d0`, `-0x60` from 6897, verified at
`CreateLightObject` caller `0xa93451`), the street drop-shadow pair
(`0x651460` / `0x6513b0`, unchanged RVAs from 6897, exact 23/24-byte prologues
and `+0xf0`/`+0xfc`/`+0x108`/`+0x12c`/`+0x130` offsets), and the
`meshsystem.dll` MRPH face-morph SHA-256 (`9f6f2e30...`, byte-identical
`0x266e5` / `0x39f60` flex bodies and `scenesystem.dll` flex/mask bodies)
were verified against the installed build 6899 binaries.

## December 4 build 6897 review

Build 6897 (VersionDate Dec 04 2026) changes `client.dll`, `server.dll`,
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
Steam depot manifests; the stock `gameinfo.gi`, cfg, video and UI payloads
Dolly checks are unchanged. The retained 6895 `client.dll` was reviewed
directly against build 6897 (`SizeOfImage` `0x4434000`): 124 of 126 reviewed
owner regions, all 10 Follow anchor spans and 55 of 57 client contract spans
relocated by exact masked comparison, named vtables by RTTI, data globals by
agreeing relocated RIP consumers, and pdata-less predicate leaves by their
owning vtable slots. The `CHudMinimap` initializer relocated (`-0xd80`) with
only its two image-relative indexed-table operands and 34 jump-table entries
shifted by that delta; the one changed non-minimap owner is the hideout
`ShowSurvey` helper (`0x1c35830 -> 0x1c33e30`, 111 instructions), where one
instruction shifted `C_CitadelPlayerPawn::m_CCitadelHeroComponent` from
`+0x1630` to `+0x1620`. All Dolly-consumed schema offsets (`m_pObserverServices`
`+0xe98`, `m_eGameState` `+0x74`, attach fields) and the `CHudMinimap` update
read are unchanged. The confetti/particle `kBuilds` row was derived and
verified against the installed client. All seven supporting DLLs were reviewed
directly against the retained 6866 binaries (unchanged 6866–6895) with zero
unresolved proofs: `tier0.dll`, `scenesystem.dll`, `resourcesystem.dll`,
`rendersystemdx11.dll` and `filesystem_stdio.dll` kept byte-identical `.text`,
`.data` and `.pdata` sections (only PE header timestamps and 10-byte `.rdata`
debug metadata changed), and `engine2.dll` and `soundsystem.dll` kept every
reviewed vtable, function RVA, global and movie-audio layout identical to build
6866. The exact-server unlocker was rebuilt against the new 6897 `server.dll`
and `tier0.dll` pair (`0x2bc46e8`, re-resolved from the retained 6895 image by
unique whole-unwind-family matches of all three Config001 methods and a unique
24-entry `.rdata` table; slots `0x9bd584`/`0x9bd590`/`0x9c17c0`, adjustor
spacing `0xc`; Tier0 CCvar table `0x313208` and all 14 adapter slots unchanged),
passing 3 compiled suites and 1371 actual-function pair/table checks; the 6895
predecessor refuses the new pair.

One bounded local check passed on build 6897 for startup, Follow capabilities,
four exact seeks with seek-relief restore, camera path playback, a 60-frame
Color and paired Depth/EXR take, a 60-frame Players export with full decode,
and Visibility grid activation, with normal exit (`exit_code: 0`), runtime and
deployment removed, and no new crash; two local Steam userdata files updated by
Deadlock's first 6897 launch (`citadelkeys_personal.lst` adding default
`ShopBrowseBuilds`, plus `remotecache.vdf`) were explicitly restored to their
exact pre-run originals. As in builds 6894 and 6895, the final 24-frame
Visibility grid take hit the 250 ms final-frame drain window (23/24 written, 1
dropped) and was discarded by the completeness guard as designed. Recorded game
audio was not exercised live. This does not certify every replay, recording
mode or driver.

Scene sandbox build 6897 pins (`dolly_scene_sandbox_runtime_win.cpp`):
`CLightObjectDesc::Normalize` (`0x22d4430`, `-0xd80` from 6895, identical
length `0x273`, called from `CreateLightObject` at `0xa93451`), the street
drop-shadow pair (`0x651460` / `0x6513b0`, `-0x1140` from 6895, exact 23/24-byte
prologues and `+0xf0`/`+0xfc`/`+0x108`/`+0x12c`/`+0x130` offsets), and the
`meshsystem.dll` MRPH face-morph SHA-256 (`50b3729f...`, byte-identical
`0x266e5` / `0x39f60` flex bodies and `scenesystem.dll` flex/mask bodies) were
verified against the installed build 6897 binaries.

## December 2 build 6895 review

Build 6895 (VersionDate Dec 1 2026) changes `client.dll`, `server.dll` and the
Steam depot manifests; `engine2.dll`, `tier0.dll`, `scenesystem.dll`,
`soundsystem.dll`, `resourcesystem.dll`, `rendersystemdx11.dll`,
`filesystem_stdio.dll` and the stock cfg, video and UI payloads Dolly checks are
unchanged from build 6894. The reviewed 6894 `client.dll` was retained, so build
6895 (`SizeOfImage` `0x4435000`) was reviewed directly against it: all 126
reviewed owner regions, all 10 Follow anchor spans and 55 of 57 client contract
spans relocated by exact masked comparison, named vtables by RTTI, data globals
by agreeing relocated RIP consumers, and the pdata-less predicate leaves by
their owning vtable slots. The two remaining spans are both `CHudMinimap` and
differ only in relocation-class operands: the initializer's two image-relative
indexed-table operands move with the function (`+0x650`, 34 jump-table entries
shifted by the same delta) and the hooked update's two image-relative `.data`
array operands move `-0xb0` with their independently proven neighbours. No
instruction-level change was found in any reviewed function; the update's member
read stays `[rax+0xe30]`, `m_eGameState` stays `+0x74` and the consumed icon
`+0x80` range read and callers are unchanged. The confetti/particle `kBuilds`
row was derived and verified against the installed client. The exact-server
unlocker was rebuilt against the unchanged 6866–6894 Tier0 binary (`0x2bc5740`,
re-resolved from the retained 6894 image by unique whole-unwind-family matches
of all three Config001 methods and a unique 24-entry `.rdata` table; slots
`0x9c05b4`/`0x9c05c0`/`0x9c3ee0`, adjustor spacing `0xc`), passing 3 compiled
suites and 1361 actual-function pair/table checks; the 6894 predecessor refuses
the new pair.

One bounded local check passed on build 6895 for startup, Follow capabilities,
four exact seeks with seek-relief restore, camera path playback, a 60-frame
Color and paired Depth/EXR take, a 60-frame Players export with full decode,
and Visibility grid activation, with normal exit, configuration and runtime
restored and no new crash. As in build 6894, the final 24-frame Visibility grid
take hit the 250 ms final-frame drain window (23/24 written, 1 dropped) and was
discarded by the completeness guard as designed. Recorded game audio was not
exercised live. This does not certify every replay, recording mode or driver.

The Scene Sandbox light normalizer relocates to `0x22d51b0` on the 6895 client
(`+0x650` from 6894, verified at the `CreateLightObject` caller `0xa944c1` with
identical length `0x273`), and the drop-shadow helper pair relocates to
`0x6525a0` (`UpdateDropShadow`) and `0x6524f0` (`DestroyDropShadow`, `+0x650`
from 6894, exact 23- and 24-byte prologues and decal field offsets). The
supporting modules (`scenesystem.dll`, `resourcesystem.dll`, `meshsystem.dll`)
keep their reviewed identities and prologues unchanged.

## December 1 build 6894 review

Build 6894 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock cfg, video and UI payloads Dolly checks are unchanged from build 6891.
The reviewed 6891 `client.dll` was retained, so build 6894 (`SizeOfImage`
`0x4435000`) was reviewed directly against it: all 126 reviewed owner regions,
all 10 Follow anchor spans and 55 of 57 client contract spans relocated by
exact masked comparison, named vtables by RTTI, data globals by agreeing
relocated RIP consumers, and the pdata-less predicate leaves by their owning
vtable slots. The two remaining spans are both `CHudMinimap` and differ only in
relocation-class operands: the initializer's two image-relative indexed-table
operands move with the function (`+0x360`, 34 jump-table entries shifted by the
same delta) and the hooked update's two image-relative `.data` array operands
move `+0xf80` with their independently proven neighbours. No instruction-level
change was found in any reviewed function; the update's member read stays
`[rax+0xe30]`, `m_eGameState` stays `+0x74` and the consumed icon `+0x80` range
read and callers are unchanged. The confetti/particle `kBuilds` row was derived
and verified against the installed client. The exact-server unlocker was rebuilt
against the unchanged 6866–6891 Tier0 binary (`0x2bc46c0`, re-resolved from the
retained 6891 image by unique whole-unwind-family matches of all three
Config001 methods and a unique 24-entry `.rdata` table; slots
`0x9bf4d4`/`0x9bf4e0`/`0x9c2e00`, adjustor spacing `0xc`), passing 3 compiled
suites and 1351 actual-function pair/table checks; the 6891 predecessor refuses
the new pair.

One bounded local check passed on build 6894 for startup, Follow capabilities,
four exact seeks with seek-relief restore, camera path playback, a 60-frame
Color and paired Depth/EXR take, a 60-frame Players export with full decode,
and Visibility grid activation, with normal exit, configuration and runtime
restored and no new crash. On this machine during the run, concurrent GPU load
pushed Visibility grid frame times to ~254 ms (~3.9 FPS), so the final 24-frame
Visibility grid take hit the 250 ms final-frame drain window (23/24 written, 1
dropped) and was discarded by the completeness guard as designed. Recorded game
audio was not exercised live. This does not certify every replay, recording
mode or driver.

The Scene Sandbox light normalizer relocates to `0x22d4b60` on the 6894 client
(`+0x320` from 6891, verified at the `CreateLightObject` caller `0xa93eb1` with
identical length `0x273`), and the drop-shadow helper pair relocates to
`0x651f50` (`UpdateDropShadow`) and `0x651ea0` (`DestroyDropShadow`, `-0x60`
from 6891, exact 23- and 24-byte prologues and decal field offsets). The
supporting modules (`scenesystem.dll`, `resourcesystem.dll`, `meshsystem.dll`)
keep their reviewed identities and prologues unchanged.

## November 30 build 6891 review

Build 6891 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock cfg, video and UI payloads Dolly checks are unchanged from build 6890.
The reviewed 6890 `client.dll` was retained, so build 6891 (`SizeOfImage`
`0x4434000`) was reviewed directly against it: all 126 reviewed owner regions,
all 10 Follow anchor spans and 55 of 57 client contract spans relocated by
exact masked comparison, named vtables by RTTI, data globals by agreeing
relocated RIP consumers, and the pdata-less predicate leaves by their owning
vtable slots. The two remaining spans are both `CHudMinimap` and differ only in
relocation-class operands: the initializer's two image-relative indexed-table
operands move with the function (`-0x550`, 34 jump-table entries shifted by the
same delta) and the hooked update's two image-relative `.data` array operands
move `+0x90` with their independently proven neighbours. No instruction-level
change was found in any reviewed function; the update's member read stays
`[rax+0xe30]`, `m_eGameState` stays `+0x74` and the consumed icon `+0x80` range
read and callers are unchanged. The confetti/particle `kBuilds` row was derived
and verified against the installed client. The exact-server unlocker was rebuilt
against the unchanged 6866–6890 Tier0 binary (`0x2bc41d8`, re-resolved from the
retained 6890 image by unique whole-unwind-family matches of all three
Config001 methods and a unique 24-entry `.rdata` table; slots
`0x9bf514`/`0x9bf584`/`0x9c2e90`; the two `this-8` adjustors are now `0x70`
apart around an unrelated static getter), passing 3 compiled suites and 1341
actual-function pair/table checks; the 6890 predecessor refuses the new pair.

One bounded local check passed on build 6891: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

The Scene Sandbox light normalizer relocates to `0x22d4840` on the 6891
client: the 6883 body (`0x22d58f0..0x22d5b63`, from the retained 6883 image)
has exactly one relocation-masked whole-function match in
`0x22c0000..0x22f0000`, and its single direct callee (`0x22bdd00`) keeps its
`0xfb`-byte length. The 6891 row is keyed by the full `client.dll` SHA-256 and
`SizeOfImage`; any other client still takes the pure fallback.

## November 30 build 6890 review

Build 6890 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6889.
Because no 6889 `client.dll` snapshot was retained on disk, build 6890
(`SizeOfImage` `0x4434000`) was reviewed directly against the saved 6882/6883
image and cross-checked against the 6889 contracts: 123 of 126 reviewed owner
regions, 55 of 57 client contract spans, and all 10 Follow anchor spans
relocated by exact masked comparison, named vtables by RTTI, data globals by
agreeing relocated RIP consumers, and the pdata-less predicate leaves by their
owning vtable slots. The four changed functions were inspected instruction by
instruction: build 6890 removes `C_CitadelGameRules::m_nKothTrailingBonusResist`
at `+0x210` (shifting 37 later fields, including `CHudMinimap` update
`+0x240->+0x23c` and `CCitadel_Modifier_PauseUnPause` slot 6 `+0xa010->+0xa008`,
while leaving Dolly's consumed `m_eGameState` at `+0x74` unchanged); the
`CHudMinimap` member read at update `+0x200` is `[rax+0xe30]` (matching
6882/6883 rather than 6889's `0xe50`) and the consumed icon `+0x80` range read
and callers are unchanged; the gameplay screen-option fragment has one unrelated
read `+0x1660->+0x1670`. The confetti/particle `kBuilds` row was derived and
verified against the installed client. The exact-server unlocker was rebuilt
against the unchanged 6866–6889 Tier0 binary (`0x2bc6168`, independently
verified from `"Source2ServerConfig001"` factory registration and
`CCitadelGameConfiguration` RTTI; slots `0x9c0cc0`/`0x9c0cd4`/`0x9c2da0`),
passing 3 compiled suites and 1331 actual-function pair/table checks; the 6889
predecessor refuses the new pair.

One bounded local check passed on build 6890: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

The Scene Sandbox light normalizer relocates to `0x22d4d90` on the 6890
client: the 6883 body (`0x22d58f0..0x22d5b63`, taken from the retained 6882
image) has exactly one relocation-masked whole-function match in
`0x22d0000..0x22f0000`, and its single direct callee keeps its length. The
6890 row is keyed by the full `client.dll` SHA-256; any other client still
takes the pure fallback.

## November 29 build 6889 review

Build 6889 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `meshsystem.dll` and the stock
cfg, video and UI payloads are unchanged from build 6883. The client relocated
(`SizeOfImage` `0x443b000`): all 57 reviewed contract spans, the camera/clock
functions, Follow anchors and gameplay-effects hooks were re-anchored by exact
or relocation-masked comparison, named vtables by RTTI, data globals by
agreeing relocated RIP consumers, and the pdata-less predicate leaves by their
owning vtable slots. The minimap initializer was reviewed instruction by
instruction: one `CHudMinimap` member offset moved (`0xe30` to `0xe50`); the
consumed icon `+0x80` range read is unchanged. The exact-server unlocker was
rebuilt against the unchanged 6866–6883 Tier0 binary (`0x2bca9d8`; slots
`0x9c3324`/`0x9c3330`/`0x9c3c70`), passing 3 compiled suites and 1321
actual-function pair/table checks; the 6883 predecessor refuses the new pair.
The Scene Sandbox no longer requires a specific `client.dll` size: the optional
light normalizer is used only on the reviewed 6883 (`0x22d58f0`) or 6889
(`0x22d7a20`) client, otherwise the pure fallback runs.
Offline verification only; no live game run was executed for this update.

## November 28 build 6883 review

Build 6883 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock cfg, video and UI payloads are unchanged from build 6882. All 57 reviewed
client contract spans, camera/follow/gameplay-effects anchors, and the particle
table matched build 6882 at their exact RVAs and were verified offline against
the installed `client.dll`. The exact-server unlocker was rebuilt against the
unchanged 6866–6882 Tier0 binary (`0x2bc6570`; slots
`0x9c0f80`/`0x9c0f8c`/`0x9c2e30`), passing 3 compiled suites and 1311
actual-function pair/table checks; the 6882 predecessor refuses the new pair.
Offline verification only; no live game run was executed for this update.

## November 27 build 6882 review

Build 6882 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6880.
Reviewed client owner rows were re-mapped and matched with exact masked
bodies; the indexed minimap jump table and consumed mid-function sites were
requalified individually. The exact-server unlocker was rebuilt against the
unchanged 6866/6871/6873/6875/6877/6880 Tier0 binary
(`0x2bc6570`; slots `0x9c0f80`/`0x9c0f8c`/`0x9c2e30`), passing 3 compiled suites and 1301
actual-function pair/table checks; the 6880 predecessor refuses the new pair.

One bounded local check passed on build 6882: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 27 build 6880 review

Build 6880 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6877.
Reviewed client owner rows were re-mapped and matched with exact masked
bodies; the indexed minimap jump table and consumed mid-function sites were
requalified individually. The exact-server unlocker was rebuilt against the
unchanged 6866/6871/6873/6875/6877 Tier0 binary
(`0x2bc6570`; slots `0x9c1180`/`0x9c118c`/`0x9c3030`), passing 3 compiled suites and 1291
actual-function pair/table checks; the 6877 predecessor refuses the new pair.

One bounded local check passed on build 6880: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 27 build 6877 review

Build 6877 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6875.
Reviewed client owner rows were re-mapped and matched with exact masked
bodies; the indexed minimap jump table and consumed mid-function sites were
requalified individually. The exact-server unlocker was rebuilt against the
unchanged 6866/6871/6873/6875 Tier0 binary
(`0x2bc6580`; slots `0x9c0ad8`/`0x9c0ae4`/`0x9c2c40`), passing 3 compiled suites and 1281
actual-function pair/table checks; the 6875 predecessor refuses the new pair.

One bounded local check passed on build 6877: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 26 build 6875 review

Build 6875 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6873.
All 125 non-minimap client owners relocated with exact masked bodies; the
minimap jump table and two consumed mid-function sites were requalified
individually with zero non-relocation instruction diffs. The exact-server
unlocker was rebuilt against the unchanged 6866/6871/6873 Tier0 binary
(`0x2bc6560`; slots `0x9c0458`/`0x9c0464`/`0x9c25c0`), passing 3 compiled suites and 1271
actual-function pair/table checks; the 6873 predecessor refuses the new pair.

One bounded local check passed on build 6875: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 26 build 6873 review

Build 6873 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6872.
All 125 non-minimap client owners relocated with exact masked bodies; the
minimap jump table and two consumed mid-function sites were requalified
individually with zero non-relocation instruction diffs. The exact-server
unlocker was rebuilt against the unchanged 6866/6871/6872 Tier0 binary
(`0x2bc6570`; slots `0x9c0318`/`0x9c0324`/`0x9c2480`), passing 3 compiled suites and 1261
actual-function pair/table checks; the 6872 predecessor refuses the new pair.

One bounded local check passed on build 6873: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 26 build 6872 review

Build 6872 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6871.
All 125 non-minimap client owners relocated with exact masked bodies; the
minimap jump table and two consumed mid-function sites were requalified
individually with zero non-relocation instruction diffs. The exact-server
unlocker was rebuilt against the unchanged 6866/6871 Tier0 binary
(`0x2bc65a0`; slots `0x9c02b8`/`0x9c02c4`/`0x9c2420`), passing 3 compiled suites and 1251
actual-function pair/table checks; the 6871 predecessor refuses the new pair.

One bounded local check passed on build 6872: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take, a 60-frame Players export with full decode, and a 24-frame Visibility
grid take at tick 64964 with clean return to Normal, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 26 build 6871 review

Build 6871 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6866.
122 client owners relocated with exact masked bodies; the minimap jump table,
two consumed mid-function sites and three single-instruction changed owners
(`CCitadel_Modifier_PauseUnPause` slot 6 `+0x9ff8->+0xa010`, `Follow.0`
composition `EModifierState` enum `0x126->0x127` at `+0x480`, and the
gameplay screen-option fragment unrelated `+0x1658->+0x1660` read at `+0x1292`)
were requalified individually. The exact-server unlocker was rebuilt against
the unchanged 6866 Tier0 binary (`0x2bc65b0`; slots `0x9c0268`/`0x9c0274`/`0x9c23d0`), passing 3
compiled suites and 1241 actual-function pair/table checks; the 6866
predecessor refuses the new pair.

One bounded local check passed on build 6871: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take and a 60-frame Players export with full decode, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 24 build 6866 review

Build 6866 changes `client.dll`, `server.dll`, `engine2.dll`, `tier0.dll`,
`scenesystem.dll`, `soundsystem.dll`, `resourcesystem.dll`,
`rendersystemdx11.dll` and `filesystem_stdio.dll`; the stock `gameinfo.gi`,
cfg, video and UI payloads are unchanged. The 6865 binaries were not retained,
so every module was reviewed directly against the frozen 6864 install (6865
changed only the client and server); no separate 6865-to-6866 comparison is
implied. Client camera, startup, Follow, effects, particle and replay-clock
consumers relocated with exact masked bodies; the minimap jump table and two
consumed mid-function sites were requalified individually. Engine `CDemoPlayer`
accessors kept their RVAs while the demo pointer, both vtables and the
`CEngineClient` accessors moved; the movie recorder table, recorder object,
`host_framerate` registration and its framerate accessor moved (the accessor RVA
is now selected per build instead of fixed). Tier0 kept its CCvar table, lookup,
data and fourteen adapter methods; only the setter moved. Scene producer and
sound owners are unchanged apart from relocations. The exact-server unlocker was
rebuilt (`0x2ba0858`; slots `0x9aed9c`/`0x9aeda8`/`0x9b46e0`), passing 3
compiled suites and 1231 actual-function pair/table checks; the 6865
predecessor refuses the new pair.

One bounded local check passed on build 6866: startup, Follow capabilities,
four exact seeks, camera path playback, a 60-frame Color and paired Depth/EXR
take and a 60-frame Players export with full decode, with normal exit,
configuration and runtime restored and no new crash. Recorded game audio was
not exercised live. This does not certify every replay, recording mode or driver.

## November 23 build 6865 review

Build 6865 changes `client.dll`, `server.dll` and the Steam depot manifests;
`engine2.dll`, `tier0.dll`, `scenesystem.dll`, `soundsystem.dll`,
`resourcesystem.dll`, `rendersystemdx11.dll`, `filesystem_stdio.dll` and the
stock `gameinfo.gi`, cfg, video and UI payloads are unchanged from build 6864.
Client camera, startup, Follow, effects, particle and replay-clock consumers
relocated with exact masked bodies; the minimap jump table and two consumed
mid-function sites were requalified individually. The exact-server unlocker was
rebuilt against the unchanged Tier0 binary (`0x2b9f178`; slots
`0x9abdc4`/`0x9abdd0`/`0x9b18b0`), passing 3 compiled suites and 1221
actual-function pair/table checks; the 6864 predecessor refuses the new pair.
These are offline proofs; live build 6865 acceptance is pending.

## November 18 build 6864 review

Build 6864 changes every reviewed module, the server and the stock GameInfo (a
higher network rate floor only). Client camera, startup, Follow, effects,
particle and replay-clock consumers relocated with exact masked bodies; the
minimap jump table and two consumed mid-function sites were requalified
individually. Engine, Tier0, scene, sound and renderer consumers kept their
layouts; the engine and Tier0 accessors kept their RVAs and the movie recorder
tables moved. The exact-server unlocker was rebuilt; the 6861 predecessor
refuses the new pair. Dolly's editing GameInfo is the new stock file plus the
same two reviewed edits.

Three bounded local checks passed: startup with four exact seeks; camera path
playback with a 60-frame Color and paired Depth/EXR take; and a 60-frame
Players export with full decode. Each exited normally with configuration and
runtime restored and no new crash. This does not certify every replay,
recording mode or driver.

## November 5 build 6860 review

Build 6860 relocates reviewed client camera, startup, Follow and effects consumers,
and the server configuration interface. Additive profiles and a rebuilt exact-pair
unlocker retain earlier reviewed builds. Supporting modules and stock UI/configuration
provenance passed offline verification.

One bounded local replay check passed normal startup and four exact seeks, with
normal exit and exact settings/runtime restoration. The two owned DLLs were removed;
unmounted session caches were preserved. The previously known Steam networking
assertion remained; no new game incident was observed. This does not certify camera
motion, rendered output or recording/export. No new release package is implied.

## October 30 build 6835 review

Build 6835 changes the client and server binaries. Its camera, startup, Follow,
attachment, gameplay effects and particle consumers were reviewed against the
previous build. Indexed image-relative data references moved; the typed observer
member remains 0xe98. The exact-server unlocker was rebuilt. Current stock
configuration, video and UI content were independently verified unchanged.

One live attempt stopped at intro/preload before replay. A second attempt reached
verified preload and editor readiness after the owned game window was brought to
the foreground, then passed four exact replay seeks with normal exit and restored
settings. The minimap guard recorded 152 skipped incomplete updates. Foreground
assistance is part of this result; unassisted intro dismissal, direct camera
movement, path playback, exports and universal replay compatibility are not
qualified by it. No readiness bypass or recording was used.

## October 31 build 6837 review

Build 6837 changes the client and server binaries relative to reviewed build 6835.
Its camera, startup, Follow, attachment, gameplay-effect, particle and minimap
consumers were reviewed directly; no intervening build review is implied.
Indexed image-relative data references and the minimap initializer jump table
moved with preserved structure. The typed observer member remains 0xe98. The
exact-server unlocker was rebuilt, and current stock configuration, video and UI
payloads were independently verified unchanged.

A bounded live check passed normal preload, editor readiness and four exact
replay seeks after bringing the owned game window to the foreground. The guard
recorded 181 skipped incomplete minimap updates; this does not count proven
prevented crashes. Normal exit and configuration/runtime restoration passed.
No recording, direct camera-motion/path-playback or visual/universal replay
qualification is implied. The foreground assistance is part of this result.

## October 31 build 6839 review

Build 6839 changes the client and server relative to reviewed build 6837. The
camera, startup, Follow, attachment, gameplay-effect, particle and minimap
consumers were reviewed directly; no intervening build review is implied.
Indexed image-relative data references and the minimap initializer jump table
moved with preserved structure. The observer member remains 0xe98. The exact-
server unlocker was rebuilt; current stock configuration, video and UI payloads
were independently verified unchanged.

One bounded live check passed normal preload, editor readiness and four exact
replay seeks with normal exit and exact configuration/runtime restoration. No
external window-activation, key or click was sent by the test operator in this
run. The minimap guard recorded 94 skipped incomplete updates; this is not a
count of proven prevented crashes. No recording, direct camera-motion/path-
playback, visual or universal replay qualification is implied.

## Published build definitions

Ordinary build support no longer requires a new Dolly release. Reviewed data
for one build can be appended to `definitions.json` at the repository root and
pushed to the default branch; installed copies fetch it from the GitHub raw
endpoint, cache it beside `Dolly.exe` and use it on the next launch. See
[published build definitions](../DEFINITIONS.md) for the schema and the exact
publish command (`tools/publish_definitions.py`).

The published document covers binary identity and reviewed offsets only: the
client camera record, engine and Tier0 identities with their named layouts,
extra compatibility module pins, editing-configuration consumers and additive
stock-cfg provenance rows. It is strictly additive, so a release pin is never
revoked or reinterpreted.

Keep these release-locked unless the corresponding reviews are rerun:

- **The cvar unlocker.** Dolly's bundled `server.dll` is a patched copy of one
  exact game server binary, so a new `server.dll` always needs a rebuilt
  unlocker and a release. The feed deliberately cannot name a new server pin.
- Follow-anchor, clip-audio, particle and prop-creation tables, plus movie-audio
  capture, which stay gated to their exact reviewed identities.
- The bundled `assets/editing/stock-provenance.json` video-resource pins and its
  own integrity hash. They describe stock content, not a binary identity.
- Any new layout, field or call-chain change that still needs the normal native
  test cycle. Publishing a hash alone does not qualify a build.

## October 30 local runtime qualification

Build 6833 uses the reviewed 6831 game DLLs. A bounded local check passed normal
Dolly startup, replay camera handoff/editor readiness and four exact seeks in one
replay, with normal exit and configuration/runtime restoration. The minimap guard
remains active: it skipped 150 incomplete updates. That count does not establish
how many would crash without the guard or that Valve fixed the underlying fault.
No recording, direct camera movement, path playback or visual output was qualified
by this check; no new package was produced.

The first run correctly refused a stale separate runtime byte prefix before replay
load. The prefix is corrected, and all byte-valued runtime contracts now require
named address anchors and comparison with installed PE bytes. The generated
compatibility owner suite (29 checks) and native suite (39 enabled checks) pass.
Earlier full-suite results refer to the source snapshot before that narrow repair.

## Shared reviewed contracts

`native/profiles/manifest.json` controls accepted module fingerprints and the
narrower feature pins. `native/profiles/runtime-contracts.json` now holds the
shared current preload, replay-camera, Follow and attachment definitions. Its
module identities reference existing reviewed profiles where available. Named
schema fields retain their evidence, stock getter bytes and audited code spans;
attachment field names/types and wire order are shared by Python and native code.
Older Follow correction profiles keep their own layouts and exact checked bytes.
Player capture profiles also keep the scene fingerprint, producer address and
calling convention, record layout, and exact renderer pairing together. This
avoids enabling a new scene build with an older producer entry point.

### Build 6833 (2026-10-30 content update)

Client, server and all seven support modules are byte-identical to the reviewed
6831 install, so no duplicate native profile, unlocker gate or rebuild is needed.
Current Steam manifests independently verify unchanged stock cfg/video/UI. Its
new content-depot identity is appended to the retained history, avoiding a
launch-time dependence on cached manifests. No 6832 module review is implied.
The 6831 code candidate passes 3555 full source tests (19 standard skips) and
39 enabled native checks; the final metadata/doc-only update has separate
owning and actual-launcher-gate proof. In-game qualification remains pending.

### Build 6831 (2026-10-30)

Installed 6831 is reviewed directly against frozen 6829; no 6830 review is
implied. All 132 client regions, consumed layouts and interfaces match,
including the minimap initializer's indexed references and jump table.
Server Config001 owners and tuple still match; the rebuilt exact gate passes
862 actual-function pair/table checks and three compiled tests. Stock payloads
and support modules are unchanged.

Repeated updates also exposed a real startup failure: nine saved depot maps
exceeded the reader's eight-map cap. The bounded history now admits up to 64
reviewed maps while retaining the independent 64 KiB asset limit and all map,
identity, content and video validation. The regression exercises nine and 64
valid maps, rejects 65 maps, malformed identities and oversized assets, and
fails with the old cap. The actual installed editing-configuration gate is
verified after updating the saved history; binary checks alone are insufficient.

### Build 6829 (2026-10-30 third hotfix)

The next client/server update retains the consumed layouts and hook interfaces.
All 132 reviewed client regions are accounted for, including separate indexed-
address and 34-entry jump-table relocation checks for the minimap initializer.
The server Config001 table and complete method bodies still match 6828. Its
new exact fingerprint has an additive rebuilt unlocker gate; 837 actual-function
pair/table checks and three compiled lifecycle/adapter/pair tests pass.
Stock cfg/video/UI and the seven support modules remain unchanged. Current
owning/native checks and earlier full-suite evidence are recorded separately;
in-game qualification is pending.

### Build 6828 (2026-10-30 second hotfix)

The next same-day update changes the client/server again. All 132 reviewed
client regions are accounted for: 131 retain their instruction layouts, and
the minimap initializer's indexed references and 34-entry jump table have a
separate relocation proof. Consumed field offsets and hook interfaces are
unchanged. The server Config001 table and complete method bodies are identical
to 6827, while its exact fingerprint requires a rebuilt additive unlocker gate.
The current pair passes 812 actual-function checks and three compiled tests.
Stock cfg/video/UI and the seven support modules remain unchanged.

The full Python suite passed on the preceding 6827 source candidate before this
hotfix arrived. Current-build compatibility/native checks remain separate;
no 6828 game-runtime or new-replay output claim follows from either.

### Build 6827 (2026-10-30 hotfix)

The same-day hotfix changes the client and server again. All 132 reviewed
client regions map from the frozen 6826 evidence; three regions require
explicit indexed-address/jump-table relocation checks. Dolly's consumed
layouts and hook ABIs are unchanged. The exact server interface tuple was
independently re-reviewed, and the rebuilt unlocker passes 787 actual-function
pair/table checks plus lifecycle and adapter tests. Stock cfg/video/UI and
the seven reviewed support modules remain unchanged. Automatic startup uses
6827; the intermediate 6826 camera/Follow/unlocker records remain separate.
No game-runtime or output qualification is claimed yet.

### Build 6826 (2026-10-30)

The October 30 patch changes the client and server. The reviewed engine,
Tier0, scene, sound, resource, renderer and filesystem modules are unchanged.
Current Steam depot metadata confirms the bundled stock cfg/video payloads;
the shader-loading UI resources also remain byte-identical.

Camera, startup, replay handoff, observer-services, Follow and attachment
consumers have been reviewed at their new addresses. Stock pawn members and
modifier tokens changed in several consumers; those changes are recorded
separately from Dolly's unchanged typed observer-services layout. The minimap
update and initializer were reviewed, including their changed panel members
and relocated jump table, to carry the null-child seek guard forward.

The rebuilt unlocker adds the exact server/Tier0 pair and reviewed
Source2ServerConfig001 table and methods, retaining prior pairs and shutdown
guards. Particle wrappers, gameplay-effect consumers and Follow composition
have separate reviews. These are offline proofs; bounded runtime and output
qualification are still pending.

### Build 6821 (2026-10-26)

The October 26 update changes the client and server; the reviewed engine,
Tier0, scene, sound, resource, renderer and filesystem modules are unchanged.
The camera, replay, Follow, observer-services schema, attachment and preload
contracts use the current reviewed addresses and bytes. One stock startup
function changed after the section Dolly reads; its saved startup section and
containing instruction block are independently equivalent, without changing
the readiness conditions.

The named death-effect controller moved again. Its factory, RTTI vtable,
weight/update functions and named death-event consumer identify the current
object. The screen-option hook and complete relevant caller fragment retain
their instruction structure. Particle wrappers and their stock callees are
reviewed separately. The server interface has a new table and method tuple;
the rebuilt unlocker passes 737 actual-function pair/interface checks, with
the old implementation correctly rejecting the new pair. Stock cfg and video
resources match the current Steam depot content. These are offline proofs;
bounded runtime and rendered-output qualification remain separate.

### Build 6819 (2026-10-22)

The 6819 hotfix changes `client.dll` and `server.dll`; the reviewed engine,
Tier0, scene, sound, resource and renderer files are unchanged from 6817. The
6817-to-6819 complete-owner map relocates all 100 required owners (deltas 0 or
`+0xA0`). Camera wrapper/matrix, preload, Follow, schema, gameplay-effect,
confetti and attachment consumers were regenerated from that map. The server
Source2ServerConfig001 table and all three method bodies are byte-identical to
6817, so the unlocker is an additive exact-hash gate over the retained tuple
(`0x2b5a1b0`; slots `0x99d9e4/0x99d9f0/0x99ab40`), with 712 actual-function
pair/table checks. Offline verification passes; no 6819 live claim yet.

### Build 6807 (2026-10-20)

The next hotfix changes both client and server images. Required camera, startup,
Follow, gameplay and server-interface consumers are reviewed against the 6806
checkpoint. Updated code, named schema records and data-table addresses remain
separate from unchanged field offsets and interface layouts. Earlier profiles
keep their individual checked bytes and admissions; new hashes alone do not
qualify a build. The stock engine, Tier0, filesystem, renderer, scene, sound and
resource files are unchanged.

Stock configuration payloads remain unchanged; provenance records the complete
current Steam depot map. The exact current unlocker pair and generated Python
and C++ artifact pins must agree. Console retains its independent configuration
and server checks while avoiding Native client-layout dependencies.

### Build 6806 (2026-10-20)

The Nurse Harrow update series changed both client and server code. The current
6806 profile adds reviewed camera, startup, replay, schema and Follow contracts,
plus separate gameplay-filter and weather entries. Earlier profiles retain their
own offsets and checked bytes. Scene, sound, resource, renderer, engine and Tier0
files are unchanged from the reviewed 6805 checkpoint; their admissions remain
unchanged. The unlocker adds the exact reviewed server/Tier0 pair and retains its
named interface, table and lifecycle checks.

Stock gameinfo, cfg and video payloads remain unchanged from the 6801 baseline.
The provenance metadata adds the complete installed 6806 Steam depot map.
Configuration dependencies are checked independently of Native camera support,
so Console Legacy can retain its manual route when only the native client layout
is unsupported. It still requires reviewed configuration and unlocker dependencies.
The specific early-development warning is disabled only in Dolly's editing
session; hero announcements and all ordinary readiness checks remain in place.

Offline layout and package checks do not certify runtime output or every new
hero effect. Bounded replay qualification must identify the actual installed
build, replay recording build, outputs and restoration result separately.

### Build 6796 (2026-10-19)

Build 6796 changed `client.dll` and the unlocker target `server.dll`;
`engine2.dll`, `tier0.dll`, `soundsystem.dll`, `scenesystem.dll`,
`resourcesystem.dll` and `rendersystemdx11.dll` are unchanged. All reviewed
client code/data anchors are byte-identical at their 6793 RVAs. The 6796 client
profile, Follow anchor, runtime contract and manifest pin were added. The
reviewed `Source2ServerConfig001` table and method bodies are unchanged from
6793, so the unlocker accepts 6796 through a hash-only patch of the reviewed
6793 binary. Live validation on 6796 covered Native camera startup, the cvar
unlocker, a 0.5x fixed-step game-audio take and a 0.5x reconstructed-audio take;
no live acceptance is claimed beyond those probes.

Use the unified generator from the repository root:

```powershell
python tools/generate_compatibility.py --check
python tools/generate_compatibility.py --write
python tools/generate_compatibility.py --check --verify-game-dir "<Deadlock install>"
```

`--check` is the default and detects stale generated files without writing.
`--write` validates saved reviews and regenerates the Python runtime constants,
native runtime definitions, Follow correction table, player scene table, camera
header and sound header. It needs no installed game and never changes accepted fingerprints or
approves a new build. Native builds run the check before removing the previous
DLL. Edit the reviewed inputs and generator, not generated files.

The optional `--verify-game-dir` reads installed PE files; it never launches or
attaches to Deadlock. It checks the current runtime contract's exact client,
tier0 and resource identities, saved code spans, and named observer-services
field against both stock getters. It also checks the installed scene/renderer
pair, player producer entry bytes and its saved complete code span where present.
It needs the build dependencies used by the
profile tools. This is offline evidence, not an in-game or output certification.

For a game update, first review the changed subsystems and retain the old
profiles. The existing client and sound profile tools remain discovery tools;
their output still needs review. Update the relevant saved contracts, evidence
and manifest pins, then regenerate all six outputs with the unified command.
Inspect the diff, run the Python/native checks, and verify the actual affected
workflow in a bounded owned replay before claiming new runtime support.
Never widen preload or an optional feature's support merely because camera
code was accepted.

Generation preserves each reviewed profile's values and feature gates; it does
not automatically discover private layouts or make Dolly update-proof. Historical
attachment branches and Depth target/calibration contracts remain independently
reviewed. The 6745 player scene candidate uses its reviewed producer at `0x5c8f0`
with the retained ten-argument ABI; older profiles keep their original entries.
Offline review and test passes do not certify live Players or Depth output.

## Historical review: Version6722 hotfix and Follow slide correction

Steam build25614556 uses client44a50bc2.../image40f5000. Exact original6712
and6722 PE files were compared privately; startup, replay, observer, camera,
entity resolver and effect wrapper RVAs/types are reviewed and updated. Other
six reviewed game modules and original gameinfo are unchanged. The separate
hotfix camera profile preserves older profiles and exact-build admission.

The stock normal crouch camera composition still initializes one intermediate
world anchor to zero; custom overrides leave it zero. Blending scales the hero's
world anchor toward map origin. Dolly's guarded correction scopes the actual
current ThirdPerson camera and full observer/tracked-pawn identity, then passes
a private input descriptor with the valid anchor into the exact faulty blend.
Angles, offsets, crouch weight, later ADS/sequence effects and collision remain
stock. No persistent game memory or installed game files are patched. Exact
module and live function bytes gate the resident detours. Missing ownership,
changed config/command, nonfinite data or another callsite passes through.
Optional diagnostics report scopes/blends/corrections/rejections for live proof.
This correction still needs bounded runtime and visual acceptance.

## Historical review: Build 6712 replay startup and schema printing

Production startup now waits for the reviewed normal replay camera handoff
before pausing. The selected replay and first-packet gates remain intact;
read-only, exact-build camera checks replace no existing safety checks.
The state-based starting view and responsive controls were visually accepted.

The stock detailed pawn-schema printer crashes while recursively expanding an
inline structure in this build (schemasystem+0xa4e3, null record). Attachment
queries now use `schema_dump_binding C_CitadelPlayerPawn`, whose reviewed
nonrecursive mode retains typed top-level rows. Existing presence, type and
offset validation remains; the other three schema queries are unchanged.
Bounded live verification returned m_angEyeAngles at4352 as QAngle and exited
normally. Roster/bone and export compatibility checks remain incomplete.

The entity-system global also moved outside the legacy attach-roster scan
window. The new exact-client path verifies initializer20049f0 and resolves
global3cfc7c0, requiring the reviewed CGameEntitySystem primary RTTI vtable on
each lookup. Existing player list, identity and handle validation is retained.
Unrecognized legacy clients retain their existing resolver; a recognized new
client with invalid initializer/type data refuses resolution.

Source-audio event capture worked, but the start-parameter structure shifted:
the initial amplitude/envelope float moved0x24->0x20 and the legacy rate/fade
parameter float moved0x30->0x2c. These offsets now belong to the selected sound
profile, including signature fallback; missing metadata refuses resolution.
The field at new0x30 is integer pitch and must not be read as the old float.
CSV columns retain their meanings; source_volume is not final mixed loudness,
and source_rate_parameter is not asserted to be pitch. Runtime retest pending.

## Historical review: Build 6712 offline compatibility (2026-09-29)

The September 29 profiles cover the camera wrapper and changed view fields,
engine replay accessors, ICvar interface, ten-argument scene producer, renderer
buffer/retirement layouts, audio voice map, particle wrappers, screen effects,
and preload completion. Exact module gates remain in place. The scene producer
requires its matching reviewed renderer because the GPU buffer member moved
from +0x60 to +0x70. CPU allocation pointers remain +0x18. Older camera, engine,
scene, renderer and audio profiles are retained; automatic preload and the editing
baseline target the new build.

The camera's new wrapper is exact-build only; it must not seed the old camera
signature fallback. Its profile generator verifies the reviewed camera functions,
RTTI and engine/tier0 identities before emission. The new unlocker includes a
DLL-local ICvar adapter for two removed virtual slots and tolerates the removed
optional string-token debug export. Its patch and provenance are bundled under
`third_party/cvar_unlocker/`; secure-mode and shutdown guards remain enforced.

The audio generator now emits current `soundsystem-2026-09-29.json` and retained
`soundsystem-2026-09-09.json` profiles. Resolution carries each profile's voice-map
offset and rejects ambiguous cross-profile matches. No game binary is needed to
regenerate the header from saved profiles.

These are offline-reviewed compatibility changes, not an in-game certification.
An owned replay startup, camera/F9 recovery, audio and layered export still need
runtime verification before release. No running game was inspected or modified.

## Historical review: Complete module scan and audio fallback (2026-09-28)

**Check game build** and Native launch now hash seven game modules in one scan:
`client`, `engine2`, `tier0`, `scenesystem`, `soundsystem`, `resourcesystem`, and
`rendersystemdx11`. The manifest lists the existing reviewed pins for all seven.
The details include observed hash, review date, newer-than-reviewed status and
the affected feature. Unknown or missing optional modules make the overall
report unsupported/incomplete but do not change the three-module camera launch
gate. Players capture, audio, preload and renderer diagnostics keep their own
runtime gates. The unlocker's `server.dll` is Dolly's bundled binary, checked
separately, not an installed game-module dependency.

Audio now has an exact-hash fast path and a fail-closed signature fallback.
`tools/generate_sound_profile.py` creates five unique masked instruction-prefix
signatures from the exact reviewed sound binary: four hooks plus the event-name
helper. RIP displacements and direct call/jump operands are wildcarded using
Capstone's operand offsets/sizes. Four decoded RIP-relative references, from
three independent functions, must agree on one aligned slot in writable,
non-executable `.data`. All five prologues are checked. Ambiguous/missing matches,
changed fixed bytes or disagreeing/out-of-range pointers leave audio disabled.
The native worker probes each loaded module base once, avoiding repeated scans
of an unsupported build. The offline Python scan still reports an unknown sound
hash as unreviewed; it does not claim that the native fallback has succeeded.

The saved `native/profiles/soundsystem-2026-09-09.json` preserves the signatures
after Steam replaces the binary. Regenerate its header with
`python tools/generate_sound_profile.py`; add `--game-dir <Deadlock>` only to
rebuild the profile from its exact reviewed binary. The normal client generator
also emits the sound header from this saved profile. It preserves optional
module pins instead of approving them during a client-only review. New sound
code/layouts require a fresh review and updated profile; prefix matches do not
prove every helper or data layout unchanged.

The generated client header and `dolly/preload.py::CLIENT_SHA256` now obtain
their hashes from saved reviewed inputs through the unified generator above.
Camera support accepts several older hashes; preload's code/layout review
accepts one. The manifest's `feature_pins` records that narrower requirement,
which the generator checks against the runtime contract. An older accepted
camera build therefore does not imply preload support. Existing tests also
cross-check the resource-system, native scene, sound and renderer pins. Review
each relevant subsystem before updating its inputs; do not copy the camera's
accepted hash list into preload.

Validation is offline: generated signatures are unique in the installed PE,
native resolution is checked against its full `.text` snapshot, and synthetic
tests cover moved functions/data, signed displacements, ambiguity, changed
prologues, truncation and invalid table targets. A bounded owned replay remains
necessary before claiming in-game capture behavior on a newly updated build.

## Historical reference: Compatibility scanner and generator — 0.5.3

`native/profiles/manifest.json` is the single source of truth for the reviewed
builds. It lists the accepted SHA-256 pin for every reviewed `client.dll`,
`engine2.dll` and `tier0.dll`, plus the date each module was last reviewed.
The Python launcher, the native bridge and `tests/test_native_packaging.py` all
read the same pins, so they cannot drift apart.

On every Native launch Dolly re-hashes the installed modules and classifies the
build:

| Result | Meaning |
| --- | --- |
| Supported | Every installed module hash is listed for this Dolly release. |
| Unsupported | A module is not listed. The message names each module, the observed hash, the reviewed date and whether the file is newer than the review. |
| Incomplete | A required module is missing from the install. |

No network request is made; the manifest is bundled. The current on-demand entry is **Settings → Troubleshooting & recovery →
Startup controls → Check game build**. The section above describes the
original three-module scanner; current scans include the optional modules.

### The AOB fallback

A new game build is normally blocked until its profile is reviewed. When a build
is not listed, the native bridge may still recognize it if a reviewed profile's
wildcard signature matches exactly one location in `.text`. A signature is the
reviewed function body with every RIP-relative displacement and call/jump
operand wildcarded, so it matches only code that is byte-identical modulo
relocated addresses. On a match the bridge re-derives every other camera symbol
from the image (the direct caller, the `CViewRender` vtable through its RTTI
locator, the `SetGlobals` globals pointer and the aspect-source interface
pointer). If any symbol is ambiguous or missing, or the reviewed 32-byte
prologue changed, the build stays blocked. Layout changes still require a new
reviewed profile.

### Historical profile generation procedure

The original client-only procedure has been superseded by the
[shared reviewed-contract workflow](#shared-reviewed-contracts). Profile
discovery does not approve new fingerprints. Review each affected subsystem,
regenerate the saved contracts, inspect and test the changes, then validate
the affected runtime behavior before publishing support.

## Historical reference: 0.3.13 compatibility

This release supports the supplied September 9 client.dll, engine2.dll and tier0.dll.
The previous September 7 client remains supported. Both use the same native
camera hook, view layout, clock access and DOF bridge. Camera movement and
interpolation code were not changed.

The native loader verifies complete file fingerprints. A familiar function
prologue alone is not enough to approve a changed game. In this update, both
camera functions were reconstructed from the saved previous disassembly and
compared against the new file; the only changes were six calls to relocated
helpers. The relocated framing helper was separately checked for equivalence.
The bundled new compatibility profile records this static review.

The new engine2 has identical executable code, data, relocation and exception
sections. The mapped-section differences are debug timestamps and PDB age.
The saved tier0 setter/callback disassembly matches (3,530 instructions), and
its current lookup/data-accessor ABI and interface slots were reviewed.
All three game modules retain exact fingerprint checks. The game's server.dll
is not a native-camera compatibility dependency and is not bundled.

## Historical 0.3.13 installation procedure

1. Check out the matching tag or branch, or use a source ZIP from the same build
   if you have one. Either way the tree must contain the complete repository
   source, including native/src/dolly_effects.cpp and native/tests/effect_tests.cpp.
2. Upload its contents at the GitHub repository root, preserving folder paths.
   For browser uploads use batches: native first, dolly and tests next, then
   remaining folders/root files. Commit every batch before building.
3. Start a new Build Windows app run on the updated branch. Re-running an old
   failed run uses its old checkout and will not include the new commits.
4. Download the successful artifact and extract its Windows_x64 ZIP into a
   fresh directory. Keep Dolly.exe and the complete _internal folder together.
5. Check native startup, play a short path twice, animate DOF, and Stop / restore.

## Historical updater proposal (0.3.13)

This version does not automatically download or install Dolly updates.
The release page is https://github.com/cravvnn/deadlock-dolly/releases.

An update checker can notify users when a matching reviewed Dolly release
is available. Automatic delivery is separate from compatibility validation:
an updater cannot prove that changed game code still uses the same fields,
interfaces, calling conventions or rendering order.

A future implementation can detect installed module fingerprints, compare
them to compatibility metadata attached to a published release, and offer
that complete Windows package. Unrecognized builds should remain blocked in
Native mode until reviewed. Pattern scanning can help maintainers locate
relocated functions, but must not automatically approve an unknown layout.

Console mode remains a temporary alternative when Native is unavailable.
It uses console delivery and does not provide native per-render-frame camera
and DOF synchronization. The bundled unlocker must still work with that build.

Console's primary Play action uses the manual Startup controls rather than the
private-client automatic preload and replay-camera readers. Its configuration
admission is separate from camera layout admission: reviewed engine, Tier0,
filesystem and DX11 settings consumers, bundle integrity, current stock-content
provenance and the exact server/unlocker pair are still required. Native remains
blocked on unknown client layouts. Changed configuration content or consumers
and a changed server ABI remain independent update boundaries.

Dolly's temporary GameInfo sets the stock
`deadlock_early_development_warning_disabled` preference before the specific
early-development warning is constructed. The normal interactive intro retains
its existing verified phase2 advancement. Hero announcements and other prompts
remain available. If one blocks the hideout, the user dismisses it and
**Check startup again** reuses the same owned session and all normal checks.
Dolly does not dispatch input at an unverified screen or load a replay merely
because a timer elapsed. Normal-play warning preferences stay untouched.
