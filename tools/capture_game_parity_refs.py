"""Automated Deadlock Stage ground-truth reference capture for 1:1 Blender parity.

Launches Deadlock in Dolly Stage mode on ``dl_midtown`` at an exact fixed
window size (default ``1280x720``, graphics profile ``max``), hides all HUD /
healthbars / viewmodels, teleports the native manual camera through every pose
in ``tools/midtown_parity_cameras.json`` (spawning any benchmark hero prop at
the exact coordinates), waits for TAA & auto-exposure to settle, and captures
lossless PNG ground-truth frames via Source 2's ``screenshot`` command.

Usage::

    py -3 tools/capture_game_parity_refs.py --game "B:\\SteamLibrary\\steamapps\\common\\Deadlock" \\
        --out "B:\\DeadlockDollyCache\\game_refs_midtown_current"

Pass ``--dry-run`` to inspect the exact capture plan without launching Deadlock.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import sys
import time

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from dolly.controller import Controller
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project


DEFAULT_MANIFEST = Path(__file__).resolve().with_name("midtown_parity_cameras.json")


def _newest_screenshot(shot_dirs: list[Path], before: dict[Path, float]) -> Path | None:
    candidates: list[tuple[float, Path]] = []
    for shot_dir in shot_dirs:
        if not shot_dir.is_dir():
            continue
        for ext in ("*.png", "*.tga", "*.jpg", "*.jpeg"):
            for p in shot_dir.glob(ext):
                try:
                    mt = p.stat().st_mtime
                except OSError:
                    continue
                prev = before.get(p)
                if prev is None or mt > prev + 1e-3:
                    candidates.append((mt, p))
    if not candidates:
        return None
    candidates.sort(key=lambda x: x[0], reverse=True)
    return candidates[0][1]


def _snapshot_dirs(shot_dirs: list[Path]) -> dict[Path, float]:
    out: dict[Path, float] = {}
    for shot_dir in shot_dirs:
        if not shot_dir.is_dir():
            continue
        for ext in ("*.png", "*.tga", "*.jpg", "*.jpeg"):
            for p in shot_dir.glob(ext):
                try:
                    out[p] = p.stat().st_mtime
                except OSError:
                    continue
    return out


def _save_lossless_png(src: Path, dst: Path, width: int, height: int) -> tuple[int, int]:
    from PIL import Image

    dst.parent.mkdir(parents=True, exist_ok=True)
    with Image.open(src) as im:
        rgb = im.convert("RGB")
        if rgb.size != (width, height):
            rgb = rgb.resize((width, height), Image.Resampling.LANCZOS)
        rgb.save(dst, format="PNG")
        return rgb.size


def _make_pose_project(cam: dict) -> Project:
    pos = cam["cam_pos"]
    pyr = cam["cam_pyr"]
    fov = float(cam["cam_fov"])
    return Project(
        name=cam["title"],
        keyframes=[
            Keyframe(
                time=0.0,
                x=float(pos[0]),
                y=float(pos[1]),
                z=float(pos[2]),
                pitch=float(pyr[0]),
                yaw=float(pyr[1]),
                roll=float(pyr[2]),
                fov=fov,
            )
        ],
    )


def _make_hero_objects(cam: dict) -> list[PlacedObject]:
    hero = cam.get("hero")
    if not isinstance(hero, dict) or not hero.get("model"):
        return []
    pos = hero["pos"]
    return [
        PlacedObject(
            library_id="crate",
            kind="prop",
            name=str(hero.get("name") or "Hero"),
            model=str(hero["model"]),
            position=(float(pos[0]), float(pos[1]), float(pos[2])),
            angles=(0.0, float(hero.get("yaw", 0.0)), 0.0),
            scale=1.0,
            uid=101,
        )
    ]


def capture_refs(
    game_path: Path,
    out_dir: Path,
    manifest_path: Path,
    *,
    view_ids: list[str] | None = None,
    classic_no_snow: bool = False,
    settle_s: float = 0.75,
    graphics_profile: str = "",
    dry_run: bool = False,
) -> dict:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    map_name = str(manifest.get("map_name") or "dl_midtown")
    width = int(manifest.get("width") or 1280)
    height = int(manifest.get("height") or 720)
    all_cams = list(manifest.get("cameras") or [])
    if view_ids:
        wanted = set(view_ids)
        cams = [c for c in all_cams if c["id"] in wanted]
    else:
        cams = all_cams
    if not cams:
        raise ValueError("No cameras selected from manifest.")

    if dry_run:
        print(
            f"[DRY-RUN] Would launch Deadlock Stage on {map_name} "
            f"({width}x{height}, profile={graphics_profile}, classic_no_snow={classic_no_snow}) "
            f"and capture {len(cams)} cameras into {out_dir}:"
        )
        for c in cams:
            hero = c.get("hero")
            h_txt = f" + hero={hero['name']}" if hero else ""
            print(f"  - {c['id']:24s} pos={c['cam_pos']} pyr={c['cam_pyr']} fov={c['cam_fov']}{h_txt}")
        return {"dry_run": True, "count": len(cams)}

    out_dir.mkdir(parents=True, exist_ok=True)
    shot_dirs = [game_path / "game" / "citadel" / "screenshots"]
    ctrl = Controller(log_callback=lambda msg: print(f"[dolly] {msg}", flush=True))

    captured: list[dict] = []
    try:
        launch_opts = f"-windowed -noborder -w {width} -h {height}"
        print(f"Launching Deadlock Stage ({map_name}, {width}x{height})...", flush=True)
        ctrl.start_stage(
            str(game_path),
            map_name,
            protocol="netcon",
            native=True,
            launch_options=launch_opts,
            graphics_profile=graphics_profile,
            classic_map_no_snow=classic_no_snow,
        )
        dep_dir = ctrl.deployment_directory()
        if dep_dir:
            dp = Path(dep_dir)
            for cand in (dp, *dp.parents):
                if cand.name.startswith("citadel_dolly_"):
                    for sub in (cand / "session-files" / "screenshots", cand / "screenshots"):
                        if sub not in shot_dirs:
                            shot_dirs.append(sub)
                    break
            s_dep = dp / "screenshots"
            if s_dep not in shot_dirs:
                shot_dirs.append(s_dep)
        # Hide all HUD, viewmodels, and healthbars for clean plates.
        ctrl._request(
            "cl_drawhud 0; citadel_hud_visible 0; r_drawviewmodel 0; "
            "citadel_hide_healthbars 1; jpeg_quality 100",
            timeout=5.0,
            allow_error=True,
        )
        time.sleep(0.5)

        for idx, cam in enumerate(cams, 1):
            cid = cam["id"]
            print(f"[{idx}/{len(cams)}] Positioning {cid}: {cam['title']}...", flush=True)
            objs = _make_hero_objects(cam)
            ctrl.set_native_scene_sandbox(objs, active=bool(objs))
            if objs:
                bridge = ctrl._native_bridge()
                if bridge is not None:
                    bridge.wait_scene_sandbox_ready(timeout=8.0)

            proj = _make_pose_project(cam)
            pose = {
                "x": float(cam["cam_pos"][0]),
                "y": float(cam["cam_pos"][1]),
                "z": float(cam["cam_pos"][2]),
                "pitch": float(cam["cam_pyr"][0]),
                "yaw": float(cam["cam_pyr"][1]),
                "roll": float(cam["cam_pyr"][2]),
            }
            ctrl.focus_paused_camera(proj, 0.0, pose)
            time.sleep(max(0.25, settle_s))

            before = _snapshot_dirs(shot_dirs)
            # Request lossless TGA/PNG screenshot from Source 2 engine.
            ctrl._request("screenshot", timeout=5.0, allow_error=True)
            src_img = None
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline:
                src_img = _newest_screenshot(shot_dirs, before)
                if src_img is not None and src_img.stat().st_size > 4096:
                    time.sleep(0.15)
                    break
                time.sleep(0.1)
            if src_img is None:
                raise RuntimeError(f"Deadlock did not write a screenshot for {cid} in {shot_dirs}")

            dst_png = out_dir / f"{cid}.png"
            saved_size = _save_lossless_png(src_img, dst_png, width, height)
            # Clean up the raw engine screenshot so Deadlock's screenshots/ folder stays uncluttered.
            try:
                src_img.unlink(missing_ok=True)
            except OSError:
                pass
            captured.append({
                "id": cid,
                "title": cam["title"],
                "category": cam.get("category", ""),
                "png": str(dst_png),
                "size": list(saved_size),
                "cam_pos": cam["cam_pos"],
                "cam_pyr": cam["cam_pyr"],
                "cam_fov": cam["cam_fov"],
                "hero": cam.get("hero"),
            })
            print(f"  -> saved {dst_png} ({saved_size[0]}x{saved_size[1]})", flush=True)
    finally:
        try:
            ctrl.close()
        except Exception:
            pass

    meta = {
        "captured_utc": datetime.now(timezone.utc).isoformat(),
        "map_name": map_name,
        "variant": "classic_no_snow" if classic_no_snow else "current",
        "width": width,
        "height": height,
        "graphics_profile": graphics_profile,
        "manifest": str(manifest_path),
        "cameras": captured,
    }
    meta_path = out_dir / "capture_manifest.json"
    meta_path.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(f"CAPTURE COMPLETE ({len(captured)}/{len(cams)}): {meta_path}", flush=True)
    return meta


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--game", required=True, help="Deadlock install directory")
    ap.add_argument("--out", required=True, help="Output folder for game_ref PNGs and capture_manifest.json")
    ap.add_argument("--manifest", default=str(DEFAULT_MANIFEST), help="Camera manifest JSON")
    ap.add_argument("--views", default="", help="Optional comma-separated subset of camera IDs")
    ap.add_argument("--classic-no-snow", action="store_true", help="Capture Classic (no snow) map variant")
    ap.add_argument("--settle", type=float, default=0.75, help="Seconds to wait per pose for TAA/exposure settle")
    ap.add_argument("--graphics-profile", default="", help="Optional Dolly saved graphics profile ID (empty = Dolly reviewed high-quality baseline)")
    ap.add_argument("--dry-run", action="store_true", help="Print plan without launching Deadlock")
    args = ap.parse_args()
    vids = [v.strip() for v in args.views.split(",") if v.strip()] or None
    capture_refs(
        Path(args.game),
        Path(args.out),
        Path(args.manifest),
        view_ids=vids,
        classic_no_snow=args.classic_no_snow,
        settle_s=args.settle,
        graphics_profile=args.graphics_profile,
        dry_run=args.dry_run,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
