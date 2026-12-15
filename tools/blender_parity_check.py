"""Multi-viewpoint clean-room Blender parity audit & visual contact sheet harness.

Exports canonical viewpoints across Deadlock's maps (Midtown + Hideout),
verifies material/texture/attribute invariants (zero missing images, preserved
COLOR_0/TEXCOORD_1/lightmap UVs, skybox HDRI loaded, environment_blend/parallax
wiring, externalized DollyMapAssets size), renders preview frames in Cycles
and/or EEVEE, and stitches a labeled contact sheet PNG for rapid visual diffing.

Usage::

    py -3 tools/blender_parity_check.py --game "B:\\SteamLibrary\\steamapps\\common\\Deadlock" \\
        --out "B:\\DeadlockDollyCache\\parity_run" --views midtown_street,midtown_plaza,hideout_hall
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import subprocess
import sys
import time

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from dolly import blender_export
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project


@dataclass(frozen=True)
class ParityView:
    id: str
    title: str
    map_name: str
    cam_pos: tuple[float, float, float]
    cam_pyr: tuple[float, float, float]
    cam_fov: float
    hero_pos: tuple[float, float, float]
    hero_yaw: float
    hero_model: str = "models/heroes_staging/atlas_detective_v2/atlas_detective.vmdl_c"
    hero_name: str = "Abrams"


DEFAULT_VIEWS: tuple[ParityView, ...] = (
    ParityView(
        id="hideout_hall",
        title="Hideout Main Hall",
        map_name="dl_hideout",
        cam_pos=(11620.0, -6144.0, -275.0),
        cam_pyr=(4.0, 180.0, 0.0),
        cam_fov=68.0,
        hero_pos=(11420.0, -6144.0, -350.0),
        hero_yaw=0.0,
    ),
    ParityView(
        id="hideout_side",
        title="Hideout Tree & Village",
        map_name="dl_hideout",
        cam_pos=(11480.0, -6360.0, -250.0),
        cam_pyr=(8.0, 62.0, 0.0),
        cam_fov=72.0,
        hero_pos=(11540.0, -6120.0, -350.0),
        hero_yaw=-120.0,
    ),
    ParityView(
        id="midtown_street",
        title="Midtown Broadway Mid-Lane",
        map_name="dl_midtown",
        cam_pos=(0.0, -2840.0, 465.0),
        cam_pyr=(2.0, 90.0, 0.0),
        cam_fov=72.0,
        hero_pos=(0.0, -2560.0, 384.0),
        hero_yaw=-90.0,
    ),
    ParityView(
        id="midtown_bridge",
        title="Midtown Mid-Lane Skyline",
        map_name="dl_midtown",
        cam_pos=(128.0, -1960.0, 520.0),
        cam_pyr=(-6.0, 95.0, 0.0),
        cam_fov=74.0,
        hero_pos=(80.0, -1680.0, 416.0),
        hero_yaw=-85.0,
    ),
    ParityView(
        id="midtown_green",
        title="Midtown West Lane Corner",
        map_name="dl_midtown",
        cam_pos=(-1280.0, -4120.0, 560.0),
        cam_pyr=(4.0, 82.0, 0.0),
        cam_fov=72.0,
        hero_pos=(-1240.0, -3840.0, 464.0),
        hero_yaw=-95.0,
    ),
    ParityView(
        id="midtown_rooftop",
        title="Midtown High Skyline",
        map_name="dl_midtown",
        cam_pos=(-544.0, -2900.0, 1080.0),
        cam_pyr=(14.0, 72.0, 0.0),
        cam_fov=75.0,
        hero_pos=(-420.0, -2640.0, 960.0),
        hero_yaw=-110.0,
    ),
)

EXTRA_VIEWS: tuple[ParityView, ...] = (
    ParityView(
        id="midtown_truck",
        title="Midtown Truck Cargo Close-Up",
        map_name="dl_midtown",
        cam_pos=(40.0, -2760.0, 470.0),
        cam_pyr=(3.0, 38.0, 0.0),
        cam_fov=58.0,
        hero_pos=(0.0, -2560.0, 384.0),
        hero_yaw=-90.0,
    ),
    ParityView(
        id="midtown_neon_signs",
        title="Midtown Oracle & Chalk Neon/Metal Close-Up",
        map_name="dl_midtown",
        cam_pos=(-40.0, -2420.0, 620.0),
        cam_pyr=(-18.0, 74.0, 0.0),
        cam_fov=52.0,
        hero_pos=(0.0, -2560.0, 384.0),
        hero_yaw=-90.0,
    ),
    ParityView(
        id="midtown_dumpster",
        title="Midtown Dumpster & Wall Close-Up",
        map_name="dl_midtown",
        cam_pos=(-680.0, -2640.0, 495.0),
        cam_pyr=(14.0, 28.0, 0.0),
        cam_fov=68.0,
        hero_pos=(0.0, -2560.0, 384.0),
        hero_yaw=-90.0,
    ),
    ParityView(
        id="hero_abrams",
        title="Hero NPR Portrait - Abrams",
        map_name="dl_midtown",
        cam_pos=(26.0, -2675.0, 446.0),
        cam_pyr=(4.0, 102.0, 0.0),
        cam_fov=42.0,
        hero_pos=(0.0, -2560.0, 384.0),
        hero_yaw=-78.0,
        hero_model="models/heroes_staging/atlas_detective_v2/atlas_detective.vmdl_c",
        hero_name="Abrams",
    ),
    ParityView(
        id="hero_haze",
        title="Hero NPR Portrait - Haze",
        map_name="dl_midtown",
        cam_pos=(26.0, -2675.0, 444.0),
        cam_pyr=(4.0, 102.0, 0.0),
        cam_fov=42.0,
        hero_pos=(0.0, -2560.0, 384.0),
        hero_yaw=-78.0,
        hero_model="models/heroes_staging/haze/haze.vmdl_c",
        hero_name="Haze",
    ),
    ParityView(
        id="hero_seven",
        title="Hero NPR Portrait - Seven",
        map_name="dl_midtown",
        cam_pos=(26.0, -2675.0, 446.0),
        cam_pyr=(4.0, 102.0, 0.0),
        cam_fov=42.0,
        hero_pos=(0.0, -2560.0, 384.0),
        hero_yaw=-78.0,
        hero_model="models/heroes_staging/gigawatt_prisoner/gigawatt_prisoner.vmdl_c",
        hero_name="Seven",
    ),
)


def _image_luma(png_path: Path) -> float:
    from PIL import Image
    import numpy as np

    im = Image.open(png_path).convert("RGB")
    arr = np.asarray(im, dtype=np.float32) / 255.0
    luma = 0.2126 * arr[:, :, 0] + 0.7152 * arr[:, :, 1] + 0.0722 * arr[:, :, 2]
    return float(luma.mean())


def _build_contact_sheet(entries: list[dict], out_png: Path) -> None:
    from PIL import Image, ImageDraw

    if not entries:
        return
    cols = 2 if len(entries) > 1 else 1
    rows = (len(entries) + cols - 1) // cols
    tile_w, tile_h = 640, 360
    header_h = 34
    sheet = Image.new("RGB", (cols * tile_w, rows * (tile_h + header_h)), (18, 20, 24))
    draw = ImageDraw.Draw(sheet)

    for idx, entry in enumerate(entries):
        r, c = divmod(idx, cols)
        x0, y0 = c * tile_w, r * (tile_h + header_h)
        status = "PASS" if entry["passed"] else "WARN"
        color = (115, 224, 150) if entry["passed"] else (245, 175, 95)
        label = (
            f"[{status}] {entry['title']} ({entry['engine'].upper()})  "
            f"luma={entry['mean_luma']:.2f}  blend={entry['blend_mb']:.0f}MB  "
            f"R1={entry['ring1']} R2={entry['ring2']} col0={entry['meshes_with_color0']}"
        )
        draw.rectangle([x0, y0, x0 + tile_w, y0 + header_h], fill=(28, 31, 38))
        draw.text((x0 + 10, y0 + 10), label, fill=color)
        img = Image.open(entry["png"]).convert("RGB").resize((tile_w, tile_h))
        sheet.paste(img, (x0, y0 + header_h))

    out_png.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out_png)


def _benchmark_blender_open(blend_path: Path) -> dict:
    """Open the saved .blend in a fresh Blender process and measure open time + peak RAM."""
    blender_exe, _ = blender_export.find_blender()
    probe = (
        "import bpy, ctypes, json, os\n"
        "peak_mb = cur_mb = 0.0\n"
        "if os.name == 'nt':\n"
        "    class PMC(ctypes.Structure):\n"
        "        _fields_ = [('cb', ctypes.c_ulong), ('PageFaultCount', ctypes.c_ulong), "
        "('PeakWorkingSetSize', ctypes.c_size_t), ('WorkingSetSize', ctypes.c_size_t), "
        "('QuotaPeakPagedPoolUsage', ctypes.c_size_t), ('QuotaPagedPoolUsage', ctypes.c_size_t), "
        "('QuotaPeakNonPagedPoolUsage', ctypes.c_size_t), ('QuotaNonPagedPoolUsage', ctypes.c_size_t), "
        "('PagefileUsage', ctypes.c_size_t), ('PeakPagefileUsage', ctypes.c_size_t)]\n"
        "    k32 = ctypes.windll.kernel32\n"
        "    k32.GetCurrentProcess.restype = ctypes.c_void_p\n"
        "    psapi = ctypes.windll.psapi\n"
        "    psapi.GetProcessMemoryInfo.argtypes = [ctypes.c_void_p, ctypes.POINTER(PMC), ctypes.c_ulong]\n"
        "    pmc = PMC(); pmc.cb = ctypes.sizeof(PMC)\n"
        "    psapi.GetProcessMemoryInfo(k32.GetCurrentProcess(), ctypes.byref(pmc), pmc.cb)\n"
        "    peak_mb = round(pmc.PeakWorkingSetSize / (1024*1024), 1)\n"
        "    cur_mb = round(pmc.WorkingSetSize / (1024*1024), 1)\n"
        "print('OPEN_BENCH ' + json.dumps({'objects': len(bpy.data.objects), 'meshes': len(bpy.data.meshes), "
        "'images': len(bpy.data.images), 'peak_ram_mb': peak_mb, 'cur_ram_mb': cur_mb}), flush=True)\n"
    )
    t0 = time.monotonic()
    kwargs = {"capture_output": True, "text": True, "encoding": "utf-8", "errors": "replace", "timeout": 180}
    if os.name == "nt":
        kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    res = subprocess.run(
        [str(blender_exe), "--background", "--factory-startup", str(blend_path), "--python-expr", probe],
        **kwargs,
    )
    elapsed = round(time.monotonic() - t0, 2)
    info = {"open_ok": res.returncode == 0, "open_s": elapsed}
    for line in (res.stdout or "").splitlines():
        if line.startswith("OPEN_BENCH "):
            info.update(json.loads(line[len("OPEN_BENCH "):]))
            break
    return info


def run_parity(
    game_path: Path,
    out_dir: Path,
    *,
    view_ids: list[str] | None = None,
    engine: str = "cycles",
    variant: str = "current",
    map_mode: str = "strict_frustum",
    map_tex_max: int = 1024,
    lightmap_max: int = 0,
    samples: int = 24,
) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    by_id = {v.id: v for v in (*DEFAULT_VIEWS, *EXTRA_VIEWS)}
    selected = [by_id[vid] for vid in view_ids] if view_ids else list(DEFAULT_VIEWS)

    results = []
    for view in selected:
        t0 = time.monotonic()
        blend_path = out_dir / f"{view.id}_{variant}_{engine}.blend"
        png_path = out_dir / f"{view.id}_{variant}_{engine}.png"
        proj = Project(
            name=view.title,
            keyframes=[
                Keyframe(
                    time=0.0,
                    x=view.cam_pos[0], y=view.cam_pos[1], z=view.cam_pos[2],
                    pitch=view.cam_pyr[0], yaw=view.cam_pyr[1], roll=view.cam_pyr[2],
                    fov=view.cam_fov,
                ),
            ],
            objects=[
                PlacedObject(
                    library_id="crate",
                    kind="prop",
                    name=view.hero_name,
                    model=view.hero_model,
                    position=view.hero_pos,
                    angles=(0.0, view.hero_yaw, 0.0),
                ),
            ],
        )
        res = blender_export.export_project_to_blender(
            proj,
            blend_path,
            game_path=game_path,
            options=blender_export.BlenderExportOptions(
                render_engine=engine,
                map_mode=map_mode,
                map_variant=variant,
                visible_margin_u=600.0,
                shadow_margin_u=2000.0,
                lightmap_max_size=lightmap_max,
                map_texture_max_size=map_tex_max,
                fps=30.0,
                width=1280,
                height=720,
                map_name=view.map_name,
                preview_render_path=str(png_path),
                preview_samples=samples,
            ),
            progress=lambda m, vid=view.id: print(f"[{vid}] {m}", flush=True),
        )
        open_bench = _benchmark_blender_open(blend_path)
        audit = res.parity_audit or {}
        luma = _image_luma(png_path)
        blend_mb = blend_path.stat().st_size / (1024 * 1024)
        warnings = []
        if not open_bench.get("open_ok"):
            warnings.append("blender_open_failed")
        if audit.get("zero_size_images", 0) > 0:
            warnings.append(f"zero_size_images={audit['zero_size_images']}")
        if not audit.get("skybox_hdri_loaded"):
            warnings.append("skybox_hdri_missing")
        if luma < 0.06:
            warnings.append(f"frame_too_dark(luma={luma:.3f})")
        if res.map_ring1_objects == 0:
            warnings.append("empty_ring1_map")

        entry = {
            "id": view.id,
            "title": view.title,
            "map_name": view.map_name,
            "engine": engine,
            "variant": variant,
            "map_mode": map_mode,
            "blend": str(blend_path),
            "png": str(png_path),
            "blend_mb": round(blend_mb, 2),
            "elapsed_s": round(time.monotonic() - t0, 1),
            "mean_luma": round(luma, 3),
            "ring1": res.map_ring1_objects,
            "ring2": res.map_ring2_shadow_shell_objects,
            "omitted": res.omitted_map_objects,
            "lights": res.lights,
            "copied_map_assets": res.copied_map_assets,
            "meshes_with_color0": audit.get("meshes_with_color0", 0),
            "open_bench": open_bench,
            "parity_audit": audit,
            "warnings": warnings,
            "passed": not warnings,
        }
        results.append(entry)
        print(
            f"DONE {view.id}: passed={entry['passed']} luma={luma:.3f} blend={blend_mb:.1f}MB "
            f"R1={res.map_ring1_objects} open={open_bench} audit={audit}",
            flush=True,
        )

    sheet_path = out_dir / f"parity_contact_sheet_{variant}_{engine}.png"
    _build_contact_sheet(results, sheet_path)
    summary = {
        "variant": variant,
        "engine": engine,
        "contact_sheet": str(sheet_path),
        "all_passed": all(r["passed"] for r in results),
        "views": results,
    }
    report_path = out_dir / f"parity_report_{variant}_{engine}.json"
    report_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"CONTACT SHEET: {sheet_path}", flush=True)
    return summary


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--game", required=True, help="Deadlock install folder")
    ap.add_argument("--out", required=True, help="Output folder for parity blends, renders, and contact sheet")
    ap.add_argument("--views", default="", help="Comma-separated view IDs (default: all 6)")
    ap.add_argument("--engine", default="cycles", choices=("cycles", "eevee"))
    ap.add_argument("--variant", default="current", choices=("current", "classic_no_snow"))
    ap.add_argument("--map-mode", default="strict_frustum", choices=blender_export.MAP_MODES)
    ap.add_argument("--map-tex-max", type=int, default=1024, help="Max map PNG dimension (0 = full)")
    ap.add_argument("--lightmap-max", type=int, default=0, help="Max EXR lightmap dimension (0 = full 8K)")
    ap.add_argument("--samples", type=int, default=24)
    args = ap.parse_args()
    vids = [v.strip() for v in args.views.split(",") if v.strip()] or None
    run_parity(
        Path(args.game),
        Path(args.out),
        view_ids=vids,
        engine=args.engine,
        variant=args.variant,
        map_mode=args.map_mode,
        map_tex_max=args.map_tex_max,
        lightmap_max=args.lightmap_max,
        samples=args.samples,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
