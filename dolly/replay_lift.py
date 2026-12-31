"""Animated Replay-to-Stage Bone Strip Lift (L4-08 + L2-02).

Consumes bounded ``.dlylift`` captures written by ``DollyNative.dll``
(zero new engine hooks, zero shared-memory ABI changes, zero ``.dem``
mutation), filters heroes (``Near camera | Selected | All``), decimates
root-motion Move tracks, and materializes a validated, editable Stage
:class:`dolly.path.Project` with ``anim_timeline`` Move + Pose strips via
:func:`dolly.replay_to_stage.attach_bone_strips_to_stage_project`.
"""
from __future__ import annotations

import json
import math
import os
from pathlib import Path
import time
from typing import Any, Iterable, Mapping, Sequence

from . import anim_timeline, replay_to_stage, rig_pose, stage_fx, vpk_models
from .path import Keyframe, Project, STANDARD_ASPECT

FORMAT_VERSION = 2
SUPPORTED_FORMAT_VERSIONS = (1, 2)
DEFAULT_SPAN_SECONDS = 3.0
MIN_SPAN_SECONDS = 0.5
MAX_SPAN_SECONDS = 300.0
DEFAULT_SAMPLE_HZ = 15
MIN_SAMPLE_HZ = 5
MAX_SAMPLE_HZ = 30
MAX_HEROES = 12
MAX_SCENE_ENTITIES = 32
DEFAULT_MAX_SCENE_ENTITIES = 24
DEFAULT_SCENE_RADIUS = 2800.0
MAX_SAMPLES = 9000
DEFAULT_NEAR_CAMERA_RADIUS = 2400.0
DEFAULT_POS_EPSILON = 1.5
DEFAULT_YAW_EPSILON = 1.5
TRACER_BURST_SECONDS = 0.15
DEFAULT_TRACER_PATH = "particles/weapon_fx/default_tracer.vpcf"

HERO_TRACER_PATHS: dict[str, str] = {
    "abrams": "particles/weapon_fx/atlas/atlas_tracer.vpcf",
    "atlas": "particles/weapon_fx/atlas/atlas_tracer.vpcf",
    "archer": "particles/weapon_fx/orion/orion_tracer.vpcf",
    "astro": "particles/weapon_fx/astro/astro_tracer.vpcf",
    "bebop": "particles/weapon_fx/bebop/bebop_tracer.vpcf",
    "chrono": "particles/weapon_fx/chrono/chrono_tracer.vpcf",
    "digger": "particles/weapon_fx/krill/krill_tracer.vpcf",
    "dynamo": "particles/weapon_fx/dynamo/dynamo_tracer.vpcf",
    "geist": "particles/weapon_fx/ghost/ghost_tracer.vpcf",
    "gigawatt": "particles/weapon_fx/gigawatt/gigawatt_tracer.vpcf",
    "haze": "particles/weapon_fx/haze/haze_tracer.vpcf",
    "hornet": "particles/weapon_fx/hornet/hornet_tracer.vpcf",
    "inferno": "particles/weapon_fx/inferno/inferno_tracer.vpcf",
    "ivy": "particles/weapon_fx/tengu/tengu_tracer.vpcf",
    "kelvin": "particles/weapon_fx/kelvin/kelvin_tracer.vpcf",
    "lash": "particles/weapon_fx/lash/lash_tracer.vpcf",
    "mcginnis": "particles/weapon_fx/forge/forge_tracer.vpcf",
    "mirage": "particles/weapon_fx/mirage/mirage_tracer.vpcf",
    "nano": "particles/weapon_fx/nano/nano_tracer.vpcf",
    "pocket": "particles/weapon_fx/synth/synth_tracer.vpcf",
    "shiv": "particles/weapon_fx/shiv/shiv_tracer.vpcf",
    "viper": "particles/weapon_fx/viper/viper_tracer.vpcf",
    "viscous": "particles/weapon_fx/viscous/viscous_tracer.vpcf",
    "warden": "particles/weapon_fx/warden/warden_tracer.vpcf",
    "wraith": "particles/weapon_fx/wraith/wraith_tracer.vpcf",
    "yamato": "particles/weapon_fx/yamato/yamato_tracer.vpcf",
}

HERO_FILTERS = ("near_camera", "selected", "all")
HERO_FILTER_LABELS = {
    "near_camera": "Near camera",
    "selected": "Selected",
    "all": "All",
}
HERO_FILTER_TO_ID = {
    "near_camera": 0,
    "selected": 1,
    "all": 2,
}
HERO_FILTER_FROM_ID = {v: k for k, v in HERO_FILTER_TO_ID.items()}

CAMERA_SOURCES = ("live_f9", "campath")
CAMERA_SOURCE_TO_ID = {
    "live_f9": 0,
    "campath": 1,
}
CAMERA_SOURCE_FROM_ID = {v: k for k, v in CAMERA_SOURCE_TO_ID.items()}


def normalize_camera_source(source: object) -> str:
    if isinstance(source, int) and not isinstance(source, bool):
        return CAMERA_SOURCE_FROM_ID.get(source, "live_f9")
    text = str(source or "").strip().casefold().replace(" ", "_")
    if text in CAMERA_SOURCE_TO_ID:
        return text
    if text in ("path", "camera_path", "replay_path", "replay_campath"):
        return "campath"
    return "live_f9"


def default_cache_dir() -> Path:
    base = os.environ.get("LOCALAPPDATA") or str(Path.home())
    return Path(base) / "DeadlockDolly" / "cache" / "replay_lift"


def normalize_filter_mode(mode: object) -> str:
    if isinstance(mode, int) and not isinstance(mode, bool):
        return HERO_FILTER_FROM_ID.get(mode, "near_camera")
    text = str(mode or "").strip().casefold().replace(" ", "_")
    if text in HERO_FILTER_TO_ID:
        return text
    if text in ("near", "camera", "in_frame"):
        return "near_camera"
    return "near_camera"


def resolve_lift_span(
    current_tick: int,
    tick_rate: float = 64.0,
    *,
    loop_in: int | None = None,
    loop_out: int | None = None,
    default_seconds: float = DEFAULT_SPAN_SECONDS,
) -> tuple[int, int, str]:
    rate = float(tick_rate) if (isinstance(tick_rate, (int, float)) and tick_rate > 1.0) else 64.0
    min_ticks = max(8, int(round(MIN_SPAN_SECONDS * rate)))
    max_ticks = max(min_ticks, int(round(MAX_SPAN_SECONDS * rate)))
    cur = max(0, int(current_tick or 0))

    if loop_in is not None and loop_out is not None:
        in_t = max(0, int(loop_in))
        out_t = max(0, int(loop_out))
        if out_t - in_t >= min_ticks:
            if out_t - in_t > max_ticks:
                out_t = in_t + max_ticks
            return in_t, out_t, "loop"

    span_s = max(MIN_SPAN_SECONDS, min(MAX_SPAN_SECONDS, float(default_seconds or DEFAULT_SPAN_SECONDS)))
    span_ticks = max(min_ticks, int(round(span_s * rate)))
    half = span_ticks // 2
    start = max(0, cur - half)
    end = start + span_ticks
    return start, end, "default"


def write_lift_request(
    *,
    request_id: int | None = None,
    start_tick: int,
    end_tick: int,
    sample_hz: int = DEFAULT_SAMPLE_HZ,
    max_heroes: int = MAX_HEROES,
    max_samples: int = 180,
    filter_mode: str | int = "near_camera",
    selected_handle: int = 0,
    include_scene_entities: bool = True,
    include_ragdolls: bool = True,
    max_scene_entities: int | None = DEFAULT_MAX_SCENE_ENTITIES,
    scene_radius: float | None = DEFAULT_SCENE_RADIUS,
    output_path: str | Path | None = None,
    cache_dir: str | Path | None = None,
    offsets: Mapping[str, int] | None = None,
    target_pid: int | None = None,
) -> tuple[int, Path, Path]:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    root.mkdir(parents=True, exist_ok=True)
    req_id = int(request_id) if request_id else int(time.time() * 1000)
    out_file = Path(output_path) if output_path is not None else (root / f"capture_{req_id}.dlylift")
    norm_filter = normalize_filter_mode(filter_mode)
    hz = max(MIN_SAMPLE_HZ, min(MAX_SAMPLE_HZ, int(sample_hz)))
    heroes_cap = max(1, min(MAX_HEROES, int(max_heroes)))
    samples_cap = max(1, min(MAX_SAMPLES, int(max_samples)))
    scene_cap = max(
        0,
        min(
            MAX_SCENE_ENTITIES,
            int(DEFAULT_MAX_SCENE_ENTITIES if max_scene_entities is None else max_scene_entities),
        ),
    )
    radius_u = max(
        256.0,
        min(8000.0, float(DEFAULT_SCENE_RADIUS if scene_radius is None else scene_radius)),
    )

    lines = [
        f"id={req_id}",
        f"start_tick={max(0, int(start_tick))}",
        f"end_tick={max(0, int(end_tick))}",
        f"sample_hz={hz}",
        f"max_heroes={heroes_cap}",
        f"max_samples={samples_cap}",
        f"filter_mode={HERO_FILTER_TO_ID[norm_filter]}",
        f"selected_handle={max(0, int(selected_handle or 0))}",
        f"include_scene_entities={1 if include_scene_entities else 0}",
        f"include_ragdolls={1 if include_ragdolls else 0}",
        f"max_scene_entities={scene_cap}",
        f"scene_radius={radius_u:.1f}",
        f"output_path={out_file}",
    ]
    if offsets:
        order = (
            "scene_node", "owner", "player_origin", "player_angles",
            "eye_offset", "eye_angles", "scene_child", "scene_sibling",
        )
        if all(k in offsets for k in order):
            lines.append("offsets=" + ",".join(str(int(offsets[k])) for k in order))
    if target_pid is not None and not isinstance(target_pid, bool) and int(target_pid) > 0:
        lines.append(f"target_pid={int(target_pid)}")
    req_path = root / "request.txt"
    tmp_path = root / "request.txt.tmp"
    tmp_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    os.replace(tmp_path, req_path)
    return req_id, req_path, out_file


def load_lift_file(path: str | Path) -> dict[str, Any]:
    """Load and lightly validate a ``.dlylift`` JSON artifact (v1 or v2)."""
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError("Invalid .dlylift payload: expected JSON object")
    if int(data.get("version", 0) or 0) not in SUPPORTED_FORMAT_VERSIONS:
        raise ValueError(f"Unsupported .dlylift version: {data.get('version')!r}")
    return data


def validate_lift_oracle(payload: Mapping[str, Any], *, min_samples: int = 31) -> dict[str, Any]:
    """Evaluate L4-08 raw-bone readback oracle criteria on a ``.dlylift`` payload."""
    heroes = payload.get("heroes") if isinstance(payload.get("heroes"), list) else []
    passing_heroes: list[dict[str, Any]] = []
    max_samples_seen = 0
    max_bone_motion = 0.0
    max_root_motion = 0.0
    for hero in heroes:
        if not isinstance(hero, Mapping):
            continue
        rv = hero.get("raw_validation") if isinstance(hero.get("raw_validation"), Mapping) else {}
        total = int(rv.get("total_samples", hero.get("sample_count", 0)) or 0)
        finite = int(rv.get("finite_samples", 0) or 0)
        unit_q = int(rv.get("unit_quat_samples", 0) or 0)
        motion = int(rv.get("non_zero_motion_samples", 0) or 0)
        b_mot = float(rv.get("max_bone_motion_u", 0.0) or 0.0)
        r_mot = float(rv.get("max_root_motion_u", 0.0) or 0.0)
        max_samples_seen = max(max_samples_seen, total)
        max_bone_motion = max(max_bone_motion, b_mot)
        max_root_motion = max(max_root_motion, r_mot)
        if total >= min_samples and finite == total and unit_q == total and motion > 0:
            passing_heroes.append({
                "handle": int(hero.get("handle", 0) or 0),
                "model_path": str(hero.get("model_path") or ""),
                "samples": total,
                "motion_samples": motion,
                "max_bone_motion_u": b_mot,
                "max_root_motion_u": r_mot,
            })
    return {
        "ok": bool(passing_heroes),
        "hero_count": len(heroes),
        "passing_hero_count": len(passing_heroes),
        "passing_heroes": passing_heroes,
        "max_samples_seen": max_samples_seen,
        "max_bone_motion_u": max_bone_motion,
        "max_root_motion_u": max_root_motion,
        "error": str(payload.get("error") or ""),
    }


def _angle_diff_deg(a: float, b: float) -> float:
    return abs(((a - b + 180.0) % 360.0) - 180.0)


def _lerp_angle_deg(a: float, b: float, t: float) -> float:
    delta = ((b - a + 180.0) % 360.0) - 180.0
    return a + delta * t


def rdp_decimate_move_samples(
    samples: Sequence[Mapping[str, Any]],
    *,
    pos_epsilon: float = DEFAULT_POS_EPSILON,
    yaw_epsilon: float = DEFAULT_YAW_EPSILON,
) -> list[int]:
    n = len(samples)
    if n <= 2:
        return list(range(n))

    def _time(idx: int) -> float:
        return float(samples[idx].get("time_s", 0.0) or 0.0)

    def _pos(idx: int) -> tuple[float, float, float]:
        p = samples[idx].get("origin") or (0.0, 0.0, 0.0)
        return (float(p[0]), float(p[1]), float(p[2]))

    def _ang(idx: int) -> tuple[float, float, float]:
        a = samples[idx].get("angles") or (0.0, 0.0, 0.0)
        return (float(a[0]), float(a[1]), float(a[2]))

    has_ragdoll = any(bool(s.get("is_ragdoll")) for s in samples)

    keep = {0, n - 1}
    stack = [(0, n - 1)]
    while stack:
        lo, hi = stack.pop()
        if hi - lo <= 1:
            continue
        t0, t1 = _time(lo), _time(hi)
        dt = max(1e-6, t1 - t0)
        p0, p1 = _pos(lo), _pos(hi)
        a0, a1 = _ang(lo), _ang(hi)
        best_idx = -1
        best_score = 0.0
        for idx in range(lo + 1, hi):
            frac = max(0.0, min(1.0, (_time(idx) - t0) / dt))
            ix = p0[0] + (p1[0] - p0[0]) * frac
            iy = p0[1] + (p1[1] - p0[1]) * frac
            iz = p0[2] + (p1[2] - p0[2]) * frac
            px, py, pz = _pos(idx)
            pos_err = math.sqrt((px - ix) ** 2 + (py - iy) ** 2 + (pz - iz) ** 2)
            ai = _ang(idx)
            ang_err = _angle_diff_deg(ai[1], _lerp_angle_deg(a0[1], a1[1], frac))
            if has_ragdoll or bool(samples[idx].get("is_ragdoll")):
                ang_err = max(
                    ang_err,
                    _angle_diff_deg(ai[0], _lerp_angle_deg(a0[0], a1[0], frac)),
                    _angle_diff_deg(ai[2], _lerp_angle_deg(a0[2], a1[2], frac)),
                )
            score = max(
                pos_err / max(1e-3, pos_epsilon),
                ang_err / max(1e-3, yaw_epsilon),
            )
            if score > best_score:
                best_score = score
                best_idx = idx
        if best_idx > 0 and best_score > 1.0:
            keep.add(best_idx)
            stack.append((lo, best_idx))
            stack.append((best_idx, hi))
    return sorted(keep)


def _dist3(a: Sequence[float], b: Sequence[float]) -> float:
    return math.sqrt(
        (float(a[0]) - float(b[0])) ** 2
        + (float(a[1]) - float(b[1])) ** 2
        + (float(a[2]) - float(b[2])) ** 2
    )


def filter_lifted_heroes(
    heroes: Sequence[Mapping[str, Any]],
    camera_pos: Sequence[float],
    *,
    filter_mode: str | int = "near_camera",
    selected_handle: int = 0,
    max_heroes: int = MAX_HEROES,
    near_radius: float = DEFAULT_NEAR_CAMERA_RADIUS,
) -> list[Mapping[str, Any]]:
    valid = [
        h for h in heroes
        if isinstance(h, Mapping) and isinstance(h.get("samples"), list) and h["samples"]
    ]
    if not valid:
        return []
    mode = normalize_filter_mode(filter_mode)
    if mode == "selected" and selected_handle:
        matched = [h for h in valid if int(h.get("handle", 0) or 0) == int(selected_handle)]
        if matched:
            return matched[:1]

    ranked = sorted(
        valid,
        key=lambda h: _dist3(h["samples"][0].get("origin") or (0.0, 0.0, 0.0), camera_pos),
    )
    if mode == "selected":
        return ranked[:1]
    if mode == "near_camera":
        in_range = [
            h for h in ranked
            if _dist3(h["samples"][0].get("origin") or (0.0, 0.0, 0.0), camera_pos) <= near_radius
        ]
        chosen = in_range if in_range else ranked[:4]
        return chosen[:max(1, int(max_heroes))]
    return ranked[:max(1, int(max_heroes))]


def filter_lifted_scene_entities(
    entities: Sequence[Mapping[str, Any]],
    ref_positions: Sequence[Sequence[float]],
    *,
    max_entities: int = DEFAULT_MAX_SCENE_ENTITIES,
    near_radius: float = DEFAULT_SCENE_RADIUS,
) -> list[Mapping[str, Any]]:
    if max_entities <= 0:
        return []
    valid = [
        e for e in entities
        if isinstance(e, Mapping) and isinstance(e.get("samples"), list) and e["samples"]
    ]
    if not valid:
        return []
    refs = [tuple(float(v) for v in p[:3]) for p in ref_positions if isinstance(p, (list, tuple)) and len(p) >= 3]
    ranked: list[tuple[int, float, Mapping[str, Any]]] = []
    for ent in valid:
        prio = max(1, min(5, int(ent.get("priority", 3) or 3)))
        org = ent["samples"][0].get("origin") or (0.0, 0.0, 0.0)
        if refs:
            dist = min(_dist3(org, r) for r in refs)
            allowed = max(near_radius, 4800.0) if prio == 1 else (near_radius if prio == 2 else min(near_radius, 1800.0))
            if dist > allowed:
                continue
        else:
            dist = 0.0
        ranked.append((prio, dist, ent))
    ranked.sort(key=lambda item: (item[0], item[1]))
    return [item[2] for item in ranked[:max_entities]]


def _pose_differs(a: Mapping[str, Sequence[float]], b: Mapping[str, Sequence[float]],
                  eps_deg: float = 1.5) -> bool:
    if set(a.keys()) != set(b.keys()):
        return True
    for k, va in a.items():
        vb = b[k]
        if any(abs(float(va[i]) - float(vb[i])) > eps_deg for i in range(3)):
            return True
    return False


def _select_top_bones(raw_bones: Mapping[str, Sequence[float]], limit: int) -> dict[str, list[float]]:
    if limit <= 0 or not raw_bones:
        return {}
    if len(raw_bones) <= limit:
        return {k: [float(v[0]), float(v[1]), float(v[2])] for k, v in raw_bones.items()}
    ranked = sorted(
        raw_bones.items(),
        key=lambda kv: abs(float(kv[1][0])) + abs(float(kv[1][1])) + abs(float(kv[1][2])),
        reverse=True,
    )
    return {k: [float(v[0]), float(v[1]), float(v[2])] for k, v in ranked[:limit]}


def _uniform_sample_indices(count: int, max_keys: int) -> set[int]:
    if count <= 0 or max_keys <= 0:
        return set()
    if count <= max_keys:
        return set(range(count))
    if max_keys == 1:
        return {0}
    step = (count - 1) / float(max_keys - 1)
    return {min(count - 1, int(round(i * step))) for i in range(max_keys)}


def rdp_decimate_camera_samples(
    samples: Sequence[Mapping[str, Any]],
    *,
    pos_epsilon: float = 2.0,
    angle_epsilon: float = 0.75,
    fov_epsilon: float = 0.5,
    max_keys: int = 96,
) -> list[int]:
    n = len(samples)
    if n <= 2:
        return list(range(n))

    pts: list[tuple[float, float, float, float, float, float, float, float]] = []
    for s in samples:
        t = float(s.get("time_s", 0.0) or 0.0)
        p = s.get("position") or (0.0, 0.0, 0.0)
        a = s.get("angles") or (0.0, 0.0, 0.0)
        fov = float(s.get("fov", replay_to_stage.DEFAULT_CAMERA_FOV) or replay_to_stage.DEFAULT_CAMERA_FOV)
        pts.append((
            t,
            float(p[0]), float(p[1]), float(p[2]),
            float(a[0]), float(a[1]), float(a[2]),
            fov,
        ))

    def _ang_diff(a: float, b: float) -> float:
        d = (b - a + 180.0) % 360.0 - 180.0
        return abs(d)

    def _lerp_ang(a: float, b: float, u: float) -> float:
        d = (b - a + 180.0) % 360.0 - 180.0
        return a + d * u

    keep: set[int] = {0, n - 1}
    stack: list[tuple[int, int]] = [(0, n - 1)]
    while stack:
        lo, hi = stack.pop()
        if hi <= lo + 1:
            continue
        p0 = pts[lo]
        p1 = pts[hi]
        dt = p1[0] - p0[0]
        worst_idx = -1
        worst_score = 1.0
        for i in range(lo + 1, hi):
            pi = pts[i]
            u = ((pi[0] - p0[0]) / dt) if dt > 1e-6 else ((i - lo) / float(hi - lo))
            ex = pi[1] - (p0[1] + (p1[1] - p0[1]) * u)
            ey = pi[2] - (p0[2] + (p1[2] - p0[2]) * u)
            ez = pi[3] - (p0[3] + (p1[3] - p0[3]) * u)
            pos_err = math.sqrt(ex * ex + ey * ey + ez * ez) / max(0.1, pos_epsilon)
            ang_err = max(
                _ang_diff(pi[4], _lerp_ang(p0[4], p1[4], u)),
                _ang_diff(pi[5], _lerp_ang(p0[5], p1[5], u)),
                _ang_diff(pi[6], _lerp_ang(p0[6], p1[6], u)),
            ) / max(0.05, angle_epsilon)
            fov_err = abs(pi[7] - (p0[7] + (p1[7] - p0[7]) * u)) / max(0.05, fov_epsilon)
            score = max(pos_err, ang_err, fov_err)
            if score > worst_score:
                worst_score = score
                worst_idx = i
        if worst_idx >= 0:
            keep.add(worst_idx)
            stack.append((lo, worst_idx))
            stack.append((worst_idx, hi))

    ordered = sorted(keep)
    if len(ordered) > max_keys:
        subset = _uniform_sample_indices(len(ordered), max_keys)
        ordered = [ordered[i] for i in sorted(subset)]
    return ordered


def _apply_lifted_camera_track(
    project: Project,
    *,
    camera_source: str,
    camera_samples: Sequence[Mapping[str, Any]],
    replay_keyframes: Sequence[Keyframe] | None,
    t0: float,
    span_s: float,
) -> None:
    if camera_source == "campath" and replay_keyframes and len(replay_keyframes) >= 2:
        src = sorted(replay_keyframes, key=lambda k: float(k.time))
        # Preserve 1:1 real-second camera timing instead of squeezing the entire
        # Replay path into u * span_s. When keys overlap the lifted [t0, t0+span_s]
        # window in absolute replay seconds, slice to that window and offset by t0;
        # otherwise keep exact 1:1 real-second spacing starting at 0.0.
        t1 = t0 + max(0.0, span_s)
        in_window = [k for k in src if (t0 - 1e-2) <= float(k.time) <= (t1 + 1e-2)]
        if len(in_window) >= 2:
            chosen = in_window
            origin = t0
        else:
            chosen = src
            origin = float(src[0].time)
        lifted: list[Keyframe] = []
        for k in chosen:
            t_out = round(max(0.0, float(k.time) - origin), 4)
            if lifted and t_out <= lifted[-1].time + 1e-4:
                continue
            lifted.append(
                Keyframe(
                    time=t_out,
                    x=float(k.x),
                    y=float(k.y),
                    z=float(k.z),
                    pitch=float(k.pitch),
                    yaw=float(k.yaw),
                    roll=float(k.roll),
                    fov=float(k.fov),
                    aspect_ratio=float(getattr(k, "aspect_ratio", STANDARD_ASPECT) or STANDARD_ASPECT),
                    source="free",
                    ease=getattr(k, "ease", None),
                    ease_bezier=getattr(k, "ease_bezier", None),
                )
            )
        if len(lifted) >= 2:
            project.keyframes = lifted
            if isinstance(project.replay_moment, dict):
                project.replay_moment["camera_source"] = "campath"
            return

    valid_samples: list[Mapping[str, Any]] = []
    for s in camera_samples:
        if not isinstance(s, Mapping):
            continue
        pos = s.get("position")
        ang = s.get("angles")
        if (isinstance(pos, (list, tuple)) and len(pos) >= 3
                and isinstance(ang, (list, tuple)) and len(ang) >= 3
                and all(math.isfinite(float(v)) for v in (*pos[:3], *ang[:3]))):
            valid_samples.append(s)
    if len(valid_samples) < 2:
        return

    indices = rdp_decimate_camera_samples(valid_samples)
    cam_t0 = min(t0, float(valid_samples[0].get("time_s", t0) or t0))
    lifted = []
    for idx in indices:
        s = valid_samples[idx]
        rel_t = round(max(0.0, min(span_s, float(s.get("time_s", cam_t0) or cam_t0) - cam_t0)), 4)
        if lifted and rel_t <= lifted[-1].time + 1e-4:
            if idx == indices[-1]:
                rel_t = round(max(span_s, lifted[-1].time + 0.01), 4)
            else:
                continue
        pos = s["position"]
        ang = s["angles"]
        fov = float(s.get("fov", replay_to_stage.DEFAULT_CAMERA_FOV) or replay_to_stage.DEFAULT_CAMERA_FOV)
        fov = max(1.0, min(179.0, fov)) if math.isfinite(fov) else replay_to_stage.DEFAULT_CAMERA_FOV
        lifted.append(
            Keyframe(
                time=rel_t,
                x=float(pos[0]),
                y=float(pos[1]),
                z=float(pos[2]),
                pitch=float(ang[0]),
                yaw=float(ang[1]),
                roll=float(ang[2]),
                fov=fov,
                aspect_ratio=STANDARD_ASPECT,
                source="free",
            )
        )
    if len(lifted) >= 2:
        project.keyframes = lifted
        if isinstance(project.replay_moment, dict):
            project.replay_moment["camera_source"] = "live_f9"


def _map_replay_attachment_to_anchor(
    attachment_name: str,
    attach_type: int,
    is_character: bool,
) -> str:
    if not is_character:
        return "origin"
    name = str(attachment_name or "").strip().casefold()
    if any(tok in name for tok in ("muzzle_l", "muzzle_left", "left_muzzle")):
        return "muzzle_l"
    if any(tok in name for tok in ("muzzle_r", "muzzle_right", "right_muzzle")):
        return "muzzle_r"
    if any(tok in name for tok in ("muzzle", "weapon", "barrel", "gun")):
        return "muzzle"
    if any(tok in name for tok in ("hand_l", "left_hand", "l_hand")):
        return "hand_l"
    if any(tok in name for tok in ("hand_r", "right_hand", "r_hand")):
        return "hand_r"
    if any(tok in name for tok in ("head", "eye", "face", "mouth")):
        return "head"
    if any(tok in name for tok in ("chest", "spine", "torso", "hitloc", "body")):
        return "chest"
    if any(tok in name for tok in ("pelvis", "hip", "waist")):
        return "pelvis"
    # Source 2 PATTACH_POINT / PATTACH_POINT_FOLLOW (4/5) without explicit name -> chest.
    if attach_type in (4, 5):
        return "chest"
    return "origin"


def _forward_from_qangles(angles: Sequence[float]) -> tuple[float, float, float]:
    pitch_rad = math.radians(float(angles[0]))
    yaw_rad = math.radians(float(angles[1]))
    cp = math.cos(pitch_rad)
    sp = math.sin(pitch_rad)
    cy = math.cos(yaw_rad)
    sy = math.sin(yaw_rad)
    return (cp * cy, cp * sy, -sp)


def _resolve_tracer_vpcf_path(
    explicit_path: str,
    shooter_model_path: str,
    catalog_set: set[str] | None = None,
) -> str:
    def _clean(raw: str) -> str | None:
        if not isinstance(raw, str):
            return None
        p = raw.strip().replace("\\", "/").casefold()
        if p.endswith(".vpcf_c"):
            p = p[:-2]
        return p if stage_fx.valid_path(p) else None

    explicit = _clean(explicit_path)
    if explicit is not None:
        return explicit

    candidates: list[str] = []
    if shooter_model_path:
        code = vpk_models.hero_codename(shooter_model_path).casefold()
        if code in HERO_TRACER_PATHS:
            candidates.append(HERO_TRACER_PATHS[code])
        if catalog_set and code:
            for item in sorted(catalog_set):
                if f"/{code}/" in item and "tracer" in item:
                    candidates.append(item)
                    break
    candidates.append(DEFAULT_TRACER_PATH)

    for cand in candidates:
        valid = _clean(cand)
        if valid is None:
            continue
        if catalog_set is None or valid in catalog_set:
            return valid
    return DEFAULT_TRACER_PATH


def _rdp_decimate_cp_points(
    points: Sequence[tuple[float, list[float]]],
    *,
    pos_epsilon: float = 6.0,
    max_keys: int = 12,
) -> list[dict[str, Any]]:
    n = len(points)
    if n == 0 or max_keys <= 0:
        return []
    if n == 1:
        return [{"t": round(points[0][0], 4) + 0.0, "value": list(points[0][1])}]

    keep: set[int] = {0, n - 1}
    stack: list[tuple[int, int]] = [(0, n - 1)]
    while stack:
        lo, hi = stack.pop()
        if hi <= lo + 1:
            continue
        t0, p0 = points[lo]
        t1, p1 = points[hi]
        dt = max(1e-6, t1 - t0)
        best_idx = -1
        best_err = pos_epsilon
        for idx in range(lo + 1, hi):
            ti, pi = points[idx]
            u = max(0.0, min(1.0, (ti - t0) / dt))
            ex = pi[0] - (p0[0] + (p1[0] - p0[0]) * u)
            ey = pi[1] - (p0[1] + (p1[1] - p0[1]) * u)
            ez = pi[2] - (p0[2] + (p1[2] - p0[2]) * u)
            err = math.sqrt(ex * ex + ey * ey + ez * ez)
            if err > best_err:
                best_err = err
                best_idx = idx
        if best_idx > 0:
            keep.add(best_idx)
            stack.append((lo, best_idx))
            stack.append((best_idx, hi))

    ordered = sorted(keep)
    if len(ordered) > max_keys:
        sub = _uniform_sample_indices(len(ordered), max_keys)
        ordered = [ordered[i] for i in sorted(sub)]

    out: list[dict[str, Any]] = []
    for idx in ordered:
        t_val = round(max(stage_fx.CP_TIME_RANGE[0], min(stage_fx.CP_TIME_RANGE[1], points[idx][0])), 4) + 0.0
        if out and t_val <= out[-1]["t"] + stage_fx.CP_KEY_SAME_TIME * 2.0:
            continue
        vec = [
            round(max(-stage_fx.CP_VALUE_LIMIT, min(stage_fx.CP_VALUE_LIMIT, float(v))), 4) + 0.0
            for v in points[idx][1][:3]
        ]
        out.append({"t": t_val, "value": vec})
    return out


def build_lifted_fx_cues(
    fx_span: Mapping[str, Any],
    *,
    start_tick: int,
    span_s: float,
    tick_rate: float = 64.0,
    handle_to_actor: Mapping[int, Mapping[str, Any]] | None = None,
    ref_positions: Sequence[Sequence[float]] = (),
    hidden_paths: Iterable[str | int] | None = None,
    catalog_paths: Iterable[str] | None = None,
    max_cues: int = stage_fx.MAX_FX_CUES,
) -> tuple[list[dict[str, Any]], int, int]:
    """Convert replay ``lift_fx_span`` particles (145) and tracers (450) into
    validated Stage FX cues (up to ``MAX_FX_CUES = 96``) with pinned anchors
    and RDP-decimated ``DLYFX002`` CP0..CP3 tracks.

    Returns ``(cues, particle_cue_count, tracer_cue_count)``.
    """
    if not isinstance(fx_span, Mapping) or max_cues <= 0:
        return [], 0, 0
    rate = float(fx_span.get("tick_rate") or tick_rate or 64.0)
    if not math.isfinite(rate) or rate <= 1.0:
        rate = 64.0
    span_len = max(stage_fx.DURATION_RANGE[0], min(stage_fx.START_RANGE[1], float(span_s)))
    actors = handle_to_actor or {}

    hidden_strs: set[str] = set()
    hidden_hashes: set[int] = set()
    for item in hidden_paths or ():
        if isinstance(item, int) and not isinstance(item, bool):
            hidden_hashes.add(item)
        elif isinstance(item, str) and item.strip():
            norm = item.strip().replace("\\", "/").casefold()
            if norm.endswith(".vpcf_c"):
                norm = norm[:-2]
            hidden_strs.add(norm)

    catalog_set: set[str] | None = None
    if catalog_paths is not None:
        catalog_set = set()
        for p in catalog_paths:
            if isinstance(p, str) and p.strip():
                norm = p.strip().replace("\\", "/").casefold()
                if norm.endswith(".vpcf_c"):
                    norm = norm[:-2]
                catalog_set.add(norm)

    def _lookup_actor(handle: int) -> Mapping[str, Any] | None:
        if not handle or handle in (0xFFFFFF, 0xFFFFFFFF):
            return None
        if handle in actors:
            return actors[handle]
        ent_idx15 = handle & 0x7FFF
        if ent_idx15 and ent_idx15 in actors:
            return actors[ent_idx15]
        # Networked Source 2 CEntityHandle (UM_ParticleManager 145 / GE_FireBullets 450)
        # packs a 14-bit entity index (0x3FFF) + serial << 14; odd serials set bit 14.
        ent_idx14 = handle & 0x3FFF
        if ent_idx14 and ent_idx14 in actors:
            return actors[ent_idx14]
        return None

    def _is_hidden(path: str, name_hash: int = 0) -> bool:
        if name_hash and name_hash in hidden_hashes:
            return True
        return path.casefold() in hidden_strs

    def _min_ref_dist(pos: Sequence[float]) -> float:
        if not ref_positions:
            return 0.0
        return min(_dist3(pos, r) for r in ref_positions)

    raw_particles = fx_span.get("particles") if isinstance(fx_span.get("particles"), list) else []
    raw_tracers = fx_span.get("tracers") if isinstance(fx_span.get("tracers"), list) else []

    particle_candidates: list[tuple[int, float, float, dict[str, Any], dict[int, list[tuple[float, list[float]]]]]] = []
    for p in raw_particles:
        if not isinstance(p, Mapping):
            continue
        raw_path = str(p.get("path") or "").strip().replace("\\", "/")
        if raw_path.casefold().endswith(".vpcf_c"):
            raw_path = raw_path[:-2]
        if not stage_fx.valid_path(raw_path):
            continue
        name_hash = int(p.get("name_hash", 0) or 0)
        if _is_hidden(raw_path, name_hash):
            continue

        p_start_tick = int(p.get("start_tick", start_tick) or start_tick)
        p_end_tick = int(p.get("end_tick", p_start_tick + 32) or (p_start_tick + 32))
        cue_start_s = max(0.0, min(span_len, (p_start_tick - start_tick) / rate))
        raw_dur_s = max(0.15, (p_end_tick - max(p_start_tick, start_tick)) / rate)
        cue_dur_s = max(
            stage_fx.DURATION_RANGE[0],
            min(stage_fx.DURATION_RANGE[1], min(raw_dur_s, max(0.25, span_len - cue_start_s + 0.5))),
        )

        ent_handle = int(p.get("entity_handle", 0) or 0)
        actor = _lookup_actor(ent_handle)

        cp_grouped: dict[int, list[tuple[float, list[float]]]] = {}
        for sample in p.get("cp_samples") or ():
            if not isinstance(sample, Mapping):
                continue
            cp = int(sample.get("cp", -1))
            pos = sample.get("pos")
            if not (0 <= cp < stage_fx.CP_COUNT) or not isinstance(pos, (list, tuple)) or len(pos) < 3:
                continue
            vals = [float(pos[0]), float(pos[1]), float(pos[2])]
            if not all(math.isfinite(v) and abs(v) <= stage_fx.POSITION_LIMIT for v in vals):
                continue
            s_tick = int(sample.get("tick", p_start_tick) or p_start_tick)
            local_t = max(0.0, min(cue_dur_s, ((s_tick - start_tick) / rate) - cue_start_s))
            cp_grouped.setdefault(cp, []).append((local_t, vals))

        if actor is not None:
            uid = int(actor["uid"])
            is_char = bool(actor.get("is_character", True))
            anchor = _map_replay_attachment_to_anchor(
                str(p.get("attachment_name") or ""),
                int(p.get("attach_type", 0) or 0),
                is_char,
            )
            raw_off = p.get("offset")
            if isinstance(raw_off, (list, tuple)) and len(raw_off) >= 3 and all(
                math.isfinite(float(v)) for v in raw_off[:3]
            ):
                position = [
                    round(max(-stage_fx.OFFSET_LIMIT, min(stage_fx.OFFSET_LIMIT, float(v))), 4) + 0.0
                    for v in raw_off[:3]
                ]
            else:
                position = [0.0, 0.0, 0.0]
            priority = 0 if actor.get("is_hero", False) else 1
            dist = 0.0
            # Attached cues already drive CP0 via actor anchor; keep CP1..CP3 tracks.
            cp_for_tracks = {cp: pts for cp, pts in cp_grouped.items() if cp >= 1}
        else:
            cp0_pts = cp_grouped.get(0) or []
            if not cp0_pts:
                continue
            uid = 0
            anchor = "origin"
            position = [round(v, 4) + 0.0 for v in cp0_pts[0][1]]
            low_p = raw_path.casefold()
            is_combat_or_ability = any(
                pref in low_p
                for pref in ("particles/abilities/", "particles/weapon_fx/", "particles/impact_fx/",
                             "particles/heroes/", "particles/items/")
            )
            priority = 2 if is_combat_or_ability else 3
            dist = _min_ref_dist(position)
            cp_for_tracks = {}
            if len(cp0_pts) >= 2:
                cp_for_tracks[0] = cp0_pts
            for cp, pts in cp_grouped.items():
                if cp >= 1:
                    cp_for_tracks[cp] = pts

        base_cue = {
            "path": raw_path,
            "start_s": round(cue_start_s, 4) + 0.0,
            "duration_s": round(cue_dur_s, 4) + 0.0,
            "uid": uid,
            "anchor": anchor,
            "position": position,
            "angles": [0.0, 0.0, 0.0],
            "scale": 1.0,
            "cp1_radius": 0.0,
        }
        particle_candidates.append((priority, dist, cue_start_s, base_cue, cp_for_tracks))

    particle_candidates.sort(key=lambda item: (item[0], item[1], item[2]))

    tracer_candidates: list[tuple[int, float, float, dict[str, Any], list[float]]] = []
    for tr in raw_tracers:
        if not isinstance(tr, Mapping):
            continue
        org = tr.get("origin")
        ang = tr.get("angles")
        if (not isinstance(org, (list, tuple)) or len(org) < 3
                or not isinstance(ang, (list, tuple)) or len(ang) < 3):
            continue
        origin = [float(org[0]), float(org[1]), float(org[2])]
        angles = [float(ang[0]), float(ang[1]), float(ang[2])]
        if not all(math.isfinite(v) for v in (*origin, *angles)):
            continue
        if any(abs(v) > stage_fx.POSITION_LIMIT for v in origin):
            continue

        shooter_handle = int(tr.get("shooter_entity", 0) or 0)
        actor = _lookup_actor(shooter_handle)
        shooter_model = str(actor.get("model_path") or "") if actor else ""
        tracer_hash = int(tr.get("tracer_hash", 0) or 0)
        tracer_path = _resolve_tracer_vpcf_path(
            str(tr.get("tracer_path") or ""), shooter_model, catalog_set
        )
        if _is_hidden(tracer_path, tracer_hash):
            continue

        t_tick = int(tr.get("tick", start_tick) or start_tick)
        cue_start_s = max(0.0, min(span_len, (t_tick - start_tick) / rate))
        raw_range = float(tr.get("max_range", 1800.0) or 1800.0)
        if not math.isfinite(raw_range) or raw_range <= 0.0:
            raw_range = 1800.0
        clamped_range = max(600.0, min(3500.0, raw_range))
        fx_dir = _forward_from_qangles(angles)
        cp1_end = [
            round(max(-stage_fx.CP_VALUE_LIMIT, min(stage_fx.CP_VALUE_LIMIT, origin[i] + fx_dir[i] * clamped_range)), 4) + 0.0
            for i in range(3)
        ]

        if actor is not None:
            uid = int(actor["uid"])
            is_char = bool(actor.get("is_character", True))
            muzzle_num = int(tr.get("muzzle_number", 0) or 0)
            if not is_char:
                anchor = "origin"
            elif muzzle_num == 1:
                anchor = "muzzle_l"
            elif muzzle_num == 2:
                anchor = "muzzle_r"
            else:
                anchor = "muzzle"
            position = [0.0, 0.0, 0.0]
            cue_angles = [0.0, 0.0, 0.0]
            priority = 0 if actor.get("is_hero", False) else 1
            dist = 0.0
        else:
            uid = 0
            anchor = "origin"
            position = [round(v, 4) + 0.0 for v in origin]
            cue_angles = [round(max(-stage_fx.ANGLE_LIMIT, min(stage_fx.ANGLE_LIMIT, v)), 4) + 0.0 for v in angles]
            priority = 2
            dist = _min_ref_dist(origin)

        base_cue = {
            "path": tracer_path,
            "start_s": round(cue_start_s, 4) + 0.0,
            "duration_s": TRACER_BURST_SECONDS,
            "uid": uid,
            "anchor": anchor,
            "position": position,
            "angles": cue_angles,
            "scale": 1.0,
            "cp1_radius": 0.0,
        }
        tracer_candidates.append((priority, dist, cue_start_s, base_cue, cp1_end))

    tracer_candidates.sort(key=lambda item: (item[0], item[1], item[2]))

    limit = min(stage_fx.MAX_FX_CUES, int(max_cues))
    if particle_candidates and tracer_candidates:
        # Reserve up to 1/3 of the cue budget for tracers when particles would otherwise crowd them out.
        tracer_reserve = min(len(tracer_candidates), max(1, limit // 3))
        particle_limit = min(len(particle_candidates), limit - tracer_reserve)
        tracer_limit = min(len(tracer_candidates), limit - particle_limit)
    elif particle_candidates:
        particle_limit = min(len(particle_candidates), limit)
        tracer_limit = 0
    else:
        particle_limit = 0
        tracer_limit = min(len(tracer_candidates), limit)

    chosen_particles = particle_candidates[:particle_limit]
    chosen_tracers = tracer_candidates[:tracer_limit]

    # Allocate DLYFX002 CP tracks/keys cleanly within MAX_CP_TRACKS=128, MAX_CP_KEYS=512.
    tracks_used = 0
    keys_used = 0
    cues: list[dict[str, Any]] = []
    next_cue_id = 1

    # Reserve 1 track + 1 key per tracer first so tracers always get their CP1 ballistic endpoint.
    tracer_cp_reserve_tracks = min(len(chosen_tracers), stage_fx.MAX_CP_TRACKS)
    tracer_cp_reserve_keys = min(len(chosen_tracers), stage_fx.MAX_CP_KEYS)
    particle_track_budget = max(0, stage_fx.MAX_CP_TRACKS - tracer_cp_reserve_tracks)
    particle_key_budget = max(0, stage_fx.MAX_CP_KEYS - tracer_cp_reserve_keys)

    total_particle_cp_tracks = sum(len(item[4]) for item in chosen_particles)
    per_track_key_cap = max(
        2,
        min(12, particle_key_budget // max(1, min(total_particle_cp_tracks, max(1, particle_track_budget)))),
    )

    particle_count = 0
    for _prio, _dist, _st, base_cue, cp_map in chosen_particles:
        cue = dict(base_cue)
        cue["id"] = next_cue_id
        next_cue_id += 1
        cp_tracks: dict[str, dict[str, Any]] = {}
        for cp_idx in sorted(cp_map):
            if tracks_used >= particle_track_budget or keys_used + 1 > particle_key_budget:
                break
            pts = sorted(cp_map[cp_idx], key=lambda item: item[0])
            avail_keys = min(per_track_key_cap, particle_key_budget - keys_used)
            dec = _rdp_decimate_cp_points(pts, pos_epsilon=6.0, max_keys=avail_keys)
            if not dec:
                continue
            cp_tracks[str(cp_idx)] = {
                "interp": "linear",
                "target_uid": 0,
                "target_anchor": "origin",
                "keys": dec,
            }
            tracks_used += 1
            keys_used += len(dec)
        if cp_tracks:
            cue["cp_tracks"] = cp_tracks
        cues.append(cue)
        particle_count += 1

    tracer_count = 0
    for _prio, _dist, _st, base_cue, cp1_end in chosen_tracers:
        cue = dict(base_cue)
        cue["id"] = next_cue_id
        next_cue_id += 1
        if tracks_used < stage_fx.MAX_CP_TRACKS and keys_used + 1 <= stage_fx.MAX_CP_KEYS:
            cue["cp_tracks"] = {
                "1": {
                    "interp": "linear",
                    "target_uid": 0,
                    "target_anchor": "origin",
                    "keys": [{"t": 0.0, "value": cp1_end}],
                }
            }
            tracks_used += 1
            keys_used += 1
        cues.append(cue)
        tracer_count += 1

    return stage_fx.validate(cues), particle_count, tracer_count


def build_stage_project_from_lift(
    payload: Mapping[str, Any],
    *,
    name: str = "",
    filter_mode: str | int | None = None,
    selected_handle: int = 0,
    stage_map: str | None = None,
    allow_custom: bool = False,
    pos_epsilon: float = DEFAULT_POS_EPSILON,
    yaw_epsilon: float = DEFAULT_YAW_EPSILON,
    camera_source: str | int = "live_f9",
    replay_keyframes: Sequence[Keyframe] | None = None,
    include_scene_entities: bool = True,
    include_ragdolls: bool = True,
    max_scene_entities: int = DEFAULT_MAX_SCENE_ENTITIES,
    scene_radius: float = DEFAULT_SCENE_RADIUS,
    fx_span: Mapping[str, Any] | None = None,
    include_fx: bool = True,
    fx_hidden_paths: Iterable[str | int] | None = None,
    fx_catalog_paths: Iterable[str] | None = None,
) -> Project:
    """Convert a ``.dlylift`` capture into an editable Stage :class:`Project`."""
    cam = payload.get("camera") if isinstance(payload.get("camera"), Mapping) else {}
    cam_pos = tuple(float(v) for v in (cam.get("position") or (0.0, 0.0, 0.0))[:3])
    cam_ang = tuple(float(v) for v in (cam.get("angles") or (0.0, 0.0, 0.0))[:3])
    cam_fov = float(cam.get("fov", replay_to_stage.DEFAULT_CAMERA_FOV) or replay_to_stage.DEFAULT_CAMERA_FOV)

    raw_heroes = payload.get("heroes") if isinstance(payload.get("heroes"), list) else []
    mode = filter_mode if filter_mode is not None else payload.get("filter_mode", "near_camera")
    kept = filter_lifted_heroes(
        raw_heroes,
        cam_pos,
        filter_mode=mode,
        selected_handle=selected_handle,
    )
    if not kept:
        raise ValueError("No animated hero tracks available in replay lift capture")

    kept_scene: list[Mapping[str, Any]] = []
    eff_max_scene = (
        DEFAULT_MAX_SCENE_ENTITIES
        if max_scene_entities is None
        else int(max_scene_entities)
    )
    eff_scene_radius = (
        DEFAULT_SCENE_RADIUS
        if scene_radius is None
        else float(scene_radius)
    )
    if include_scene_entities and eff_max_scene > 0:
        raw_scene = payload.get("scene_entities") if isinstance(payload.get("scene_entities"), list) else []
        if not include_ragdolls:
            raw_scene = [
                e for e in raw_scene
                if not (isinstance(e, Mapping) and str(e.get("kind") or "").casefold() == "ragdoll")
            ]
        if raw_scene:
            ref_pts = [cam_pos] + [
                tuple(float(v) for v in (h["samples"][0].get("origin") or (0.0, 0.0, 0.0))[:3])
                for h in kept
            ]
            room = max(0, replay_to_stage.MAX_OBJECTS - len(kept))
            kept_scene = filter_lifted_scene_entities(
                raw_scene,
                ref_pts,
                max_entities=min(eff_max_scene, room),
                near_radius=eff_scene_radius,
            )

    t0 = min(float(h["samples"][0].get("time_s", 0.0) or 0.0) for h in kept)
    t_end = max(float(h["samples"][-1].get("time_s", t0) or t0) for h in kept)
    span_s = max(anim_timeline.DURATION_MIN, min(anim_timeline.DURATION_MAX, max(0.5, t_end - t0)))

    hero_n = len(kept)
    rigged_scene_n = sum(
        1 for e in kept_scene
        if any(isinstance(s.get("pose_bones"), Mapping) and s["pose_bones"] for s in e["samples"])
    )
    total_pose_actors = hero_n + rigged_scene_n
    max_pose_per_hero = max(2, min(32, anim_timeline.MAX_POSE_KEYS // max(1, total_pose_actors)))
    max_pose_per_npc = max(2, min(16, max_pose_per_hero))
    moving_scene_flags: list[bool] = []
    for ent in kept_scene:
        esamps = ent["samples"]
        if len(esamps) < 2:
            moving_scene_flags.append(False)
            continue
        p0 = esamps[0].get("origin") or (0.0, 0.0, 0.0)
        y0 = float((esamps[0].get("angles") or (0.0, 0.0, 0.0))[1])
        moved = any(
            _dist3(s.get("origin") or p0, p0) > pos_epsilon
            or _angle_diff_deg(float((s.get("angles") or (0.0, y0, 0.0))[1]), y0) > yaw_epsilon
            for s in esamps[1:]
        )
        moving_scene_flags.append(moved)
    total_move_actors = hero_n + sum(1 for m in moving_scene_flags if m)
    max_move_per_actor = max(2, anim_timeline.MAX_MOVE_KEYS // max(1, total_move_actors))
    planned_pose_keys = (
        sum(min(len(h["samples"]), max_pose_per_hero) for h in kept)
        + sum(
            min(len(e["samples"]), max_pose_per_npc)
            for e in kept_scene
            if any(isinstance(s.get("pose_bones"), Mapping) and s["pose_bones"] for s in e["samples"])
        )
    )
    bones_per_key = max(
        8,
        min(
            rig_pose.MAX_BONES_PER_OBJECT,
            (anim_timeline.MAX_POSE_ROWS // max(1, planned_pose_keys)) - 1,
        ),
    )

    init_bones_per_actor = max(
        8,
        min(rig_pose.MAX_BONES_PER_OBJECT, (rig_pose.MAX_WIRE_ROWS // max(1, total_pose_actors)) - 1),
    )

    frozen_heroes: list[replay_to_stage.FrozenHeroSnapshot] = []
    frozen_scene_entities: list[replay_to_stage.FrozenSceneEntitySnapshot] = []
    strips: list[replay_to_stage.HeroBoneStrip] = []
    sample_hz = float(payload.get("sample_hz", DEFAULT_SAMPLE_HZ) or DEFAULT_SAMPLE_HZ)
    start_tick = int(payload.get("start_tick", 0) or 0)
    end_tick = int(payload.get("end_tick", 0) or 0)

    for slot_idx, hero in enumerate(kept):
        samples = hero["samples"]
        first = samples[0]
        model_path = str(hero.get("model_path") or "")
        origin0 = tuple(float(v) for v in (first.get("origin") or (0.0, 0.0, 0.0))[:3])
        angles0 = tuple(float(v) for v in (first.get("angles") or (0.0, 0.0, 0.0))[:3])
        pose0 = first.get("pose_bones") if isinstance(first.get("pose_bones"), Mapping) else {}
        init_bones = _select_top_bones(pose0, init_bones_per_actor)
        init_pose = {"preset": "bind", "bones": init_bones} if init_bones else {}

        first_is_ragdoll = bool(first.get("is_ragdoll"))
        frozen_heroes.append(
            replay_to_stage.FrozenHeroSnapshot(
                slot=slot_idx,
                hero_id=0,
                hero_name="",
                model_path=model_path,
                position=origin0,
                angles=angles0 if first_is_ragdoll else (0.0, angles0[1], 0.0),
                alive=True,
                pose_patch=init_pose,
                preserve_pitch_roll=first_is_ragdoll,
            )
        )

        rdp_indices = rdp_decimate_move_samples(
            samples, pos_epsilon=pos_epsilon, yaw_epsilon=yaw_epsilon
        )
        rag_transitions = [
            i
            for i in range(1, len(samples))
            if bool(samples[i].get("is_ragdoll")) and not bool(samples[i - 1].get("is_ragdoll"))
        ]
        rdp_indices = sorted(set(rdp_indices).union(rag_transitions))
        if len(rdp_indices) > max_move_per_actor:
            forced = set(rag_transitions)
            if rdp_indices:
                forced.add(rdp_indices[0])
                forced.add(rdp_indices[-1])
            if len(forced) >= max_move_per_actor:
                move_keep = set(sorted(forced)[:max_move_per_actor])
            else:
                remaining = [i for i in rdp_indices if i not in forced]
                keep_pos = _uniform_sample_indices(len(remaining), max_move_per_actor - len(forced))
                move_keep = forced | {remaining[i] for i in keep_pos}
        else:
            move_keep = set(rdp_indices)
        pose_keep = _uniform_sample_indices(len(samples), max_pose_per_hero)

        strip_samples: list[replay_to_stage.BoneStripSample] = []
        last_pose: Mapping[str, Any] | None = None
        for idx, s in enumerate(samples):
            rel_t = max(0.0, float(s.get("time_s", t0) or t0) - t0)
            is_rag = bool(s.get("is_ragdoll"))
            want_move = idx in move_keep
            raw_bones = s.get("pose_bones") if isinstance(s.get("pose_bones"), Mapping) else {}
            want_pose = bool(raw_bones) and (idx in pose_keep) and (
                last_pose is None or idx == len(samples) - 1 or _pose_differs(raw_bones, last_pose)
            )
            if not want_move and not want_pose:
                continue
            pos = tuple(float(v) for v in (s.get("origin") or origin0)[:3]) if want_move else None
            ang_raw = s.get("angles") or angles0
            if want_move:
                ang = (
                    (float(ang_raw[0]), float(ang_raw[1]), float(ang_raw[2]))
                    if is_rag
                    else (0.0, float(ang_raw[1]), 0.0)
                )
            else:
                ang = None
            pose_patch: dict[str, Any] = {}
            if want_pose:
                bones_capped = _select_top_bones(raw_bones, bones_per_key)
                pose_patch = {"preset": "bind", "bones": bones_capped}
                last_pose = bones_capped
            strip_samples.append(
                replay_to_stage.BoneStripSample(
                    time_s=rel_t,
                    pose_patch=pose_patch,
                    root_position=pos,
                    root_angles=ang,
                    easing="linear",
                )
            )

        strips.append(
            replay_to_stage.HeroBoneStrip(
                slot=slot_idx,
                source_start_tick=int(samples[0].get("tick", start_tick) or start_tick),
                source_end_tick=int(samples[-1].get("tick", end_tick) or end_tick),
                sample_rate_hz=sample_hz,
                samples=tuple(strip_samples),
            )
        )

    for eslot, (ent, is_moving) in enumerate(zip(kept_scene, moving_scene_flags)):
        esamps = ent["samples"]
        first = esamps[0]
        model_path = str(ent.get("model_path") or "")
        designer_name = str(ent.get("designer_name") or "")
        kind = str(ent.get("kind") or "prop")
        priority = int(ent.get("priority", 3) or 3)
        origin0 = tuple(float(v) for v in (first.get("origin") or (0.0, 0.0, 0.0))[:3])
        angles0 = tuple(float(v) for v in (first.get("angles") or (0.0, 0.0, 0.0))[:3])
        pose0 = first.get("pose_bones") if isinstance(first.get("pose_bones"), Mapping) else {}
        init_bones = _select_top_bones(pose0, init_bones_per_actor)
        init_pose = {"preset": "bind", "bones": init_bones} if init_bones else None

        frozen_scene_entities.append(
            replay_to_stage.FrozenSceneEntitySnapshot(
                entity_slot=eslot,
                kind=kind,
                designer_name=designer_name,
                model_path=model_path,
                position=origin0,
                angles=angles0,
                scale=1.0,
                priority=priority,
                pose_patch=init_pose,
            )
        )

        has_any_pose = any(isinstance(s.get("pose_bones"), Mapping) and s["pose_bones"] for s in esamps)
        if not is_moving and not has_any_pose:
            continue

        move_keep_e: set[int] = set()
        if is_moving:
            rdp_e = rdp_decimate_move_samples(esamps, pos_epsilon=pos_epsilon, yaw_epsilon=yaw_epsilon)
            if len(rdp_e) > max_move_per_actor:
                kp = _uniform_sample_indices(len(rdp_e), max_move_per_actor)
                move_keep_e = {rdp_e[i] for i in kp}
            else:
                move_keep_e = set(rdp_e)
        pose_keep_e = _uniform_sample_indices(len(esamps), max_pose_per_npc) if has_any_pose else set()

        ent_samples: list[replay_to_stage.BoneStripSample] = []
        last_pose_e: Mapping[str, Any] | None = None
        for idx, s in enumerate(esamps):
            rel_t = max(0.0, float(s.get("time_s", t0) or t0) - t0)
            want_move = idx in move_keep_e
            raw_bones = s.get("pose_bones") if isinstance(s.get("pose_bones"), Mapping) else {}
            want_pose = bool(raw_bones) and (idx in pose_keep_e) and (
                last_pose_e is None or idx == len(esamps) - 1 or _pose_differs(raw_bones, last_pose_e)
            )
            if not want_move and not want_pose:
                continue
            pos = tuple(float(v) for v in (s.get("origin") or origin0)[:3]) if want_move else None
            ang_raw = s.get("angles") or angles0
            ang = (float(ang_raw[0]), float(ang_raw[1]), float(ang_raw[2])) if want_move else None
            pose_patch = {}
            if want_pose:
                bones_capped = _select_top_bones(raw_bones, bones_per_key)
                pose_patch = {"preset": "bind", "bones": bones_capped}
                last_pose_e = bones_capped
            ent_samples.append(
                replay_to_stage.BoneStripSample(
                    time_s=rel_t,
                    pose_patch=pose_patch,
                    root_position=pos,
                    root_angles=ang,
                    easing="linear",
                )
            )
        if ent_samples:
            strips.append(
                replay_to_stage.HeroBoneStrip(
                    entity_slot=eslot,
                    source_start_tick=int(esamps[0].get("tick", start_tick) or start_tick),
                    source_end_tick=int(esamps[-1].get("tick", end_tick) or end_tick),
                    sample_rate_hz=sample_hz,
                    samples=tuple(ent_samples),
                )
            )

    demo_name = str(payload.get("demo_name") or "")
    tick_rate = float(payload.get("tick_rate", 64.0) or 64.0)
    snapshot = replay_to_stage.ReplayMomentSnapshot(
        demo_path=demo_name,
        tick=start_tick,
        tick_rate=tick_rate,
        map_name=stage_map or "dl_midtown",
        match_time_s=t0,
        camera_position=cam_pos,
        camera_angles=cam_ang,
        camera_fov=cam_fov,
        heroes=tuple(frozen_heroes),
        scene_entities=tuple(frozen_scene_entities),
    )
    proj_name = name.strip() or (
        f"Lifted Span {Path(demo_name).stem or 'Replay'} t{start_tick}-{end_tick}"
    )
    base_project = replay_to_stage.build_stage_project_from_moment(
        snapshot,
        project_name=proj_name,
        stage_map=stage_map,
        hold_duration_s=span_s,
        allow_custom=allow_custom,
    )
    project = replay_to_stage.attach_bone_strips_to_stage_project(
        base_project,
        strips,
        source_start_tick=start_tick,
        source_end_tick=end_tick,
    )
    cam_src = normalize_camera_source(camera_source)
    raw_cam_samples = payload.get("camera_samples") if isinstance(payload.get("camera_samples"), list) else []
    _apply_lifted_camera_track(
        project,
        camera_source=cam_src,
        camera_samples=raw_cam_samples,
        replay_keyframes=replay_keyframes,
        t0=t0,
        span_s=span_s,
    )

    # C4-2: 1:1 Stock .vpcf Replay Particles (145) + Bullet Tracers (450).
    fx_cue_count = 0
    tracer_cue_count = 0
    if include_fx and fx_span is not None:
        obj_by_uid = {obj.uid: obj for obj in project.objects if obj.uid}
        handle_to_actor: dict[int, dict[str, Any]] = {}
        meta = project.replay_moment or {}
        slot_to_hero_uid = {
            int(row["slot"]): int(row["uid"])
            for row in (meta.get("heroes") or ())
            if isinstance(row, Mapping) and "slot" in row and "uid" in row
        }
        for slot_idx, hero in enumerate(kept):
            uid = slot_to_hero_uid.get(slot_idx)
            if not uid or uid not in obj_by_uid:
                continue
            obj = obj_by_uid[uid]
            actor_info = {
                "uid": uid,
                "model_path": obj.model,
                "is_character": bool(obj.is_character),
                "is_hero": True,
            }
            for raw_h in (hero.get("handle"), hero.get("entity_index")):
                h_int = int(raw_h or 0)
                if h_int > 0:
                    handle_to_actor[h_int] = actor_info
                    idx15 = h_int & 0x7FFF
                    if idx15 > 0:
                        handle_to_actor[idx15] = actor_info
                    idx14 = h_int & 0x3FFF
                    if idx14 > 0 and idx15 < 0x4000:
                        handle_to_actor[idx14] = actor_info

        eslot_to_uid = {
            int(row["entity_slot"]): int(row["uid"])
            for row in (meta.get("scene_entities") or ())
            if isinstance(row, Mapping) and "entity_slot" in row and "uid" in row
        }
        for eslot, ent in enumerate(kept_scene):
            uid = eslot_to_uid.get(eslot)
            if not uid or uid not in obj_by_uid:
                continue
            obj = obj_by_uid[uid]
            actor_info = {
                "uid": uid,
                "model_path": obj.model,
                "is_character": bool(obj.is_character),
                "is_hero": False,
            }
            for raw_h in (ent.get("handle"), ent.get("entity_index")):
                h_int = int(raw_h or 0)
                if h_int > 0:
                    handle_to_actor.setdefault(h_int, actor_info)
                    idx15 = h_int & 0x7FFF
                    if idx15 > 0:
                        handle_to_actor.setdefault(idx15, actor_info)
                    idx14 = h_int & 0x3FFF
                    if idx14 > 0 and idx15 < 0x4000:
                        handle_to_actor.setdefault(idx14, actor_info)

        fx_ref_pts = [cam_pos] + [
            tuple(float(v) for v in (h["samples"][0].get("origin") or (0.0, 0.0, 0.0))[:3])
            for h in kept
        ]
        lifted_cues, fx_cue_count, tracer_cue_count = build_lifted_fx_cues(
            fx_span,
            start_tick=start_tick,
            span_s=span_s,
            tick_rate=tick_rate,
            handle_to_actor=handle_to_actor,
            ref_positions=fx_ref_pts,
            hidden_paths=fx_hidden_paths,
            catalog_paths=fx_catalog_paths,
        )
        if lifted_cues:
            project.anim_timeline = anim_timeline.set_fx(
                project.anim_timeline or anim_timeline.validate({}),
                lifted_cues,
            )

    if isinstance(project.replay_moment, dict):
        hero_ragdoll_count = sum(
            1 for h in kept
            if any(bool(s.get("is_ragdoll")) for s in h.get("samples") or ())
        )
        scene_ragdoll_count = sum(
            1 for e in kept_scene
            if str(e.get("kind") or "").casefold() == "ragdoll"
        )
        project.replay_moment["lift_summary"] = {
            "heroes": len(project.replay_moment.get("heroes") or ()),
            "ragdolls": hero_ragdoll_count + scene_ragdoll_count,
            "scene_entities": len(project.replay_moment.get("scene_entities") or ()),
            "fx_cues": fx_cue_count,
            "tracer_cues": tracer_cue_count,
        }
        project.replay_moment = replay_to_stage.validate_replay_moment_metadata(
            project.replay_moment
        )
    project.validate()
    return project


__all__ = [
    "CAMERA_SOURCES",
    "CAMERA_SOURCE_FROM_ID",
    "CAMERA_SOURCE_TO_ID",
    "DEFAULT_MAX_SCENE_ENTITIES",
    "DEFAULT_NEAR_CAMERA_RADIUS",
    "DEFAULT_POS_EPSILON",
    "DEFAULT_SAMPLE_HZ",
    "DEFAULT_SCENE_RADIUS",
    "DEFAULT_SPAN_SECONDS",
    "DEFAULT_TRACER_PATH",
    "DEFAULT_YAW_EPSILON",
    "FORMAT_VERSION",
    "HERO_FILTERS",
    "HERO_FILTER_FROM_ID",
    "HERO_FILTER_LABELS",
    "HERO_FILTER_TO_ID",
    "HERO_TRACER_PATHS",
    "MAX_HEROES",
    "MAX_SAMPLES",
    "MAX_SAMPLE_HZ",
    "MAX_SCENE_ENTITIES",
    "MAX_SPAN_SECONDS",
    "MIN_SAMPLE_HZ",
    "MIN_SPAN_SECONDS",
    "SUPPORTED_FORMAT_VERSIONS",
    "TRACER_BURST_SECONDS",
    "build_lifted_fx_cues",
    "build_stage_project_from_lift",
    "default_cache_dir",
    "filter_lifted_heroes",
    "filter_lifted_scene_entities",
    "load_lift_file",
    "normalize_camera_source",
    "normalize_filter_mode",
    "rdp_decimate_camera_samples",
    "rdp_decimate_move_samples",
    "resolve_lift_span",
    "validate_lift_oracle",
    "write_lift_request",
]
