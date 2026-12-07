"""Automated DX11 WARP Visual Regression & DPI Harness for Deadlock Dolly.

Captures Unified Studio and Anim/Curves UI screens across 720p, 1080p, 1440p,
and 2160p via ``overlay_smoke.exe``, computes deterministic full-frame and
region-of-interest (ROI) grid signatures, checks them against the golden
manifest (``tests/visual_baselines/studio_dpi_baselines.json``), and optionally
writes a self-contained HTML pass/fail report.

Usage:
    # Record / refresh golden baselines from the current native build:
    py -3.12 tools/check_visual_regressions.py --record

    # Verify the current native build against golden baselines:
    py -3.12 tools/check_visual_regressions.py --check

    # Compare an existing capture folder and generate an HTML report:
    py -3.12 tools/check_visual_regressions.py --capture-dir <dir> --html-report report.html
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import html as html_mod
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = ROOT / "tests" / "visual_baselines" / "studio_dpi_baselines.json"
DEFAULT_SMOKE_CANDIDATES = (
    ROOT / "build" / "native-msvc" / "Release" / "overlay_smoke.exe",
    ROOT / "build" / "native-msvc" / "tests" / "Release" / "overlay_smoke.exe",
    ROOT / "native" / "build" / "tests" / "Release" / "overlay_smoke.exe",
    ROOT / "native" / "build" / "Release" / "overlay_smoke.exe",
)

# Curated high-signal screens spanning all 4 DPI tiers (720p..2160p),
# Unified Studio panels, Anim timeline, Curves, menus, and help cards.
TRACKED_SCREENS: tuple[str, ...] = (
    "studio_nothing_selected_720p.ppm",
    "studio_nothing_selected_1080p.ppm",
    "studio_nothing_selected_1440p.ppm",
    "studio_nothing_selected_2160p.ppm",
    "studio_prop_selected_1080p.ppm",
    "studio_prop_selected_1440p.ppm",
    "studio_hero_rig_1080p.ppm",
    "studio_library_open_1080p.ppm",
    "studio_drawer_camera_1080p.ppm",
    "studio_quick_search_1080p.ppm",
    "studio_whisper_1080p.ppm",
    "anim_dock_ui_warp.ppm",
    "multicam_camera_menu_warp.ppm",
    "curves_move_bezier_handles.ppm",
    "stage35_anim_zoom_loop_on_warp.ppm",
    "stage35_anim_zoom_loop_off_warp.ppm",
    "stage39_anim_help_card_1080p_warp.ppm",
    "stage39_anim_help_card_720p_warp.ppm",
)

# Normalized (x0, y0, x1, y1) ROIs catching toolbar, timeline ruler/gutter,
# Library/Outliner, and right-edge inspector regressions.
ROIS: dict[str, tuple[float, float, float, float]] = {
    "studio_toolbar": (0.28, 0.72, 0.72, 0.79),
    "anim_header_ruler": (0.19, 0.77, 0.81, 0.89),
    "anim_gutter": (0.19, 0.78, 0.34, 0.99),
    "left_shelf": (0.00, 0.00, 0.24, 0.55),
    "right_inspector": (0.76, 0.00, 1.00, 0.70),
}

GRID_W = 16
GRID_H = 12
ROI_GRID_W = 8
ROI_GRID_H = 6

DEFAULT_MAX_CELL_DELTA = 3.5
DEFAULT_MAX_ROI_DELTA = 4.5
DEFAULT_MAX_MEAN_DELTA = 1.25


def read_ppm_rgb(path: Path) -> tuple[int, int, bytes]:
    """Read a binary P6 PPM file without requiring Pillow."""
    raw = path.read_bytes()
    if not raw.startswith(b"P6"):
        raise ValueError(f"Unsupported PPM header in {path}")
    pos = 2
    tokens: list[bytes] = []
    n = len(raw)
    while len(tokens) < 3 and pos < n:
        while pos < n and raw[pos] in b" \t\r\n":
            pos += 1
        if pos < n and raw[pos] == ord("#"):
            while pos < n and raw[pos] != ord("\n"):
                pos += 1
            continue
        start = pos
        while pos < n and raw[pos] not in b" \t\r\n#":
            pos += 1
        if pos > start:
            tokens.append(raw[start:pos])
    if len(tokens) != 3:
        raise ValueError(f"Incomplete PPM header in {path}")
    width, height, maxval = int(tokens[0]), int(tokens[1]), int(tokens[2])
    if maxval != 255 or width <= 0 or height <= 0:
        raise ValueError(f"Unsupported PPM geometry {width}x{height} maxval={maxval} in {path}")
    # Exactly one whitespace byte separates maxval from raw RGB pixels.
    if pos < n and raw[pos] in b" \t\r\n":
        pos += 1
    expected = width * height * 3
    pixels = raw[pos:pos + expected]
    if len(pixels) != expected:
        raise ValueError(f"Truncated PPM pixel payload in {path}: got {len(pixels)}, expected {expected}")
    return width, height, pixels


def _grid_signature(
    width: int,
    height: int,
    pixels: bytes,
    box: tuple[float, float, float, float],
    gw: int,
    gh: int,
) -> list[list[float]]:
    """Compute mean RGB per cell inside normalized ``box`` via strided sampling."""
    x0 = max(0, min(width - 1, int(round(box[0] * width))))
    y0 = max(0, min(height - 1, int(round(box[1] * height))))
    x1 = max(x0 + 1, min(width, int(round(box[2] * width))))
    y1 = max(y0 + 1, min(height, int(round(box[3] * height))))
    bw = x1 - x0
    bh = y1 - y0
    stride_x = max(1, bw // (gw * 12))
    stride_y = max(1, bh // (gh * 12))
    cells: list[list[float]] = []
    mv = memoryview(pixels)
    row_bytes = width * 3
    for gy in range(gh):
        cy0 = y0 + (gy * bh) // gh
        cy1 = max(cy0 + 1, y0 + ((gy + 1) * bh) // gh)
        for gx in range(gw):
            cx0 = x0 + (gx * bw) // gw
            cx1 = max(cx0 + 1, x0 + ((gx + 1) * bw) // gw)
            sr = sg = sb = cnt = 0
            for py in range(cy0, cy1, stride_y):
                base = py * row_bytes
                for px in range(cx0, cx1, stride_x):
                    off = base + px * 3
                    sr += mv[off]
                    sg += mv[off + 1]
                    sb += mv[off + 2]
                    cnt += 1
            denom = float(max(1, cnt))
            cells.append([round(sr / denom, 2), round(sg / denom, 2), round(sb / denom, 2)])
    return cells


def _non_bg_ratio(width: int, height: int, pixels: bytes) -> float:
    """Fraction of sampled pixels that differ from the top-left corner background."""
    mv = memoryview(pixels)
    br, bg, bb = mv[0], mv[1], mv[2]
    step_x = max(1, width // 160)
    step_y = max(1, height // 90)
    row_bytes = width * 3
    diff = total = 0
    for py in range(0, height, step_y):
        base = py * row_bytes
        for px in range(0, width, step_x):
            off = base + px * 3
            if abs(mv[off] - br) + abs(mv[off + 1] - bg) + abs(mv[off + 2] - bb) > 12:
                diff += 1
            total += 1
    return round(diff / float(max(1, total)), 4)


def compute_screen_signature(path: Path) -> dict:
    """Compute a compact, deterministic visual signature for one PPM capture."""
    width, height, pixels = read_ppm_rgb(path)
    full_grid = _grid_signature(width, height, pixels, (0.0, 0.0, 1.0, 1.0), GRID_W, GRID_H)
    roi_grids = {
        name: _grid_signature(width, height, pixels, box, ROI_GRID_W, ROI_GRID_H)
        for name, box in ROIS.items()
    }
    return {
        "name": path.name,
        "width": width,
        "height": height,
        "non_bg_ratio": _non_bg_ratio(width, height, pixels),
        "grid": full_grid,
        "rois": roi_grids,
    }


def _grid_delta(a: list[list[float]], b: list[list[float]]) -> tuple[float, float]:
    """Return ``(mean_channel_delta, max_cell_delta)`` in 0..255 RGB units."""
    if len(a) != len(b) or not a:
        return 255.0, 255.0
    total = 0.0
    worst = 0.0
    for ca, cb in zip(a, b):
        cell_err = (abs(ca[0] - cb[0]) + abs(ca[1] - cb[1]) + abs(ca[2] - cb[2])) / 3.0
        total += cell_err
        if cell_err > worst:
            worst = cell_err
    return round(total / len(a), 3), round(worst, 3)


@dataclass
class ScreenComparison:
    name: str
    passed: bool
    width: int
    height: int
    mean_delta: float
    max_cell_delta: float
    worst_roi: str
    worst_roi_delta: float
    reason: str = ""


def compare_signatures(
    baseline: dict,
    actual: dict,
    *,
    max_cell_delta: float = DEFAULT_MAX_CELL_DELTA,
    max_roi_delta: float = DEFAULT_MAX_ROI_DELTA,
    max_mean_delta: float = DEFAULT_MAX_MEAN_DELTA,
) -> ScreenComparison:
    """Compare one actual capture signature against its golden baseline."""
    name = baseline["name"]
    if (baseline["width"], baseline["height"]) != (actual["width"], actual["height"]):
        return ScreenComparison(
            name=name,
            passed=False,
            width=actual["width"],
            height=actual["height"],
            mean_delta=255.0,
            max_cell_delta=255.0,
            worst_roi="geometry",
            worst_roi_delta=255.0,
            reason=f"Expected {baseline['width']}x{baseline['height']}, got {actual['width']}x{actual['height']}",
        )
    mean_d, max_d = _grid_delta(baseline["grid"], actual["grid"])
    worst_roi = ""
    worst_roi_d = 0.0
    for roi_name, base_roi in baseline.get("rois", {}).items():
        act_roi = actual.get("rois", {}).get(roi_name, [])
        _rm, rmax = _grid_delta(base_roi, act_roi)
        if rmax > worst_roi_d:
            worst_roi_d = rmax
            worst_roi = roi_name
    bg_diff = abs(float(baseline.get("non_bg_ratio", 0.0)) - float(actual.get("non_bg_ratio", 0.0)))
    reasons: list[str] = []
    if mean_d > max_mean_delta:
        reasons.append(f"mean_delta {mean_d:.2f} > {max_mean_delta:.2f}")
    if max_d > max_cell_delta:
        reasons.append(f"max_cell_delta {max_d:.2f} > {max_cell_delta:.2f}")
    if worst_roi_d > max_roi_delta:
        reasons.append(f"ROI {worst_roi} delta {worst_roi_d:.2f} > {max_roi_delta:.2f}")
    if bg_diff > 0.04:
        reasons.append(f"non_bg_ratio shifted by {bg_diff:.3f}")
    return ScreenComparison(
        name=name,
        passed=not reasons,
        width=actual["width"],
        height=actual["height"],
        mean_delta=mean_d,
        max_cell_delta=max_d,
        worst_roi=worst_roi or "none",
        worst_roi_delta=worst_roi_d,
        reason="; ".join(reasons),
    )


def find_smoke_exe(explicit: Path | None = None) -> Path:
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"overlay_smoke.exe not found at {explicit}")
        return explicit
    for candidate in DEFAULT_SMOKE_CANDIDATES:
        if candidate.is_file():
            return candidate
    raise FileNotFoundError("Could not find overlay_smoke.exe; build native first via tools/build_native.py")


def capture_screens(smoke_exe: Path, out_dir: Path) -> None:
    """Run ``overlay_smoke.exe --rail-studio`` and ``--rail-anim`` into ``out_dir``."""
    out_dir.mkdir(parents=True, exist_ok=True)
    for flag in ("--rail-studio", "--rail-anim"):
        proc = subprocess.run(
            [str(smoke_exe), flag, str(out_dir)],
            capture_output=True,
            text=True,
            timeout=120,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"{smoke_exe.name} {flag} failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}"
            )


def record_baselines(capture_dir: Path, manifest_path: Path, screens: tuple[str, ...] = TRACKED_SCREENS) -> dict:
    entries: dict[str, dict] = {}
    missing: list[str] = []
    for name in screens:
        path = capture_dir / name
        if not path.is_file():
            missing.append(name)
            continue
        entries[name] = compute_screen_signature(path)
    if missing:
        raise FileNotFoundError(f"Missing expected captures: {', '.join(missing)}")
    payload = {
        "schema_version": 1,
        "grid": [GRID_W, GRID_H],
        "roi_grid": [ROI_GRID_W, ROI_GRID_H],
        "rois": {k: list(v) for k, v in ROIS.items()},
        "screens": entries,
    }
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return payload


def check_baselines(
    capture_dir: Path,
    manifest_path: Path,
    *,
    max_cell_delta: float = DEFAULT_MAX_CELL_DELTA,
    max_roi_delta: float = DEFAULT_MAX_ROI_DELTA,
    max_mean_delta: float = DEFAULT_MAX_MEAN_DELTA,
) -> list[ScreenComparison]:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("schema_version") != 1:
        raise ValueError(f"Unsupported visual baseline schema_version: {manifest.get('schema_version')!r}")
    if manifest.get("grid") != [GRID_W, GRID_H] or manifest.get("roi_grid") != [ROI_GRID_W, ROI_GRID_H]:
        raise ValueError("Visual baseline grid dimensions do not match harness constants; re-run --record")
    screens = manifest.get("screens")
    if not isinstance(screens, dict) or not screens:
        raise ValueError("Visual baseline manifest contains no screens")
    results: list[ScreenComparison] = []
    for name, base in sorted(screens.items()):
        path = capture_dir / name
        if not path.is_file():
            results.append(ScreenComparison(
                name=name,
                passed=False,
                width=0,
                height=0,
                mean_delta=255.0,
                max_cell_delta=255.0,
                worst_roi="missing",
                worst_roi_delta=255.0,
                reason="Capture file missing",
            ))
            continue
        actual = compute_screen_signature(path)
        results.append(compare_signatures(
            base,
            actual,
            max_cell_delta=max_cell_delta,
            max_roi_delta=max_roi_delta,
            max_mean_delta=max_mean_delta,
        ))
    return results


def write_html_report(results: list[ScreenComparison], out_path: Path) -> None:
    passed = sum(1 for r in results if r.passed)
    failed = len(results) - passed
    rows = []
    for r in results:
        badge = '<span class="pill ok">PASS</span>' if r.passed else '<span class="pill fail">FAIL</span>'
        rows.append(
            f"<tr><td>{html_mod.escape(r.name)}</td><td>{r.width}×{r.height}</td>"
            f"<td>{badge}</td><td>{r.mean_delta:.2f}</td><td>{r.max_cell_delta:.2f}</td>"
            f"<td>{html_mod.escape(r.worst_roi)} ({r.worst_roi_delta:.2f})</td>"
            f"<td>{html_mod.escape(r.reason or 'Within tolerance')}</td></tr>"
        )
    doc = f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<title>Deadlock Dolly — Visual Regression &amp; DPI Report</title>
<style>
body{{margin:0;padding:28px;background:#0e1015;color:#e8eaf0;font:13px/1.5 "Segoe UI",system-ui,sans-serif;}}
h1{{margin:0 0 8px;font-size:20px;font-weight:600;}}
.meta{{color:#9aa1b2;margin-bottom:18px;}}
table{{width:100%;border-collapse:collapse;background:#141720;border:1px solid #262a36;border-radius:8px;overflow:hidden;}}
th,td{{padding:9px 12px;border-bottom:1px solid #222632;text-align:left;font-variant-numeric:tabular-nums;}}
th{{background:#191d28;color:#aeb6c8;font-weight:600;font-size:12px;}}
.pill{{display:inline-block;padding:2px 8px;border-radius:999px;font-weight:600;font-size:11px;}}
.ok{{background:#173427;color:#5ee3a0;border:1px solid #255b42;}}
.fail{{background:#3b1a20;color:#ff8093;border:1px solid #6e2835;}}
</style></head><body>
<h1>Deadlock Dolly — Visual Regression &amp; DPI Report</h1>
<div class="meta">{passed}/{len(results)} passed · {failed} failed · 720p / 1080p / 1440p / 2160p WARP captures</div>
<table><thead><tr><th>Screen</th><th>Resolution</th><th>Status</th><th>Mean Δ</th><th>Max Cell Δ</th><th>Worst ROI</th><th>Notes</th></tr></thead>
<tbody>{''.join(rows)}</tbody></table></body></html>"""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(doc, encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Deadlock Dolly Visual Regression & DPI Harness")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Compare captures against golden baselines (default)")
    mode.add_argument("--record", action="store_true", help="Record golden baselines from current build")
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--smoke-exe", type=Path, default=None)
    parser.add_argument("--capture-dir", type=Path, default=None, help="Reuse an existing PPM capture directory")
    parser.add_argument("--html-report", type=Path, default=None)
    parser.add_argument("--json", action="store_true", help="Print JSON summary")
    parser.add_argument("--max-cell-delta", type=float, default=DEFAULT_MAX_CELL_DELTA)
    parser.add_argument("--max-roi-delta", type=float, default=DEFAULT_MAX_ROI_DELTA)
    parser.add_argument("--max-mean-delta", type=float, default=DEFAULT_MAX_MEAN_DELTA)
    args = parser.parse_args(argv)

    tmp_ctx = None
    try:
        if args.capture_dir is not None:
            cap_dir = args.capture_dir
        else:
            tmp_ctx = tempfile.TemporaryDirectory(prefix="dolly-visual-")
            cap_dir = Path(tmp_ctx.name)
            capture_screens(find_smoke_exe(args.smoke_exe), cap_dir)

        if args.record:
            payload = record_baselines(cap_dir, args.manifest)
            msg = f"Recorded {len(payload['screens'])} golden visual baselines -> {args.manifest}"
            print(json.dumps({"recorded": len(payload["screens"]), "manifest": str(args.manifest)}) if args.json else msg)
            return 0

        results = check_baselines(
            cap_dir,
            args.manifest,
            max_cell_delta=args.max_cell_delta,
            max_roi_delta=args.max_roi_delta,
            max_mean_delta=args.max_mean_delta,
        )
        if args.html_report is not None:
            write_html_report(results, args.html_report)
        passed = sum(1 for r in results if r.passed)
        failed = [r for r in results if not r.passed]
        if args.json:
            print(json.dumps({
                "passed": passed,
                "failed": len(failed),
                "total": len(results),
                "results": [asdict(r) for r in results],
            }, indent=2))
        else:
            for r in results:
                status = "PASS" if r.passed else "FAIL"
                extra = f" ({r.reason})" if r.reason else ""
                print(f"[{status}] {r.name:40s} {r.width}x{r.height:4d} mean={r.mean_delta:.2f} "
                      f"max={r.max_cell_delta:.2f} roi={r.worst_roi}:{r.worst_roi_delta:.2f}{extra}")
            print(f"Visual regression check: {passed}/{len(results)} passed.")
        return 0 if not failed else 1
    finally:
        if tmp_ctx is not None:
            tmp_ctx.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
