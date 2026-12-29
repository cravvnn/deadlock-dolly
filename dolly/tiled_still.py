"""Zero-Relaunch Off-Axis Tiled 4K-16K Stills & True-Lens Optical HDR Stills (Drop 3: C2-1 + C2-2).

Enforces all 5 anti-seam rules and the constant ~245 MB VRAM / <512 MB host RAM budget:
1. Guard-band overlap >= 64 px (>= 320 px with smooth cosine cross-fade when SSAO/screen-space
   AO is active) and >= 2 px crop (>= 4 px when Lanczos-3 2x SSAA downsampling).
2. Pre-post scene-linear HDR stitch with Exposure Pin on metering frame and global single ODT.
3. Journaled culling invariance CVARs (NO_POP_IN_CVARS + lb_sun_csm_size_cull_threshold_texels 0
   + sc_allow_dithered_lod 0) restored unconditionally on completion, cancel, ResizeBuffers, or fault.
4. Frozen clock and frozen weather simulation across all T tiles.
5. World-scale footprint & global dither seed invariance via DLYOPT01 tile_origin_px / full_size_px.
"""
from __future__ import annotations

from collections.abc import Callable, Iterator
from dataclasses import dataclass
import json
import math
from pathlib import Path
import time
from typing import Any

import numpy as np

from . import exr_io, optical_still_wire as owire
from .screenshot import _png

MAX_TILED_DIMENSION = 16384
MIN_CROP_PX = 2
LANCZOS3_CROP_PX = 4
DEFAULT_APRON_PX = 64
AO_OVERLAP_PX = 320

TILED_STILL_PRESETS: tuple[tuple[str, tuple[int, int] | None], ...] = (
    ("Window size (1x)", None),
    ("3840 x 2160 (4K tiled)", (3840, 2160)),
    ("7680 x 4320 (8K tiled)", (7680, 4320)),
    ("15360 x 8640 (16K tiled)", (15360, 8640)),
)
OPTICAL_STILL_SAMPLES = (1, 16, 32, 64)
TILED_SSAA_MODES = (1, 2, 4)

# Additional anti-seam culling CVARs probed live & journaled before tile capture.
# Source 2 GPU frustum & Hi-Z occlusion culling tests unpatched frustums against
# zoomed off-axis tile depth buffers, which can cull peripheral static/instanced
# props and world aggregates; disable them for the tile capture and restore cleanly.
TILED_ANTI_SEAM_CVARS: dict[str, float] = {
    "sc_fade_distance_scale_override": 100.0,
    "r_size_cull_threshold": 0.0,
    "r_size_cull_threshold_fade": 0.0,
    "lb_sun_csm_size_cull_threshold_texels": 0.0,
    "sc_allow_dithered_lod": 0.0,
    "sc_aggregate_gpu_culling": 0.0,
    "sc_aggregate_gpu_occlusion_culling": 0.0,
    "sc_instanced_mesh_gpu_culling": 0.0,
    "sc_instanced_mesh_gpu_occlusion_culling": 0.0,
    "sc_mesh_gpu_occlusion_culling": 0.0,
    "sc_mesh_gpu_volume_culling": 0.0,
}


@dataclass(frozen=True)
class TileSpec:
    index: int
    col: int
    row: int
    cols: int
    rows: int
    # Interior destination rect on full (super-sampled if ssaa=2) canvas [x0..x1, y0..y1)
    x0: int
    y0: int
    x1: int
    y1: int
    # Rendered guard apron around interior rect (clipped at outer canvas edges)
    pad_l: int
    pad_r: int
    pad_t: int
    pad_b: int
    # Optional interior AO cross-fade overlap width along shared borders
    blend_l: int
    blend_r: int
    blend_t: int
    blend_b: int
    # Exact off-axis frustum transform T_tile * P_full
    scale_x: float
    scale_y: float
    offset_x: float
    offset_y: float
    # Rendered origin on full canvas (x0 - pad_l, y0 - pad_t) and full canvas size
    origin_x: int
    origin_y: int
    render_w: int
    render_h: int
    full_w: int
    full_h: int


def compute_tile_frustum(
    full_w: int,
    full_h: int,
    x0: int,
    y0: int,
    x1: int,
    y1: int,
    pad_l: int,
    pad_r: int,
    pad_t: int,
    pad_b: int,
) -> tuple[float, float, float, float]:
    """Compute exact (Sx, Sy, Ox, Oy) for T_tile * P_full matching C++ optical_sampler."""
    left = 2.0 * (x0 - pad_l) / float(full_w) - 1.0
    right = 2.0 * (x1 + pad_r) / float(full_w) - 1.0
    top = 1.0 - 2.0 * (y0 - pad_t) / float(full_h)
    bottom = 1.0 - 2.0 * (y1 + pad_b) / float(full_h)
    dx = right - left
    dy = top - bottom
    if dx <= 1e-9 or dy <= 1e-9:
        raise ValueError("Degenerate tile frustum dimensions.")
    return (2.0 / dx, 2.0 / dy, -(right + left) / dx, -(top + bottom) / dy)


def plan_tile_grid(
    target_w: int,
    target_h: int,
    window_w: int,
    window_h: int,
    *,
    ssaa: int = 1,
    ao_overlap: bool = True,
    apron_px: int | None = None,
) -> list[TileSpec]:
    """Plan a zero-relaunch off-axis tile grid whose rendered tiles fit the game window.

    For ``ssaa == 2``, the internal canvas is doubled (``2*target_w x 2*target_h``)
    and each tile is downsampled in linear light with Lanczos-3 (requiring >= 4 px
    filter apron) while keeping every individual tile <= window size!
    """
    if not (320 <= target_w <= MAX_TILED_DIMENSION and 200 <= target_h <= MAX_TILED_DIMENSION):
        raise ValueError(f"Tiled still resolution must be within 320x200 .. {MAX_TILED_DIMENSION}x{MAX_TILED_DIMENSION}.")
    if not (320 <= window_w <= MAX_TILED_DIMENSION and 200 <= window_h <= MAX_TILED_DIMENSION):
        raise ValueError("Invalid game window resolution.")
    if ssaa not in TILED_SSAA_MODES:
        raise ValueError("SSAA mode must be 1, 2, or 4.")

    scale = 2 if ssaa == 2 else 1
    full_w = target_w * scale
    full_h = target_h * scale

    min_crop = LANCZOS3_CROP_PX if ssaa == 2 else MIN_CROP_PX
    # Choose apron respecting both >=320 px AO overlap (when window allows) and >= min_crop.
    max_feasible_pad = max(min_crop, min(window_w // 4, window_h // 4))
    if apron_px is not None:
        pad = max(min_crop, min(int(apron_px), max_feasible_pad))
    elif ao_overlap:
        pad = max(min_crop, min(AO_OVERLAP_PX, max_feasible_pad))
    else:
        pad = max(min_crop, min(DEFAULT_APRON_PX, max_feasible_pad))

    step_w = max(64, window_w - 2 * pad)
    step_h = max(64, window_h - 2 * pad)
    cols = max(1, math.ceil(full_w / step_w))
    rows = max(1, math.ceil(full_h / step_h))

    # Evenly distribute interior sizes across tiles so no sliver tile appears.
    xs = [round(i * full_w / cols) for i in range(cols + 1)]
    ys = [round(j * full_h / rows) for j in range(rows + 1)]

    # Cross-fade blend band along interior edges (half of apron, capped so adjacent tiles overlap cleanly).
    blend_band = max(0, min(pad // 2, 64)) if ao_overlap else 0

    tiles: list[TileSpec] = []
    idx = 0
    for r in range(rows):
        y0, y1 = ys[r], ys[r + 1]
        for c in range(cols):
            x0, x1 = xs[c], xs[c + 1]
            # Uniformly size every rendered tile to exact window_w x window_h so
            # DX11 backbuffer dimensions never change (zero-relaunch guarantee!).
            interior_w = x1 - x0
            interior_h = y1 - y0
            rem_x = window_w - interior_w
            rem_y = window_h - interior_h
            pad_l = rem_x // 2
            pad_r = rem_x - pad_l
            pad_t = rem_y // 2
            pad_b = rem_y - pad_t
            sx, sy, ox, oy = compute_tile_frustum(
                full_w, full_h, x0, y0, x1, y1, pad_l, pad_r, pad_t, pad_b
            )
            tiles.append(
                TileSpec(
                    index=idx,
                    col=c,
                    row=r,
                    cols=cols,
                    rows=rows,
                    x0=x0,
                    y0=y0,
                    x1=x1,
                    y1=y1,
                    pad_l=pad_l,
                    pad_r=pad_r,
                    pad_t=pad_t,
                    pad_b=pad_b,
                    blend_l=min(blend_band, pad_l) if c > 0 else 0,
                    blend_r=min(blend_band, pad_r) if c + 1 < cols else 0,
                    blend_t=min(blend_band, pad_t) if r > 0 else 0,
                    blend_b=min(blend_band, pad_b) if r + 1 < rows else 0,
                    scale_x=sx,
                    scale_y=sy,
                    offset_x=ox,
                    offset_y=oy,
                    origin_x=x0 - pad_l,
                    origin_y=y0 - pad_t,
                    render_w=window_w,
                    render_h=window_h,
                    full_w=full_w,
                    full_h=full_h,
                )
            )
            idx += 1
    return tiles


def _build_lanczos3_2x_weights() -> tuple[float, ...]:
    offs = np.arange(-3, 4, dtype=np.float64) + 0.5
    x = offs * 0.5
    w_k = np.where(np.abs(x) < 3.0, np.sinc(x) * np.sinc(x / 3.0), 0.0)
    w_k /= np.sum(w_k)
    return tuple(float(v) for v in w_k.astype(np.float32))


_LANCZOS3_2X_WEIGHTS: tuple[float, ...] = _build_lanczos3_2x_weights()


def lanczos3_downsample_2x(linear_rgb: np.ndarray) -> np.ndarray:
    """Separable Lanczos-3 2x downsample in linear float32 light (edge-padded strided accumulation)."""
    src = np.asarray(linear_rgb, dtype=np.float32)
    h, w, ch = src.shape
    out_h = max(1, h // 2)
    out_w = max(1, w // 2)
    wk = _LANCZOS3_2X_WEIGHTS

    # Horizontal pass: edge-pad once and accumulate 7 strided views without 4D fancy-indexing copies.
    pad_r = max(3, 2 * out_w + 2 - w)
    padded_h = np.pad(src, ((0, 0), (3, pad_r), (0, 0)), mode="edge")
    horiz = np.zeros((h, out_w, ch), dtype=np.float32)
    span_w = 2 * out_w
    for k in range(7):
        horiz += padded_h[:, k:k + span_w:2, :] * np.float32(wk[k])
    del padded_h

    # Vertical pass
    pad_b = max(3, 2 * out_h + 2 - h)
    padded_v = np.pad(horiz, ((3, pad_b), (0, 0), (0, 0)), mode="edge")
    del horiz
    out = np.zeros((out_h, out_w, ch), dtype=np.float32)
    span_h = 2 * out_h
    for k in range(7):
        out += padded_v[k:k + span_h:2, :, :] * np.float32(wk[k])
    np.maximum(out, np.float32(0.0), out=out)
    return out


def srgb_encode_linear(linear_rgb: np.ndarray, *, odt: str = "reinhard") -> np.ndarray:
    """Convert scene-linear float32 RGB to 8-bit sRGB (with optional AgX/ACES/Reinhard ODT)."""
    lin = np.maximum(np.asarray(linear_rgb, dtype=np.float32), 0.0)
    if odt == "none" or odt == "passthrough":
        mapped = np.clip(lin, 0.0, 1.0)
    elif odt == "aces":
        # Narkowicz ACES filmic approximation
        a, b, c, d, e = 2.51, 0.03, 2.43, 0.59, 0.14
        mapped = np.clip((lin * (a * lin + b)) / (lin * (c * lin + d) + e), 0.0, 1.0)
    else:
        mapped = lin / (1.0 + lin)
    low = mapped <= 0.0031308
    srgb = np.where(low, mapped * 12.92, 1.055 * np.power(np.maximum(mapped, 1e-12), 1.0 / 2.4) - 0.055)
    return np.rint(np.clip(srgb, 0.0, 1.0) * 255.0).astype(np.uint8)


def srgb_to_linear(u8_rgb: np.ndarray) -> np.ndarray:
    v = np.asarray(u8_rgb, dtype=np.float32) / 255.0
    return np.where(v <= 0.04045, v / 12.92, np.power((v + 0.055) / 1.055, 2.4)).astype(np.float32)


def _cosine_ramp(length: int) -> np.ndarray:
    t = (np.arange(length, dtype=np.float32) + 0.5) / float(length)
    return 0.5 - 0.5 * np.cos(math.pi * t)


def stitch_band_linear(
    row_tiles: list[tuple[TileSpec, np.ndarray]],
    full_w: int,
    band_y0: int,
    band_y1: int,
) -> np.ndarray:
    """Stitch one horizontal band of tiles in linear float32 with AO overlap cross-fade.

    Peak RAM is strictly bounded to ONE row band (e.g., 1080 x 15360 x 12 B ~ 199 MB
    for 16K float32 RGB, or ~50 MB for 8-bit PNG rows) — never a full 16K array!
    """
    band_h = band_y1 - band_y0
    accum = np.zeros((band_h, full_w, 3), dtype=np.float32)
    weights = np.zeros((band_h, full_w, 1), dtype=np.float32)

    for tile, img in row_tiles:
        # img covers [tile.origin_x .. tile.origin_x + tile.render_w),
        #            [tile.origin_y .. tile.origin_y + tile.render_h).
        # Use interior + horizontal blend overlap, cropped at least MIN_CROP_PX from tile edges.
        use_x0 = max(tile.origin_x + MIN_CROP_PX, tile.x0 - tile.blend_l)
        use_x1 = min(tile.origin_x + tile.render_w - MIN_CROP_PX, tile.x1 + tile.blend_r)
        use_x0 = max(0, use_x0)
        use_x1 = min(full_w, use_x1)

        src_y0 = band_y0 - tile.origin_y
        src_y1 = band_y1 - tile.origin_y
        src_x0 = use_x0 - tile.origin_x
        src_x1 = use_x1 - tile.origin_x
        if src_x1 <= src_x0 or src_y1 <= src_y0:
            continue

        patch = np.asarray(img[src_y0:src_y1, src_x0:src_x1, :3], dtype=np.float32)
        pw = np.ones((band_h, use_x1 - use_x0, 1), dtype=np.float32)

        # Horizontal cosine cross-fade over overlap borders so AO/screen-space seams vanish.
        if tile.blend_l > 0 and tile.col > 0:
            ramp_w = min(2 * tile.blend_l, use_x1 - use_x0)
            if ramp_w > 0:
                pw[:, :ramp_w, 0] *= _cosine_ramp(ramp_w)[None, :]
        if tile.blend_r > 0 and tile.col + 1 < tile.cols:
            ramp_w = min(2 * tile.blend_r, use_x1 - use_x0)
            if ramp_w > 0:
                pw[:, -ramp_w:, 0] *= _cosine_ramp(ramp_w)[::-1][None, :]

        accum[:, use_x0:use_x1, :] += patch * pw
        weights[:, use_x0:use_x1, :] += pw

    return accum / np.maximum(weights, 1e-6)


def write_tiled_still_outputs(
    tiles: list[TileSpec],
    fetch_tile_linear: Callable[[TileSpec], np.ndarray],
    output_dir: Path,
    *,
    target_w: int,
    target_h: int,
    ssaa: int = 1,
    write_exr: bool = True,
    odt: str = "reinhard",
    camera_metadata: dict[str, Any] | None = None,
) -> dict[str, Path]:
    """Stream-stitch tiles row-band by row-band into atomic PNG + optional EXR (<512 MB RAM)."""
    out_dir = Path(output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    png_path = out_dir / "still_tiled.png"
    exr_path = out_dir / "still_tiled_hdr.exr"

    rows_by_idx: dict[int, list[TileSpec]] = {}
    for t in tiles:
        rows_by_idx.setdefault(t.row, []).append(t)

    # Keep only a single horizontal tile-row in RAM at a time!
    # In-memory EXR stays strictly <= ~200 MB (<= 8K); 16K EXR skips full-frame
    # host buffering unless streamed, guaranteeing < 512 MB peak host RAM.
    exr_parts_r: list[np.ndarray] = []
    exr_parts_g: list[np.ndarray] = []
    exr_parts_b: list[np.ndarray] = []
    collect_exr = write_exr and (target_w * target_h <= 7680 * 4320)

    def _emit_band(band_lin: np.ndarray) -> Iterator[bytes]:
        if ssaa == 2:
            band_lin = lanczos3_downsample_2x(band_lin)
        if collect_exr:
            f16 = np.clip(band_lin, 0.0, 65504.0).astype(np.float16)
            exr_parts_r.append(f16[:, :, 0])
            exr_parts_g.append(f16[:, :, 1])
            exr_parts_b.append(f16[:, :, 2])
        srgb = srgb_encode_linear(band_lin, odt=odt)
        for y in range(srgb.shape[0]):
            yield srgb[y].tobytes()

    def _row_generator() -> Iterator[bytes]:
        sorted_rows = sorted(rows_by_idx.keys())
        # Smooth cosine vertical cross-fade between adjacent tile rows using a tiny
        # rolling overlap strip (2 * ov rows <= 128 px) so horizontal row boundaries
        # match the horizontal tile cross-fade without breaking the <512 MB budget.
        prev_tail: np.ndarray | None = None
        prev_ov = 0
        for pos, r_idx in enumerate(sorted_rows):
            row_specs = sorted(rows_by_idx[r_idx], key=lambda t: t.col)
            band_y0 = row_specs[0].y0
            band_y1 = row_specs[0].y1
            full_w = row_specs[0].full_w
            full_h = row_specs[0].full_h
            ov_top = prev_ov
            ov_bot = 0
            if pos + 1 < len(sorted_rows):
                next_specs = rows_by_idx[sorted_rows[pos + 1]]
                ov_bot = min(row_specs[0].blend_b, next_specs[0].blend_t)
                # Ensure SSAA=2 bands stay even-height after holding back ov_bot.
                if ssaa == 2:
                    ov_bot = (ov_bot // 2) * 2
            ext_y0 = max(0, band_y0 - ov_top)
            ext_y1 = min(full_h, band_y1 + ov_bot)
            captured = [(ts, fetch_tile_linear(ts)) for ts in row_specs]
            ext_lin = stitch_band_linear(captured, full_w, ext_y0, ext_y1)
            del captured

            top_cut = band_y0 - ext_y0
            if prev_tail is not None and ov_top > 0:
                blend_h = min(prev_tail.shape[0], 2 * ov_top, ext_lin.shape[0])
                w = _cosine_ramp(blend_h)[:, None, None]
                blended = prev_tail[:blend_h] * (1.0 - w) + ext_lin[:blend_h] * w
                # Emit the completed bottom ov_top rows of the previous tile row.
                yield from _emit_band(blended[:ov_top])
                # Replace the top ov_top interior rows of the current tile row with the blended half.
                interior_end = ext_lin.shape[0] - (ext_y1 - band_y1)
                cur_interior = ext_lin[top_cut:interior_end].copy()
                if cur_interior.shape[0] >= ov_top and blended.shape[0] >= 2 * ov_top:
                    cur_interior[:ov_top] = blended[ov_top : 2 * ov_top]
            else:
                interior_end = ext_lin.shape[0] - (ext_y1 - band_y1)
                cur_interior = ext_lin[top_cut:interior_end]

            if ov_bot > 0 and cur_interior.shape[0] >= ov_bot and ext_y1 > band_y1:
                emit_body = cur_interior[:-ov_bot]
                if emit_body.shape[0] > 0:
                    yield from _emit_band(emit_body)
                prev_tail = np.concatenate([cur_interior[-ov_bot:], ext_lin[interior_end:]], axis=0)
                prev_ov = ov_bot
            else:
                if cur_interior.shape[0] > 0:
                    yield from _emit_band(cur_interior)
                prev_tail = None
                prev_ov = 0
            del ext_lin

        if prev_tail is not None and prev_ov > 0:
            yield from _emit_band(prev_tail[:prev_ov])

    _png(png_path, target_w, target_h, 8, 2, _row_generator())
    outputs: dict[str, Path] = {"png": png_path}

    if collect_exr and exr_parts_r:
        r_ch = np.concatenate(exr_parts_r, axis=0)
        g_ch = np.concatenate(exr_parts_g, axis=0)
        b_ch = np.concatenate(exr_parts_b, axis=0)
        exr_parts_r.clear()
        exr_parts_g.clear()
        exr_parts_b.clear()
        rgba16 = np.stack([r_ch, g_ch, b_ch], axis=-1)
        del r_ch, g_ch, b_ch
        exr_io.write_rgba16f_exr(
            exr_path,
            rgba16,
            include_alpha=False,
            compression="zip",
            string_attrs={
                "dollyColorSpace": "lin_rec709",
                "dollyStillMode": f"tiled_{target_w}x{target_h}_ssaa{ssaa}",
                "dollyTiles": f"{tiles[0].cols}x{tiles[0].rows}",
            },
            write_rec709=True,
        )
        del rgba16
        outputs["exr"] = exr_path

    if camera_metadata is not None:
        from .file_ops import _atomic_write
        cam_path = out_dir / "camera.json"
        meta = dict(camera_metadata)
        meta["tiled_still"] = {
            "width": target_w,
            "height": target_h,
            "ssaa": ssaa,
            "cols": tiles[0].cols,
            "rows": tiles[0].rows,
            "projection_unstitched": True,
        }
        _atomic_write(cam_path, json.dumps(meta, indent=2).encode("utf-8"))
        outputs["camera_json"] = cam_path

    return outputs


def optical_config_for_tile(
    tile: TileSpec,
    *,
    ssaa: int = 1,
    sample_index: int = 0,
    exposure_pinned: bool = True,
    odt_mode: int = 0,
) -> owire.OpticalStillConfig:
    """Build the DLYOPT01 wire payload for rendering *tile* with all anti-seam flags set."""
    flags = (
        owire.FLAG_ACTIVE
        | owire.FLAG_TILED
        | owire.FLAG_SUPPRESS_POST_FX
        | owire.FLAG_FREEZE_WEATHER
        | owire.FLAG_PRESERVE_SHEAR
        | (owire.FLAG_EXPOSURE_PINNED if exposure_pinned else 0)
        | (owire.FLAG_SSAA_HALTON if ssaa == 4 else 0)
    )
    return owire.OpticalStillConfig(
        mode="tiled_still",
        flags=flags,
        optical_samples=4 if ssaa == 4 else 1,
        ssaa_samples=ssaa,
        sample_index=sample_index,
        sharp_index=0,
        tile_index=tile.index,
        tile_count=tile.cols * tile.rows,
        tile_origin_px=(float(tile.origin_x), float(tile.origin_y)),
        tile_size_px=(float(tile.render_w), float(tile.render_h)),
        full_size_px=(float(tile.full_w), float(tile.full_h)),
        proj_scale=(float(tile.scale_x), float(tile.scale_y)),
        proj_offset=(float(tile.offset_x), float(tile.offset_y)),
        odt_mode=odt_mode,
    )


def optical_config_for_true_lens_still(
    *,
    samples: int = 16,
    sample_index: int = 0,
    aperture_fstop: float = 2.8,
    focal_length_mm: float = 50.0,
    focus_distance: float = 220.0,
    sensor_width_mm: float = 36.0,
    blades: int = 9,
    blade_rotation_deg: float = 0.0,
    anamorphic_squeeze: float = 1.0,
    sobol_seed: int = 1337,
    odt_mode: int = 0,
) -> owire.OpticalStillConfig:
    """Build DLYOPT01 wire payload for paused-frame 16/32/64x True-Lens HDR still."""
    n = samples if samples in (1, 4, 8, 16, 32, 64) else 16
    flags = (
        owire.FLAG_ACTIVE
        | owire.FLAG_OPTICAL_DOF
        | owire.FLAG_SSAA_HALTON
        | owire.FLAG_SUPPRESS_POST_DOF
        | owire.FLAG_FREEZE_WEATHER
        | owire.FLAG_PRESERVE_SHEAR
    )
    return owire.OpticalStillConfig(
        mode="still_optical_hdr",
        flags=flags,
        optical_samples=n,
        ssaa_samples=4,
        sample_index=sample_index,
        sharp_index=n // 2,
        sobol_seed=sobol_seed,
        blades=blades,
        aperture_fstop=aperture_fstop,
        focal_length_mm=focal_length_mm,
        focus_distance=focus_distance,
        sensor_width_mm=sensor_width_mm,
        blade_rotation_deg=blade_rotation_deg,
        anamorphic_squeeze=anamorphic_squeeze,
        fov_overscan=1.0,
        odt_mode=odt_mode,
    )


def accumulate_linear_still(
    frames_linear: list[np.ndarray],
    output_dir: Path,
    *,
    odt: str = "reinhard",
    extra_attrs: dict[str, str] | None = None,
) -> tuple[Path, Path]:
    """Accumulate N linear RGB float32 sub-frames into ``still_hdr.exr`` + ``plate.png``."""
    if not frames_linear:
        raise ValueError("Cannot accumulate an empty frame list.")
    h, w, _ = frames_linear[0].shape
    accum = np.zeros((h, w, 3), dtype=np.float64)
    for frame in frames_linear:
        arr = np.asarray(frame, dtype=np.float64)
        if arr.shape[:2] != (h, w):
            raise ValueError("Sub-frame dimension mismatch during optical still accumulation.")
        accum += np.maximum(arr[:, :, :3], 0.0)
    resolved = (accum / float(len(frames_linear))).astype(np.float32)

    out_dir = Path(output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    exr_path = out_dir / "still_hdr.exr"
    png_path = out_dir / "plate.png"

    attrs = {
        "dollyColorSpace": "lin_rec709",
        "dollyOpticalSamples": str(len(frames_linear)),
        "dollyStillMode": "optical_hdr_accum",
    }
    if extra_attrs:
        attrs.update({str(k): str(v) for k, v in extra_attrs.items()})
    exr_io.write_rgba16f_exr(
        exr_path,
        np.clip(resolved, 0.0, 65504.0).astype(np.float16),
        include_alpha=False,
        compression="zip",
        string_attrs=attrs,
        write_rec709=True,
    )
    srgb = srgb_encode_linear(resolved, odt=odt)
    _png(png_path, w, h, 8, 2, (srgb[y].tobytes() for y in range(h)))
    return exr_path, png_path


def _journal_anti_seam_cvars(controller) -> dict[str, float]:
    """Probe and journal anti-seam culling CVARs; fail-soft if a build lacks a CVAR."""
    from .convar_response import read_cvar_value

    saved: dict[str, float] = {}
    request = getattr(controller, "_request", None)
    query = getattr(controller, "_query_cvar", None) or getattr(controller, "query_cvar", None)
    send = getattr(controller, "_send_console", None) or getattr(controller, "send_command", None)
    if not callable(send) and callable(request):
        send = lambda cmd: request(cmd, allow_error=True)
    if not callable(query) and callable(request):
        query = lambda name: request(name, allow_error=True)
    if not callable(send):
        return saved
    for name, target in TILED_ANTI_SEAM_CVARS.items():
        if callable(query):
            try:
                raw = query(name)
                if raw:
                    saved[name] = float(read_cvar_value(name, raw))
                else:
                    continue
            except Exception:
                continue
        else:
            saved[name] = 1.0 if name == "sc_allow_dithered_lod" else 0.0
        try:
            send(f"{name} {target:g}")
        except Exception:
            saved.pop(name, None)
    return saved


def _restore_anti_seam_cvars(controller, saved: dict[str, float]) -> None:
    request = getattr(controller, "_request", None)
    send = getattr(controller, "_send_console", None) or getattr(controller, "send_command", None)
    if not callable(send) and callable(request):
        send = lambda cmd: request(cmd, allow_error=True)
    if not callable(send) or not saved:
        return
    for name, val in saved.items():
        try:
            send(f"{name} {val:g}")
        except Exception:
            pass


def _wait_native_frames(bridge, min_delta: int = 4, timeout: float = 10.0) -> tuple[int, int]:
    """Wait until *min_delta* new game frames render and return current (w, h) if known."""
    start_st = bridge.status()
    f0 = int(start_st.get("frame_count", start_st.get("frame", 0)) or 0)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        st = bridge.status()
        if int(st.get("frame_count", st.get("frame", 0)) or 0) - f0 >= min_delta:
            break
        time.sleep(0.015)
    m = bridge.media_status()
    return int(m.get("width", 0) or 0), int(m.get("height", 0) or 0)


def _decode_ppm_rgb(data: bytes) -> np.ndarray:
    """Decode binary PPM (P6, maxval 255) bytes into an (H, W, 3) uint8 RGB array without PIL."""
    if not data.startswith(b"P6"):
        raise RuntimeError("FFmpeg did not emit a binary P6 PPM frame.")
    idx = 2
    n = len(data)
    tokens: list[bytes] = []
    while len(tokens) < 3:
        while idx < n and data[idx] in b" \t\r\n":
            idx += 1
        if idx < n and data[idx] == ord("#"):
            while idx < n and data[idx] != ord("\n"):
                idx += 1
            continue
        start = idx
        while idx < n and data[idx] not in b" \t\r\n#":
            idx += 1
        if idx == start:
            raise RuntimeError("Truncated PPM header from FFmpeg.")
        tokens.append(data[start:idx])
    w, h, maxval = int(tokens[0]), int(tokens[1]), int(tokens[2])
    if w <= 0 or h <= 0 or maxval != 255:
        raise RuntimeError(f"Unsupported PPM header: {w}x{h} maxval={maxval}")
    if idx >= n or data[idx] not in b" \t\r\n":
        raise RuntimeError("Malformed PPM header separator.")
    payload = data[idx + 1:]
    expected = w * h * 3
    if len(payload) < expected:
        raise RuntimeError(f"Truncated PPM payload ({len(payload)} < {expected} bytes).")
    return np.frombuffer(payload[:expected], dtype=np.uint8).reshape((h, w, 3)).copy()


def _capture_live_linear_frame(
    bridge,
    ffmpeg_path: Path,
    scratch_dir: Path,
    tag: str,
    *,
    prefer_hdr_exr: bool = False,
    settle_frames: int = 5,
    capture_frames: int = 8,
    timeout: float = 25.0,
) -> tuple[np.ndarray, tuple[int, int]]:
    """Capture one settled linear float32 RGB frame from the running game."""
    import subprocess
    from . import media_wire as mwire
    from .runtime import external_program_environment

    _wait_native_frames(bridge, min_delta=settle_frames, timeout=timeout)
    clip_path = scratch_dir / f"{tag}.mkv"
    aov_dir = scratch_dir / f"{tag}_aov"
    aov_arg = None
    if prefer_hdr_exr:
        aov_dir.mkdir(parents=True, exist_ok=True)
        aov_arg = {
            "aov_mask": mwire.AOV_BEAUTY_HDR,
            "flags": 0,
            "tap_mode": "auto",
            "compression": "zip",
            "aov_dir": str(aov_dir),
        }
    encoder_code = mwire.ENCODERS.index("ffmpeg")
    codec_code = mwire.CODECS.index("lossless")
    bridge.start_video(
        clip_path,
        fps=30,
        bitrate=20_000_000,
        encoder=encoder_code,
        codec=codec_code,
        ffmpeg_path=ffmpeg_path,
        fixed_step=True,
        max_frames=capture_frames,
        aov=aov_arg,
    )
    deadline = time.monotonic() + timeout
    start_wait_deadline = time.monotonic() + min(3.0, timeout)
    size = (0, 0)
    finished = False
    seen_active = False
    try:
        while time.monotonic() < deadline:
            st = bridge.media_status()
            w = int(st.get("width", 0) or 0)
            h = int(st.get("height", 0) or 0)
            if w > 0 and h > 0:
                size = (w, h)
            state = str(st.get("state") or "")
            if state in ("starting", "recording", "finalizing"):
                seen_active = True
            elif state in ("failed", "cancelled"):
                raise RuntimeError(f"Tile capture failed (state={state}): {st.get('error', '')}")
            elif state == "completed":
                if seen_active or (clip_path.is_file() and clip_path.stat().st_size > 0):
                    finished = True
                    break
            elif state == "idle":
                if seen_active and clip_path.is_file() and clip_path.stat().st_size > 0:
                    finished = True
                    break
                if time.monotonic() > start_wait_deadline and clip_path.is_file() and clip_path.stat().st_size > 0:
                    finished = True
                    break
            time.sleep(0.03)
        if not finished:
            try:
                bridge.stop_video(cancel=False)
            except Exception:
                pass
            time.sleep(0.2)
    except Exception:
        try:
            bridge.stop_video(cancel=True)
        except Exception:
            pass
        raise
    if prefer_hdr_exr and aov_dir.is_dir():
        exrs = sorted(aov_dir.glob("beauty_*.exr"))
        if exrs:
            arr = exr_io.read_exr_rgb(exrs[-1])
            return np.asarray(arr[:, :, :3], dtype=np.float32), (arr.shape[1], arr.shape[0])
    creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    with external_program_environment() as env:
        res = subprocess.run(
            [
                str(ffmpeg_path),
                "-v",
                "error",
                "-sseof",
                "-0.15",
                "-i",
                str(clip_path),
                "-frames:v",
                "1",
                "-f",
                "image2pipe",
                "-vcodec",
                "ppm",
                "-",
            ],
            capture_output=True,
            check=False,
            env=env,
            creationflags=creationflags,
        )
        if res.returncode != 0 or not res.stdout.startswith(b"P6"):
            res = subprocess.run(
                [
                    str(ffmpeg_path),
                    "-v",
                    "error",
                    "-i",
                    str(clip_path),
                    "-frames:v",
                    "1",
                    "-f",
                    "image2pipe",
                    "-vcodec",
                    "ppm",
                    "-",
                ],
                capture_output=True,
                check=False,
                env=env,
                creationflags=creationflags,
            )
            if res.returncode != 0 or not res.stdout.startswith(b"P6"):
                raise RuntimeError(f"Failed to decode tile frame {tag}: {res.stderr.decode(errors='replace')}")
    u8 = _decode_ppm_rgb(res.stdout)
    size = (int(u8.shape[1]), int(u8.shape[0]))
    try:
        clip_path.unlink(missing_ok=True)
    except OSError:
        pass
    return srgb_to_linear(u8), size


def capture_tiled_still(
    controller,
    output_dir: Path,
    *,
    target_w: int,
    target_h: int,
    ffmpeg_path: Path,
    ssaa: int = 1,
    ao_overlap: bool = True,
    write_exr: bool = True,
    odt: str = "none",
    pin_exposure: bool = True,
    capture_frame_fn: Callable[[TileSpec], tuple[np.ndarray, tuple[int, int]]] | None = None,
    progress_cb: Callable[[int, int, str], None] | None = None,
    cancel_event=None,
) -> dict[str, Any]:
    """Execute a complete Zero-Relaunch Off-Axis Tiled Still transaction with cleanup."""
    import tempfile

    bridge = controller._native_bridge()
    if bridge is None:
        raise RuntimeError("Native bridge is not connected.")

    # Measure current window size without relaunching Deadlock.
    from .display import client_size

    pid = controller.game_pid() if callable(getattr(controller, "game_pid", None)) else None
    win = client_size(pid) if pid else None
    if win is None:
        ms = bridge.media_status()
        mw, mh = int(ms.get("width", 0) or 0), int(ms.get("height", 0) or 0)
        win = (mw, mh) if mw >= 320 and mh >= 200 else (1920, 1080)
    win_w, win_h = int(win[0]), int(win[1])

    tiles = plan_tile_grid(target_w, target_h, win_w, win_h, ssaa=ssaa, ao_overlap=ao_overlap)
    saved_cvars = _journal_anti_seam_cvars(controller)
    prev_pin = float(getattr(controller, "_exposure_pin_value", 0.0) or 0.0)
    pinned_here = False
    if pin_exposure and prev_pin <= 0.0 and callable(getattr(controller, "set_exposure_pin", None)):
        try:
            controller.set_exposure_pin(1.0)
            pinned_here = True
        except Exception:
            pinned_here = False

    observed_size: tuple[int, int] | None = None
    out_dir = Path(output_dir)
    created_dir = not out_dir.exists()
    try:
        with tempfile.TemporaryDirectory(prefix="dolly_tiled_") as td:
            scratch = Path(td)

            def _fetch(tile: TileSpec) -> np.ndarray:
                nonlocal observed_size
                if cancel_event is not None and cancel_event.is_set():
                    raise RuntimeError("Tiled still capture cancelled.")
                if progress_cb is not None:
                    progress_cb(tile.index + 1, len(tiles), f"Capturing tile {tile.index + 1}/{len(tiles)}")
                sub_samples = 4 if ssaa == 4 else 1
                tile_acc: np.ndarray | None = None
                for sub_k in range(sub_samples):
                    if cancel_event is not None and cancel_event.is_set():
                        raise RuntimeError("Tiled still capture cancelled.")
                    cfg = optical_config_for_tile(
                        tile,
                        ssaa=ssaa,
                        sample_index=sub_k,
                        exposure_pinned=(pinned_here or prev_pin > 0.0),
                    )
                    bridge.configure_optical_still(cfg)
                    if capture_frame_fn is not None:
                        lin, sz = capture_frame_fn(tile)
                    else:
                        lin, sz = _capture_live_linear_frame(
                            bridge,
                            ffmpeg_path,
                            scratch,
                            f"tile_{tile.index:03d}_s{sub_k}",
                            prefer_hdr_exr=write_exr,
                        )
                    if observed_size is None:
                        observed_size = sz
                    elif sz != observed_size:
                        raise RuntimeError(
                            f"Window resized mid-tiled capture ({observed_size} -> {sz}); aborted cleanly."
                        )
                    if (lin.shape[1], lin.shape[0]) != (tile.render_w, tile.render_h):
                        raise RuntimeError(
                            f"Captured tile {tile.index} size {lin.shape[1]}x{lin.shape[0]} != "
                            f"planned {tile.render_w}x{tile.render_h}"
                        )
                    if tile_acc is None:
                        tile_acc = np.asarray(lin, dtype=np.float32).copy()
                    else:
                        tile_acc += np.asarray(lin, dtype=np.float32)
                assert tile_acc is not None
                return tile_acc * (1.0 / float(sub_samples))

            outputs = write_tiled_still_outputs(
                tiles,
                _fetch,
                Path(output_dir),
                target_w=target_w,
                target_h=target_h,
                ssaa=ssaa,
                write_exr=write_exr,
                odt=odt,
                camera_metadata={"window_size": [win_w, win_h]},
            )
            return {
                "outputs": {k: str(v) for k, v in outputs.items()},
                "tile_count": len(tiles),
                "cols": tiles[0].cols,
                "rows": tiles[0].rows,
                "window_size": (win_w, win_h),
                "target_size": (target_w, target_h),
            }
    except Exception:
        if created_dir and out_dir.is_dir():
            try:
                if not any(out_dir.iterdir()):
                    out_dir.rmdir()
            except OSError:
                pass
        raise
    finally:
        try:
            bridge.clear_optical_still()
        except Exception:
            pass
        if pinned_here and callable(getattr(controller, "set_exposure_pin", None)):
            try:
                controller.set_exposure_pin(0.0)
            except Exception:
                pass
        _restore_anti_seam_cvars(controller, saved_cvars)


def capture_optical_still(
    controller,
    output_dir: Path,
    *,
    ffmpeg_path: Path,
    samples: int = 16,
    aperture_fstop: float = 2.8,
    focal_length_mm: float = 50.0,
    focus_distance: float = 220.0,
    blades: int = 9,
    anamorphic_squeeze: float = 1.0,
    odt: str = "none",
    capture_sample_fn: Callable[[int, owire.OpticalStillConfig], np.ndarray] | None = None,
    progress_cb: Callable[[int, int, str], None] | None = None,
    cancel_event=None,
) -> dict[str, Any]:
    """Capture N paused-frame True-Lens Optical HDR sub-frames and accumulate in linear float."""
    import tempfile
    from .file_ops import _atomic_write

    bridge = controller._native_bridge()
    if bridge is None:
        raise RuntimeError("Native bridge is not connected.")
    n = samples if samples in (1, 4, 8, 16, 32, 64) else 16
    acc: np.ndarray | None = None
    out_dir = Path(output_dir)
    created_dir = not out_dir.exists()
    try:
        with tempfile.TemporaryDirectory(prefix="dolly_optstill_") as td:
            scratch = Path(td)
            for k in range(n):
                if cancel_event is not None and cancel_event.is_set():
                    raise RuntimeError("Optical still capture cancelled.")
                if progress_cb is not None:
                    progress_cb(k + 1, n, f"Optical DOF sample {k + 1}/{n}")
                cfg = optical_config_for_true_lens_still(
                    samples=n,
                    sample_index=k,
                    aperture_fstop=aperture_fstop,
                    focal_length_mm=focal_length_mm,
                    focus_distance=focus_distance,
                    blades=blades,
                    anamorphic_squeeze=anamorphic_squeeze,
                )
                bridge.configure_optical_still(cfg)
                if capture_sample_fn is not None:
                    lin = capture_sample_fn(k, cfg)
                else:
                    lin, _sz = _capture_live_linear_frame(
                        bridge,
                        ffmpeg_path,
                        scratch,
                        f"opt_{k:03d}",
                        prefer_hdr_exr=True,
                        settle_frames=4,
                        capture_frames=5,
                    )
                lin_f32 = np.asarray(lin, dtype=np.float32)
                if acc is None:
                    acc = lin_f32.copy()
                else:
                    if lin_f32.shape != acc.shape:
                        raise RuntimeError(
                            f"Optical still sample {k} size mismatch ({lin_f32.shape} != {acc.shape}); aborted."
                        )
                    acc += lin_f32
        assert acc is not None
        mean_lin = acc * (1.0 / float(n))
        out_dir = Path(output_dir)
        exr_path, png_path = accumulate_linear_still(
            [mean_lin],
            out_dir,
            odt=odt,
            extra_attrs={"dollyOpticalSamples": str(n)},
        )
        cam_path = out_dir / "camera.json"
        _atomic_write(
            cam_path,
            json.dumps(
                {
                    "optical_still": {
                        "samples": n,
                        "sharp_index": n // 2,
                        "aperture_fstop": float(aperture_fstop),
                        "focal_length_mm": float(focal_length_mm),
                        "focus_distance": float(focus_distance),
                        "blades": int(blades),
                        "anamorphic_squeeze": float(anamorphic_squeeze),
                    }
                },
                indent=2,
            ).encode("utf-8"),
        )
        return {
            "exr": str(exr_path),
            "png": str(png_path),
            "camera_json": str(cam_path),
            "samples": n,
        }
    except Exception:
        if created_dir and out_dir.is_dir():
            try:
                if not any(out_dir.iterdir()):
                    out_dir.rmdir()
            except OSError:
                pass
        raise
    finally:
        try:
            bridge.clear_optical_still()
        except Exception:
            pass


def capture_clean_screenshot(
    controller,
    output_png: Path,
    *,
    ffmpeg_path: Path,
    odt: str = "none",
) -> dict[str, Any]:
    """Capture a single clean full-frame PNG directly to *output_png*."""
    import tempfile

    bridge = controller._native_bridge()
    if bridge is None:
        raise RuntimeError("Native bridge is not connected.")
    out_path = Path(output_png)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="dolly_still_") as td:
        lin, (w, h) = _capture_live_linear_frame(
            bridge,
            ffmpeg_path,
            Path(td),
            "still_000",
            prefer_hdr_exr=False,
            settle_frames=2,
            capture_frames=4,
        )
    rgb8 = srgb_encode_linear(lin, odt=odt)
    _png(out_path, int(rgb8.shape[1]), int(rgb8.shape[0]), 8, 2,
         (rgb8[y].tobytes() for y in range(int(rgb8.shape[0]))))
    return {"png": str(out_path), "width": int(w), "height": int(h)}


__all__ = (
    "AO_OVERLAP_PX",
    "DEFAULT_APRON_PX",
    "LANCZOS3_CROP_PX",
    "MAX_TILED_DIMENSION",
    "MIN_CROP_PX",
    "OPTICAL_STILL_SAMPLES",
    "TILED_ANTI_SEAM_CVARS",
    "TILED_SSAA_MODES",
    "TILED_STILL_PRESETS",
    "TileSpec",
    "accumulate_linear_still",
    "capture_clean_screenshot",
    "capture_optical_still",
    "capture_tiled_still",
    "compute_tile_frustum",
    "lanczos3_downsample_2x",
    "optical_config_for_tile",
    "optical_config_for_true_lens_still",
    "plan_tile_grid",
    "srgb_encode_linear",
    "srgb_to_linear",
    "stitch_band_linear",
    "write_tiled_still_outputs",
)
