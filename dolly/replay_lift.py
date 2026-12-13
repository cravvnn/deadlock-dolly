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
from typing import Any, Mapping, Sequence

from . import anim_timeline, replay_to_stage, rig_pose
from .path import Keyframe, Project, STANDARD_ASPECT

FORMAT_VERSION = 1
DEFAULT_SPAN_SECONDS = 3.0
MIN_SPAN_SECONDS = 0.5
MAX_SPAN_SECONDS = 10.0
DEFAULT_SAMPLE_HZ = 15
MIN_SAMPLE_HZ = 5
MAX_SAMPLE_HZ = 30
MAX_HEROES = 12
MAX_SAMPLES = 300
DEFAULT_NEAR_CAMERA_RADIUS = 2400.0
DEFAULT_POS_EPSILON = 1.5
DEFAULT_YAW_EPSILON = 1.5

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
    """Return ``%LOCALAPPDATA%/DeadlockDolly/cache/replay_lift``."""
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
    """Resolve ``(start_tick, end_tick, source)`` from Replay In/Out or default window.

    Uses the Replay In/Out loop region when both bounds are set and valid
    (clamped to :data:`MAX_SPAN_SECONDS`), otherwise builds a centered
    ``default_seconds`` window around ``current_tick``.
    """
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
    output_path: str | Path | None = None,
    cache_dir: str | Path | None = None,
    offsets: Mapping[str, int] | None = None,
) -> tuple[int, Path, Path]:
    """Atomically write ``request.txt`` for ``DollyNative.dll`` to execute.

    Returns ``(request_id, request_path, output_path)``.
    """
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    root.mkdir(parents=True, exist_ok=True)
    req_id = int(request_id) if request_id else int(time.time() * 1000)
    out_file = Path(output_path) if output_path is not None else (root / f"capture_{req_id}.dlylift")
    norm_filter = normalize_filter_mode(filter_mode)
    hz = max(MIN_SAMPLE_HZ, min(MAX_SAMPLE_HZ, int(sample_hz)))
    heroes_cap = max(1, min(MAX_HEROES, int(max_heroes)))
    samples_cap = max(1, min(MAX_SAMPLES, int(max_samples)))

    lines = [
        f"id={req_id}",
        f"start_tick={max(0, int(start_tick))}",
        f"end_tick={max(0, int(end_tick))}",
        f"sample_hz={hz}",
        f"max_heroes={heroes_cap}",
        f"max_samples={samples_cap}",
        f"filter_mode={HERO_FILTER_TO_ID[norm_filter]}",
        f"selected_handle={max(0, int(selected_handle or 0))}",
        f"output_path={out_file}",
    ]
    if offsets:
        order = (
            "scene_node", "owner", "player_origin", "player_angles",
            "eye_offset", "eye_angles", "scene_child", "scene_sibling",
        )
        if all(k in offsets for k in order):
            lines.append("offsets=" + ",".join(str(int(offsets[k])) for k in order))
    req_path = root / "request.txt"
    tmp_path = root / "request.txt.tmp"
    tmp_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    os.replace(tmp_path, req_path)
    return req_id, req_path, out_file


def load_lift_file(path: str | Path) -> dict[str, Any]:
    """Load and lightly validate a ``.dlylift`` JSON artifact."""
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError("Invalid .dlylift payload: expected JSON object")
    if int(data.get("version", 0) or 0) != FORMAT_VERSION:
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
    """Return sorted indices of Move keyframes retained by RDP decimation."""
    n = len(samples)
    if n <= 2:
        return list(range(n))

    def _time(idx: int) -> float:
        return float(samples[idx].get("time_s", 0.0) or 0.0)

    def _pos(idx: int) -> tuple[float, float, float]:
        p = samples[idx].get("origin") or (0.0, 0.0, 0.0)
        return (float(p[0]), float(p[1]), float(p[2]))

    def _yaw(idx: int) -> float:
        a = samples[idx].get("angles") or (0.0, 0.0, 0.0)
        return float(a[1])

    keep = {0, n - 1}
    stack = [(0, n - 1)]
    while stack:
        lo, hi = stack.pop()
        if hi - lo <= 1:
            continue
        t0, t1 = _time(lo), _time(hi)
        dt = max(1e-6, t1 - t0)
        p0, p1 = _pos(lo), _pos(hi)
        y0, y1 = _yaw(lo), _yaw(hi)
        best_idx = -1
        best_score = 0.0
        for idx in range(lo + 1, hi):
            frac = max(0.0, min(1.0, (_time(idx) - t0) / dt))
            ix = p0[0] + (p1[0] - p0[0]) * frac
            iy = p0[1] + (p1[1] - p0[1]) * frac
            iz = p0[2] + (p1[2] - p0[2]) * frac
            px, py, pz = _pos(idx)
            pos_err = math.sqrt((px - ix) ** 2 + (py - iy) ** 2 + (pz - iz) ** 2)
            yaw_err = _angle_diff_deg(_yaw(idx), _lerp_angle_deg(y0, y1, frac))
            score = max(
                pos_err / max(1e-3, pos_epsilon),
                yaw_err / max(1e-3, yaw_epsilon),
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
    """Filter captured heroes by ``Near camera | Selected | All``."""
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
    """RDP-decimate moving camera samples (position + angles + FOV) to key indices."""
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
    """Populate Stage camera keyframes from either the Replay campath or live F9 samples."""
    if camera_source == "campath" and replay_keyframes and len(replay_keyframes) >= 2:
        src = sorted(replay_keyframes, key=lambda k: float(k.time))
        src_t0 = float(src[0].time)
        src_span = max(1e-4, float(src[-1].time) - src_t0)
        lifted: list[Keyframe] = []
        for idx, k in enumerate(src):
            u = (float(k.time) - src_t0) / src_span
            t_out = round(max(0.0, min(span_s, u * span_s)), 4)
            if lifted and t_out <= lifted[-1].time + 1e-4:
                if idx == len(src) - 1:
                    t_out = round(max(span_s, lifted[-1].time + 0.01), 4)
                else:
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


def build_stage_project_from_lift(
    payload: Mapping[str, Any],
    *,
    name: str = "",
    filter_mode: str | int | None = None,
    selected_handle: int = 0,
    stage_map: str | None = None,
    pos_epsilon: float = DEFAULT_POS_EPSILON,
    yaw_epsilon: float = DEFAULT_YAW_EPSILON,
    camera_source: str | int = "live_f9",
    replay_keyframes: Sequence[Keyframe] | None = None,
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

    # Compute global start time t0 across kept heroes.
    t0 = min(float(h["samples"][0].get("time_s", 0.0) or 0.0) for h in kept)
    t_end = max(float(h["samples"][-1].get("time_s", t0) or t0) for h in kept)
    span_s = max(anim_timeline.DURATION_MIN, min(anim_timeline.DURATION_MAX, max(0.5, t_end - t0)))

    # Budget pose keys, move keys, and bones-per-key strictly within anim_timeline limits.
    hero_n = len(kept)
    max_pose_per_hero = max(2, min(32, anim_timeline.MAX_POSE_KEYS // hero_n))
    max_move_per_hero = max(2, anim_timeline.MAX_MOVE_KEYS // hero_n)
    planned_pose_keys = sum(min(len(h["samples"]), max_pose_per_hero) for h in kept)
    bones_per_key = max(
        8,
        min(
            rig_pose.MAX_BONES_PER_OBJECT,
            (anim_timeline.MAX_POSE_ROWS // max(1, planned_pose_keys)) - 1,
        ),
    )

    init_bones_per_hero = max(
        8,
        min(rig_pose.MAX_BONES_PER_OBJECT, (rig_pose.MAX_WIRE_ROWS // hero_n) - 1),
    )

    frozen_heroes: list[replay_to_stage.FrozenHeroSnapshot] = []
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
        init_bones = _select_top_bones(pose0, init_bones_per_hero)
        init_pose = {"preset": "bind", "bones": init_bones} if init_bones else {}

        frozen_heroes.append(
            replay_to_stage.FrozenHeroSnapshot(
                slot=slot_idx,
                hero_id=0,
                hero_name="",
                model_path=model_path,
                position=origin0,
                angles=(0.0, angles0[1], 0.0),
                alive=True,
                pose_patch=init_pose,
            )
        )

        rdp_indices = rdp_decimate_move_samples(
            samples, pos_epsilon=pos_epsilon, yaw_epsilon=yaw_epsilon
        )
        if len(rdp_indices) > max_move_per_hero:
            keep_pos = _uniform_sample_indices(len(rdp_indices), max_move_per_hero)
            move_keep = {rdp_indices[i] for i in keep_pos}
        else:
            move_keep = set(rdp_indices)
        pose_keep = _uniform_sample_indices(len(samples), max_pose_per_hero)

        strip_samples: list[replay_to_stage.BoneStripSample] = []
        last_pose: Mapping[str, Any] | None = None
        for idx, s in enumerate(samples):
            rel_t = max(0.0, float(s.get("time_s", t0) or t0) - t0)
            want_move = idx in move_keep
            raw_bones = s.get("pose_bones") if isinstance(s.get("pose_bones"), Mapping) else {}
            want_pose = bool(raw_bones) and (idx in pose_keep) and (
                last_pose is None or idx == len(samples) - 1 or _pose_differs(raw_bones, last_pose)
            )
            if not want_move and not want_pose:
                continue
            pos = tuple(float(v) for v in (s.get("origin") or origin0)[:3]) if want_move else None
            ang_raw = s.get("angles") or angles0
            ang = (0.0, float(ang_raw[1]), 0.0) if want_move else None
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
    )
    proj_name = name.strip() or (
        f"Lifted Span {Path(demo_name).stem or 'Replay'} t{start_tick}-{end_tick}"
    )
    base_project = replay_to_stage.build_stage_project_from_moment(
        snapshot,
        project_name=proj_name,
        stage_map=stage_map,
        hold_duration_s=span_s,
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
    return project


__all__ = [
    "CAMERA_SOURCES",
    "CAMERA_SOURCE_FROM_ID",
    "CAMERA_SOURCE_TO_ID",
    "DEFAULT_NEAR_CAMERA_RADIUS",
    "DEFAULT_POS_EPSILON",
    "DEFAULT_SAMPLE_HZ",
    "DEFAULT_SPAN_SECONDS",
    "DEFAULT_YAW_EPSILON",
    "FORMAT_VERSION",
    "HERO_FILTERS",
    "HERO_FILTER_FROM_ID",
    "HERO_FILTER_LABELS",
    "HERO_FILTER_TO_ID",
    "MAX_HEROES",
    "MAX_SAMPLES",
    "MAX_SAMPLE_HZ",
    "MAX_SPAN_SECONDS",
    "MIN_SAMPLE_HZ",
    "MIN_SPAN_SECONDS",
    "build_stage_project_from_lift",
    "default_cache_dir",
    "filter_lifted_heroes",
    "load_lift_file",
    "normalize_camera_source",
    "normalize_filter_mode",
    "rdp_decimate_camera_samples",
    "rdp_decimate_move_samples",
    "resolve_lift_span",
    "validate_lift_oracle",
    "write_lift_request",
]
