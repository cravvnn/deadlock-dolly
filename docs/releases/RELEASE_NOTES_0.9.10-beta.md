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
