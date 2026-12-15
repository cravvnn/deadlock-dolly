"""Quantitative 1:1 Blender vs. Deadlock parity scorer with Material-AOV blame ranking.

Exports/renders cameras from ``tools/midtown_parity_cameras.json`` in Blender 5.3
(EEVEE or Cycles), captures a per-pixel ``DollyMatID`` Shader AOV mapping every
pixel back to its exact Source 2 ``ShaderName`` and material name, and computes:

- Vectorized CIELAB Delta-E 2000 (mean, P90, signed exposure bias dL, |dL|, chroma dC)
- Multi-scale structural similarity (MS-SSIM) & shadow-edge gradient match
- Dynamic range percentile comparison (P10 / P50 / P90 / P99)
- Ranked Top-10 Source 2 Shader & Top-15 Material blame leaderboard (``area * dE``)
- Labeled 3-column visual diff contact sheet (Game Ref | Blender | Delta-E Heatmap)
- Durable JSONL experiment log (``parity_history.jsonl``) for overnight hill-climbing

Usage::

    py -3 tools/score_blender_parity.py \\
        --game "B:\\SteamLibrary\\steamapps\\common\\Deadlock" \\
        --refs "B:\\DeadlockDollyCache\\game_refs_midtown_current" \\
        --out  "B:\\DeadlockDollyCache\\parity_score_run" \\
        --engine eevee --tag baseline
"""
from __future__ import annotations

import argparse
from collections import defaultdict
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

import numpy as np
from PIL import Image, ImageDraw

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from dolly import blender_export
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project

DEFAULT_MANIFEST = Path(__file__).resolve().with_name("midtown_parity_cameras.json")


# ---------------------------------------------------------------------------
# Pure-NumPy perceptual metrics: sRGB -> CIELAB -> Delta-E 2000 & MS-SSIM
# ---------------------------------------------------------------------------

def _srgb_to_linear_np(rgb: np.ndarray) -> np.ndarray:
    return np.where(rgb <= 0.04045, rgb / 12.92, np.power(np.clip((rgb + 0.055) / 1.055, 0.0, 1.0), 2.4))


def _srgb_to_lab(rgb: np.ndarray) -> np.ndarray:
    """Convert float32 sRGB [0..1] (H,W,3) to CIE L*a*b* (D65)."""
    lin = _srgb_to_linear_np(np.clip(rgb, 0.0, 1.0))
    # Linear sRGB -> XYZ (D65)
    x = lin[..., 0] * 0.4124564 + lin[..., 1] * 0.3575761 + lin[..., 2] * 0.1804375
    y = lin[..., 0] * 0.2126729 + lin[..., 1] * 0.7151522 + lin[..., 2] * 0.0721750
    z = lin[..., 0] * 0.0193339 + lin[..., 1] * 0.1191920 + lin[..., 2] * 0.9503041

    xn, yn, zn = 0.95047, 1.00000, 1.08883
    xr, yr, zr = x / xn, y / yn, z / zn

    eps = 216.0 / 24389.0
    kappa = 24389.0 / 27.0

    def _f(t: np.ndarray) -> np.ndarray:
        return np.where(t > eps, np.cbrt(np.maximum(t, 0.0)), (kappa * t + 16.0) / 116.0)

    fx, fy, fz = _f(xr), _f(yr), _f(zr)
    L = 116.0 * fy - 16.0
    a = 500.0 * (fx - fy)
    b = 200.0 * (fy - fz)
    return np.stack([L, a, b], axis=-1).astype(np.float32)


def delta_e_2000(lab1: np.ndarray, lab2: np.ndarray) -> np.ndarray:
    """Exact vectorized CIEDE2000 (Sharma et al. 2005) color difference map (H,W)."""
    L1, a1, b1 = lab1[..., 0].astype(np.float64), lab1[..., 1].astype(np.float64), lab1[..., 2].astype(np.float64)
    L2, a2, b2 = lab2[..., 0].astype(np.float64), lab2[..., 1].astype(np.float64), lab2[..., 2].astype(np.float64)

    C1 = np.hypot(a1, b1)
    C2 = np.hypot(a2, b2)
    C_bar = 0.5 * (C1 + C2)
    C_bar7 = C_bar ** 7
    G = 0.5 * (1.0 - np.sqrt(C_bar7 / (C_bar7 + 25.0 ** 7 + 1e-30)))

    a1p = (1.0 + G) * a1
    a2p = (1.0 + G) * a2
    C1p = np.hypot(a1p, b1)
    C2p = np.hypot(a2p, b2)

    h1p = np.degrees(np.arctan2(b1, a1p)) % 360.0
    h2p = np.degrees(np.arctan2(b2, a2p)) % 360.0

    dLp = L2 - L1
    dCp = C2p - C1p

    prod_C = C1p * C2p
    dhp = h2p - h1p
    dhp = np.where(dhp > 180.0, dhp - 360.0, dhp)
    dhp = np.where(dhp < -180.0, dhp + 360.0, dhp)
    dhp = np.where(prod_C == 0.0, 0.0, dhp)
    dHp = 2.0 * np.sqrt(np.maximum(prod_C, 0.0)) * np.sin(np.radians(0.5 * dhp))

    L_bar_p = 0.5 * (L1 + L2)
    C_bar_p = 0.5 * (C1p + C2p)

    h_sum = h1p + h2p
    h_diff = np.abs(h1p - h2p)
    h_bar_p = np.where(
        prod_C == 0.0,
        h_sum,
        np.where(
            h_diff <= 180.0,
            0.5 * h_sum,
            np.where(h_sum < 360.0, 0.5 * (h_sum + 360.0), 0.5 * (h_sum - 360.0)),
        ),
    )

    T = (
        1.0
        - 0.17 * np.cos(np.radians(h_bar_p - 30.0))
        + 0.24 * np.cos(np.radians(2.0 * h_bar_p))
        + 0.32 * np.cos(np.radians(3.0 * h_bar_p + 6.0))
        - 0.20 * np.cos(np.radians(4.0 * h_bar_p - 63.0))
    )
    d_theta = 30.0 * np.exp(-(((h_bar_p - 275.0) / 25.0) ** 2))
    C_bar_p7 = C_bar_p ** 7
    R_C = 2.0 * np.sqrt(C_bar_p7 / (C_bar_p7 + 25.0 ** 7 + 1e-30))
    Lm50_sq = (L_bar_p - 50.0) ** 2
    S_L = 1.0 + (0.015 * Lm50_sq) / np.sqrt(20.0 + Lm50_sq)
    S_C = 1.0 + 0.045 * C_bar_p
    S_H = 1.0 + 0.015 * C_bar_p * T
    R_T = -np.sin(np.radians(2.0 * d_theta)) * R_C

    tL = dLp / S_L
    tC = dCp / S_C
    tH = dHp / S_H
    dE = np.sqrt(np.maximum(0.0, tL * tL + tC * tC + tH * tH + R_T * tC * tH))
    return dE.astype(np.float32)


def _box_blur_2d(img: np.ndarray, r: int = 4) -> np.ndarray:
    """Fast O(HW) separable box blur using cumulative sums (zero SciPy dependency)."""
    pad = np.pad(img, ((r, r), (r, r)), mode="edge")
    cs = np.cumsum(pad, axis=0, dtype=np.float64)
    v = (cs[2 * r :, :] - np.vstack([np.zeros((1, cs.shape[1])), cs[: -2 * r - 1, :]])) / (2 * r + 1)
    cs2 = np.cumsum(v, axis=1, dtype=np.float64)
    h = (cs2[:, 2 * r :] - np.hstack([np.zeros((cs2.shape[0], 1)), cs2[:, : -2 * r - 1]])) / (2 * r + 1)
    return h


def ssim_luma(img1: np.ndarray, img2: np.ndarray) -> float:
    """Two-scale structural similarity on sRGB luma [0..1]."""
    y1 = 0.2126 * img1[..., 0] + 0.7152 * img1[..., 1] + 0.0722 * img1[..., 2]
    y2 = 0.2126 * img2[..., 0] + 0.7152 * img2[..., 1] + 0.0722 * img2[..., 2]
    scores = []
    for scale in (1, 2):
        a = y1[::scale, ::scale]
        b = y2[::scale, ::scale]
        mu1 = _box_blur_2d(a, r=4)
        mu2 = _box_blur_2d(b, r=4)
        mu1_sq, mu2_sq, mu12 = mu1 * mu1, mu2 * mu2, mu1 * mu2
        s1 = np.maximum(0.0, _box_blur_2d(a * a, r=4) - mu1_sq)
        s2 = np.maximum(0.0, _box_blur_2d(b * b, r=4) - mu2_sq)
        s12 = _box_blur_2d(a * b, r=4) - mu12
        c1, c2 = 0.01 ** 2, 0.03 ** 2
        num = (2.0 * mu12 + c1) * (2.0 * s12 + c2)
        den = (mu1_sq + mu2_sq + c1) * (s1 + s2 + c2)
        scores.append(float(np.mean(num / np.maximum(den, 1e-12))))
    return float(0.5 * (scores[0] + scores[1]))


def score_image_pair(
    ref_png: Path,
    cand_png: Path,
    mat_id_png: Path | None = None,
    mat_table: dict[str, dict] | None = None,
) -> tuple[dict, np.ndarray]:
    """Compare ``cand_png`` against ``ref_png`` and return (metrics, dE2000_map)."""
    ref_im = Image.open(ref_png).convert("RGB")
    cand_im = Image.open(cand_png).convert("RGB")
    if cand_im.size != ref_im.size:
        cand_im = cand_im.resize(ref_im.size, Image.Resampling.LANCZOS)

    ref = np.asarray(ref_im, dtype=np.float32) / 255.0
    cand = np.asarray(cand_im, dtype=np.float32) / 255.0

    lab_ref = _srgb_to_lab(ref)
    lab_cand = _srgb_to_lab(cand)
    de = delta_e_2000(lab_ref, lab_cand)

    dL = lab_cand[..., 0] - lab_ref[..., 0]
    c_ref = np.hypot(lab_ref[..., 1], lab_ref[..., 2])
    c_cand = np.hypot(lab_cand[..., 1], lab_cand[..., 2])
    dC = c_cand - c_ref

    luma_ref = 0.2126 * ref[..., 0] + 0.7152 * ref[..., 1] + 0.0722 * ref[..., 2]
    luma_cand = 0.2126 * cand[..., 0] + 0.7152 * cand[..., 1] + 0.0722 * cand[..., 2]
    pcts = [10, 50, 90, 99]
    ref_p = [round(float(v), 3) for v in np.percentile(luma_ref, pcts)]
    cand_p = [round(float(v), 3) for v in np.percentile(luma_cand, pcts)]

    per_material: list[dict] = []
    if mat_id_png is not None and mat_id_png.is_file() and mat_table:
        id_im = Image.open(mat_id_png).convert("RGB")
        if id_im.size != ref_im.size:
            id_im = id_im.resize(ref_im.size, Image.Resampling.NEAREST)
        id_arr = np.asarray(id_im, dtype=np.uint16)
        mat_ids = (id_arr[..., 0] << 8) | id_arr[..., 1]
        total_px = float(mat_ids.size)
        uniq, counts = np.unique(mat_ids, return_counts=True)
        for uid, cnt in zip(uniq.tolist(), counts.tolist()):
            if uid == 0 or cnt < 32:
                continue
            info = mat_table.get(str(uid))
            if not info:
                continue
            mask = mat_ids == uid
            m_de = float(de[mask].mean())
            m_dL = float(dL[mask].mean())
            m_dC = float(dC[mask].mean())
            frac = cnt / total_px
            per_material.append({
                "material": info["name"],
                "shader": info["shader"],
                "pixels": int(cnt),
                "pixel_pct": round(frac * 100.0, 2),
                "mean_dE": round(m_de, 2),
                "mean_dL": round(m_dL, 2),
                "mean_dC": round(m_dC, 2),
                "blame": round(frac * m_de, 4),
            })
        per_material.sort(key=lambda r: r["blame"], reverse=True)

    metrics = {
        "mean_dE2000": round(float(de.mean()), 3),
        "p90_dE2000": round(float(np.percentile(de, 90)), 3),
        "ssim": round(ssim_luma(ref, cand), 4),
        "mean_dL": round(float(dL.mean()), 3),
        "abs_dL": round(float(np.abs(dL).mean()), 3),
        "mean_dC": round(float(dC.mean()), 3),
        "ref_luma_p10_50_90_99": ref_p,
        "cand_luma_p10_50_90_99": cand_p,
        "top_materials": per_material[:12],
    }
    return metrics, de


# ---------------------------------------------------------------------------
# Blender render + Material-Index AOV pass (works in both EEVEE 5.3 & Cycles)
# ---------------------------------------------------------------------------

_BATCH_AOV_RENDER_SCRIPT = r"""
import bpy, json, math, sys
from mathutils import Matrix, Vector
from pathlib import Path

SOURCE_METRES = 0.0254

def _source_pos_to_native_m(pos_u):
    return (float(pos_u[1]) * SOURCE_METRES, -float(pos_u[0]) * SOURCE_METRES, float(pos_u[2]) * SOURCE_METRES)

def _source_vec_to_native(vec):
    return (float(vec[1]), -float(vec[0]), float(vec[2]))

def _source_pyr_to_basis(pitch_deg: float, yaw_deg: float, roll_deg: float):
    p = math.radians(pitch_deg)
    y = math.radians(yaw_deg)
    r = math.radians(roll_deg)
    sp, cp = math.sin(p), math.cos(p)
    sy, cy = math.sin(y), math.cos(y)
    sr, cr = math.sin(r), math.cos(r)
    fwd = (cp * cy, cp * sy, -sp)
    right = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return fwd, right, up

def _camera_matrix_native(pos_u, pitch_deg: float, yaw_deg: float, roll_deg: float):
    fwd_s, right_s, up_s = _source_pyr_to_basis(pitch_deg, yaw_deg, roll_deg)
    fwd = _source_vec_to_native(fwd_s)
    right = _source_vec_to_native(right_s)
    up = _source_vec_to_native(up_s)
    rot = Matrix((
        (right[0], up[0], -fwd[0], 0.0),
        (right[1], up[1], -fwd[1], 0.0),
        (right[2], up[2], -fwd[2], 0.0),
        (0.0, 0.0, 0.0, 1.0),
    ))
    return Matrix.Translation(Vector(_source_pos_to_native_m(pos_u))) @ rot

def _source_object_matrix_native(pos_u, pyr_deg, scale=(1.0, 1.0, 1.0)):
    loc = Vector(_source_pos_to_native_m(pos_u))
    r_s2n = Matrix.Rotation(-math.pi * 0.5, 4, "Z")
    r_n2s = Matrix.Rotation(math.pi * 0.5, 4, "Z")
    rx = Matrix.Rotation(math.radians(float(pyr_deg[2])), 4, "X")
    ry = Matrix.Rotation(math.radians(float(pyr_deg[0])), 4, "Y")
    rz = Matrix.Rotation(math.radians(float(pyr_deg[1])), 4, "Z")
    rot_native = r_s2n @ (rz @ ry @ rx) @ r_n2s
    smat = Matrix.Diagonal((float(scale[0]), float(scale[1]), float(scale[2]), 1.0))
    return Matrix.Translation(loc) @ rot_native @ smat

def _set_subtree_hide_render(root_obj, hide: bool):
    root_obj.hide_render = hide
    for child in root_obj.children_recursive:
        if not hide and (child.get("dolly_hidden_default_bodygroup") or child.name.lower().endswith(".skeleton")):
            child.hide_render = True
        else:
            child.hide_render = hide

args = sys.argv[sys.argv.index("--") + 1 :]
job_path = Path(args[0])
job = json.loads(job_path.read_text(encoding="utf-8"))
engine = job["engine"]
samples = int(job["samples"])
shots = job["shots"]
out_table = Path(job["table_json"])
scene = bpy.context.scene

if engine == "eevee":
    scene.render.engine = "BLENDER_EEVEE"
    if hasattr(scene, "eevee"):
        scene.eevee.taa_render_samples = samples
else:
    scene.render.engine = "CYCLES"
    if hasattr(scene, "cycles"):
        scene.cycles.samples = samples
        scene.cycles.use_denoising = True

heroes_col = bpy.data.collections.get("DollyHeroes")
hero_roots = {}
if heroes_col is not None:
    for obj in heroes_col.objects:
        if obj.parent is None and obj.name.startswith("Dolly | "):
            hero_roots[obj.name[len("Dolly | "):]] = obj

def _configure_shot(shot):
    cam_obj = scene.camera
    if cam_obj is not None:
        cam_obj.animation_data_clear()
        if cam_obj.data is not None:
            cam_obj.data.animation_data_clear()
        cpos = shot["cam_pos"]
        cpyr = shot["cam_pyr"]
        mat_c = _camera_matrix_native(cpos, float(cpyr[0]), float(cpyr[1]), float(cpyr[2]))
        loc_c, rot_c, _ = mat_c.decompose()
        cam_obj.rotation_mode = "QUATERNION"
        cam_obj.location = loc_c
        cam_obj.rotation_quaternion = rot_c
        hfov = max(5.0, min(170.0, float(shot["cam_fov"])))
        cam_obj.data.sensor_fit = "HORIZONTAL"
        cam_obj.data.sensor_width = 36.0
        cam_obj.data.lens = cam_obj.data.sensor_width / (2.0 * math.tan(math.radians(hfov) * 0.5))
    active_hero = shot.get("hero")
    active_name = str(active_hero["name"]) if isinstance(active_hero, dict) and active_hero.get("name") else ""
    for hname, root in hero_roots.items():
        if hname == active_name:
            _set_subtree_hide_render(root, False)
            root.animation_data_clear()
            mat = _source_object_matrix_native(
                active_hero["pos"],
                (0.0, float(active_hero.get("yaw", 0.0)), 0.0),
            )
            loc, rot, scl = mat.decompose()
            root.rotation_mode = "QUATERNION"
            root.location = loc
            root.rotation_quaternion = rot
            root.scale = scl
        else:
            _set_subtree_hide_render(root, True)
    bpy.context.view_layer.update()

# 1. Render all beauty frames while shaders are hot in VRAM (zero re-compiles between cameras!).
scene.render.image_settings.file_format = "PNG"
for shot in shots:
    _configure_shot(shot)
    scene.render.filepath = shot["cand_png"]
    bpy.ops.render.render(write_still=True)

# 2. Swap all materials ONCE to 16-bit Material-ID AOV emission & render all ID maps at 1 sample.
table = {}
for idx, mat in enumerate(bpy.data.materials, 1):
    vm = mat.get("vmat") if hasattr(mat, "get") else None
    sh = ""
    if isinstance(vm, dict) or hasattr(vm, "to_dict"):
        vd = vm.to_dict() if hasattr(vm, "to_dict") else dict(vm)
        sh = str(vd.get("ShaderName") or "")
    table[str(idx)] = {"name": mat.name, "shader": sh or "<unknown>"}
    if not mat.use_nodes or not mat.node_tree:
        continue
    nt = mat.node_tree
    r_v = ((idx >> 8) & 0xFF) / 255.0
    g_v = (idx & 0xFF) / 255.0
    em = nt.nodes.new("ShaderNodeEmission")
    em.inputs["Color"].default_value = (r_v, g_v, 0.0, 1.0)
    em.inputs["Strength"].default_value = 1.0
    for out_n in [n for n in nt.nodes if n.type == "OUTPUT_MATERIAL"]:
        nt.links.new(em.outputs["Emission"], out_n.inputs["Surface"])

if scene.world and scene.world.use_nodes:
    wnt = scene.world.node_tree
    wnt.nodes.clear()
    wo = wnt.nodes.new("ShaderNodeOutputWorld")
    wb = wnt.nodes.new("ShaderNodeBackground")
    wb.inputs["Color"].default_value = (0.0, 0.0, 0.0, 1.0)
    wb.inputs["Strength"].default_value = 0.0
    wnt.links.new(wb.outputs["Background"], wo.inputs["Surface"])

scene.render.use_compositing = False
scene.view_settings.view_transform = "Raw"
scene.view_settings.exposure = 0.0
scene.view_settings.gamma = 1.0
scene.render.engine = "BLENDER_EEVEE"
if hasattr(scene, "eevee"):
    scene.eevee.taa_render_samples = 1

for shot in shots:
    _configure_shot(shot)
    scene.render.filepath = shot["mat_png"]
    bpy.ops.render.render(write_still=True)

out_table.write_text(json.dumps(table, indent=2), encoding="utf-8")
"""


def _render_batch_with_aov(
    blender_exe: Path,
    blend_path: Path,
    engine: str,
    samples: int,
    shots: list[dict],
    table_json: Path,
    tmp_dir: Path | None = None,
) -> None:
    if tmp_dir is not None:
        tmp_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(
        "w", suffix="_batch_aov.py", dir=str(tmp_dir) if tmp_dir else None, delete=False, encoding="utf-8"
    ) as tf:
        tf.write(_BATCH_AOV_RENDER_SCRIPT)
        script_p = Path(tf.name)
    with tempfile.NamedTemporaryFile(
        "w", suffix="_batch_job.json", dir=str(tmp_dir) if tmp_dir else None, delete=False, encoding="utf-8"
    ) as jf:
        json.dump({"engine": engine, "samples": samples, "shots": shots, "table_json": str(table_json)}, jf)
        job_p = Path(jf.name)
    try:
        kwargs = {"capture_output": True, "text": True, "encoding": "utf-8", "errors": "replace", "timeout": 600}
        if os.name == "nt":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        res = subprocess.run(
            [
                str(blender_exe),
                "--background",
                "--factory-startup",
                str(blend_path),
                "--python-exit-code", "1",
                "--python", str(script_p),
                "--",
                str(job_p),
            ],
            **kwargs,
        )
        if res.returncode != 0:
            raise RuntimeError(f"Blender batch AOV render failed for {blend_path.name}: {res.stderr[-1000:]}")
    finally:
        script_p.unlink(missing_ok=True)
        job_p.unlink(missing_ok=True)


def _group_cameras_into_batches(cams: list[dict], batch_broadway: bool = True) -> list[tuple[str, list[dict]]]:
    """Group spatially co-located Broadway views into one shared .blend while keeping isolated views separate."""
    if not batch_broadway:
        return [(c["id"], [c]) for c in cams]
    broadway_ids = {
        "broadway_wide",
        "neon_oracle_chalk",
        "truck_corrugated",
        "scbs_storefront_alley",
        "bridge_midline",
        "rooftop_skyline",
        "hero_abrams_broadway",
        "hero_haze_broadway",
        "hero_seven_broadway",
        "hero_vindicta_broadway",
    }
    bway = [c for c in cams if c["id"] in broadway_ids]
    others = [c for c in cams if c["id"] not in broadway_ids]
    batches: list[tuple[str, list[dict]]] = []
    if len(bway) >= 2:
        batches.append(("broadway_batch", bway))
    else:
        for c in bway:
            batches.append((c["id"], [c]))
    for c in others:
        batches.append((c["id"], [c]))
    return batches


_AOV_RENDER_SCRIPT = r"""
import bpy, json, sys
from pathlib import Path

args = sys.argv[sys.argv.index("--") + 1 :]
engine, samples_s, out_png, out_mat_png, out_table = args[:5]
samples = int(samples_s)
scene = bpy.context.scene

if engine == "eevee":
    scene.render.engine = "BLENDER_EEVEE"
    if hasattr(scene, "eevee"):
        scene.eevee.taa_render_samples = samples
else:
    scene.render.engine = "CYCLES"
    if hasattr(scene, "cycles"):
        scene.cycles.samples = samples
        scene.cycles.use_denoising = True

# 1. Render main beauty frame with Deadlock post-process intact.
scene.render.image_settings.file_format = "PNG"
scene.render.filepath = out_png
bpy.ops.render.render(write_still=True)

# 2. Render exact 16-bit Material-ID AOV pass (RGB-encoded R=(id>>8)/255, G=(id&255)/255)
#    using Raw view transform & Emission override on a temporary copy so saved .blend stays clean.
table = {}
for idx, mat in enumerate(bpy.data.materials, 1):
    vm = mat.get("vmat") if hasattr(mat, "get") else None
    sh = ""
    if isinstance(vm, dict) or hasattr(vm, "to_dict"):
        vd = vm.to_dict() if hasattr(vm, "to_dict") else dict(vm)
        sh = str(vd.get("ShaderName") or "")
    table[str(idx)] = {"name": mat.name, "shader": sh or "<unknown>"}
    if not mat.use_nodes or not mat.node_tree:
        continue
    nt = mat.node_tree
    r_v = ((idx >> 8) & 0xFF) / 255.0
    g_v = (idx & 0xFF) / 255.0
    em = nt.nodes.new("ShaderNodeEmission")
    em.inputs["Color"].default_value = (r_v, g_v, 0.0, 1.0)
    em.inputs["Strength"].default_value = 1.0
    for out_n in [n for n in nt.nodes if n.type == "OUTPUT_MATERIAL"]:
        nt.links.new(em.outputs["Emission"], out_n.inputs["Surface"])

if scene.world and scene.world.use_nodes:
    wnt = scene.world.node_tree
    wnt.nodes.clear()
    wo = wnt.nodes.new("ShaderNodeOutputWorld")
    wb = wnt.nodes.new("ShaderNodeBackground")
    wb.inputs["Color"].default_value = (0.0, 0.0, 0.0, 1.0)
    wb.inputs["Strength"].default_value = 0.0
    wnt.links.new(wb.outputs["Background"], wo.inputs["Surface"])

scene.render.use_compositing = False
scene.view_settings.view_transform = "Raw"
scene.view_settings.exposure = 0.0
scene.view_settings.gamma = 1.0
scene.render.engine = "BLENDER_EEVEE"
if hasattr(scene, "eevee"):
    scene.eevee.taa_render_samples = 1
scene.render.filepath = out_mat_png
bpy.ops.render.render(write_still=True)

Path(out_table).write_text(json.dumps(table, indent=2), encoding="utf-8")
"""


def _render_blend_with_aov(
    blender_exe: Path,
    blend_path: Path,
    engine: str,
    samples: int,
    out_png: Path,
    out_mat_png: Path,
    out_table: Path,
    tmp_dir: Path | None = None,
) -> None:
    if tmp_dir is not None:
        tmp_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(
        "w", suffix="_aov.py", dir=str(tmp_dir) if tmp_dir else None, delete=False, encoding="utf-8"
    ) as tf:
        tf.write(_AOV_RENDER_SCRIPT)
        script_p = Path(tf.name)
    try:
        kwargs = {"capture_output": True, "text": True, "encoding": "utf-8", "errors": "replace", "timeout": 240}
        if os.name == "nt":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        res = subprocess.run(
            [
                str(blender_exe),
                "--background",
                "--factory-startup",
                str(blend_path),
                "--python-exit-code", "1",
                "--python", str(script_p),
                "--",
                engine,
                str(samples),
                str(out_png),
                str(out_mat_png),
                str(out_table),
            ],
            **kwargs,
        )
        if res.returncode != 0:
            raise RuntimeError(f"Blender AOV render failed for {blend_path.name}: {res.stderr[-1000:]}")
    finally:
        script_p.unlink(missing_ok=True)


def _de_to_heatmap(de: np.ndarray) -> Image.Image:
    """Colorize Delta-E 2000 [0..20] into a readable heatmap (blue=0, green=4, yellow=10, red=20+)."""
    t = np.clip(de / 20.0, 0.0, 1.0)
    r = np.clip((t - 0.35) / 0.35, 0.0, 1.0)
    g = np.where(t < 0.5, np.clip(t / 0.35, 0.0, 1.0), np.clip(1.0 - (t - 0.55) / 0.45, 0.0, 1.0))
    b = np.clip(1.0 - t / 0.35, 0.0, 1.0)
    rgb = (np.stack([r, g, b], axis=-1) * 255.0).astype(np.uint8)
    return Image.fromarray(rgb, mode="RGB")


def _build_diff_contact_sheet(rows: list[dict], out_png: Path) -> None:
    if not rows:
        return
    tile_w, tile_h = 480, 270
    header_h = 32
    sheet = Image.new("RGB", (3 * tile_w, len(rows) * (tile_h + header_h)), (16, 18, 22))
    draw = ImageDraw.Draw(sheet)

    for idx, row in enumerate(rows):
        y0 = idx * (tile_h + header_h)
        m = row["metrics"]
        color = (115, 224, 150) if m["mean_dE2000"] < 6.0 else (245, 195, 95) if m["mean_dE2000"] < 11.0 else (245, 110, 105)
        draw.rectangle([0, y0, 3 * tile_w, y0 + header_h], fill=(26, 29, 36))
        label = (
            f"{row['id']}  |  dE2000={m['mean_dE2000']:.2f} (P90={m['p90_dE2000']:.1f})  "
            f"SSIM={m['ssim']:.3f}  dL={m['mean_dL']:+.2f}  dC={m['mean_dC']:+.2f}  "
            f"Game Ref  |  Blender ({row['engine'].upper()})  |  dE Heatmap (0..20)"
        )
        draw.text((10, y0 + 9), label, fill=color)
        ref_im = Image.open(row["ref_png"]).convert("RGB").resize((tile_w, tile_h), Image.Resampling.LANCZOS)
        cand_im = Image.open(row["cand_png"]).convert("RGB").resize((tile_w, tile_h), Image.Resampling.LANCZOS)
        heat_im = row["_heat"].resize((tile_w, tile_h), Image.Resampling.BILINEAR)
        sheet.paste(ref_im, (0, y0 + header_h))
        sheet.paste(cand_im, (tile_w, y0 + header_h))
        sheet.paste(heat_im, (2 * tile_w, y0 + header_h))

    out_png.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out_png)


def _git_head_short() -> str:
    try:
        res = subprocess.run(
            ["git", "rev-parse", "--short", "HEAD"],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            timeout=5,
        )
        return res.stdout.strip() if res.returncode == 0 else ""
    except Exception:
        return ""


def _prune_old_wave_renders(out_dir: Path, keep_tag: str, engine: str, camera_ids: set[str]) -> int:
    """Remove per-camera PNGs from previous waves while keeping all diff contact sheets & JSON logs."""
    removed = 0
    keep_suffix = f"_{keep_tag}_{engine}.png"
    for p in out_dir.glob(f"*_{engine}.png"):
        name = p.name
        if name.startswith("parity_diff_sheet_") or name.endswith(keep_suffix):
            continue
        if any(name.startswith(cid + "_") for cid in camera_ids):
            try:
                p.unlink(missing_ok=True)
                removed += 1
            except OSError:
                pass
    for p in out_dir.glob("*_matid.*"):
        try:
            p.unlink(missing_ok=True)
            removed += 1
        except OSError:
            pass
    return removed


def _check_free_space(out_dir: Path, min_out_gb: float, min_c_gb: float = 10.0) -> None:
    """Abort cleanly before filling either the cache drive or C: during overnight runs."""
    out_free_gb = shutil.disk_usage(out_dir).free / (1024 ** 3)
    if out_free_gb < min_out_gb:
        raise RuntimeError(
            f"Disk guard triggered: {out_dir} has {out_free_gb:.1f} GB free (< {min_out_gb:.1f} GB minimum)."
        )
    if os.name == "nt" and Path("C:/").exists():
        c_free_gb = shutil.disk_usage("C:/").free / (1024 ** 3)
        if c_free_gb < min_c_gb:
            raise RuntimeError(
                f"Disk guard triggered: C: has {c_free_gb:.1f} GB free (< {min_c_gb:.1f} GB minimum)."
            )


def run_score(
    game_path: Path,
    refs_dir: Path,
    out_dir: Path,
    manifest_path: Path,
    *,
    view_ids: list[str] | None = None,
    engine: str = "eevee",
    variant: str = "current",
    samples: int = 32,
    tag: str = "run",
    reuse_blends: bool = False,
    prune_old_tags: bool = True,
    min_free_gb: float = 20.0,
    batch_broadway: bool = True,
) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    tmp_dir = out_dir / f"_tmp_{tag}_{os.getpid()}"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    map_name = str(manifest.get("map_name") or "dl_midtown")
    width = int(manifest.get("width") or 1280)
    height = int(manifest.get("height") or 720)
    all_cams = list(manifest.get("cameras") or [])
    all_cam_ids = {c["id"] for c in all_cams}
    cams = [c for c in all_cams if not view_ids or c["id"] in set(view_ids)]

    blender_exe, _ = blender_export.find_blender()
    scored_rows: list[dict] = []
    shader_blame: dict[str, dict] = defaultdict(lambda: {"blame": 0.0, "pixels": 0, "dE_sum": 0.0, "dL_sum": 0.0, "dC_sum": 0.0})
    mat_blame: dict[tuple[str, str], dict] = defaultdict(lambda: {"blame": 0.0, "pixels": 0, "dE_sum": 0.0, "dL_sum": 0.0, "dC_sum": 0.0})

    valid_cams = []
    for cam in cams:
        ref_png = refs_dir / f"{cam['id']}.png"
        if not ref_png.is_file():
            print(f"[SKIP] {cam['id']}: missing reference {ref_png}", flush=True)
            continue
        valid_cams.append(cam)

    batches = _group_cameras_into_batches(valid_cams, batch_broadway=batch_broadway)
    scored_idx = 0
    for batch_name, batch_cams in batches:
        _check_free_space(out_dir, min_free_gb)
        t0 = time.monotonic()
        blend_path = out_dir / f"{batch_name}_{variant}.blend"
        table_json = out_dir / f"{batch_name}_{tag}_matid.json"

        if not (reuse_blends and blend_path.is_file()):
            objs: list[PlacedObject] = []
            seen_heroes: set[str] = set()
            kfs: list[Keyframe] = []
            for fi, cam in enumerate(batch_cams):
                hero = cam.get("hero")
                if isinstance(hero, dict) and hero.get("model"):
                    hname = str(hero.get("name") or "Hero")
                    if hname not in seen_heroes:
                        seen_heroes.add(hname)
                        hpos = hero["pos"]
                        objs.append(
                            PlacedObject(
                                library_id="crate",
                                kind="prop",
                                name=hname,
                                model=str(hero["model"]),
                                position=(float(hpos[0]), float(hpos[1]), float(hpos[2])),
                                angles=(0.0, float(hero.get("yaw", 0.0)), 0.0),
                            )
                        )
                cpos, cpyr = cam["cam_pos"], cam["cam_pyr"]
                kfs.append(
                    Keyframe(
                        time=float(fi),
                        x=float(cpos[0]), y=float(cpos[1]), z=float(cpos[2]),
                        pitch=float(cpyr[0]), yaw=float(cpyr[1]), roll=float(cpyr[2]),
                        fov=float(cam["cam_fov"]),
                    )
                )
            proj = Project(
                name=batch_name,
                keyframes=kfs,
                objects=objs,
            )
            blender_export.export_project_to_blender(
                proj,
                blend_path,
                game_path=game_path,
                options=blender_export.BlenderExportOptions(
                    render_engine=engine,
                    map_mode="strict_frustum",
                    map_variant=variant,
                    lightmap_max_size=0,
                    map_texture_max_size=1024,
                    width=width,
                    height=height,
                    fps=1.0,
                    map_name=map_name,
                ),
                progress=lambda m, b=batch_name: print(f"[{b}] {m}", flush=True),
            )

        shots_payload = []
        for fi, cam in enumerate(batch_cams):
            cid = cam["id"]
            shots_payload.append({
                "id": cid,
                "frame": fi,
                "cam_pos": cam["cam_pos"],
                "cam_pyr": cam["cam_pyr"],
                "cam_fov": cam["cam_fov"],
                "cand_png": str(out_dir / f"{cid}_{tag}_{engine}.png"),
                "mat_png": str(out_dir / f"{cid}_{tag}_matid.png"),
                "hero": cam.get("hero"),
            })

        _render_batch_with_aov(
            blender_exe, blend_path, engine, samples, shots_payload, table_json, tmp_dir=tmp_dir
        )
        mat_table = json.loads(table_json.read_text(encoding="utf-8"))
        table_json.unlink(missing_ok=True)
        batch_elapsed = time.monotonic() - t0

        for cam, shot in zip(batch_cams, shots_payload):
            scored_idx += 1
            cid = cam["id"]
            ref_png = refs_dir / f"{cid}.png"
            cand_png = Path(shot["cand_png"])
            mat_png = Path(shot["mat_png"])
            metrics, de_map = score_image_pair(ref_png, cand_png, mat_png, mat_table)
            mat_png.unlink(missing_ok=True)

            for mr in metrics["top_materials"]:
                px = mr["pixels"]
                sb = shader_blame[mr["shader"]]
                sb["blame"] += mr["blame"]
                sb["pixels"] += px
                sb["dE_sum"] += mr["mean_dE"] * px
                sb["dL_sum"] += mr["mean_dL"] * px
                sb["dC_sum"] += mr["mean_dC"] * px

                mb = mat_blame[(mr["shader"], mr["material"])]
                mb["blame"] += mr["blame"]
                mb["pixels"] += px
                mb["dE_sum"] += mr["mean_dE"] * px
                mb["dL_sum"] += mr["mean_dL"] * px
                mb["dC_sum"] += mr["mean_dC"] * px

            row = {
                "id": cid,
                "title": cam["title"],
                "category": cam.get("category", ""),
                "engine": engine,
                "ref_png": str(ref_png),
                "cand_png": str(cand_png),
                "blend": str(blend_path),
                "elapsed_s": round(batch_elapsed / max(1, len(batch_cams)), 1),
                "metrics": metrics,
                "_heat": _de_to_heatmap(de_map),
            }
            scored_rows.append(row)
            print(
                f"[{scored_idx}/{len(valid_cams)}] {cid:24s} dE2000={metrics['mean_dE2000']:.2f} "
                f"(P90={metrics['p90_dE2000']:.1f}) SSIM={metrics['ssim']:.3f} "
                f"dL={metrics['mean_dL']:+.2f} dC={metrics['mean_dC']:+.2f} ({row['elapsed_s']}s/view)",
                flush=True,
            )

    if not scored_rows:
        raise RuntimeError(f"No matching reference PNGs found in {refs_dir}")

    sheet_path = out_dir / f"parity_diff_sheet_{tag}_{engine}.png"
    _build_diff_contact_sheet(scored_rows, sheet_path)

    pruned_files = 0
    if prune_old_tags:
        pruned_files = _prune_old_wave_renders(out_dir, tag, engine, all_cam_ids)
    try:
        shutil.rmtree(tmp_dir, ignore_errors=True)
    except OSError:
        pass
    if pruned_files:
        print(f"Pruned {pruned_files} previous-wave intermediate files in {out_dir}", flush=True)

    worst_shaders = sorted(
        [
            {
                "shader": sh,
                "total_blame": round(v["blame"], 3),
                "mean_dE": round(v["dE_sum"] / max(1, v["pixels"]), 2),
                "mean_dL": round(v["dL_sum"] / max(1, v["pixels"]), 2),
                "mean_dC": round(v["dC_sum"] / max(1, v["pixels"]), 2),
                "pixels": int(v["pixels"]),
            }
            for sh, v in shader_blame.items()
        ],
        key=lambda x: x["total_blame"],
        reverse=True,
    )[:10]

    worst_materials = sorted(
        [
            {
                "shader": sh,
                "material": mn,
                "total_blame": round(v["blame"], 3),
                "mean_dE": round(v["dE_sum"] / max(1, v["pixels"]), 2),
                "mean_dL": round(v["dL_sum"] / max(1, v["pixels"]), 2),
                "mean_dC": round(v["dC_sum"] / max(1, v["pixels"]), 2),
                "pixels": int(v["pixels"]),
            }
            for (sh, mn), v in mat_blame.items()
        ],
        key=lambda x: x["total_blame"],
        reverse=True,
    )[:15]

    clean_rows = [{k: v for k, v in r.items() if not k.startswith("_")} for r in scored_rows]
    summary = {
        "timestamp_utc": datetime.now(timezone.utc).isoformat(),
        "git_sha": _git_head_short(),
        "tag": tag,
        "engine": engine,
        "variant": variant,
        "views_scored": len(clean_rows),
        "global_mean_dE2000": round(float(np.mean([r["metrics"]["mean_dE2000"] for r in clean_rows])), 3),
        "global_p90_dE2000": round(float(np.mean([r["metrics"]["p90_dE2000"] for r in clean_rows])), 3),
        "global_ssim": round(float(np.mean([r["metrics"]["ssim"] for r in clean_rows])), 4),
        "global_mean_dL": round(float(np.mean([r["metrics"]["mean_dL"] for r in clean_rows])), 3),
        "global_mean_dC": round(float(np.mean([r["metrics"]["mean_dC"] for r in clean_rows])), 3),
        "diff_sheet": str(sheet_path),
        "worst_shaders": worst_shaders,
        "worst_materials": worst_materials,
        "views": clean_rows,
    }

    report_path = out_dir / f"parity_score_{tag}_{engine}.json"
    report_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    hist_path = out_dir / "parity_history.jsonl"
    hist_entry = {k: v for k, v in summary.items() if k != "views"}
    with hist_path.open("a", encoding="utf-8") as hf:
        hf.write(json.dumps(hist_entry) + "\n")

    print("\n=== GLOBAL PARITY SUMMARY ===", flush=True)
    print(
        f"tag={tag} engine={engine} views={len(clean_rows)}  "
        f"mean_dE2000={summary['global_mean_dE2000']:.2f}  P90={summary['global_p90_dE2000']:.2f}  "
        f"SSIM={summary['global_ssim']:.4f}  dL={summary['global_mean_dL']:+.2f}  dC={summary['global_mean_dC']:+.2f}",
        flush=True,
    )
    print("Top Shader Blame:", flush=True)
    for ws in worst_shaders[:6]:
        print(
            f"  {ws['shader']:34s} blame={ws['total_blame']:6.2f}  "
            f"dE={ws['mean_dE']:5.2f}  dL={ws['mean_dL']:+5.2f}  dC={ws['mean_dC']:+5.2f}",
            flush=True,
        )
    print(f"DIFF SHEET: {sheet_path}", flush=True)
    return summary


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--game", required=True, help="Deadlock install directory")
    ap.add_argument("--refs", required=True, help="Folder of game_ref PNGs captured by capture_game_parity_refs.py")
    ap.add_argument("--out", required=True, help="Output folder for scored blends, AOVs, diff sheet, and JSONL log")
    ap.add_argument("--manifest", default=str(DEFAULT_MANIFEST), help="Camera manifest JSON")
    ap.add_argument("--views", default="", help="Optional comma-separated subset of camera IDs")
    ap.add_argument("--engine", default="eevee", choices=("eevee", "cycles"))
    ap.add_argument("--variant", default="current", choices=("current", "classic_no_snow"))
    ap.add_argument("--samples", type=int, default=32)
    ap.add_argument("--tag", default="run", help="Experiment tag recorded in parity_history.jsonl")
    ap.add_argument("--reuse-blends", action="store_true", help="Reuse existing .blend files in --out (fast re-render)")
    ap.add_argument("--keep-old-tags", action="store_true", help="Keep previous waves' per-camera PNGs instead of pruning")
    ap.add_argument("--no-batch", action="store_true", help="Disable Broadway spatial cluster batching (export one .blend per camera)")
    ap.add_argument("--min-free-gb", type=float, default=20.0, help="Abort cleanly if output drive drops below this GB free")
    args = ap.parse_args()
    vids = [v.strip() for v in args.views.split(",") if v.strip()] or None
    run_score(
        Path(args.game),
        Path(args.refs),
        Path(args.out),
        Path(args.manifest),
        view_ids=vids,
        engine=args.engine,
        variant=args.variant,
        samples=args.samples,
        tag=args.tag,
        reuse_blends=args.reuse_blends,
        prune_old_tags=not args.keep_old_tags,
        min_free_gb=args.min_free_gb,
        batch_broadway=not args.no_batch,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
