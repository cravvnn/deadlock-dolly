"""
Camera exports for After Effects (.jsx) and USD (.usda).

The camera track data is recorded to <video>.camera-track.json, with one
row per video frame. Without the recorded data, the shot's keyframes are sampled
instead. Player POV takes need the camera track since their keyframes are placeholders.

X forward, Y left, Z up. Positions are offsets from the first frame's camera.

After Effects (X right, Y down, Z into the screen)
pos:      (x, y, z) -> (x, -z, y)
rotation: X/Y/Z Rotation, R = Rx * Ry * Rz
zoom:     (comp_width / 2) / tan(hfov / 2)
dof:      Focus Distance = focus distance, Aperture = aperture diameter

USD (Z up, one unit is about an inch)
pos:      (x, y, z) -> (x, y, z)
rotation: rotateXYZ, R = Rz * Ry * Rx
focal:    (horizontalAperture / 2) / tan(hfov / 2)
dof:      focusDistance = focus distance, fStop = (focalLength / 10) / aperture diameter

DOF is derived from authored settings, not renderer lens readback. Native ranges are approximate.
"""

from __future__ import annotations

import json
import math
from pathlib import Path
from typing import NamedTuple
import xml.etree.ElementTree as ET

from .file_ops import publish_new
from .path import (
    ASPECT_MAX,
    ASPECT_MIN,
    CURVE_CHANNELS,
    Keyframe,
    MAX_KEYS,
    POSITION_CHANNELS,
    Project,
    STANDARD_ASPECT,
    _finite,
    channel_value,
)

DEFAULT_LENS = .75
DEFAULT_COMP = 1920
GIMBAL = 1 - 1e-9 # gimbal lock floating point rounding errors
MAX_CAMERA_FRAMES = 262144
MAX_CAMERA_BYTES = 128 * 1024 * 1024
CAMERA_FIELDS = ["frame", "video_time", "phase", "x", "y", "z", "pitch", "yaw", "roll", "horizontal_fov"]
CAMERA_FIELDS_V2 = CAMERA_FIELDS + ["capture_time"]


class Frame(NamedTuple):
    frame: int
    time: float
    position: tuple[float, float, float]
    angles: tuple[float, float, float]
    fov: float
    phase: float
    basis: tuple[float, ...] | None = None
    projection: tuple[float, ...] | None = None
    capture_time: float | None = None
    video_time: float | None = None


class Marker(NamedTuple):
    key: int
    time: float
    position: tuple[float, float, float]


class Take(NamedTuple):
    frames: list[Frame]
    video_frames: int
    warnings: list[str]
    markers: tuple[Marker, ...] = ()
    source: str = "authored"
    size: tuple[int, int] | None = None
    first_qpc: int | None = None
    fixed_step: bool | None = None
    depth: bool = False
    cuts: tuple[tuple[int, str], ...] = ()


def angle_vectors(pitch: float, yaw: float, roll: float):
    sp, cp = math.sin(math.radians(pitch)), math.cos(math.radians(pitch))
    sy, cy = math.sin(math.radians(yaw)), math.cos(math.radians(yaw))
    sr, cr = math.sin(math.radians(roll)), math.cos(math.radians(roll))
    forward = (cp * cy, cp * sy, -sp)
    right = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return forward, right, up


def horizontal_fov(lens_scale: float, aspect_ratio: float) -> float:
    fov = math.degrees(2 * math.atan(lens_scale * aspect_ratio))
    if not math.isfinite(fov) or not 1 < fov < 179:
        raise ValueError(f"Invalid FOV ({fov})")
    return fov


def comp_size(standard_aspect: float, width: int = DEFAULT_COMP) -> tuple[int, int]:
    height = max(2, int(round(width / standard_aspect / 2)) * 2)
    return width, height


def _speed_map(project: Project, speed: float, speed_map):
    if speed_map is not None:
        return speed_map
    if not getattr(project, "speed_keys", None):
        return None
    from . import speed_curve
    return speed_curve.project_map(project, speed)


def _center_offset(shutter_plan, fps: float) -> float:
    if shutter_plan is None:
        return 0.0
    from . import shutter
    return shutter.center_offset_frames(shutter_plan) / fps


def _frame_phase(time: float, offset: float, speed: float, speed_map) -> float:
    """Shot time frame ``time`` shows: the motion-blur centre offset is added
    in output time, then mapped through the speed curve (B-10) or ``speed``."""
    t_out = time + offset
    return speed_map.shot_time(t_out) if speed_map is not None else t_out * speed


def _resolve_physical_shake(project: Project, settings):
    """Return active PhysicalShakeConfig if enabled for paths on project or cinema settings."""
    from . import phys_shake_wire
    raw = getattr(project, "physical_shake", None)
    if raw is None:
        raw = getattr(settings, "physical_shake", None)
    if raw is None:
        return None
    cfg = raw if isinstance(raw, phys_shake_wire.PhysicalShakeConfig) else phys_shake_wire.PhysicalShakeConfig.from_dict(raw)
    if not cfg.physical_mode or not cfg.active or not (cfg.apply_mask & phys_shake_wire.APPLY_PATHS):
        return None
    return cfg


def _kinematics_for_frames(
    positions: list[tuple[float, float, float]],
    angles_list: list[tuple[float, float, float]],
    phases: list[float],
) -> tuple[list[float], list[tuple[float, float, float]]]:
    """Derive per-frame horizontal ground speed and camera-local acceleration."""
    n = len(positions)
    speeds = [0.0] * n
    accels = [(0.0, 0.0, 0.0)] * n
    if n < 2:
        return speeds, accels

    vel = [(0.0, 0.0, 0.0)] * n
    for i in range(n):
        if i == 0:
            dt = phases[1] - phases[0]
            p0, p1 = positions[0], positions[1]
        elif i == n - 1:
            dt = phases[n - 1] - phases[n - 2]
            p0, p1 = positions[n - 2], positions[n - 1]
        else:
            dt = phases[i + 1] - phases[i - 1]
            p0, p1 = positions[i - 1], positions[i + 1]
        if dt > 1e-6:
            vx = (p1[0] - p0[0]) / dt
            vy = (p1[1] - p0[1]) / dt
            vz = (p1[2] - p0[2]) / dt
            vel[i] = (vx, vy, vz)
            speeds[i] = math.hypot(vx, vy)

    for i in range(n):
        if i == 0:
            dt = phases[1] - phases[0]
            v0, v1 = vel[0], vel[1]
        elif i == n - 1:
            dt = phases[n - 1] - phases[n - 2]
            v0, v1 = vel[n - 2], vel[n - 1]
        else:
            dt = phases[i + 1] - phases[i - 1]
            v0, v1 = vel[i - 1], vel[i + 1]
        if dt > 1e-6:
            ax = (v1[0] - v0[0]) / dt
            ay = (v1[1] - v0[1]) / dt
            az = (v1[2] - v0[2]) / dt
            fwd, right, up = angle_vectors(*angles_list[i])
            accels[i] = (
                ax * right[0] + ay * right[1] + az * right[2],
                ax * fwd[0] + ay * fwd[1] + az * fwd[2],
                ax * up[0] + ay * up[1] + az * up[2],
            )
    return speeds, accels


def sample_camera(project: Project, fps: float, speed: float = 1.0,
                  video_frames: int | None = None, speed_map=None, *,
                  shutter_plan=None) -> Take:
    if not math.isfinite(fps) or fps <= 0:
        raise ValueError(f"Invalid fps ({fps})")
    if not math.isfinite(speed) or speed <= 0:
        raise ValueError(f"Invalid export speed ({speed})")
    if video_frames is not None and video_frames < 1:
        raise ValueError(f"Invalid frame count ({video_frames})")

    project.validate()
    speed_map = _speed_map(project, speed, speed_map)
    if project.camera_cuts:
        return _sample_master(project, fps, speed, video_frames, speed_map,
                              shutter_plan=shutter_plan)
    if not project.keyframes:
        raise ValueError("Add a camera keyframe before exporting the camera.")

    duration = speed_map.out_duration if speed_map is not None else project.duration / speed
    count = int(math.floor(duration * fps + 1e-9)) + 1
    if video_frames is not None:
        count = min(count, video_frames)
    has_lens = any(key.lens_scale is not None for key in project.keyframes)
    position = [project._camera_channel_samples(name) for name in POSITION_CHANNELS]
    angles = [project._camera_channel_samples(name) for name in CURVE_CHANNELS]
    aspect = project._camera_channel_samples("aspect_ratio")
    lens = project._camera_channel_samples("lens_scale") if has_lens else None
    frames = []
    from . import cinema, wave2_wire
    settings = getattr(project, "cinema", cinema.CINEMA_DEFAULT)
    phys_cfg = _resolve_physical_shake(project, settings)
    shaped = settings.look_at_enabled or settings.shake_enabled
    w2_cam = getattr(project, "wave2_camera", None)
    w2_mods = list(w2_cam.get("modifiers", ())) if isinstance(w2_cam, dict) else []
    offset = _center_offset(shutter_plan, fps)

    base_rows: list[tuple[int, float, float, tuple[float, float, float], tuple[float, float, float], float]] = []
    for index in range(count):
        time = index / fps
        phase = _frame_phase(time, offset, speed, speed_map)
        eval_t = phase
        lens_scale = lens.evaluate(eval_t) if lens is not None else DEFAULT_LENS
        xyz = tuple(channel.evaluate(eval_t) for channel in position)
        pitch_yaw_roll = tuple(channel.evaluate(eval_t) for channel in angles)
        fov = horizontal_fov(lens_scale, aspect.evaluate(eval_t))
        base_rows.append((index, time, eval_t, xyz, pitch_yaw_roll, fov))

    speeds: list[float] | None = None
    accels: list[tuple[float, float, float]] | None = None
    if phys_cfg is not None:
        speeds, accels = _kinematics_for_frames(
            [row[3] for row in base_rows],
            [row[4] for row in base_rows],
            [row[2] for row in base_rows],
        )

    for idx, (index, time, eval_t, xyz, pitch_yaw_roll, fov) in enumerate(base_rows):
        if phys_cfg is not None and phys_cfg.physical_mode:
            if settings.look_at_enabled:
                target = cinema.look_at_target(project, settings, eval_t)
                if target is not None:
                    pitch_yaw_roll = cinema.apply_look_at(
                        xyz, pitch_yaw_roll, target, settings.look_at_weight
                    )
        elif shaped:
            xyz, pitch_yaw_roll = cinema.apply_camera(project, settings, eval_t, xyz,
                                                      pitch_yaw_roll)
        if phys_cfg is not None:
            offsets = cinema.evaluate_physical_shake(
                phys_cfg,
                eval_t,
                fov,
                speeds[idx] if speeds is not None else 0.0,
                accels[idx] if accels is not None else None,
            )
            xyz, pitch_yaw_roll = cinema.apply_shake(xyz, pitch_yaw_roll, offsets)
        if w2_mods:
            xyz, pitch_yaw_roll = wave2_wire.apply_camera_modifiers_py(
                w2_cam, eval_t, xyz, pitch_yaw_roll
            )
        frames.append(Frame(index, time, xyz, pitch_yaw_roll, fov, eval_t))

    warnings = []
    if any(key.source == "attach" for key in project.keyframes):
        warnings.append("Attach keys are currently unsupported; their markers are left out.")
    if not has_lens:
        warnings.append("No captured lens, assuming a standard 90-degree lens.")

    return Take(frames, video_frames or len(frames), warnings)


def _sample_master(project: Project, fps: float, speed: float,
                   video_frames: int | None, speed_map=None, *, shutter_plan=None) -> Take:
    if not project.all_camera_keys():
        raise ValueError("Add a camera keyframe before exporting the camera.")
    duration = speed_map.out_duration if speed_map is not None else project.duration / speed
    count = int(math.floor(duration * fps + 1e-9)) + 1
    if video_frames is not None:
        count = min(count, video_frames)
    has_lens = project.master_has_lens()
    from . import cinema
    settings = getattr(project, "cinema", cinema.CINEMA_DEFAULT)
    phys_cfg = _resolve_physical_shake(project, settings)
    shaped = settings.look_at_enabled or settings.shake_enabled
    cache: dict = {}
    frames = []
    offset = _center_offset(shutter_plan, fps)
    base_rows: list[tuple[int, float, float, tuple[float, float, float], tuple[float, float, float], float]] = []
    for index in range(count):
        time = index / fps
        phase = _frame_phase(time, offset, speed, speed_map)
        pose = project.master_pose(phase, cache)
        lens_scale = pose["lens_scale"] if has_lens else DEFAULT_LENS
        xyz = tuple(pose[name] for name in POSITION_CHANNELS)
        pitch_yaw_roll = tuple(pose[name] for name in CURVE_CHANNELS)
        fov = horizontal_fov(lens_scale, pose["aspect_ratio"])
        base_rows.append((index, time, phase, xyz, pitch_yaw_roll, fov))

    speeds: list[float] | None = None
    accels: list[tuple[float, float, float]] | None = None
    if phys_cfg is not None:
        speeds, accels = _kinematics_for_frames(
            [row[3] for row in base_rows],
            [row[4] for row in base_rows],
            [row[2] for row in base_rows],
        )

    for idx, (index, time, phase, xyz, pitch_yaw_roll, fov) in enumerate(base_rows):
        if phys_cfg is not None and phys_cfg.physical_mode:
            if settings.look_at_enabled:
                target = cinema.look_at_target(project, settings, phase)
                if target is not None:
                    pitch_yaw_roll = cinema.apply_look_at(
                        xyz, pitch_yaw_roll, target, settings.look_at_weight
                    )
        elif shaped:
            xyz, pitch_yaw_roll = cinema.apply_camera(project, settings, phase, xyz,
                                                      pitch_yaw_roll)
        if phys_cfg is not None:
            offsets = cinema.evaluate_physical_shake(
                phys_cfg,
                phase,
                fov,
                speeds[idx] if speeds is not None else 0.0,
                accels[idx] if accels is not None else None,
            )
            xyz, pitch_yaw_roll = cinema.apply_shake(xyz, pitch_yaw_roll, offsets)
        frames.append(Frame(index, time, xyz, pitch_yaw_roll, fov, phase))
    warnings = []
    if any(key.source == "attach" for key in project.all_camera_keys()):
        warnings.append("Attach keys are currently unsupported; their markers are left out.")
    if not has_lens:
        warnings.append("No captured lens, assuming a standard 90-degree lens.")
    return Take(frames, video_frames or len(frames), warnings, cuts=take_cuts(project, frames))


def take_cuts(project: Project, frames: list[Frame]) -> tuple[tuple[int, str], ...]:
    if not project.camera_cuts or not frames:
        return ()
    blended = {blend[0] for blend in project.master_blends()}
    cuts = []
    previous = project.master_locate(frames[0].phase)[0]
    for frame in frames[1:]:
        span, cam, _at = project.master_locate(frame.phase)
        if span != previous and span not in blended:
            cuts.append((frame.frame, project.camera_name(cam)))
        previous = span
    return tuple(cuts)


def _read_camera_json(path):
    with Path(path).open("rb") as handle:
        raw = handle.read(MAX_CAMERA_BYTES + 1)
    if not raw or len(raw) > MAX_CAMERA_BYTES:
        raise ValueError("Camera data is empty or exceeds the 128 MiB limit")
    return json.loads(raw)


def sample_camera_data(path: str | Path, fps: float, *, expected_status=None) -> Take:
    if not math.isfinite(fps) or fps <= 0:
        raise ValueError(f"Invalid fps ({fps})")
    data = _read_camera_json(path)
    if (not isinstance(data, dict) or data.get("format") != "deadlock-dolly-camera-track"
            or data.get("version") not in (1, 2) or data.get("fields") != (CAMERA_FIELDS_V2 if data.get("version") == 2 else CAMERA_FIELDS)):
        raise ValueError("Not a supported camera track")
    recorded = data.get("fps")
    if (isinstance(recorded, bool) or not isinstance(recorded, (int, float))
            or not math.isfinite(recorded) or recorded <= 0 or not math.isclose(recorded, fps)):
        raise ValueError(f"The camera data was recorded at {recorded} fps, not {number(float(fps))} fps")
    if type(data.get("fixed_step")) is not bool:
        raise ValueError("The camera data has no valid time policy")
    written, rows = data.get("frames_written"), data.get("frames")
    if data["version"] == 2 and data.get("complete") is not True:
        raise ValueError("Incomplete camera data: " + str(data.get("partial_reason") or "unknown reason"))
    if (type(written) is not int or not 0 < written <= MAX_CAMERA_FRAMES
            or not isinstance(rows, list) or len(rows) != written):
        raise ValueError("Incomplete camera data: every encoded frame needs a camera row")
    size = None
    if data["version"] == 2:
        for field in ("width", "height", "first_qpc", "qpc_frequency"):
            if type(data.get(field)) is not int or data[field] <= 0:
                raise ValueError("Camera data has no valid " + field)
        if data.get("source") != "native-view-hook" or type(data.get("depth")) is not bool:
            raise ValueError("Camera data has no valid source")
        size = (data["width"], data["height"])
    if expected_status is not None:
        if data["version"] != 2:
            raise ValueError("Legacy camera data cannot identify this recording")
        for field in ("frames_written", "first_qpc", "qpc_frequency", "width", "height", "fps"):
            expected = expected_status.get("video_first_qpc" if field == "first_qpc" else field)
            if type(expected) is not int or expected != data[field]:
                raise ValueError("Camera data belongs to a different recording (" + field + ")")
    frames = []
    last_time = -1.0
    for index, row in enumerate(rows):
        if (not isinstance(row, list) or len(row) != (len(CAMERA_FIELDS_V2) if data["version"] == 2 else len(CAMERA_FIELDS))
                or any(isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v) for v in row)):
            raise ValueError("The camera data has an invalid frame")
        frame, video_time, phase, x, y, z, pitch, yaw, roll, fov = row[:10]
        capture_time = row[10] if data["version"] == 2 else video_time
        if frame != index or video_time < 0 or video_time < last_time or phase < 0 or capture_time < 0 or not 1 < fov < 179:
            raise ValueError("The camera data has an invalid or missing frame")
        last_time = video_time
        frames.append(Frame(index, index / fps, (x, y, z), (pitch, yaw, roll), fov, phase,
                            capture_time=capture_time, video_time=video_time))
    return Take(frames, written, [], source="native-view-hook", size=size,
                first_qpc=data.get("first_qpc"), fixed_step=data["fixed_step"], depth=data.get("depth", False))


def sample_camera_bundle(path: str | Path, fps: float) -> Take:
    from .camera_bundle import load_bundle, validate_bundle
    if not math.isfinite(fps) or fps <= 0:
        raise ValueError("Invalid camera frame rate")
    bundle = load_bundle(path)
    issues = validate_bundle(bundle, require_complete=True)
    if issues:
        raise ValueError("Camera bundle cannot provide a complete camera: " + "; ".join(issues[:3]))
    if not 0 < bundle.frames <= MAX_CAMERA_FRAMES:
        raise ValueError("Camera bundle frame limit exceeded")
    frames, jitter = [], False
    for index, record in enumerate(bundle.records):
        if record.frame != index or record.view is None:
            raise ValueError("Camera bundle is missing an encoded frame or full view")
        view, projection = record.view, record.projection
        forward, up = view.forward, view.up
        right = tuple(view.matrix[i * 4] for i in range(3))
        pitch = math.degrees(math.atan2(-forward[2], math.hypot(*forward[:2])))
        yaw = math.degrees(math.atan2(forward[1], forward[0]))
        sp, cp = math.sin(math.radians(pitch)), math.cos(math.radians(pitch))
        sy, cy = math.sin(math.radians(yaw)), math.cos(math.radians(yaw))
        zero_right, zero_up = (sy, -cy, 0), (sp * cy, sp * sy, cp)
        roll = math.degrees(math.atan2(-sum(a*b for a,b in zip(right, zero_up)),
                                       sum(a*b for a,b in zip(right, zero_right))))
        fov = math.degrees(2 * math.atan(abs(projection[14] / projection[0])))
        if not math.isclose(projection[5] / projection[0], bundle.color_width / bundle.color_height,
                            rel_tol=1e-4, abs_tol=1e-4):
            raise ValueError("Camera bundle projection and output aspect ratio disagree")
        jitter |= projection[2] != 0 or projection[6] != 0
        basis = (*right, *up, *(-v for v in forward))
        frames.append(Frame(index, index / fps, view.position, (pitch, yaw, roll), fov,
                            record.replay_time, basis, projection, record.capture_pts_100ns / 1e7))
    warnings = (["External camera uses the stable projection; per-frame temporal jitter is retained in the depth camera bundle."]
                if jitter else [])
    return Take(frames, bundle.frames, warnings, source="renderer-bundle",
                size=(bundle.color_width, bundle.color_height), depth=True)


def _compare_camera_sources(track: Take, bundle: Take):
    if track.video_frames != bundle.video_frames or track.size != bundle.size:
        raise ValueError("Recorded camera sources disagree on frame count or dimensions")
    for a, b in zip(track.frames, bundle.frames):
        af, ar, au = angle_vectors(*a.angles)
        axes = (*ar, *au, *(-v for v in af))
        if (abs(a.phase - b.phase) > 1e-5 or abs(a.capture_time - b.capture_time) > 2e-6
                or max(abs(x-y) for x,y in zip(a.position,b.position)) > .05
                or max(abs(x-y) for x,y in zip(axes,b.basis)) > 1e-4
                or abs(a.fov - b.fov) > .01):
            raise ValueError("Recorded camera sources disagree at encoded frame " + str(a.frame))


def load_take(project: Project, fps: float, camera_data: str | Path | None = None,
              speed: float = 1.0, video_frames: int | None = None, pov: bool = False,
              *, expected_status=None, camera_bundle=None, require_recorded=False,
              speed_map=None, shutter_plan=None) -> Take:
    if camera_data is not None:
        take = sample_camera_data(camera_data, fps, expected_status=expected_status)
        if camera_bundle is None and take.depth and expected_status is not None:
            camera_bundle = Path(camera_data).parent / "depth" / "camera.json"
        if camera_bundle is not None:
            calibrated = sample_camera_bundle(camera_bundle, fps)
            _compare_camera_sources(take, calibrated)
            take = calibrated._replace(first_qpc=take.first_qpc, fixed_step=take.fixed_step)
    elif camera_bundle is not None and expected_status is None:
        take = sample_camera_bundle(camera_bundle, fps)
    elif pov or require_recorded:
        raise ValueError("Recording saved no camera data; video is preserved")
    else:
        if any(key.source == "attach" for key in project.all_camera_keys()):
            raise ValueError("Attached camera export needs recorded camera data")
        take = sample_camera(project, fps, speed, video_frames, speed_map,
                             shutter_plan=shutter_plan)
        take.warnings.append("Camera sampled from authored keys, not a recorded view.")
    if video_frames is not None and take.video_frames != video_frames:
        raise ValueError("Camera and video frame counts disagree")
    if pov:
        return take
    if project.camera_cuts and not take.cuts:
        take = take._replace(cuts=take_cuts(project, take.frames))
    return take._replace(markers=key_markers(project, take.frames, take.source != "authored"))


def key_markers(project: Project, frames: list[Frame], recorded: bool) -> tuple[Marker, ...]:
    markers = []
    timed = [(float(key.time), key) for key in project.keyframes]
    if project.camera_cuts:
        timed = []
        spans = project.master_spans()
        for index, (begin, end, cam, offset) in enumerate(spans):
            last = index + 1 == len(spans)
            for key in project.camera_keys(cam):
                time = float(key.time) - offset
                if begin - 1e-9 <= time and (time < end - 1e-9 or (last and time <= end + 1e-9)):
                    timed.append((time, key))
        timed.sort(key=lambda entry: entry[0])
    for number, (time, key) in enumerate(timed, start=1):
        if recorded:
            arrival = arrival_at(frames, time)
            if arrival is not None:
                markers.append(Marker(number, *arrival))
        elif key.source != "attach":
            arrival = arrival_at(frames, time)
            if arrival is not None:
                markers.append(Marker(number, arrival[0], (key.x, key.y, key.z)))
    return tuple(markers)


def arrival_at(frames: list[Frame], phase: float):
    from itertools import pairwise
    step = abs(frames[-1].phase - frames[-2].phase) if len(frames) > 1 else 0.0
    if frames[0].phase - step <= phase < frames[0].phase:
        return frames[0].time, frames[0].position
    for before, after in pairwise(frames):
        if before.phase <= phase <= after.phase:
            span = after.phase - before.phase
            weight = (phase - before.phase) / span if span > 0 else 0.0
            return (before.time + (after.time - before.time) * weight,
                    tuple(a + (b - a) * weight for a, b in zip(before.position, after.position)))
    if frames[-1].phase <= phase <= frames[-1].phase + step:
        return frames[-1].time, frames[-1].position
    return None


CITADEL_SWITCHES = ("r_depth_of_field", "r_citadel_depthoffield_enable")
CITADEL_FOCUS = "r_citadel_depthoffield_focus_distance"
CITADEL_APERTURE = "r_citadel_depthoffield_aperture_diameter"
CITADEL_FOCUS_DEFAULT = 200.0


def _rack_focus(project: Project, frames: list[Frame]):
    from . import cinema
    settings = getattr(project, "cinema", cinema.CINEMA_DEFAULT)
    if not settings.focus_enabled             or cinema.find_object(project.objects, settings.focus_uid) is None:
        return None
    pull, previous, result = cinema.RackFocusFilter(), None, []
    for frame in frames:
        target = cinema.focus_target(project, settings, frame.phase)
        if target is None:
            pull.reset()
            result.append(None)
            previous = None
            continue
        raw = cinema.rack_focus_distance(frame.position, target, settings.focus_offset)
        dt = frame.time - previous.time if previous is not None else 0.0
        result.append(pull.sample(raw, dt, settings.focus_smoothing))
        previous = frame
    return result


def depth_of_field(project: Project, frames: list[Frame]):
    if not project.all_camera_keys() or not frames:
        return None, []

    project.validate()
    authored = set(project.setup_values)
    for track in project.tracks:
        if track.keys:
            authored.add(track.name)
    if CITADEL_APERTURE not in authored or not all(name in authored for name in CITADEL_SWITCHES):
        return None, []

    rack = _rack_focus(project, frames)
    lenses, notes = [], set()
    for index, frame in enumerate(frames):
        cvars = project._evaluate_cvars(_finite(max(0.0, frame.phase), "Evaluation time"))
        aperture = float(cvars.get(CITADEL_APERTURE, 0))
        if all(cvars.get(name, 0) for name in CITADEL_SWITCHES) and aperture > 0:
            if rack is not None and rack[index] is not None:
                lenses.append((rack[index], aperture))
                if cvars.get("r_citadel_depthoffield_mode", 0):
                    notes.add("Citadel near-only and far-only modes are exported as normal depth of field.")
                continue
            if CITADEL_FOCUS not in cvars:
                notes.add(f"No Citadel focus distance is authored - exported at {CITADEL_FOCUS_DEFAULT:g} inches.")
            if cvars.get("r_citadel_depthoffield_mode", 0):
                notes.add("Citadel near-only and far-only modes are exported as normal depth of field.")
            lenses.append((max(1.0, float(cvars.get(CITADEL_FOCUS, CITADEL_FOCUS_DEFAULT))), aperture))
        else:
            lenses.append(None)

    if not any(lenses):
        return None, sorted(notes)

    focus = next(lens[0] for lens in lenses if lens)
    filled = []
    for lens in lenses:
        focus = lens[0] if lens else focus
        filled.append(lens or (focus, 0.0))
    return filled, sorted(notes)


def ae_vector(x: float, y: float, z: float) -> tuple[float, float, float]:
    return (x, -z, y)


def ae_rotation(pitch: float, yaw: float, roll: float) -> list[tuple[float, float, float]]:
    forward, right, up = angle_vectors(pitch, yaw, roll)
    columns = (ae_vector(*right), tuple(-v for v in ae_vector(*up)), ae_vector(*forward))
    matrix = [[columns[col][row] for col in range(3)] for row in range(3)]
    return euler_candidates(matrix)


def euler_candidates(matrix) -> list[tuple[float, float, float]]:
    r02 = max(-1.0, min(1.0, matrix[0][2]))
    if abs(r02) >= GIMBAL: # Gimbal lock
        b = math.copysign(90.0, r02)
        a = math.degrees(math.atan2(matrix[2][1], matrix[1][1]))
        return [(a, b, 0.0)]
    b = math.asin(r02)
    a = math.atan2(-matrix[1][2], matrix[2][2])
    c = math.atan2(-matrix[0][1], matrix[0][0])
    first = (math.degrees(a), math.degrees(b), math.degrees(c))
    second = (first[0] + 180.0, 180.0 - first[1], first[2] + 180.0)
    return [first, second]


def nearest(value: float, previous: float) -> float:
    return value - 360.0 * round((value - previous) / 360.0)


def continuous(candidates, previous):
    if previous is None:
        return candidates[0]
    best = None
    for candidate in candidates:
        unwrapped = tuple(nearest(v, p) for v, p in zip(candidate, previous))
        distance = sum((v - p) ** 2 for v, p in zip(unwrapped, previous))
        if best is None or distance < best[0]:
            best = (distance, unwrapped)
    return best[1]


def ae_rotations(frames: list[Frame]) -> list[tuple[float, float, float]]:
    rotations = []
    previous = None
    for frame in frames:
        previous = continuous(ae_rotation(*frame.angles), previous)
        rotations.append(previous)
    return rotations


def build_jsx(project: Project, fps: float, *, camera_data: str | Path | None = None,
              width: int | None = None, height: int | None = None,
              speed: float = 1.0, video_frames: int | None = None,
              video: str | None = None, pov: bool = False, take: Take | None = None) -> tuple[str, list[str]]:
    take = take if take is not None else load_take(project, fps, camera_data, speed, video_frames, pov)
    frames = take.frames
    default_width, default_height = comp_size(project.standard_aspect)
    width, height = width or (take.size[0] if take.size else default_width), height or (take.size[1] if take.size else default_height)

    origin = ae_vector(*frames[0].position)
    def offset(position):
        return tuple(value - base for value, base in zip(ae_vector(*position), origin))

    keys = [(marker.key, marker.time, offset(marker.position)) for marker in take.markers]
    lenses, dof_warnings = depth_of_field(project, frames)
    data = {
        "frame_numbers": array(str(f.frame) for f in frames),
        "positions": array(array(map(number, offset(f.position))) for f in frames),
        "rotations": array(array(map(number, r)) for r in ae_rotations(frames)),
        "fovs": array(number(f.fov) for f in frames),
        "keys": array(array([str(n), number(t), *map(number, p)]) for n, t, p in keys),
        "origin": array(map(number, origin)),
        "dof": array(array(map(number, lens)) for lens in lenses) if lenses else "null",
    }
    name = json.dumps(project.name, ensure_ascii=True)
    video_name = json.dumps(video, ensure_ascii=True) if video else "null"
    cut_data, cut_holds = _jsx_cuts(take)
    script = f"""// Dolly camera for After Effects.
// Camera source: {take.source}; timing: encoded-frame conform; projection: stable camera.
// Run with File > Scripts > Run Script File...
(function () {{
    var COMP_WIDTH = {int(width)};
    var COMP_HEIGHT = {int(height)};
    var SCALE = 1.0;
    var ADD_KEY_MARKERS = true;
    var IMPORT_VIDEO = true;

    var SHOT_NAME = {name};
    var VIDEO_FILE = {video_name};
    var SCRIPT_FOLDER = $.fileName ? new File($.fileName).parent : null;
    var FPS = {number(float(fps))};
    var FRAMES = {take.video_frames};
    var ORIGIN = {data["origin"]};
    var frameNumbers = {data["frame_numbers"]};
    var positions = {data["positions"]};
    var rotations = {data["rotations"]};
    var fovs = {data["fovs"]};
    var dollyKeys = {data["keys"]};
    var dof = {data["dof"]}; // null, or per frame [focus distance, aperture]; aperture 0 is off
{cut_data}
    function importVideo() {{
        var file = SCRIPT_FOLDER ? new File(SCRIPT_FOLDER.fsName + "/" + VIDEO_FILE) : null;
        if (!file || !file.exists) {{
            file = File.openDialog("Locate " + VIDEO_FILE + " for " + SHOT_NAME);
            if (!file) return null;
        }}
        var item = null;
        for (var n = 1; n <= app.project.numItems && !item; n++) {{
            var candidate = app.project.item(n);
            if (candidate instanceof FootageItem && candidate.file && candidate.file.fsName === file.fsName)
                item = candidate;
        }}
        item = item || app.project.importFile(new ImportOptions(file));
        // One video frame per comp frame, so each frame meets its camera key.
        item.mainSource.conformFrameRate = FPS;
        return item;
    }}

    app.beginUndoGroup("Import Dolly camera");
    try {{
        if (!app.project) app.newProject();
        var footage = null, footageError = null;
        if (IMPORT_VIDEO && VIDEO_FILE) {{
            try {{ footage = importVideo(); }}
            catch (error) {{ footageError = error.toString(); }}
        }}
        if (footage) {{
            COMP_WIDTH = footage.width;
            COMP_HEIGHT = footage.height;
        }}
        var comp = app.project.items.addComp(SHOT_NAME + " (Dolly Camera)", COMP_WIDTH, COMP_HEIGHT,
                                             1, FRAMES / FPS, FPS);
        // Camera, markers, and video layers
        if (footage) comp.layers.add(footage);
        if (ADD_KEY_MARKERS) {{
            for (var k = 0; k < dollyKeys.length; k++) {{
                var key = dollyKeys[k]; // [key number, video seconds, x, y, z]
                var marker = comp.layers.addNull();
                marker.name = "Dolly key " + key[0] + " @ " + key[1].toFixed(3) + "s";
                marker.threeDLayer = true;
                marker.guideLayer = true;
                marker.property("ADBE Transform Group").property("ADBE Position")
                    .setValue([key[2] * SCALE, key[3] * SCALE, key[4] * SCALE]);
            }}
        }}
        var camera = comp.layers.addCamera("Dolly camera", [COMP_WIDTH / 2, COMP_HEIGHT / 2]);
        camera.autoOrient = AutoOrientType.NO_AUTO_ORIENT;
        var times = [], scaled = [], xs = [], ys = [], zs = [], zooms = [];
        for (var i = 0; i < positions.length; i++) {{
            var p = positions[i], r = rotations[i];
            times.push(frameNumbers[i] / FPS);
            scaled.push([p[0] * SCALE, p[1] * SCALE, p[2] * SCALE]);
            xs.push(r[0]); ys.push(r[1]); zs.push(r[2]);
            zooms.push((COMP_WIDTH / 2) / Math.tan(fovs[i] * Math.PI / 360));
        }}
        var transform = camera.property("ADBE Transform Group");
        transform.property("ADBE Position").setValuesAtTimes(times, scaled);
        transform.property("ADBE Orientation").setValue([0, 0, 0]);
        transform.property("ADBE Rotate X").setValuesAtTimes(times, xs);
        transform.property("ADBE Rotate Y").setValuesAtTimes(times, ys);
        transform.property("ADBE Rotate Z").setValuesAtTimes(times, zs);
        var options = camera.property("ADBE Camera Options Group");
        options.property("ADBE Camera Zoom").setValuesAtTimes(times, zooms);
        // Always set it: some renderers turn depth of field on for a new camera.
        options.property("ADBE Camera Depth of Field").setValue(dof ? 1 : 0);
        if (dof) {{
            var focuses = [], apertures = [];
            for (var d = 0; d < dof.length; d++) {{
                focuses.push(dof[d][0] * SCALE);
                apertures.push(dof[d][1] * SCALE);
            }}
            options.property("ADBE Camera Blur Level").setValue(100);
            options.property("ADBE Camera Focus Distance").setValuesAtTimes(times, focuses);
            options.property("ADBE Camera Aperture").setValuesAtTimes(times, apertures);
        }}
{cut_holds}        comp.openInViewer();
        if (footageError) {{
            var message = "Dolly camera imported, but After Effects could not import " + VIDEO_FILE + ".\\n\\n" +
                "Convert the video to an After Effects-supported format, keeping its dimensions, frame count and " +
                FPS + " FPS, then add it to this composition starting at frame 0.\\n\\n" + footageError;
            comp.comment = message;
            alert(message);
        }}
    }} catch (error) {{
        alert("Dolly camera import failed: " + error.toString());
    }} finally {{
        app.endUndoGroup();
    }}
}})();
"""
    return script, take.warnings + dof_warnings


def _jsx_cuts(take: Take) -> tuple[str, str]:
    if not take.cuts:
        return "", ""
    cuts = array(array([str(frame), json.dumps(name, ensure_ascii=True)])
                 for frame, name in take.cuts)
    data = f"    var cutFrames = {cuts}; // [first frame, camera] of every camera cut\n"
    holds = """        // Camera cuts: hold the frame before each cut and mark it on the comp.
        var held = [transform.property("ADBE Position"), transform.property("ADBE Rotate X"),
                    transform.property("ADBE Rotate Y"), transform.property("ADBE Rotate Z"),
                    options.property("ADBE Camera Zoom")];
        if (dof) {
            held.push(options.property("ADBE Camera Focus Distance"));
            held.push(options.property("ADBE Camera Aperture"));
        }
        for (var c = 0; c < cutFrames.length; c++) {
            var before = cutFrames[c][0]; // 1-based key of the frame before the cut
            for (var h = 0; h < held.length; h++) {
                if (before >= 1 && before <= held[h].numKeys)
                    held[h].setInterpolationTypeAtKey(before, KeyframeInterpolationType.LINEAR,
                                                      KeyframeInterpolationType.HOLD);
            }
            comp.markerProperty.setValueAtTime(cutFrames[c][0] / FPS,
                                               new MarkerValue("Cut to " + cutFrames[c][1]));
        }
"""
    return data, holds


def export_jsx(project: Project, path: str | Path, fps: float, **options) -> list[str]:
    script, warnings = build_jsx(project, fps, **options)
    write_script(path, script)
    return warnings


USD_APERTURE = 36.0
USD_METERS_PER_UNIT = 0.0254


def usd_rotation(pitch: float, yaw: float, roll: float) -> list[tuple[float, float, float]]:
    forward, right, up = angle_vectors(pitch, yaw, roll)
    columns = (right, up, tuple(-v for v in forward))
    m = [[columns[col][row] for col in range(3)] for row in range(3)]
    r20 = max(-1.0, min(1.0, m[2][0]))
    if abs(r20) >= GIMBAL: # Gimbal lock
        b = -math.copysign(90.0, r20)
        a = math.degrees(math.atan2(-m[1][2], m[1][1]))
        return [(a, b, 0.0)]
    b = -math.asin(r20)
    a = math.atan2(m[2][1], m[2][2])
    c = math.atan2(m[1][0], m[0][0])
    first = (math.degrees(a), math.degrees(b), math.degrees(c))
    second = (first[0] + 180.0, 180.0 - first[1], first[2] + 180.0)
    return [first, second]


def usd_rotations(frames: list[Frame]) -> list[tuple[float, float, float]]:
    rotations = []
    previous = None
    for frame in frames:
        previous = continuous(usd_rotation(*frame.angles), previous)
        rotations.append(previous)
    return rotations


def usd_string(text: str) -> str:
    safe = "".join(c if c >= " " and not "\x7f" <= c <= "\x9f"
                   and not "\ud800" <= c <= "\udfff" else "?" for c in text)
    return '"' + safe.replace("\\", "\\\\").replace('"', '\\"') + '"'


def usd_tuple(values) -> str:
    return "(" + ", ".join(map(number, values)) + ")"


USD_HOLD = 1e-3


def usd_samples(frames: list[Frame], values, holds=()) -> str:
    if not holds:
        rows = "".join(f"            {f.frame}: {v},\n" for f, v in zip(frames, values))
        return "{\n" + rows + "        }"
    rows, previous = [], None
    for f, v in zip(frames, values):
        if f.frame in holds and previous is not None:
            rows.append(f"            {number(f.frame - USD_HOLD)}: {previous},\n")
        rows.append(f"            {f.frame}: {v},\n")
        previous = v
    return "{\n" + "".join(rows) + "        }"


def build_usda(project: Project, fps: float, *, camera_data: str | Path | None = None,
               width: int | None = None, height: int | None = None,
               speed: float = 1.0, video_frames: int | None = None,
               pov: bool = False, take: Take | None = None) -> tuple[str, list[str]]:
    take = take if take is not None else load_take(project, fps, camera_data, speed, video_frames, pov)
    frames = take.frames
    default_width, default_height = comp_size(project.standard_aspect)
    width, height = width or (take.size[0] if take.size else default_width), height or (take.size[1] if take.size else default_height)
    vertical_aperture = USD_APERTURE * height / width

    origin = frames[0].position
    def offset(position):
        return tuple(value - base for value, base in zip(position, origin))

    holds = frozenset(frame for frame, _name in take.cuts)
    translations = (usd_tuple(offset(f.position)) for f in frames)
    rotations = (usd_tuple(r) for r in usd_rotations(frames))
    focals = [USD_APERTURE / 2 / math.tan(math.radians(f.fov) / 2) for f in frames]
    lenses, dof_warnings = depth_of_field(project, frames)
    dof = ""
    if lenses:
        stops = (number(focal / 10 / aperture) if aperture else "0"
                 for focal, (_focus, aperture) in zip(focals, lenses))
        dof = (f"        float focusDistance.timeSamples = {usd_samples(frames, (number(focus) for focus, _ in lenses), holds)}\n"
               f"        float fStop.timeSamples = {usd_samples(frames, stops, holds)}\n")
    keys = "".join(f'''
        def Xform "Key_{marker.key:02d}" (
            doc = "Dolly key {marker.key} @ {marker.time:.3f}s"
        )
        {{
            double3 xformOp:translate = {usd_tuple(offset(marker.position))}
            uniform token[] xformOpOrder = ["xformOp:translate"]
        }}
''' for marker in take.markers)
    transform = (f"        double3 xformOp:translate.timeSamples = {usd_samples(frames, translations, holds)}\n"
                 f"        float3 xformOp:rotateXYZ.timeSamples = {usd_samples(frames, rotations, holds)}\n"
                 '        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]')
    if all(frame.basis is not None for frame in frames):
        def matrix(frame):
            basis = frame.basis
            rows = [(*basis[i:i+3], 0) for i in (0, 3, 6)] + [(*offset(frame.position), 1)]
            return "(" + ", ".join(usd_tuple(row) for row in rows) + ")"
        transform = (f"        matrix4d xformOp:transform.timeSamples = {usd_samples(frames, map(matrix, frames), holds)}\n"
                     '        uniform token[] xformOpOrder = ["xformOp:transform"]')
    cut_meta = ""
    if take.cuts:
        names = ", ".join(usd_string(f"{frame}: {name}") for frame, name in take.cuts)
        cut_meta = f"\n        string[] cameraCuts = [{names}]"
    layer = f"""#usda 1.0
(
    defaultPrim = "Dolly"
    doc = "Deadlock Dolly Camera"
    customLayerData = {{
        string shot = {usd_string(project.name)}
        string cameraSource = {usd_string(take.source)}
        string timing = "encoded-frame-conform"
        string projectionPolicy = "stable-camera"
        double3 origin = {usd_tuple(origin)}{cut_meta}
    }}
    metersPerUnit = {number(USD_METERS_PER_UNIT)}
    upAxis = "Z"
    framesPerSecond = {number(float(fps))}
    timeCodesPerSecond = {number(float(fps))}
    startTimeCode = 0
    endTimeCode = {max(0, take.video_frames - 1)}
)

def Xform "Dolly"
{{
    def Camera "Camera"
    {{
        token projection = "perspective"
        float2 clippingRange = (1, 1000000)
        float horizontalAperture = {number(USD_APERTURE)}
        float verticalAperture = {number(vertical_aperture)}
        float focalLength.timeSamples = {usd_samples(frames, map(number, focals), holds)}
{dof}{transform}
    }}

    def Xform "Keys"
    {{{keys}    }}
}}
"""
    return layer, take.warnings + dof_warnings


def export_usda(project: Project, path: str | Path, fps: float, **options) -> list[str]:
    stage, warnings = build_usda(project, fps, **options)
    write_script(path, stage)
    return warnings


def _hlae_angles_from_quaternion(
    qw: float, qx: float, qy: float, qz: float
) -> tuple[float, float, float]:
    """Convert a Source 2 / advancedfx camera quaternion (W, X, Y, Z) to (pitch, yaw, roll) degrees.

    Exact inverse of ``qYawZ * qPitchY * qRollX`` matching ``angle_vectors``.
    """
    norm = math.sqrt(qw * qw + qx * qx + qy * qy + qz * qz)
    if not math.isfinite(norm) or norm <= 1e-12:
        raise ValueError("HLAE camera keyframe has a degenerate quaternion.")
    w, x, y, z = qw / norm, qx / norm, qy / norm, qz / norm
    sqw, sqx, sqy, sqz = w * w, x * x, y * y, z * z
    ssq = sqx + sqy + sqz + sqw
    invs = 1.0 / ssq if ssq else 0.0

    m00 = (sqx - sqy - sqz + sqw) * invs
    m10 = 2.0 * (x * y + z * w) * invs
    m20 = 2.0 * (x * z - y * w) * invs
    m21 = 2.0 * (y * z + x * w) * invs
    m22 = (-sqx - sqy + sqz + sqw) * invs

    sin_pitch = max(-1.0, min(1.0, -m20))
    if sin_pitch > 1.0 - 1e-6:
        pitch = math.pi / 2.0
        yaw = 0.0
        roll = -2.0 * math.atan2(z * invs, w * invs)
    elif sin_pitch < -1.0 + 1e-6:
        pitch = -math.pi / 2.0
        yaw = 0.0
        roll = 2.0 * math.atan2(z * invs, w * invs)
    else:
        pitch = math.asin(sin_pitch)
        yaw = math.atan2(m10, m00)
        roll = math.atan2(m21, m22)
    return (math.degrees(pitch), math.degrees(yaw), math.degrees(roll))


def _hlae_interp(value: str | None) -> str:
    return "linear" if str(value or "").strip().lower() == "linear" else "cubic"


def _clean_zero(value: float) -> float:
    return 0.0 if value == 0.0 else float(value)


def build_hlae_xml(
    project: Project,
    fps: float = 60.0,
    *,
    camera_data: str | Path | None = None,
    speed: float = 1.0,
    video_frames: int | None = None,
    pov: bool = False,
    take: Take | None = None,
    baked: bool = False,
) -> tuple[str, list[str]]:
    """Build an HLAE ``mirv_campath`` XML document (``rx=roll, ry=pitch, rz=yaw``)."""
    if not math.isfinite(fps) or fps <= 0:
        raise ValueError(f"Invalid fps ({fps})")
    if not math.isfinite(speed) or speed <= 0:
        raise ValueError(f"Invalid export speed ({speed})")

    pos_interp = _hlae_interp(project.interpolation)
    rot_interp = _hlae_interp(project.interpolation)
    fov_interp = _hlae_interp(getattr(project, "lens_interpolation", project.interpolation))

    points: list[tuple[float, float, float, float, float, float, float, float]] = []
    warnings: list[str] = []

    if (
        not baked
        and project.keyframes
        and take is None
        and camera_data is None
        and not pov
        and not project.camera_cuts
    ):
        project.validate()
        has_lens = any(key.lens_scale is not None for key in project.keyframes)
        if any(key.source == "attach" for key in project.keyframes):
            warnings.append("Attach keys are currently unsupported; authored coordinates were exported.")
        if not has_lens:
            warnings.append("No captured lens, assuming a standard 90-degree lens.")
        for key in project.keyframes:
            lens_scale = key.lens_scale if key.lens_scale is not None else DEFAULT_LENS
            fov = horizontal_fov(lens_scale, key.aspect_ratio)
            pitch = channel_value(key, "pitch")
            yaw = channel_value(key, "yaw")
            roll = channel_value(key, "roll")
            points.append((
                _clean_zero(key.time / speed),
                _clean_zero(key.x),
                _clean_zero(key.y),
                _clean_zero(key.z),
                _clean_zero(roll),
                _clean_zero(pitch),
                _clean_zero(yaw),
                _clean_zero(fov),
            ))
    else:
        resolved = take if take is not None else load_take(
            project, fps, camera_data, speed, video_frames, pov
        )
        warnings = list(resolved.warnings)
        for frame in resolved.frames:
            pitch, yaw, roll = frame.angles
            points.append((
                _clean_zero(frame.time),
                _clean_zero(frame.position[0]),
                _clean_zero(frame.position[1]),
                _clean_zero(frame.position[2]),
                _clean_zero(roll),
                _clean_zero(pitch),
                _clean_zero(yaw),
                _clean_zero(frame.fov),
            ))

    lines = [
        '<?xml version="1.0" encoding="utf-8"?>',
        f'<campath positionInterp="{pos_interp}" rotationInterp="{rot_interp}" fovInterp="{fov_interp}">',
        "  <points>",
    ]
    for t, x, y, z, roll, pitch, yaw, fov in points:
        lines.append(
            f'    <p t="{number(t)}" x="{number(x)}" y="{number(y)}" z="{number(z)}" '
            f'rx="{number(roll)}" ry="{number(pitch)}" rz="{number(yaw)}" fov="{number(fov)}" />'
        )
    lines.append("  </points>")
    lines.append("</campath>")
    return "\n".join(lines) + "\n", warnings


def export_hlae_xml(project: Project, path: str | Path, fps: float = 60.0, **options) -> list[str]:
    xml_text, warnings = build_hlae_xml(project, fps, **options)
    write_script(path, xml_text)
    return warnings


def _parse_hlae_float(raw: str, label: str) -> float:
    try:
        value = float(raw)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"HLAE camera path has invalid {label}: {raw!r}") from exc
    if not math.isfinite(value):
        raise ValueError(f"HLAE camera path has non-finite {label}: {raw!r}")
    return value


def import_hlae_xml(
    source: str | Path,
    *,
    name: str | None = None,
    aspect_ratio: float = STANDARD_ASPECT,
    max_bytes: int = MAX_CAMERA_BYTES,
) -> Project:
    """Import an HLAE ``mirv_campath`` XML file or text into a validated Dolly ``Project``."""
    aspect = _finite(aspect_ratio, "Aspect ratio")
    if not ASPECT_MIN <= aspect <= ASPECT_MAX:
        raise ValueError(f"Aspect ratio must be between {ASPECT_MIN:g} and {ASPECT_MAX:g}.")
    if isinstance(max_bytes, bool) or not isinstance(max_bytes, int) or max_bytes <= 0:
        raise ValueError("max_bytes must be a positive integer.")

    default_name = "HLAE Camera"
    if isinstance(source, Path):
        with source.open("rb") as handle:
            raw = handle.read(max_bytes + 1)
        if not raw or len(raw) > max_bytes:
            raise ValueError(f"HLAE camera path is empty or exceeds the {max_bytes} byte limit.")
        try:
            text = raw.decode("utf-8-sig")
        except UnicodeDecodeError as exc:
            raise ValueError("HLAE camera path XML is not valid UTF-8.") from exc
        default_name = source.stem or default_name
    elif isinstance(source, str):
        if not source.lstrip().startswith("<") and not any(ch in source for ch in "\r\n\x00"):
            candidate = Path(source)
            if candidate.is_file():
                with candidate.open("rb") as handle:
                    raw = handle.read(max_bytes + 1)
                if not raw or len(raw) > max_bytes:
                    raise ValueError(f"HLAE camera path is empty or exceeds the {max_bytes} byte limit.")
                try:
                    text = raw.decode("utf-8-sig")
                except UnicodeDecodeError as exc:
                    raise ValueError("HLAE camera path XML is not valid UTF-8.") from exc
                default_name = candidate.stem or default_name
            else:
                encoded = source.encode("utf-8")
                if not encoded or len(encoded) > max_bytes:
                    raise ValueError(f"HLAE camera path is empty or exceeds the {max_bytes} byte limit.")
                text = source
        else:
            encoded = source.encode("utf-8")
            if not encoded or len(encoded) > max_bytes:
                raise ValueError(f"HLAE camera path is empty or exceeds the {max_bytes} byte limit.")
            text = source
    else:
        raise ValueError("HLAE camera source must be a Path or XML string.")

    if "\x00" in text:
        raise ValueError("HLAE camera path XML contains NUL bytes.")
    upper = text.upper()
    if "<!DOCTYPE" in upper or "<!ENTITY" in upper:
        raise ValueError("HLAE camera path XML with DOCTYPE or ENTITY declarations is not accepted.")

    try:
        root = ET.fromstring(text)
    except ET.ParseError as exc:
        raise ValueError(f"HLAE camera path XML could not be parsed: {exc}") from exc

    if root.tag.rsplit("}", 1)[-1].lower() != "campath":
        raise ValueError(f"HLAE camera path root element must be <campath>, got <{root.tag}>.")

    root_attrs = {key.lower(): value for key, value in root.attrib.items()}
    points_node = None
    for child in root:
        if child.tag.rsplit("}", 1)[-1].lower() == "points":
            points_node = child
            break
    if points_node is None:
        raise ValueError("HLAE camera path XML is missing a <points> block.")

    parsed: dict[float, tuple[float, float, float, float, float, float, float, float]] = {}
    point_count = 0
    for child in points_node:
        if child.tag.rsplit("}", 1)[-1].lower() != "p":
            continue
        point_count += 1
        if point_count > MAX_KEYS:
            raise ValueError(f"HLAE camera path exceeds the {MAX_KEYS:,} keyframe limit.")
        values = {key.lower(): value for key, value in child.attrib.items()}
        if "t" not in values:
            raise ValueError(f"HLAE camera keyframe {point_count} is missing required 't' attribute.")
        t = _parse_hlae_float(values["t"], "t")
        x = _parse_hlae_float(values["x"], "x") if "x" in values else 0.0
        y = _parse_hlae_float(values["y"], "y") if "y" in values else 0.0
        z = _parse_hlae_float(values["z"], "z") if "z" in values else 0.0
        fov = _parse_hlae_float(values["fov"], "fov") if "fov" in values else 90.0
        if not 1.0 < fov < 179.0:
            raise ValueError(f"HLAE camera keyframe {point_count} fov ({fov}) must be between 1 and 179 degrees.")
        lens_scale = math.tan(math.radians(fov) / 2.0) / aspect
        if not math.isfinite(lens_scale) or not 0.001 <= lens_scale <= 100.0:
            raise ValueError(f"HLAE camera keyframe {point_count} fov ({fov}) is outside supported lens range.")

        quat_keys = ("qw", "qx", "qy", "qz")
        has_any_quat = any(k in values for k in quat_keys)
        if has_any_quat:
            if not all(k in values for k in quat_keys):
                raise ValueError(
                    f"HLAE camera keyframe {point_count} must provide all four quaternion attributes (qw, qx, qy, qz)."
                )
            pitch, yaw, roll = _hlae_angles_from_quaternion(
                _parse_hlae_float(values["qw"], "qw"),
                _parse_hlae_float(values["qx"], "qx"),
                _parse_hlae_float(values["qy"], "qy"),
                _parse_hlae_float(values["qz"], "qz"),
            )
        else:
            roll = _parse_hlae_float(values["rx"], "rx") if "rx" in values else 0.0
            pitch = _parse_hlae_float(values["ry"], "ry") if "ry" in values else 0.0
            yaw = _parse_hlae_float(values["rz"], "rz") if "rz" in values else 0.0

        parsed[t] = (x, y, z, pitch, yaw, roll, fov, lens_scale)

    if not parsed:
        raise ValueError("HLAE camera path XML contains no <p> keyframes.")

    sorted_times = sorted(parsed)
    base_t = sorted_times[0]
    keyframes: list[Keyframe] = []
    for raw_t in sorted_times:
        rel_t = _clean_zero(raw_t - base_t)
        x, y, z, pitch, yaw, roll, fov, lens_scale = parsed[raw_t]
        kf = Keyframe(
            time=rel_t,
            x=x,
            y=y,
            z=z,
            pitch=pitch,
            yaw=yaw,
            roll=roll,
            fov=fov,
            aspect_ratio=aspect,
            lens_scale=lens_scale,
        )
        if keyframes and rel_t <= keyframes[-1].time:
            keyframes[-1] = kf
        else:
            keyframes.append(kf)

    pos_interp = "linear" if root_attrs.get("positioninterp", "").strip().lower() == "linear" else "smooth"
    fov_interp = "linear" if root_attrs.get("fovinterp", "").strip().lower() == "linear" else "smooth"
    proj_name = (name if name is not None else default_name).strip() or "HLAE Camera"
    project = Project(
        name=proj_name,
        interpolation=pos_interp,
        lens_interpolation=fov_interp,
        standard_aspect=aspect,
        keyframes=keyframes,
    )
    project.validate()
    return project


def export_camera_track_json(
    project: Project,
    path: str | Path,
    fps: float,
    *,
    speed: float = 1.0,
    video_frames: int | None = None,
    width: int = DEFAULT_COMP,
    height: int | None = None,
) -> dict:
    """Export an offline ``.camera-track.json`` file including Wave 2 metadata.

    Preserves standard ``deadlock-dolly-camera-track`` v2 fields alongside
    backward-compatible ``cut_attach`` (L1-08 / ``DLYCUT02``) metadata.
    """
    take = sample_camera(project, fps, speed, video_frames)
    w, h = width, height or comp_size(project.standard_aspect, width)[1]
    rows = [
        [
            f.frame,
            round(f.time, 6),
            round(f.phase, 6),
            round(f.position[0], 4),
            round(f.position[1], 4),
            round(f.position[2], 4),
            round(f.angles[0], 4),
            round(f.angles[1], 4),
            round(f.angles[2], 4),
            round(f.fov, 4),
            round(f.time, 6),
        ]
        for f in take.frames
    ]
    w2_cut_attach = getattr(project, "cut_attach", None) or getattr(project, "wave2_cut_attach", None)
    payload: dict = {
        "format": "deadlock-dolly-camera-track",
        "version": 2,
        "source": "authored",
        "complete": True,
        "fixed_step": True,
        "depth": False,
        "fps": float(fps),
        "width": int(w),
        "height": int(h),
        "frames_written": len(rows),
        "fields": list(CAMERA_FIELDS_V2),
        "frames": rows,
    }
    if take.cuts:
        payload["cuts"] = [[frame, name] for frame, name in take.cuts]
    if isinstance(w2_cut_attach, dict) and w2_cut_attach:
        payload["cut_attach"] = {str(k): dict(v) for k, v in w2_cut_attach.items()}
    elif isinstance(w2_cut_attach, list) and w2_cut_attach:
        payload["cut_attach"] = [dict(slot) for slot in w2_cut_attach]
    write_script(path, json.dumps(payload, indent=2) + "\n")
    return payload


def write_script(path: str | Path, script: str) -> None:
    import os
    import tempfile

    destination = Path(path)
    temporary: str | None = None
    try:
        with tempfile.NamedTemporaryFile(dir=destination.parent, prefix=f".{destination.name}.",
                                         suffix=".tmp", delete=False) as handle:
            temporary = handle.name
            handle.write(script.encode("utf-8"))
            handle.flush()
            os.fsync(handle.fileno())
        publish_new(temporary, destination)
    finally:
        if temporary is not None:
            try:
                Path(temporary).unlink(missing_ok=True)
            except OSError:
                pass


def number(value: float) -> str:
    return format(round(value, 6), ".10g")


def array(values) -> str:
    return "[" + ",".join(values) + "]"
