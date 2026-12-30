"""Clean-room MIT Stage & Replay -> Blender (.blend) scene exporter for Deadlock Dolly.

Combines:
1. Blender 4.2 LTS - 5.x auto-discovery (:func:`find_blender`).
2. Clean-room ``Source2Viewer-CLI`` world export + real-AABB glTF 2.0 3-ring
   shot slicing (:mod:`dolly.blender_map_builder`), supporting both **Current**
   and **Classic map (no snow)** pre-winter maps.
3. Dolly's camera spline & Stage object/rig/timeline evaluation (plus ``L2-02``
   animated Replay bone-strip lift for direct Replay -> Blender exports).
4. Background Blender assembly (:mod:`dolly.blender_scene_script`) producing an
   editable **Cycles** & **EEVEE** ``.blend`` scene with real Deadlock map
   lights, rigged heroes, editable map pieces, and behind-camera shadow shell.
"""
from __future__ import annotations

from copy import deepcopy
from dataclasses import asdict, dataclass
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
from typing import Any, Callable

from . import blender_map_builder, camera_export, scene_bake
from .blender_map_builder import (
    DEFAULT_SHADOW_MARGIN_U,
    DEFAULT_VISIBLE_MARGIN_U,
    MAP_VARIANTS,
    MapEnvironment,
    ensure_world_gltf,
    extract_hero_and_prop_glbs,
    slice_world_gltf,
)
from .path import Project

MIN_BLENDER_VERSION = (5, 3, 0)
MAP_MODES = ("strict_frustum", "full_with_shell", "visible_only", "full_unsliced", "none")
RENDER_ENGINES = ("eevee", "cycles")
_VERSION_RE = re.compile(r"Blender\s+(\d+)\.(\d+)(?:\.(\d+))?")


@dataclass(frozen=True)
class BlenderExportOptions:

    render_engine: str = "eevee"
    map_mode: str = "strict_frustum"
    map_variant: str = "current"
    visible_margin_u: float = DEFAULT_VISIBLE_MARGIN_U
    shadow_margin_u: float = DEFAULT_SHADOW_MARGIN_U
    lightmap_max_size: int = 0
    map_texture_max_size: int = 1024
    fps: float = 60.0
    width: int = 1920
    height: int = 1080
    map_name: str = ""
    blender_path: str = ""
    replay_hero_filter: str = "near_camera"
    replay_span_s: float = 3.0
    preview_render_path: str = ""
    preview_samples: int = 32


@dataclass(frozen=True)
class BlenderExportResult:

    output_blend: Path
    blender_version: tuple[int, int, int]
    render_engine: str
    heroes: int
    props: int
    lights: int
    map_ring1_objects: int
    map_ring2_shadow_shell_objects: int
    omitted_map_objects: int
    copied_map_assets: int
    frame_start: int
    frame_end: int
    seconds: float
    parity_audit: dict[str, Any] = None  # type: ignore[assignment]


def probe_blender_version(executable: str | Path) -> tuple[int, int, int] | None:
    """Return ``(major, minor, patch)`` for a Blender executable, or ``None``."""
    exe = Path(executable)
    if not exe.is_file():
        return None
    kwargs: dict[str, Any] = {
        "capture_output": True,
        "text": True,
        "encoding": "utf-8",
        "errors": "replace",
        "timeout": 15,
    }
    if os.name == "nt":
        kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    try:
        res = subprocess.run([str(exe), "--version"], **kwargs)
    except (OSError, subprocess.SubprocessError):
        return None
    if res.returncode != 0:
        return None
    match = _VERSION_RE.search(res.stdout or "")
    if not match:
        return None
    return (int(match.group(1)), int(match.group(2)), int(match.group(3) or 0))


def find_blender(preferred: str | Path | None = None) -> tuple[Path, tuple[int, int, int]]:
    candidates: list[Path] = []
    if preferred:
        p = Path(preferred)
        if p.name.casefold() == "blender-launcher.exe" and p.with_name("blender.exe").is_file():
            p = p.with_name("blender.exe")
        candidates.append(p)
    env_override = os.environ.get("DOLLY_BLENDER", "").strip()
    if env_override:
        candidates.append(Path(env_override))

    if os.name == "nt":
        local_programs = Path(os.environ.get("LOCALAPPDATA", "")) / "Programs"
        for root_path in (
            local_programs,
            Path(os.environ.get("ProgramFiles", r"C:\Program Files")),
            Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")),
        ):
            bf = root_path / "Blender Foundation"
            if bf.is_dir():
                for entry in sorted(bf.iterdir(), key=lambda p: p.name, reverse=True):
                    exe = entry / "blender.exe"
                    if exe.is_file():
                        candidates.append(exe)
        steam_blender = Path(r"C:\Program Files (x86)\Steam\steamapps\common\Blender\blender.exe")
        if steam_blender.is_file():
            candidates.append(steam_blender)

    which = shutil.which("blender")
    if which:
        candidates.append(Path(which))

    seen: set[str] = set()
    valid: list[tuple[tuple[int, int, int], int, Path]] = []
    too_old: list[tuple[Path, tuple[int, int, int]]] = []
    for order, cand in enumerate(candidates):
        key = str(cand).casefold()
        if key in seen:
            continue
        seen.add(key)
        ver = probe_blender_version(cand)
        if ver is None:
            continue
        if ver >= MIN_BLENDER_VERSION:
            if preferred and order == 0:
                return cand, ver
            valid.append((ver, -order, cand))
        else:
            too_old.append((cand, ver))

    if valid:
        valid.sort(reverse=True)
        best_ver, _, best_path = valid[0]
        return best_path, best_ver

    if too_old:
        found_str = ", ".join(f"{p} ({v[0]}.{v[1]}.{v[2]})" for p, v in too_old)
        raise FileNotFoundError(
            f"Found Blender {found_str}, but Deadlock Dolly requires Blender "
            f"{MIN_BLENDER_VERSION[0]}.{MIN_BLENDER_VERSION[1]} or newer for EEVEE Material Lighting NPR shaders."
        )
    raise FileNotFoundError(
        "Blender 5.3 or newer was not found. Install Blender 5.3+ "
        "or select blender.exe in the Export to Blender dialog."
    )


def _euler_pyr_to_quat_wxyz(pitch_deg: float, yaw_deg: float, roll_deg: float) -> list[float]:
    hr = math.radians(float(roll_deg)) * 0.5
    hp = math.radians(float(pitch_deg)) * 0.5
    hy = math.radians(float(yaw_deg)) * 0.5
    cr, sr = math.cos(hr), math.sin(hr)
    cp, sp = math.cos(hp), math.sin(hp)
    cy, sy = math.cos(hy), math.sin(hy)
    return [
        cr * cp * cy + sr * sp * sy,
        sr * cp * cy - cr * sp * sy,
        cr * sp * cy + sr * cp * sy,
        cr * cp * sy - sr * sp * cy,
    ]


def _build_camera_track(project: Project, fps: float) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    has_cam = bool(project.keyframes) or bool(project.camera_cuts)
    samples: list[dict[str, Any]] = []
    cuts: list[dict[str, Any]] = []
    if has_cam:
        take = camera_export.load_take(project, fps, None, 1.0, None, False)
        lenses, _dof_notes = camera_export.depth_of_field(project, take.frames)
        cuts = [{"frame": int(f), "camera": str(name)} for f, name in take.cuts]
        for idx, frame in enumerate(take.frames):
            dof_enabled = False
            focus_distance_u = 256.0
            fstop = 4.0
            if lenses is not None and idx < len(lenses) and lenses[idx] is not None:
                focus_u, aperture_cm = lenses[idx]
                focus_distance_u = max(1.0, float(focus_u))
                if float(aperture_cm) > 0.0:
                    dof_enabled = True
                    hfov = max(5.0, min(170.0, float(frame.fov)))
                    focal_mm = 36.0 / (2.0 * math.tan(math.radians(hfov) * 0.5))
                    fstop = max(0.5, min(64.0, (focal_mm / 10.0) / float(aperture_cm)))
                else:
                    fstop = 64.0
            samples.append({
                "frame": int(frame.frame),
                "position": [float(v) for v in frame.position[:3]],
                "pitch": float(frame.angles[0]),
                "yaw": float(frame.angles[1]),
                "roll": float(frame.angles[2]),
                "fov": float(frame.fov),
                "dof_enabled": dof_enabled,
                "focus_distance_u": focus_distance_u,
                "fstop": fstop,
            })
    else:
        pos = [0.0, -240.0, 96.0]
        if project.objects:
            o0 = project.objects[0]
            pos = [float(o0.position[0]) - 200.0, float(o0.position[1]), float(o0.position[2]) + 72.0]
        samples.append({
            "frame": 0,
            "position": pos,
            "pitch": 0.0,
            "yaw": 0.0,
            "roll": 0.0,
            "fov": 75.0,
            "dof_enabled": False,
            "focus_distance_u": 256.0,
            "fstop": 4.0,
        })
    return samples, cuts


def _build_camera_samples(project: Project, fps: float) -> list[dict[str, Any]]:
    samples, _cuts = _build_camera_track(project, fps)
    return samples


def _uid_matches(item_uid: Any, obj_uid: Any) -> bool:
    if item_uid == obj_uid:
        return True
    try:
        return int(item_uid) == int(obj_uid)
    except (TypeError, ValueError):
        return False


def _decimate_actor_positions(
    positions: list[list[float]],
    cell_u: float = 80.0,
) -> list[list[float]]:
    """Deduplicate actor positions on a 3D Source-unit voxel grid to keep manifests compact."""
    if len(positions) <= 1 or cell_u <= 0.0:
        return list(positions)
    inv = 1.0 / float(cell_u)
    seen: set[tuple[int, int, int]] = set()
    out: list[list[float]] = []
    for pos in positions:
        if len(pos) < 3:
            continue
        key = (
            int(math.floor(float(pos[0]) * inv)),
            int(math.floor(float(pos[1]) * inv)),
            int(math.floor(float(pos[2]) * inv)),
        )
        if key not in seen:
            seen.add(key)
            out.append([float(pos[0]), float(pos[1]), float(pos[2])])
    return out


def _extract_object_moves(
    obj: Any,
    timeline: dict[str, Any],
    fps: float,
    *,
    is_light: bool = False,
) -> list[dict[str, Any]]:
    tl = timeline if isinstance(timeline, dict) else {}
    obj_uid = getattr(obj, "uid", 0)
    if not obj_uid:
        return []
    by_frame: dict[int, dict[str, Any]] = {}
    for mk in tl.get("moves") or ():
        if not isinstance(mk, dict) or not _uid_matches(mk.get("uid"), obj_uid):
            continue
        t = float(mk.get("time_s", mk.get("time", 0.0)))
        frame = int(round(t * fps))
        pos = mk.get("position") or list(obj.position)
        ang = mk.get("angles") or list(obj.angles)
        scl = mk.get("scale")
        if scl is None:
            scl_v = [float(getattr(obj, "scale", 1.0) or 1.0)] * 3
        elif isinstance(scl, (int, float)):
            scl_v = [float(scl)] * 3
        else:
            scl_v = [float(v) for v in scl[:3]]
        entry: dict[str, Any] = {
            "frame": frame,
            "position": [float(v) for v in pos[:3]],
            "angles": [float(v) for v in ang[:3]],
            "scale": scl_v,
            "visible": bool(mk.get("visible", getattr(obj, "visible", True))),
        }
        if is_light:
            if "intensity" in mk:
                entry["energy"] = float(mk["intensity"]) * 100.0
            if "color" in mk:
                entry["color"] = [float(v) for v in mk["color"][:3]]
            if "radius" in mk:
                entry["radius"] = float(mk["radius"])
            if "inner_cone" in mk:
                entry["inner_cone"] = float(mk["inner_cone"])
            if "outer_cone" in mk:
                entry["outer_cone"] = float(mk["outer_cone"])
                entry["spot_angle_deg"] = float(mk["outer_cone"]) * 2.0
            if "softness" in mk:
                entry["softness"] = float(mk["softness"])
        by_frame[frame] = entry
    return [by_frame[f] for f in sorted(by_frame)]


def _extract_bone_keyframes(
    obj: Any,
    timeline: dict[str, Any],
    fps: float,
) -> tuple[list[dict[str, Any]], dict[str, list[dict[str, Any]]]]:
    root_by_frame: dict[int, dict[str, Any]] = {}
    bone_by_frame: dict[str, dict[int, dict[str, Any]]] = {}

    tl = timeline if isinstance(timeline, dict) else {}
    obj_uid = getattr(obj, "uid", 0)
    if obj_uid in (None, ""):
        obj_uid = getattr(obj, "id", "")

    def _record_move(mk: dict[str, Any]) -> None:
        t = float(mk.get("time_s", mk.get("time", 0.0)))
        frame = int(round(t * fps))
        pos = mk.get("position") or list(obj.position)
        ang = mk.get("angles") or list(obj.angles)
        scl = mk.get("scale")
        if scl is None:
            scl = [float(getattr(obj, "scale", 1.0) or 1.0)] * 3
        elif isinstance(scl, (int, float)):
            scl = [float(scl)] * 3
        root_by_frame[frame] = {
            "frame": frame,
            "position": [float(v) for v in pos[:3]],
            "angles": [float(v) for v in ang[:3]],
            "scale": [float(v) for v in scl[:3]],
        }

    def _append_bone_pose(bones: dict[str, Any], frame: int) -> None:
        for bone_name, bval in bones.items():
            entry: dict[str, Any] = {"frame": frame}
            if isinstance(bval, (list, tuple)) and len(bval) >= 3:
                entry["quat_wxyz"] = _euler_pyr_to_quat_wxyz(float(bval[0]), float(bval[1]), float(bval[2]))
            elif isinstance(bval, dict):
                if "quat" in bval and len(bval["quat"]) == 4:
                    q = bval["quat"]
                    entry["quat_wxyz"] = [float(q[0]), float(q[1]), float(q[2]), float(q[3])]
                elif "angles" in bval and len(bval["angles"]) >= 3:
                    a = bval["angles"]
                    entry["quat_wxyz"] = _euler_pyr_to_quat_wxyz(float(a[0]), float(a[1]), float(a[2]))
                if "pos" in bval and len(bval["pos"]) >= 3:
                    p = bval["pos"]
                    entry["pos_u"] = [float(p[0]), float(p[1]), float(p[2])]
            else:
                continue
            if "quat_wxyz" in entry or "pos_u" in entry:
                bone_by_frame.setdefault(str(bone_name), {})[frame] = entry

    # Canonical flat anim_timeline schema: moves[] and poses[] filtered by uid.
    for mk in tl.get("moves") or ():
        if isinstance(mk, dict) and _uid_matches(mk.get("uid"), obj_uid):
            _record_move(mk)

    char_layers = [
        l for l in (tl.get("layers") or ())
        if isinstance(l, dict) and _uid_matches(l.get("uid"), obj_uid)
    ]
    char_dense = next(
        (ds for ds in (tl.get("dense_streams") or ())
         if isinstance(ds, dict) and _uid_matches(ds.get("uid"), obj_uid)),
        None,
    )

    pose_frames: list[int] = []
    if char_layers or char_dense is not None:
        from . import anim_layers, anim_timeline as _atl, dense_anim
        times_set: set[float] = set()
        for pk in tl.get("poses") or ():
            if isinstance(pk, dict) and _uid_matches(pk.get("uid"), obj_uid):
                times_set.add(round(float(pk.get("time_s", pk.get("time", 0.0))), 4))
        for layer in char_layers:
            for pk in layer.get("pose_keys") or ():
                times_set.add(round(float(pk.get("time_s", 0.0)), 4))
            for wk in layer.get("weight_keys") or ():
                times_set.add(round(float(wk.get("time_s", 0.0)), 4))
        if char_dense is not None:
            start_s = float(char_dense.get("start_s", 0.0))
            dur_s = float(char_dense.get("duration_s", 0.0))
            step_s = 1.0 / max(1.0, float(fps))
            n_steps = max(1, int(round(dur_s * fps)) + 1)
            for si in range(n_steps):
                times_set.add(round(min(start_s + dur_s, start_s + si * step_s), 4))
        for t in sorted(times_set):
            frame = int(round(t * fps))
            pose_frames.append(frame)
            base_pose: dict[str, Any] = {}
            if char_dense is not None:
                base_pose = dense_anim.sample_pose(char_dense, t)
            sparse_pose = _atl.evaluate_pose(tl, obj_uid, t) if obj_uid else None
            if sparse_pose is not None:
                if base_pose:
                    merged_bones = dict(base_pose.get("bones") or {})
                    merged_bones.update(sparse_pose.get("bones") or {})
                    base_pose = dict(base_pose)
                    base_pose.update(sparse_pose)
                    if merged_bones:
                        base_pose["bones"] = merged_bones
                else:
                    base_pose = sparse_pose
            elif not base_pose:
                static_pose = getattr(obj, "rig_pose", None) or {}
                if isinstance(static_pose, dict):
                    base_pose = dict(static_pose)
            final_pose = (
                anim_layers.evaluate_stack(char_layers, obj_uid, t, base_pose)
                if char_layers else base_pose
            )
            bones = final_pose.get("bones") if isinstance(final_pose, dict) else None
            if isinstance(bones, dict):
                _append_bone_pose(bones, frame)
    else:
        for pk in tl.get("poses") or ():
            if not isinstance(pk, dict) or not _uid_matches(pk.get("uid"), obj_uid):
                continue
            t = float(pk.get("time_s", pk.get("time", 0.0)))
            frame = int(round(t * fps))
            pose_frames.append(frame)
            pose = pk.get("pose") or {}
            if isinstance(pose, dict):
                bones = pose.get("bones")
                if isinstance(bones, dict):
                    _append_bone_pose(bones, frame)
    # Zeroed bone overrides are stripped by anim_timeline.validate; emit identity
    # quaternions at omitted pose-key frames so bones animate cleanly back to rest.
    for by_frame in bone_by_frame.values():
        for pf in pose_frames:
            if pf not in by_frame:
                by_frame[pf] = {"frame": pf, "quat_wxyz": [1.0, 0.0, 0.0, 0.0]}

    # Legacy fallback for synthetic nested timeline["objects"] fixtures.
    if not root_by_frame and not bone_by_frame and isinstance(tl.get("objects"), dict):
        tracks = tl["objects"]
        obj_track = tracks.get(obj_uid) or tracks.get(str(obj_uid)) or tracks.get(str(getattr(obj, "slot", ""))) or {}
        for mk in obj_track.get("move_keys") or ():
            if isinstance(mk, dict):
                _record_move(mk)
        for pk in obj_track.get("pose_keys") or ():
            if isinstance(pk, dict):
                t = float(pk.get("time_s", pk.get("time", 0.0)))
                pose = pk.get("pose") or {}
                if isinstance(pose, dict) and isinstance(pose.get("bones"), dict):
                    _append_bone_pose(pose["bones"], int(round(t * fps)))

    if not bone_by_frame:
        static_pose = getattr(obj, "rig_pose", None) or {}
        bones = static_pose.get("bones") if isinstance(static_pose, dict) else None
        if isinstance(bones, dict):
            _append_bone_pose(bones, 0)

    root_keys = [root_by_frame[f] for f in sorted(root_by_frame)]
    bone_keys = {
        name: [by_frame[f] for f in sorted(by_frame)]
        for name, by_frame in bone_by_frame.items()
    }
    return root_keys, bone_keys


_FX_LIGHT_PROFILES: tuple[tuple[tuple[str, ...], tuple[float, float, float], float], ...] = (
    (("muzzle", "flash", "tracer", "spark", "ember"), (1.0, 0.72, 0.34), 180.0),
    (("fire", "flame", "burn", "inferno", "explosion", "blast", "sun", "solar"), (1.0, 0.42, 0.14), 320.0),
    (("lightning", "shock", "electric", "volt", "plasma", "arc", "laser", "beam"), (0.36, 0.78, 1.0), 280.0),
    (("singularity", "spirit", "magic", "arcane", "nova", "void", "hex", "orb", "glow"), (0.72, 0.42, 1.0), 240.0),
    (("heal", "regen", "poison", "acid", "toxic", "venom", "soul"), (0.28, 0.95, 0.56), 200.0),
    (("ice", "frost", "freeze", "kelvin", "chill"), (0.48, 0.85, 1.0), 190.0),
)
_FX_NON_LUMINOUS_TOKENS = ("smoke", "dust", "debris", "rain", "snow", "fog", "mist", "steam", "mud", "dirt")
_VSE_BUS_BASE_CHANNEL = {"music": 2, "voice": 3, "sfx": 4}


def _infer_stage_fx_light(
    vpcf_path: str,
    name: str,
    scale: float,
    cp1_radius: float,
) -> tuple[bool, list[float], float]:
    """Classify whether a Stage FX ``.vpcf`` cue should also spawn a dynamic emitter light."""
    haystack = f"{vpcf_path} {name}".casefold()
    for tokens, rgb, base_energy in _FX_LIGHT_PROFILES:
        if any(tok in haystack for tok in tokens):
            rad_mul = max(1.0, min(4.0, (float(cp1_radius) / 128.0))) if cp1_radius > 0.0 else 1.0
            scl_mul = max(0.25, min(6.0, float(scale) ** 1.5))
            return True, [float(rgb[0]), float(rgb[1]), float(rgb[2])], round(base_energy * scl_mul * rad_mul, 2)
    if any(tok in haystack for tok in _FX_NON_LUMINOUS_TOKENS):
        return False, [1.0, 1.0, 1.0], 0.0
    return False, [1.0, 1.0, 1.0], 0.0


def _safe_float(val: Any, default: float = 0.0) -> float:
    if isinstance(val, bool):
        return default
    try:
        out = float(val)
    except (TypeError, ValueError):
        return default
    return out if math.isfinite(out) else default


def _safe_vec3(val: Any) -> list[float]:
    if not isinstance(val, (list, tuple)) or len(val) < 3:
        return [0.0, 0.0, 0.0]
    return [_safe_float(val[0]), _safe_float(val[1]), _safe_float(val[2])]


def _extract_stage_fx_cues(project: Project, fps: float) -> list[dict[str, Any]]:
    """Build Blender emitter payloads from ``project.anim_timeline['fx']`` cues."""
    tl = project.anim_timeline if isinstance(project.anim_timeline, dict) else {}
    raw_cues = tl.get("fx") or ()
    if not isinstance(raw_cues, (list, tuple)):
        return []
    safe_fps = max(1.0, _safe_float(fps, 30.0))
    out: list[dict[str, Any]] = []
    for idx, cue in enumerate(raw_cues):
        if not isinstance(cue, dict):
            continue
        vpcf = str(cue.get("path") or "").strip()
        if not vpcf:
            continue
        cue_id = int(_safe_float(cue.get("id", idx + 1), float(idx + 1))) or (idx + 1)
        name = str(cue.get("name") or Path(vpcf).stem or f"FX_{cue_id}").strip()
        start_s = max(0.0, _safe_float(cue.get("start_s", 0.0), 0.0))
        duration_s = max(0.05, _safe_float(cue.get("duration_s", 1.0), 1.0))
        start_frame = int(round(start_s * safe_fps))
        end_frame = max(start_frame + 1, int(round((start_s + duration_s) * safe_fps)))
        pos = _safe_vec3(cue.get("position"))
        ang = _safe_vec3(cue.get("angles"))
        scale = max(0.05, _safe_float(cue.get("scale", 1.0), 1.0))
        cp1_radius = max(0.0, _safe_float(cue.get("cp1_radius", 0.0), 0.0))
        attach_uid = int(_safe_float(cue.get("uid", 0), 0.0))
        attach_anchor = str(cue.get("anchor") or "origin")
        emit_light, light_color, light_energy = _infer_stage_fx_light(vpcf, name, scale, cp1_radius)
        out.append({
            "id": cue_id,
            "name": name,
            "vpcf_path": vpcf,
            "start_s": round(start_s, 4),
            "duration_s": round(duration_s, 4),
            "start_frame": start_frame,
            "end_frame": end_frame,
            "attach_uid": attach_uid,
            "attach_anchor": attach_anchor,
            "position": pos,
            "angles": ang,
            "scale": scale,
            "cp1_radius": cp1_radius,
            "track": int(_safe_float(cue.get("track", 0), 0.0)),
            "emit_light": emit_light,
            "light_color": light_color,
            "light_energy": light_energy,
        })
    return out


def _build_vse_spec(
    project: Project,
    cam_samples: list[dict[str, Any]],
    cam_cuts: list[dict[str, Any]],
    fps: float,
) -> dict[str, Any]:
    """Build timeline-aligned VSE cut-camera strips and Stage audio/SFX strips."""
    safe_fps = max(1.0, float(fps))
    first_frame = int(cam_samples[0].get("frame", 0)) if cam_samples else 0
    last_frame = int(cam_samples[-1].get("frame", first_frame)) if cam_samples else first_frame
    total_end = max(first_frame + 1, last_frame + 1)

    cam_name_by_id = {int(c.id): str(c.name or f"Camera_{c.id}") for c in (project.cameras or ())}
    camera_strips: list[dict[str, Any]] = []
    if project.camera_cuts:
        for idx, cut in enumerate(project.camera_cuts):
            cam_label = cam_name_by_id.get(int(cut.cam_id), f"Cam_{int(cut.cam_id)}")
            sf = int(round(float(cut.start_s) * safe_fps))
            dur = max(1, int(round(float(cut.duration_s) * safe_fps)))
            blend_f = max(0, int(round(float(getattr(cut, "blend_s", 0.0) or 0.0) * safe_fps)))
            camera_strips.append({
                "name": f"Cut {idx + 1:02d} | {cam_label}",
                "camera": cam_label,
                "cam_id": int(cut.cam_id),
                "start_frame": sf,
                "end_frame": sf + dur,
                "duration_frames": dur,
                "blend_frames": blend_f,
                "channel": 1,
            })
    elif cam_cuts:
        sorted_cuts = sorted(
            (c for c in cam_cuts if isinstance(c, dict) and "frame" in c),
            key=lambda c: int(c["frame"]),
        )
        for idx, cut in enumerate(sorted_cuts):
            sf = int(cut["frame"])
            ef = int(sorted_cuts[idx + 1]["frame"]) if idx + 1 < len(sorted_cuts) else total_end
            ef = max(sf + 1, ef)
            cam_label = str(cut.get("camera") or f"Cut_{idx + 1}")
            camera_strips.append({
                "name": f"Cut {idx + 1:02d} | {cam_label}",
                "camera": cam_label,
                "cam_id": idx,
                "start_frame": sf,
                "end_frame": ef,
                "duration_frames": ef - sf,
                "blend_frames": 0,
                "channel": 1,
            })
    else:
        default_cam = (
            cam_name_by_id.get(int(getattr(project, "active_camera_id", 0) or 0), "DollyCamera")
            if cam_name_by_id else "DollyCamera"
        )
        camera_strips.append({
            "name": f"Cut 01 | {default_cam}",
            "camera": default_cam,
            "cam_id": int(getattr(project, "active_camera_id", 0) or 0),
            "start_frame": first_frame,
            "end_frame": total_end,
            "duration_frames": total_end - first_frame,
            "blend_frames": 0,
            "channel": 1,
        })

    audio_strips: list[dict[str, Any]] = []
    markers: list[dict[str, Any]] = []
    audio = getattr(project, "anim_audio", None)
    if isinstance(audio, dict):
        bus_muted = {str(b).casefold() for b in (audio.get("bus_muted") or ())}
        bus_solo = str(audio.get("bus_solo") or "").strip().casefold()

        # Track occupied frame spans per VSE channel so clips never collide.
        occupied: dict[int, list[tuple[int, int]]] = {}

        def _alloc_channel(bus_name: str, sf: int, ef: int) -> int:
            ch = _VSE_BUS_BASE_CHANNEL.get(bus_name, 4)
            while True:
                spans = occupied.get(ch, [])
                if not any(not (ef <= a or sf >= b) for a, b in spans):
                    occupied.setdefault(ch, []).append((sf, ef))
                    return ch
                ch += 1

        def _append_audio(
            name: str,
            path: str,
            bus: str,
            start_s: float,
            duration_s: float,
            gain_db: float,
            muted: bool,
        ) -> None:
            bus_low = (bus or "music").strip().casefold()
            eff_muted = bool(muted) or (bus_low in bus_muted) or (bool(bus_solo) and bus_low != bus_solo)
            s_val = _safe_float(start_s, 0.0)
            d_val = max(0.0, _safe_float(duration_s, 0.0))
            g_val = max(-60.0, min(24.0, _safe_float(gain_db, 0.0)))
            sf = int(round(s_val * safe_fps))
            dur_f = max(1, int(round(d_val * safe_fps))) if d_val > 0.0 else 0
            span_end = sf + (dur_f if dur_f > 0 else max(1, total_end - sf))
            ch = _alloc_channel(bus_low, sf, span_end)
            vol = round(10.0 ** (g_val / 20.0), 4)
            audio_strips.append({
                "name": str(name or Path(path).name or "Audio"),
                "path": str(path),
                "bus": bus_low,
                "start_s": round(s_val, 4),
                "duration_s": round(d_val, 4),
                "start_frame": sf,
                "duration_frames": dur_f,
                "gain_db": round(g_val, 2),
                "volume": vol,
                "muted": eff_muted,
                "channel": ch,
            })

        main_path = str(audio.get("path") or "").strip()
        if main_path:
            _append_audio(
                name=str(audio.get("name") or Path(main_path).name),
                path=main_path,
                bus=str(audio.get("bus") or "music"),
                start_s=_safe_float(audio.get("offset_s", 0.0), 0.0),
                duration_s=_safe_float(audio.get("duration_s", 0.0), 0.0),
                gain_db=_safe_float(audio.get("gain_db", 0.0), 0.0),
                muted=bool(audio.get("muted", False)),
            )

        for clip in audio.get("clips") or ():
            if not isinstance(clip, dict):
                continue
            cpath = str(clip.get("path") or "").strip()
            if not cpath:
                continue
            _append_audio(
                name=str(clip.get("name") or Path(cpath).name),
                path=cpath,
                bus=str(clip.get("bus") or "sfx"),
                start_s=_safe_float(clip.get("start_s", 0.0), 0.0),
                duration_s=_safe_float(clip.get("duration_s", 0.0), 0.0),
                gain_db=_safe_float(clip.get("gain_db", 0.0), 0.0),
                muted=bool(clip.get("muted", False)),
            )

        for mk in audio.get("markers") or ():
            if isinstance(mk, dict) and "time_s" in mk:
                t_mk = _safe_float(mk["time_s"], -1.0)
                if t_mk < 0.0:
                    continue
                markers.append({
                    "frame": int(round(t_mk * safe_fps)),
                    "label": str(mk.get("label") or "AudioMarker"),
                })

    return {
        "fps": safe_fps,
        "camera_strips": camera_strips,
        "audio_strips": audio_strips,
        "markers": markers,
    }


def export_project_to_blender(
    project: Project,
    destination: str | Path,
    *,
    game_path: str | Path,
    options: BlenderExportOptions | None = None,
    cancel_event: threading.Event | None = None,
    progress: Callable[[str], None] | None = None,
) -> BlenderExportResult:
    opts = options or BlenderExportOptions()
    if opts.render_engine not in RENDER_ENGINES:
        raise ValueError(f"Unsupported render engine: {opts.render_engine!r}")
    if opts.map_mode not in MAP_MODES:
        raise ValueError(f"Unsupported map mode: {opts.map_mode!r}")
    if opts.map_variant not in MAP_VARIANTS:
        raise ValueError(f"Unsupported map variant: {opts.map_variant!r}")

    dest = Path(destination).expanduser().resolve()
    if dest.suffix.lower() != ".blend":
        dest = dest.with_suffix(".blend")
    dest.parent.mkdir(parents=True, exist_ok=True)

    if progress:
        progress("Checking Blender installation...")
    blender_exe, blender_ver = find_blender(opts.blender_path or None)

    project.validate()
    if progress:
        progress("Evaluating camera path & Stage actors...")
    cam_samples, cam_cuts = _build_camera_track(project, opts.fps)

    timeline = project.anim_timeline or {}
    heroes_spec: list[dict[str, Any]] = []
    props_spec: list[dict[str, Any]] = []
    lights_spec: list[dict[str, Any]] = []
    actor_positions: list[list[float]] = []
    needed_models: list[str] = []

    for obj in project.objects:
        pos = [float(v) for v in obj.position[:3]]
        ang = [float(v) for v in obj.angles[:3]]
        scl = float(getattr(obj, "scale", 1.0) or 1.0)
        obj_uid = int(getattr(obj, "uid", 0) or 0)
        if obj.is_light:
            ltype = str(getattr(obj, "light_type", "omni") or "omni").casefold()
            blender_kind = {
                "omni": "POINT",
                "spot": "SPOT",
                "directional": "SUN",
                "ortho": "SUN",
                "barn": "AREA",
            }.get(ltype, "POINT")
            outer_cone = float(getattr(obj, "outer_cone", 42.0) or 42.0)
            inner_cone = float(getattr(obj, "inner_cone", 0.0) or 0.0)
            softness = float(getattr(obj, "softness", 0.0) or 0.0)
            lights_spec.append({
                "uid": obj_uid,
                "name": getattr(obj, "name", "") or getattr(obj, "uid", "light"),
                "kind": blender_kind,
                "light_type": ltype,
                "position": pos,
                "pitch": ang[0],
                "yaw": ang[1],
                "roll": ang[2],
                "color": list(getattr(obj, "color", (1.0, 1.0, 1.0))[:3]),
                "energy": float(getattr(obj, "intensity", 100.0) or 100.0) * 100.0,
                "spot_angle_deg": outer_cone * 2.0,
                "inner_cone": inner_cone,
                "outer_cone": outer_cone,
                "softness": softness,
                "radius": float(getattr(obj, "radius", 512.0) or 512.0),
                "cast_shadows": bool(getattr(obj, "cast_shadows", True)),
                "volumetric_fog": bool(getattr(obj, "volumetric_fog", False)),
                "natural_falloff": bool(getattr(obj, "natural_falloff", False)),
                "luminaire_scale": float(getattr(obj, "luminaire_scale", 1.0) or 1.0),
                "visible": bool(getattr(obj, "visible", True)),
                "moves": _extract_object_moves(obj, timeline, opts.fps, is_light=True),
            })
            continue
        if getattr(obj, "is_plume", False) or getattr(obj, "is_fog_volume", False):
            continue
        actor_positions.append(pos)
        model = str(getattr(obj, "model", "") or "").strip()
        if model:
            needed_models.append(model)
        if obj.is_character:
            root_keys, bone_keys = _extract_bone_keyframes(obj, timeline, opts.fps)
            for rk in root_keys:
                actor_positions.append(rk["position"])
            heroes_spec.append({
                "uid": obj_uid,
                "name": getattr(obj, "name", "") or Path(model).stem or getattr(obj, "uid", "hero"),
                "model": model,
                "position": pos,
                "angles": ang,
                "scale": [scl, scl, scl],
                "visible": bool(getattr(obj, "visible", True)),
                "root_keyframes": root_keys,
                "bone_keyframes": bone_keys,
            })
        elif model:
            prop_moves = _extract_object_moves(obj, timeline, opts.fps, is_light=False)
            props_spec.append({
                "uid": obj_uid,
                "name": getattr(obj, "name", "") or Path(model).stem or getattr(obj, "uid", "prop"),
                "model": model,
                "position": pos,
                "angles": ang,
                "scale": [scl, scl, scl],
                "visible": bool(getattr(obj, "visible", True)),
                "attach_uid": int(getattr(obj, "attach_uid", 0) or 0),
                "attach_bone": str(getattr(obj, "attach_bone", "") or ""),
                "moves": prop_moves,
            })

    actor_positions = _decimate_actor_positions(actor_positions, cell_u=80.0)
    stage_fx_spec = _extract_stage_fx_cues(project, opts.fps)
    vse_spec = _build_vse_spec(project, cam_samples, cam_cuts, opts.fps)

    map_slug = opts.map_name or getattr(project, "stage_map", "") or getattr(project, "map_name", "") or "dl_midtown"
    map_slug = Path(map_slug).stem or "dl_midtown"

    script_path = Path(__file__).resolve().with_name("blender_scene_script.py")
    with tempfile.TemporaryDirectory(prefix="dolly-blender-") as tmp:
        tmp_dir = Path(tmp)
        env = MapEnvironment()
        ring1_gltf = ""
        ring2_gltf = ""
        world_dir = ""
        omitted_nodes = 0
        active_lights: list[dict[str, Any]] = []
        active_probes: list[dict[str, Any]] = []
        active_fog_volumes: list[dict[str, Any]] = []
        active_volumetric_lights: list[dict[str, Any]] = []
        active_glow_sprites: list[dict[str, Any]] = []

        slice_tmp_cm = None
        if opts.map_mode != "none" and game_path:
            exported = ensure_world_gltf(
                game_path, map_slug, opts.map_variant, progress=progress
            )
            env = exported.environment
            world_dir = str(exported.world_dir)
            if progress:
                progress(f"Slicing {map_slug} glTF by real mesh AABBs (3-ring frustum + shadow shell)...")
            slice_tmp_cm = tempfile.TemporaryDirectory(dir=exported.world_dir, prefix=".dolly-slice-")
            sliced = slice_world_gltf(
                exported,
                cam_samples,
                actor_positions,
                Path(slice_tmp_cm.name),
                width=opts.width,
                height=opts.height,
                map_mode=opts.map_mode,
                visible_margin_u=opts.visible_margin_u,
                shadow_margin_u=opts.shadow_margin_u,
                map_texture_max_size=opts.map_texture_max_size,
            )
            ring1_gltf = str(sliced.ring1_gltf) if sliced.ring1_gltf else ""
            ring2_gltf = str(sliced.ring2_gltf) if sliced.ring2_gltf else ""
            omitted_nodes = sliced.omitted_nodes
            active_lights = [asdict(l) for l in sliced.active_lights]
            active_probes = [asdict(p) for p in sliced.active_probes]
            active_fog_volumes = [asdict(fv) for fv in sliced.active_fog_volumes]
            active_volumetric_lights = [asdict(vl) for vl in sliced.active_volumetric_lights]
            active_glow_sprites = [asdict(gs) for gs in sliced.active_glow_sprites]

        if cancel_event is not None and cancel_event.is_set():
            raise InterruptedError("Blender export cancelled.")

        glb_map: dict[str, Path] = {}
        if needed_models and game_path:
            glb_map = extract_hero_and_prop_glbs(game_path, needed_models, progress=progress)

        for h in heroes_spec:
            p = glb_map.get(h["model"])
            h["glb_path"] = str(p) if p else ""
        for pr in props_spec:
            p = glb_map.get(pr["model"])
            pr["glb_path"] = str(p) if p else ""

        scene_bake_bin = ""
        if game_path and project.objects and scene_bake.resolve_vpk_path(game_path) is not None:
            bake_out = tmp_dir / "scene_bake.bin"
            start_s = 0.0
            end_s = (
                float(cam_samples[-1]["frame"]) / max(1.0, float(opts.fps))
                if cam_samples else 0.0
            )
            baked = scene_bake.bake_project(
                project,
                game_path=game_path,
                fps=float(opts.fps),
                start_s=start_s,
                end_s=end_s,
                out_path=bake_out,
                load_result=False,
            )
            if baked is not None and bake_out.is_file():
                scene_bake_bin = str(bake_out)

        manifest_path = tmp_dir / "scene_manifest.json"
        report_path = tmp_dir / "scene_report.json"
        manifest: dict[str, Any] = {
            "output_blend": str(dest),
            "report_path": str(report_path),
            "scene_bake_bin": scene_bake_bin,
            "render_engine": opts.render_engine,
            "map_slug": f"{map_slug}_{opts.map_variant}",
            "world_dir": world_dir,
            "ring1_gltf": ring1_gltf,
            "ring2_gltf": ring2_gltf,
            "occlusion_cull": bool(opts.map_mode == "strict_frustum"),
            "actor_positions_source": actor_positions,
            "lightmap_max_size": int(opts.lightmap_max_size),
            "map_texture_max_size": int(opts.map_texture_max_size),
            "environment": {
                "sun_direction_source": list(env.sun_direction_source),
                "sun_color": list(env.sun_color),
                "sun_brightness": float(env.sun_brightness),
                "sky_color": list(env.sky_color),
                "sky_intensity": float(env.sky_intensity),
                "sky_name": str(env.sky_name or ""),
                "skybox_exr": str(env.skybox_exr or ""),
                "sky_tint": list(env.sky_tint),
                "sky_yaw": float(env.sky_yaw),
                "sky_brightness_scale": float(env.sky_brightness_scale),
                "sky_exposure_bias": float(env.sky_exposure_bias),
                "lightmap_dc_exr": str(env.lightmap_dc_exr or ""),
                "lightmap_lum_png": str(env.lightmap_lum_png or ""),
                "fog_color": list(env.fog_color),
                "fog_start_u": float(env.fog_start_u),
                "fog_end_u": float(env.fog_end_u),
                "active_lights": active_lights,
                "active_probes": active_probes,
                "active_fog_volumes": active_fog_volumes,
                "active_volumetric_lights": active_volumetric_lights,
                "active_glow_sprites": active_glow_sprites,
            },
            "camera": {
                "fps": float(opts.fps),
                "width": int(opts.width),
                "height": int(opts.height),
                "samples": cam_samples,
                "cuts": cam_cuts,
                "initial_camera": (
                    next((c.name for c in project.cameras if c.id == project.camera_cuts[0].cam_id), "")
                    if project.camera_cuts and project.cameras else ""
                ),
            },
            "heroes": heroes_spec,
            "props": props_spec,
            "lights": lights_spec,
            "stage_fx": stage_fx_spec,
            "vse": vse_spec,
        }
        if opts.preview_render_path:
            manifest["preview_render_path"] = str(Path(opts.preview_render_path).resolve())
            manifest["preview_samples"] = int(opts.preview_samples)
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")

        if progress:
            progress(f"Assembling .blend in Blender {blender_ver[0]}.{blender_ver[1]}...")
        cmd = [
            str(blender_exe),
            "--background",
            "--factory-startup",
            "--python-exit-code", "1",
            "--python", str(script_path),
            "--",
            str(manifest_path),
        ]
        kwargs: dict[str, Any] = {
            "capture_output": True,
            "text": True,
            "encoding": "utf-8",
            "errors": "replace",
            "timeout": 900,
        }
        if os.name == "nt":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        try:
            res = subprocess.run(cmd, **kwargs)
        finally:
            if slice_tmp_cm is not None:
                slice_tmp_cm.cleanup()
        if res.returncode != 0 or not report_path.is_file() or not dest.is_file():
            tail = ((res.stderr or "") + "\n" + (res.stdout or ""))[-2500:].strip()
            raise RuntimeError(f"Blender scene assembly failed (exit {res.returncode}): {tail}")
        rep = json.loads(report_path.read_text(encoding="utf-8"))

    bv = tuple(int(v) for v in rep.get("blender_version", blender_ver)[:3])
    return BlenderExportResult(
        output_blend=dest,
        blender_version=bv,  # type: ignore[arg-type]
        render_engine=str(rep.get("render_engine", opts.render_engine)),
        heroes=int(rep.get("heroes", 0)),
        props=int(rep.get("props", 0)),
        lights=int(rep.get("lights", 0)),
        map_ring1_objects=int(rep.get("map_ring1_objects", 0)),
        map_ring2_shadow_shell_objects=int(rep.get("map_ring2_shadow_shell_objects", 0)),
        omitted_map_objects=omitted_nodes,
        copied_map_assets=int(rep.get("copied_map_assets", 0)),
        frame_start=int(rep.get("frame_start", 0)),
        frame_end=int(rep.get("frame_end", 0)),
        seconds=float(rep.get("seconds", 0.0)),
        parity_audit=dict(rep.get("parity_audit") or {}),
    )


def export_replay_to_blender(
    controller: Any,
    project: Project,
    destination: str | Path,
    *,
    game_path: str | Path,
    options: BlenderExportOptions | None = None,
    cancel_event: threading.Event | None = None,
    progress: Callable[[str], None] | None = None,
) -> BlenderExportResult:
    opts = options or BlenderExportOptions()
    if progress:
        progress("Capturing animated hero bone strips from live replay...")
    lifted_out = controller.lift_replay_span_to_stage(
        filter_mode=opts.replay_hero_filter,
        save=False,
        include_scene_entities=True,
        camera_source="camera_path" if project.keyframes else "live_f9",
        replay_keyframes=list(project.keyframes) if project.keyframes else None,
    )
    lifted_project = lifted_out[0] if isinstance(lifted_out, tuple) else lifted_out
    if project.keyframes:
        lifted_project.keyframes = deepcopy(list(project.keyframes))
    if project.cameras:
        lifted_project.cameras = deepcopy(list(project.cameras))
        lifted_project.active_camera_id = int(getattr(project, "active_camera_id", 0) or 0)
    if project.camera_cuts:
        lifted_project.camera_cuts = deepcopy(list(project.camera_cuts))
    if project.tracks:
        lifted_project.tracks = deepcopy(list(project.tracks))
    if project.speed_keys:
        lifted_project.speed_keys = deepcopy(list(project.speed_keys))
    if getattr(project, "cinema", None) is not None:
        lifted_project.cinema = deepcopy(project.cinema)
    if getattr(project, "anim_audio", None) is not None and not getattr(lifted_project, "anim_audio", None):
        lifted_project.anim_audio = deepcopy(project.anim_audio)
    if hasattr(project, "wave2_camera") and getattr(project, "wave2_camera", None) is not None:
        lifted_project.wave2_camera = deepcopy(getattr(project, "wave2_camera"))
    lifted_project.standard_aspect = getattr(project, "standard_aspect", lifted_project.standard_aspect)
    lifted_project.interpolation = getattr(project, "interpolation", lifted_project.interpolation)
    lifted_project.rotation_mode = getattr(project, "rotation_mode", lifted_project.rotation_mode)
    lifted_project.lens_interpolation = getattr(project, "lens_interpolation", lifted_project.lens_interpolation)
    return export_project_to_blender(
        lifted_project,
        destination,
        game_path=game_path,
        options=opts,
        cancel_event=cancel_event,
        progress=progress,
    )
