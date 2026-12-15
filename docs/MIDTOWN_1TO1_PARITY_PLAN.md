# Midtown 1:1 Blender Parity Overnight Plan

Autonomous closed-loop calibration plan to dial all **3,153 materials**, lighting, shadows, reflections, post-processing, and Hero NPR shaders on `dl_midtown` in **Blender 5.3** (**EEVEE** + **Cycles**) against live Deadlock ground-truth captures.

## Hard Rules
- **100% Clean-Room MIT ONLY:** Zero references to or bundling of third-party rigs or shaders; verify our clean-room keyword grep across `dolly tests tools docs` returns 0 matches after every wave.
- **Local worktree only:** Commit each verified wave cleanly on `feat/dolly-blender-scene` (`git commit -s`, lowercase `topic: summary`, 72-col body, no dashes, zero AI attribution). **Never push to `main` or package/tag.**
- **Keep `C:` clean & bound `B:` peak disk to ~1.9 GB:**
  - All captures, renders, `.blend`s, and `_tmp` files live under `B:\DeadlockDollyCache\parity_midtown_overnight\`.
  - `.blend` files (`<cid>_current.blend`, ~1.2 GB total for 18 cameras) are **overwritten in place** per wave and share ONE `DollyMapAssets/dl_midtown_current/` folder (~650 MB).
  - Per-camera `*_matid.png` / `*_matid.json` AOVs are deleted immediately after scoring each camera (0 MB retained).
  - Default `--prune-old-tags` deletes previous waves' individual per-camera PNGs automatically after each wave completes, keeping only the latest wave's PNGs + every wave's compact 3-column diff contact sheet (`parity_diff_sheet_<tag>_<engine>.png`, ~3 MB each) + `parity_history.jsonl`.
  - Hard disk-space preflight guard (`--min-free-gb 20.0` on `B:` and `10.0 GB` on `C:`) runs before every camera so the PC can never run out of space overnight.
- **Keep only monotonic wins:** Every wave is scored via `tools/score_blender_parity.py` and logged to `parity_history.jsonl`. Revert any change that regresses global `mean_dE2000` or `SSIM`.

---

## Step 0 — Ground-Truth Capture (Windowed 1280x720, Requires One-Time User Approval)

```powershell
py -3 tools/capture_game_parity_refs.py `
  --game "B:\SteamLibrary\steamapps\common\Deadlock" `
  --out "B:\DeadlockDollyCache\game_refs_midtown_current"
```

Launches Deadlock Stage **windowed** (`-windowed -noborder -w 1280 -h 720`, `max` graphics profile), captures 18 HUD-free PNG plates into `B:\DeadlockDollyCache\game_refs_midtown_current\` (~25 MB total), and deletes each raw screenshot from Deadlock's `screenshots/` folder immediately after converting.

## Baseline Score Command

```powershell
py -3 tools/score_blender_parity.py `
  --game "B:\SteamLibrary\steamapps\common\Deadlock" `
  --refs "B:\DeadlockDollyCache\game_refs_midtown_current" `
  --out  "B:\DeadlockDollyCache\parity_midtown_overnight" `
  --engine eevee --samples 32 --tag baseline
```

Use `--reuse-blends` during pure render/compositor/light tweaks, and re-export whenever geometry/material-building code changes.

---

## Overnight Calibration Waves (Ordered by Map Census Impact)

### Wave 1 — Exact Deadlock Post-Process & Hable Filmic Tonemapper (`100%` of pixels)
- Source: `postprocessing/basepostprocess_deadlock.vpost_c` (32^3 LUT verified identity).
- Implement Deadlock's exact 7-parameter Hable Filmic curve in Blender 5.3 Compositor (`dolly/blender_scene_script.py`):
  - `ExposureBias = 0.8992`, `A = 0.3538`, `B = 0.3258`, `C = 0.2528`, `D = 0.6966`, `E = 0.0`, `F = 0.7819`, `W = 3.9996`.
  - Default `scene.view_settings.view_transform = "Standard"` with Deadlock Hable Compositor enabled (`dolly_use_deadlock_tonemap = 1.0`, 1-click switchable to `0.0` for `AgX`).
  - Match `basepostprocess_deadlock.vpost_c` additive Bloom (`threshold=1.0`, `computeStrength=0.03`, `radius=0.6`) and subtle Vignette (`dolly_vignette_strength`, driven by Scene Property).
- Re-score all 18 views (`--tag wave1_hable`) and inspect `parity_diff_sheet_wave1_hable_eevee.png` + Top Shader Blame leaderboard.

### Wave 2 — `environment_blend.vfx` & `environment_layer.vfx` Missing Layers (`1,705` materials)
- **`F_WORLD_OVERLAY` (`813` Midtown mats):** Wire `g_tColorWorldOverlay` using world-space projection (`Geometry.Position * g_vOverlayScaleRotationTranslation`) for authentic brick/concrete painterly weathering breakup.
- **`F_UV_OVERLAY` (`253` Midtown mats):** Wire `g_tColorOverlay` + `g_tRevealOverlay` + `g_tNormalRoughnessOverlay` modulated by `COLOR_1.Blue` (`_TEXCOORD_4.Z`).
- **Layer 2/3 Roughness, Metallic & UV Transforms (`g_tPacked1/2`, `g_tNormalRoughness2/3`, `g_vScaleRotationTranslation1/2/3`, `F_LAYER1_BIPLANAR` `143` mats):** Blend Layer 2/3 roughness/metallic by `fac2`/`fac3` so wet asphalt puddles and blended trims match in-game specular breakup.
- Re-score (`--tag wave2_env_blend`).

### Wave 3 — Windows, Glass, Decals & Emissive Flags (`1,000+` materials)
- **`environment_parallax_layered.vfx` (`153` mats):** Add camera-ray interior parallax UV offset (`Incoming` in tangent space) + Layer 3 (`g_tColor3` + `g_tMask2`).
- **`citadel_overlay.vfx` (`477` mats):** Wire `g_tSelfIllumTintMask` (`344` mats) and preserve exact decal alpha/normal blending (`F_DECAL_SPACE_NORMALS`).
- **Special `pbr.vfx` flags:** `F_UNLIT` (`14` mats -> camera/glossy/transmission emission), `F_ADDITIVE_BLEND` (`9` mats -> `AddShader(Transparent, Emission)`), `F_GLASS` (`20` mats -> Fresnel glass transmission/reflection), and `F_OVERRIDE_BLOOM_AMOUNT` (`270` mats).
- Re-score (`--tag wave3_windows_decals`).

### Wave 4 — Localized Cubemap Probes, Shadows & Un-Lightmapped Props (`174` Midtown probes)
- Parse `env_combined_light_probe_volume` bounds (`box_mins`, `box_maxs`, `edge_fade_dists`, `origin`, `angles`) from `default_ents.vents`.
- Place EEVEE `LIGHTPROBE_SPHERE` / parallax-corrected local cubemap reflections for the nearest indoor/street probes around the camera (fixing Mid-Boss, Subway, Curiosity Shop, Secret Shop, and alley brass/metal reflections).
- Sample local baked SH2 / probe irradiance for un-lightmapped static props (`simple_prop_painted_01a`, dumpsters, trash cans, vehicles) and calibrate shadow softness + `env_cubemap_fog` height/distance falloff (`cubemapfogstartdistance=1000`, `end=27000`, `heightstart=8233`).
- Re-score (`--tag wave4_probes_shadows`).

### Wave 5 — Clean-Room MIT `Dolly | Deadlock Hero NPR` Portrait Calibration
- Tune `Dolly | Deadlock Hero NPR` directly against the 4 live in-game hero portraits (`hero_abrams_broadway`, `hero_haze_broadway`, `hero_seven_broadway`, `hero_vindicta_broadway`), wiring `g_tNprTransmissiveColor` and `g_tTintMaskRimLightMask` where present and matching Valve's `npr_exposure.py` chromatic ambient retargeting across both EEVEE 5.3 and Cycles 5.3.
- Re-score (`--tag wave5_hero_npr`).

### Wave 6 — Full EEVEE + Cycles Acceptance & `classic_no_snow` Spot-Check
- Run `tools/score_blender_parity.py` on all 18 views in **EEVEE 5.3** (`--tag final_eevee`) AND key representative views in **Cycles 5.3** (`--engine cycles --samples 64 --tag final_cycles`).
- Target acceptance gate:
  - **Global `mean_dE2000 <= 5.5`**, **`global_ssim >= 0.86`**, `|global_mean_dL| <= 2.5`
  - **Zero** missing images (`zero_size_images == 0`), **zero** clean-room violations, all `tests/test_blender_export.py` & `tests/test_stage_ui.py` tests passing.
- Record final summary & `parity_history.jsonl` progression for user review.
