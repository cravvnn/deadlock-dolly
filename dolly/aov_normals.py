"""World-space normal AOV helpers: mat_debug NORMAL_WS decode and 0-pass depth normals.

Two complementary normal AOV paths share this module:
1. Primary (``normal_ws``): ``mat_debug NORMAL_WS`` captured through the
   pre-tonemap RGBA16F tap, decoded from [0, 1] to unit [-1, 1] world-space
   vectors and sky-masked using linear scene depth.
2. Zero-pass fallback (``depth_geometric``): edge-preserving min-discontinuity
   world-space geometric normals reconstructed directly from linear camera-axis
   depth + camera intrinsics (vectorized NumPy equivalent of the MIT
   SourceMVM-derived ``CoatingBaseNormal`` in ``native/shaders/dolly_env_render.hlsl``),
   requiring zero additional engine render passes.
"""
from __future__ import annotations

import math
from pathlib import Path
from typing import Mapping

import numpy as np

from . import camera_export, exr_io

DEFAULT_SKY_DEPTH = 1.0e6


def decode_normal_ws_buffer(
    encoded_rgb: np.ndarray,
    depth_z: np.ndarray | None = None,
    *,
    sky_depth: float = DEFAULT_SKY_DEPTH,
    normalize: bool = True,
) -> np.ndarray:
    """Decode [0, 1]-encoded ``mat_debug NORMAL_WS`` RGB into signed [-1, 1] float32 (H, W, 3).

    Pixels whose linear depth is non-finite, <= 0, or >= ``sky_depth`` are
    zeroed cleanly so sky pixels never carry fake normal vectors.
    """
    arr = np.asarray(encoded_rgb, dtype=np.float32)
    if arr.ndim != 3 or arr.shape[2] < 3:
        raise ValueError(f"Expected (H, W, 3|4) RGB array, got shape {arr.shape}")
    rgb = arr[:, :, :3]
    out = rgb * 2.0 - 1.0
    non_finite = ~np.all(np.isfinite(out), axis=2)
    black_sky = np.all(rgb <= 1.0e-4, axis=2)
    if normalize:
        lengths = np.linalg.norm(out, axis=2, keepdims=True)
        valid_len = (lengths[:, :, 0] > 1.0e-5) & (~non_finite) & (~black_sky)
        out = np.where(valid_len[:, :, None], out / np.maximum(lengths, 1.0e-5), 0.0)
    else:
        out = np.where((non_finite | black_sky)[:, :, None], 0.0, out)

    if depth_z is not None:
        z = np.asarray(depth_z, dtype=np.float32)
        if z.shape != out.shape[:2]:
            raise ValueError(f"Depth shape {z.shape} != normal shape {out.shape[:2]}")
        sky = (~np.isfinite(z)) | (z <= 0.0) | (z >= float(sky_depth))
        out[sky] = 0.0
    return out.astype(np.float32, copy=False)


def check_floor_normal_polarity(normals_ws: np.ndarray, *, min_up_fraction: float = 0.01) -> dict:
    """Inspect world-space normals for Source 2 Z-up floor polarity sanity.

    Returns counts of finite unit normals and whether upward-facing (+Z) floor
    surfaces are present, useful as a live calibration check for ``mat_debug NORMAL_WS``.
    """
    arr = np.asarray(normals_ws, dtype=np.float32)
    if arr.ndim != 3 or arr.shape[2] != 3:
        raise ValueError(f"Expected (H, W, 3) normal array, got {arr.shape}")
    lengths = np.linalg.norm(arr, axis=2)
    valid = np.isfinite(lengths) & (lengths > 0.5)
    valid_count = int(np.count_nonzero(valid))
    if valid_count == 0:
        return {
            "valid_pixels": 0,
            "upward_pixels": 0,
            "downward_pixels": 0,
            "upward_fraction": 0.0,
            "mean_unit_error": 0.0,
            "z_up_plausible": False,
        }
    nz = arr[valid, 2]
    up = int(np.count_nonzero(nz > 0.7))
    down = int(np.count_nonzero(nz < -0.7))
    unit_err = float(np.mean(np.abs(lengths[valid] - 1.0)))
    up_frac = up / float(valid_count)
    return {
        "valid_pixels": valid_count,
        "upward_pixels": up,
        "downward_pixels": down,
        "upward_fraction": up_frac,
        "mean_unit_error": unit_err,
        "z_up_plausible": (up >= down) and (up_frac >= min_up_fraction),
    }


def reconstruct_depth_normals_from_basis(
    depth_z: np.ndarray,
    *,
    forward: tuple[float, float, float],
    right: tuple[float, float, float],
    up: tuple[float, float, float],
    tan_x: float,
    tan_y: float,
    sky_depth: float = DEFAULT_SKY_DEPTH,
) -> np.ndarray:
    """Reconstruct edge-preserving world-space normals (H, W, 3) float32 from basis + tangents."""
    z = np.asarray(depth_z, dtype=np.float32)
    if z.ndim != 2 or z.shape[0] < 3 or z.shape[1] < 3:
        raise ValueError(f"Depth array must be 2D at least 3x3, got shape {z.shape}")
    if not (math.isfinite(tan_x) and tan_x > 0.0 and math.isfinite(tan_y) and tan_y > 0.0):
        raise ValueError(f"Invalid projection tangents: ({tan_x}, {tan_y})")

    h, w = z.shape
    f_vec = np.asarray(forward, dtype=np.float32)
    r_vec = np.asarray(right, dtype=np.float32)
    u_vec = np.asarray(up, dtype=np.float32)

    cols = (np.arange(w, dtype=np.float32) + 0.5) / float(w) * 2.0 - 1.0
    rows = 1.0 - (np.arange(h, dtype=np.float32) + 0.5) / float(h) * 2.0
    # Ray direction per pixel in world space: dir(x, y) = F + ndc_x*tan_x*R + ndc_y*tan_y*U
    ray = (
        f_vec[None, None, :]
        + (cols[None, :, None] * np.float32(tan_x)) * r_vec[None, None, :]
        + (rows[:, None, None] * np.float32(tan_y)) * u_vec[None, None, :]
    )

    valid = np.isfinite(z) & (z > 0.0) & (z < np.float32(sky_depth))
    z_safe = np.where(valid, z, np.float32(0.0))
    pos = ray * z_safe[:, :, None]

    # Pad depth, validity, and 3D position by 2 pixels for vectorized 2nd-order error checks.
    zp = np.pad(z_safe, ((2, 2), (2, 2)), mode="constant", constant_values=0.0)
    vp = np.pad(valid, ((2, 2), (2, 2)), mode="constant", constant_values=False)
    pp = np.pad(pos, ((2, 2), (2, 2), (0, 0)), mode="constant", constant_values=0.0)

    c_z = zp[2:2 + h, 2:2 + w]
    c_p = pp[2:2 + h, 2:2 + w]
    big = np.float32(1.0e30)

    # Horizontal axis (+col): compare left 2nd-order error vs right 2nd-order error.
    l1_v = vp[2:2 + h, 1:1 + w]
    l2_v = vp[2:2 + h, 0:w]
    r1_v = vp[2:2 + h, 3:3 + w]
    r2_v = vp[2:2 + h, 4:4 + w]
    l1_z = zp[2:2 + h, 1:1 + w]
    l2_z = zp[2:2 + h, 0:w]
    r1_z = zp[2:2 + h, 3:3 + w]
    r2_z = zp[2:2 + h, 4:4 + w]

    el = np.where(
        l1_v & l2_v,
        np.abs(2.0 * l1_z - l2_z - c_z),
        np.where(l1_v, np.abs(l1_z - c_z) + np.float32(1.0e3), big),
    )
    er = np.where(
        r1_v & r2_v,
        np.abs(2.0 * r1_z - r2_z - c_z),
        np.where(r1_v, np.abs(r1_z - c_z) + np.float32(1.0e3), big),
    )
    has_x = l1_v | r1_v
    use_left = (el < er) & l1_v
    tx = np.where(
        use_left[:, :, None],
        c_p - pp[2:2 + h, 1:1 + w],
        pp[2:2 + h, 3:3 + w] - c_p,
    )

    # Vertical axis (+row): compare top 2nd-order error vs bottom 2nd-order error.
    t1_v = vp[1:1 + h, 2:2 + w]
    t2_v = vp[0:h, 2:2 + w]
    b1_v = vp[3:3 + h, 2:2 + w]
    b2_v = vp[4:4 + h, 2:2 + w]
    t1_z = zp[1:1 + h, 2:2 + w]
    t2_z = zp[0:h, 2:2 + w]
    b1_z = zp[3:3 + h, 2:2 + w]
    b2_z = zp[4:4 + h, 2:2 + w]

    et = np.where(
        t1_v & t2_v,
        np.abs(2.0 * t1_z - t2_z - c_z),
        np.where(t1_v, np.abs(t1_z - c_z) + np.float32(1.0e3), big),
    )
    eb = np.where(
        b1_v & b2_v,
        np.abs(2.0 * b1_z - b2_z - c_z),
        np.where(b1_v, np.abs(b1_z - c_z) + np.float32(1.0e3), big),
    )
    has_y = t1_v | b1_v
    use_top = (et < eb) & t1_v
    ty = np.where(
        use_top[:, :, None],
        c_p - pp[1:1 + h, 2:2 + w],
        pp[3:3 + h, 2:2 + w] - c_p,
    )

    # In Source 2 right-handed Z-up (+X fwd, +Y left, +Z up), ty x tx points outward toward camera.
    n = np.cross(ty, tx)
    n_len = np.linalg.norm(n, axis=2, keepdims=True)
    ok = valid & has_x & has_y & (n_len[:, :, 0] > 1.0e-8)
    n = np.where(ok[:, :, None], n / np.maximum(n_len, 1.0e-8), 0.0)

    # Orient normals toward camera (negative view ray) to guard degenerate grazing triangles.
    facing = np.sum(n * (-ray), axis=2, keepdims=True)
    n = np.where(facing < 0.0, -n, n)
    n[~ok] = 0.0
    return n.astype(np.float32, copy=False)


def reconstruct_depth_normals(
    depth_z: np.ndarray,
    *,
    angles: tuple[float, float, float],
    horizontal_fov_deg: float,
    sky_depth: float = DEFAULT_SKY_DEPTH,
) -> np.ndarray:
    """Reconstruct edge-preserving world-space normals (H, W, 3) float32 from linear depth Z."""
    z = np.asarray(depth_z, dtype=np.float32)
    if z.ndim != 2 or z.shape[0] < 3 or z.shape[1] < 3:
        raise ValueError(f"Depth array must be 2D at least 3x3, got shape {z.shape}")
    if not math.isfinite(horizontal_fov_deg) or not 1.0 < horizontal_fov_deg < 179.0:
        raise ValueError(f"Invalid horizontal_fov_deg: {horizontal_fov_deg}")

    h, w = z.shape
    pitch, yaw, roll = (float(angles[0]), float(angles[1]), float(angles[2]))
    fwd, right, up = camera_export.angle_vectors(pitch, yaw, roll)
    tan_x = math.tan(math.radians(horizontal_fov_deg) * 0.5)
    tan_y = tan_x / (float(w) / float(h))
    return reconstruct_depth_normals_from_basis(
        z, forward=fwd, right=right, up=up, tan_x=tan_x, tan_y=tan_y, sky_depth=sky_depth
    )


def reconstruct_depth_normal_sequence(
    depth_exr_dir: str | Path,
    camera_bundle_path: str | Path,
    output_dir: str | Path,
    *,
    compression: str = "zip",
    sky_depth: float = DEFAULT_SKY_DEPTH,
    cancelled=lambda: False,
) -> dict:
    """Zero-pass geometric normal sequence from existing depth EXR frames and ``camera.json``."""
    from concurrent.futures import ThreadPoolExecutor
    import json
    import os
    from . import camera_bundle, depth_exr

    bundle = camera_bundle.load_bundle(camera_bundle_path)
    src_dir = Path(depth_exr_dir)
    out_dir = Path(output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    record_by_frame = {rec.frame: rec for rec in bundle.records}
    depth_files = sorted(src_dir.glob("*.exr"))

    def _process_depth_frame(idx: int, depth_file: Path) -> tuple[int, int]:
        if cancelled():
            raise InterruptedError("Depth normal reconstruction cancelled.")
        try:
            frame_num = int(depth_file.stem)
        except ValueError:
            frame_num = idx - 1
        rec = record_by_frame.get(frame_num) or (
            bundle.records[idx - 1] if idx - 1 < len(bundle.records) else None
        )
        if rec is None or rec.view is None:
            raise ValueError(f"Missing camera view metadata for depth frame {depth_file.name}")
        z = depth_exr.read_distances(depth_file)
        h, w = int(z.shape[0]), int(z.shape[1])
        fwd = tuple(float(v) for v in rec.view.forward)
        up = tuple(float(v) for v in rec.view.up)
        right = tuple(float(v) for v in np.cross(fwd, up))
        px = abs(float(rec.projection[0]))
        py = abs(float(rec.projection[5]))
        proj_w = abs(float(rec.projection[14])) if len(rec.projection) > 14 else 1.0
        if not math.isfinite(proj_w) or proj_w <= 1.0e-6:
            proj_w = 1.0
        if px <= 1.0e-6 or py <= 1.0e-6:
            raise ValueError(f"Invalid projection scale in camera record {rec.frame}")
        normals = reconstruct_depth_normals_from_basis(
            z,
            forward=fwd,
            right=right,
            up=up,
            tan_x=proj_w / px,
            tan_y=proj_w / py,
            sky_depth=sky_depth,
        )
        write_normal_exr(
            out_dir / f"frame_{idx:06d}.exr",
            normals,
            source_kind="depth_geometric",
            compression=compression,
        )
        return w, h

    written = 0
    width = height = 0
    workers = min(4, len(depth_files), max(1, (os.cpu_count() or 2) // 2))
    if workers <= 1:
        for idx, depth_file in enumerate(depth_files, start=1):
            width, height = _process_depth_frame(idx, depth_file)
            written += 1
    else:
        max_inflight = workers * 2
        with ThreadPoolExecutor(max_workers=workers, thread_name_prefix="dolly-nrm") as pool:
            inflight: list = []
            try:
                for idx, depth_file in enumerate(depth_files, start=1):
                    if cancelled():
                        raise InterruptedError("Depth normal reconstruction cancelled.")
                    inflight.append(pool.submit(_process_depth_frame, idx, depth_file))
                    if len(inflight) >= max_inflight:
                        width, height = inflight.pop(0).result()
                        written += 1
                for fut in inflight:
                    width, height = fut.result()
                    written += 1
            except BaseException:
                for fut in inflight:
                    fut.cancel()
                raise

    manifest = {
        "format": "deadlock-dolly-aov",
        "version": 1,
        "pass": "normal_depth",
        "source": "depth_geometric",
        "width": width,
        "height": height,
        "frames_written": written,
        "compression": str(compression).lower(),
        "normal_space": "world_z_up",
        "pattern": "frame_%06d.exr",
    }
    mpath = out_dir / "aov_manifest.json"
    tmp = mpath.with_name("aov_manifest.json.dolly_tmp")
    try:
        tmp.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp, mpath)
    except BaseException:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    return manifest


def write_normal_exr(
    path: str | Path,
    normals_ws: np.ndarray,
    *,
    source_kind: str = "depth_geometric",
    compression: str = "zip",
    extra_attrs: Mapping[str, str] | None = None,
) -> Path:
    """Write signed HALF ``normal.X``, ``normal.Y``, ``normal.Z`` world-space normal EXR."""
    arr = np.asarray(normals_ws, dtype=np.float32)
    if arr.ndim != 3 or arr.shape[2] != 3:
        raise ValueError(f"Expected (H, W, 3) normal array, got shape {arr.shape}")
    half = arr.astype(np.float16)
    attrs = {
        "dollyAovPass": "normal_ws" if source_kind == "normal_ws" else "normal_depth",
        "dollyNormalSource": str(source_kind),
        "dollyNormalSpace": "world_z_up",
        "dollyColorSpace": "data_linear",
    }
    if extra_attrs:
        attrs.update({str(k): str(v) for k, v in extra_attrs.items()})
    return exr_io.write_exr(
        path,
        {
            "normal.X": np.ascontiguousarray(half[:, :, 0]),
            "normal.Y": np.ascontiguousarray(half[:, :, 1]),
            "normal.Z": np.ascontiguousarray(half[:, :, 2]),
        },
        compression=compression,
        string_attrs=attrs,
        write_rec709=False,
    )
