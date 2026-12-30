"""Zero-Phase Lookahead POV Smoothing (D1-1).

Extracts per-player POV view tracks from a Deadlock ``.dem`` via
``DollyReplayServer.exe views`` (inside ``process_job.run_in_job``), smooths
eye orientations using a strictly zero-phase symmetrized forward-backward SO(3)
quaternion filter, clamps geodesic deviation to ``limit_deg``, tightens around
weapon-fire and ability-cast ticks (``shot_lock``), adds optional zero-phase
step / landing / strafe-lean couplings, and publishes the ``DLYPVS01`` mmap
sidecar (``Local\\DeadlockDollyNative_<token>.pov_smooth``).
"""
from __future__ import annotations

from dataclasses import dataclass
import math
import mmap
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import threading
from typing import Sequence

from . import pov_smooth_wire
from .pov_smooth_wire import (
    MAX_SIDECAR_BYTES,
    MAX_SIDECAR_SAMPLES,
    PovSmoothConfig,
    pack_sidecar,
    sidecar_mapping_name,
)
from .process_job import HELPER_POOL, PARSER_MEMORY_LIMIT_BYTES, run_in_job
from .replay_stream import helper_path

VIEWS_MAGIC = b"DLYVWS01"
VIEWS_ABI = 1
VIEWS_HEADER = struct.Struct("<8sIf4I")
VIEWS_TRACK_HEADER = struct.Struct("<8I")
VIEWS_SAMPLE = struct.Struct("<i7fI")
VIEWS_EVENT = struct.Struct("<iI")

STATE_ALIVE = 1 << 0
STATE_CROUCHED = 1 << 1
STATE_ON_GROUND = 1 << 2
STATE_FIRED = 1 << 3
STATE_ABILITY_CAST = 1 << 4
STATE_CAMERA_VALID = 1 << 5

EVENT_WEAPON_FIRE = 1
EVENT_ABILITY_CAST = 2

_DEG_TO_RAD = math.pi / 180.0
_RAD_TO_DEG = 180.0 / math.pi
_DEFAULT_VIEWS_TIMEOUT = 120.0


class PovSmoothingError(RuntimeError):
    """Raised when extracting views or publishing a POV smoothing sidecar fails."""


@dataclass(frozen=True)
class RawViewSample:
    """One extracted per-tick player POV sample from DLYVWS01."""

    tick: int
    pitch: float
    yaw: float
    roll: float
    vx: float = 0.0
    vy: float = 0.0
    vz: float = 0.0
    ground_speed: float = 0.0
    state_flags: int = STATE_ALIVE | STATE_ON_GROUND | STATE_CAMERA_VALID


@dataclass(frozen=True)
class ViewEvent:
    """One weapon-fire or ability-cast event tick."""

    tick: int
    kind: int


@dataclass(frozen=True)
class PlayerViewTrack:
    """Chronologically sorted POV samples and combat events for one player slot."""

    slot: int
    pawn_index: int
    tick_rate: float
    first_tick: int
    last_tick: int
    samples: tuple[RawViewSample, ...]
    events: tuple[ViewEvent, ...] = ()


@dataclass(frozen=True)
class ViewBundle:
    """All player view tracks extracted from a single replay."""

    tick_rate: float
    first_tick: int
    last_tick: int
    tracks: dict[int, PlayerViewTrack]


def parse_views_bytes(data: bytes) -> ViewBundle:
    """Parse a DLYVWS01 binary view stream produced by DollyReplayServer views."""
    if len(data) < VIEWS_HEADER.size:
        raise PovSmoothingError("DLYVWS01 stream is truncated.")
    magic, abi, tick_rate, track_count, first_tick, last_tick, _flags = VIEWS_HEADER.unpack_from(data, 0)
    if magic != VIEWS_MAGIC or abi != VIEWS_ABI:
        raise PovSmoothingError("Unrecognized DLYVWS01 view stream header.")
    if not math.isfinite(tick_rate) or not 1.0 <= tick_rate <= 512.0:
        tick_rate = 64.0
    if track_count > 256:
        raise PovSmoothingError("DLYVWS01 track count exceeds limit.")

    tracks: dict[int, PlayerViewTrack] = {}
    pos = VIEWS_HEADER.size
    for _ in range(track_count):
        if pos + VIEWS_TRACK_HEADER.size > len(data):
            raise PovSmoothingError("DLYVWS01 track header is truncated.")
        slot, pawn_index, sample_count, event_count, t_first, t_last, _r0, _r1 = (
            VIEWS_TRACK_HEADER.unpack_from(data, pos)
        )
        pos += VIEWS_TRACK_HEADER.size
        samples_bytes = sample_count * VIEWS_SAMPLE.size
        events_bytes = event_count * VIEWS_EVENT.size
        if pos + samples_bytes + events_bytes > len(data):
            raise PovSmoothingError("DLYVWS01 track payload is truncated.")

        samples: list[RawViewSample] = []
        for _ in range(sample_count):
            tick, pitch, yaw, roll, vx, vy, vz, gs, sflags = VIEWS_SAMPLE.unpack_from(data, pos)
            pos += VIEWS_SAMPLE.size
            samples.append(RawViewSample(tick, pitch, yaw, roll, vx, vy, vz, gs, sflags))

        events: list[ViewEvent] = []
        for _ in range(event_count):
            etick, ekind = VIEWS_EVENT.unpack_from(data, pos)
            pos += VIEWS_EVENT.size
            events.append(ViewEvent(etick, ekind))

        tracks[slot] = PlayerViewTrack(
            slot=slot,
            pawn_index=pawn_index,
            tick_rate=float(tick_rate),
            first_tick=t_first,
            last_tick=t_last,
            samples=tuple(samples),
            events=tuple(events),
        )
    return ViewBundle(
        tick_rate=float(tick_rate),
        first_tick=first_tick,
        last_tick=last_tick,
        tracks=tracks,
    )


def read_views_file(path: str | Path) -> ViewBundle:
    """Read and parse a DLYVWS01 binary file from disk."""
    return parse_views_bytes(Path(path).read_bytes())


def extract_views(
    demo_path: str | Path,
    *,
    slot: int | None = None,
    helper: str | Path | None = None,
    timeout: float = _DEFAULT_VIEWS_TIMEOUT,
    cancel_event: threading.Event | None = None,
) -> ViewBundle:
    """Run ``DollyReplayServer.exe views`` in a memory-capped job and parse its output."""
    source = Path(demo_path)
    if not source.is_file():
        raise PovSmoothingError(f"Replay file not found: {source}")
    executable = Path(helper) if helper is not None else helper_path()
    if not executable.is_file():
        raise PovSmoothingError("DollyReplayServer.exe is not installed.")

    # Stage output into a private temporary file cleaned up on every exit path.
    tmp_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(prefix="dolly_views_", suffix=".bin", delete=False) as tmp:
            tmp_path = Path(tmp.name)

        cmd = [str(executable), "views", str(source), str(tmp_path)]
        if slot is not None and int(slot) > 0:
            cmd.extend(["--slot", str(int(slot))])

        flags = 0
        if os.name == "nt":
            flags = (
                getattr(subprocess, "CREATE_NO_WINDOW", 0)
                | getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)
            )
        try:
            proc = run_in_job(
                cmd,
                capture_output=True,
                timeout=timeout,
                creationflags=flags,
                memory_limit_bytes=PARSER_MEMORY_LIMIT_BYTES,
                cancel_event=cancel_event,
                helper_kind="go",
                pool=HELPER_POOL,
            )
        except subprocess.TimeoutExpired as exc:
            raise PovSmoothingError("POV view extraction timed out.") from exc
        except InterruptedError as exc:
            raise PovSmoothingError("POV view extraction was cancelled.") from exc
        except OSError as exc:
            raise PovSmoothingError(f"Failed to launch DollyReplayServer views: {exc}") from exc

        if getattr(proc, "memory_limit_exceeded", False):
            raise PovSmoothingError("POV view extraction exceeded its memory cap.")
        if proc.returncode != 0:
            raw_err = proc.stderr
            detail = (
                raw_err.decode("utf-8", "replace").strip()[:240]
                if isinstance(raw_err, bytes)
                else str(raw_err or "").strip()[:240]
            )
            raise PovSmoothingError(detail or f"DollyReplayServer views exited with code {proc.returncode}.")
        return read_views_file(tmp_path)
    finally:
        if tmp_path is not None:
            try:
                tmp_path.unlink(missing_ok=True)
            except OSError:
                pass


# -- Source 2 SO(3) quaternion math (R = Rz(yaw) * Ry(pitch) * Rx(roll)) ----------


def wrap180(deg: float) -> float:
    if not math.isfinite(deg):
        return 0.0
    return deg - 360.0 * math.floor((deg + 180.0) / 360.0)


def euler_to_quat(pitch_deg: float, yaw_deg: float, roll_deg: float) -> tuple[float, float, float, float]:
    """Convert Source 2 (pitch, yaw, roll) degrees to unit quaternion (x, y, z, w)."""
    if not (math.isfinite(pitch_deg) and math.isfinite(yaw_deg) and math.isfinite(roll_deg)):
        return (0.0, 0.0, 0.0, 1.0)
    hp = pitch_deg * (_DEG_TO_RAD * 0.5)
    hy = yaw_deg * (_DEG_TO_RAD * 0.5)
    hr = roll_deg * (_DEG_TO_RAD * 0.5)
    sp, cp = math.sin(hp), math.cos(hp)
    sy, cy = math.sin(hy), math.cos(hy)
    sr, cr = math.sin(hr), math.cos(hr)
    # q = q_z(yaw) * q_y(pitch) * q_x(roll)
    x = sr * cp * cy - cr * sp * sy
    y = cr * sp * cy + sr * cp * sy
    z = cr * cp * sy - sr * sp * cy
    w = cr * cp * cy + sr * sp * sy
    norm = math.sqrt(x * x + y * y + z * z + w * w)
    if not math.isfinite(norm) or norm <= 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    inv = 1.0 / norm
    return (x * inv, y * inv, z * inv, w * inv)


def quat_to_euler(q: tuple[float, float, float, float]) -> tuple[float, float, float]:
    """Convert unit quaternion (x, y, z, w) back to Source 2 (pitch, yaw, roll) degrees."""
    x, y, z, w = q
    if not (math.isfinite(x) and math.isfinite(y) and math.isfinite(z) and math.isfinite(w)):
        return (0.0, 0.0, 0.0)
    norm = math.sqrt(x * x + y * y + z * z + w * w)
    if not math.isfinite(norm) or norm <= 1e-12:
        return (0.0, 0.0, 0.0)
    inv = 1.0 / norm
    x, y, z, w = x * inv, y * inv, z * inv, w * inv

    sinp = max(-1.0, min(1.0, 2.0 * (w * y - x * z)))
    if sinp >= 1.0 - 1e-7:
        pitch = 90.0
        yaw = math.degrees(math.atan2(2.0 * (w * z - x * y), 1.0 - 2.0 * (x * x + z * z)))
        roll = 0.0
        return (pitch, wrap180(yaw), roll)
    if sinp <= -1.0 + 1e-7:
        pitch = -90.0
        yaw = math.degrees(math.atan2(2.0 * (w * z - x * y), 1.0 - 2.0 * (x * x + z * z)))
        roll = 0.0
        return (pitch, wrap180(yaw), roll)
    pitch = math.degrees(math.asin(sinp))
    yaw = math.degrees(math.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z)))
    roll = math.degrees(math.atan2(2.0 * (w * x + y * z), 1.0 - 2.0 * (x * x + y * y)))
    return (pitch, wrap180(yaw), wrap180(roll))


def quat_angle_deg(a: tuple[float, float, float, float], b: tuple[float, float, float, float]) -> float:
    """Shortest geodesic rotation angle in degrees between two unit quaternions."""
    dot = abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3])
    dot = min(1.0, max(0.0, dot))
    return 2.0 * math.degrees(math.acos(dot))


def quat_slerp(
    a: tuple[float, float, float, float],
    b: tuple[float, float, float, float],
    t: float,
) -> tuple[float, float, float, float]:
    """Shortest-arc spherical linear interpolation between unit quaternions."""
    if not math.isfinite(t):
        return a
    if t <= 0.0:
        return a
    if t >= 1.0:
        return b
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    if not (math.isfinite(ax) and math.isfinite(ay) and math.isfinite(az) and math.isfinite(aw)):
        return (0.0, 0.0, 0.0, 1.0)
    if not (math.isfinite(bx) and math.isfinite(by) and math.isfinite(bz) and math.isfinite(bw)):
        return a
    dot = ax * bx + ay * by + az * bz + aw * bw
    if dot < 0.0:
        bx, by, bz, bw = -bx, -by, -bz, -bw
        dot = -dot
    if dot > 0.999995:
        x = ax + (bx - ax) * t
        y = ay + (by - ay) * t
        z = az + (bz - az) * t
        w = aw + (bw - aw) * t
    else:
        theta = math.acos(min(1.0, dot))
        sin_t = math.sin(theta)
        w0 = math.sin((1.0 - t) * theta) / sin_t
        w1 = math.sin(t * theta) / sin_t
        x = ax * w0 + bx * w1
        y = ay * w0 + by * w1
        z = az * w0 + bz * w1
        w = aw * w0 + bw * w1
    inv = 1.0 / max(1e-12, math.sqrt(x * x + y * y + z * z + w * w))
    return (x * inv, y * inv, z * inv, w * inv)


def clamp_quat_deviation(
    raw_q: tuple[float, float, float, float],
    smooth_q: tuple[float, float, float, float],
    limit_deg: float,
) -> tuple[float, float, float, float]:
    """Clamp geodesic angle between raw_q and smooth_q to at most limit_deg."""
    if limit_deg <= 0.0:
        return raw_q
    if limit_deg >= 180.0:
        return smooth_q
    ang = quat_angle_deg(raw_q, smooth_q)
    if ang <= limit_deg or ang <= 1e-9:
        return smooth_q
    return quat_slerp(raw_q, smooth_q, limit_deg / ang)


def _smoothstep(edge0: float, edge1: float, x: float) -> float:
    if edge1 <= edge0:
        return 1.0 if x >= edge1 else 0.0
    u = max(0.0, min(1.0, (x - edge0) / (edge1 - edge0)))
    return u * u * (3.0 - 2.0 * u)


def _zero_phase_scalar(values: Sequence[float], ticks: Sequence[int], tick_rate: float, tau_s: float) -> list[float]:
    """O(N) exact zero-phase symmetrized forward-backward scalar low-pass filter."""
    n = len(values)
    if n <= 1 or tau_s <= 1e-6:
        return [float(v) for v in values]

    def _run_fwd(src: Sequence[float]) -> list[float]:
        out = [float(src[0])] * n
        for i in range(1, n):
            dt = max(1, ticks[i] - ticks[i - 1]) / tick_rate
            a = 1.0 - math.exp(-dt / tau_s)
            out[i] = out[i - 1] + (src[i] - out[i - 1]) * a
        return out

    def _run_bwd(src: Sequence[float]) -> list[float]:
        out = [float(src[-1])] * n
        for i in range(n - 2, -1, -1):
            dt = max(1, ticks[i + 1] - ticks[i]) / tick_rate
            a = 1.0 - math.exp(-dt / tau_s)
            out[i] = out[i + 1] + (src[i] - out[i + 1]) * a
        return out

    fb = _run_bwd(_run_fwd(values))
    bf = _run_fwd(_run_bwd(values))
    return [0.5 * (fb[i] + bf[i]) for i in range(n)]


def _shot_lock_weights(
    ticks: Sequence[int],
    event_ticks: Sequence[int],
    tick_rate: float,
    half_window_ms: float = 95.0,
) -> list[float]:
    """Compute a symmetric raised-cosine lock weight in [0, 1] peaking at event_ticks."""
    n = len(ticks)
    if n == 0 or not event_ticks:
        return [0.0] * n
    sorted_ev = sorted(set(int(t) for t in event_ticks))
    half_ticks = max(1.0, (half_window_ms / 1000.0) * tick_rate)
    weights = [0.0] * n
    ev_i = 0
    m = len(sorted_ev)
    for i, tk in enumerate(ticks):
        while ev_i + 1 < m and sorted_ev[ev_i + 1] <= tk:
            ev_i += 1
        dist = abs(tk - sorted_ev[ev_i])
        if ev_i + 1 < m:
            d_next = abs(sorted_ev[ev_i + 1] - tk)
            if d_next < dist:
                dist = d_next
        if dist < half_ticks:
            weights[i] = 0.5 * (1.0 + math.cos(math.pi * (dist / half_ticks)))
    return weights


def smooth_angles(
    samples: Sequence[RawViewSample],
    config: PovSmoothConfig,
    *,
    fire_ticks: Sequence[int] = (),
    cast_ticks: Sequence[int] = (),
    tick_rate: float | None = None,
) -> list[tuple[int, float, float, float]]:
    """Apply zero-phase lookahead quaternion smoothing to RawViewSample data.

    Returns ``[(tick, pitch, yaw, roll), ...]`` with strictly zero time lag:
    reversing the input sequence produces the exact reverse of the output
    sequence on any rotation trajectory.
    """
    config.validate()
    n = len(samples)
    if n == 0:
        return []
    rate = float(tick_rate if tick_rate is not None else config.tick_rate)
    if not math.isfinite(rate) or rate < 1.0:
        rate = 64.0

    # If disabled or zero amount, pass raw angles through verbatim.
    if not config.active:
        return [(s.tick, wrap180(s.pitch), wrap180(s.yaw), wrap180(s.roll)) for s in samples]

    ticks = [int(s.tick) for s in samples]
    raw_q = [euler_to_quat(s.pitch, s.yaw, s.roll) for s in samples]

    # Collect shot-lock event ticks from explicit lists and sample state flags.
    lock_ticks: list[int] = []
    if config.shot_lock and config.shot_strength > 1e-6:
        lock_ticks.extend(int(t) for t in fire_ticks)
        lock_ticks.extend(int(t) for t in cast_ticks)
        for s in samples:
            if s.state_flags & (STATE_FIRED | STATE_ABILITY_CAST):
                lock_ticks.append(s.tick)
    lock_env = _shot_lock_weights(ticks, lock_ticks, rate) if lock_ticks else [0.0] * n

    # Compute symmetric central angular speed (deg/s) for small_jitter and flick_guard.
    omega = [0.0] * n
    for i in range(n):
        speed_sum = 0.0
        parts = 0
        if i > 0:
            dt_prev = max(1, ticks[i] - ticks[i - 1]) / rate
            speed_sum += quat_angle_deg(raw_q[i - 1], raw_q[i]) / dt_prev
            parts += 1
        if i + 1 < n:
            dt_next = max(1, ticks[i + 1] - ticks[i]) / rate
            speed_sum += quat_angle_deg(raw_q[i], raw_q[i + 1]) / dt_next
            parts += 1
        if parts:
            omega[i] = speed_sum / parts

    # Derive symmetric per-sample effective time constant tau[i] in seconds.
    # For a forward-backward exponential cascade, effective width matches lookahead_ms.
    base_tau = (config.lookahead_ms / 1000.0) * config.amount * 0.5
    taus = [0.0] * n
    for i in range(n):
        tau = base_tau
        if config.small_jitter > 1e-6 and tau > 0.0:
            # Boost smoothing smoothly in the low-velocity micro-jitter band (< ~30 deg/s).
            jitter_boost = 1.0 + 1.6 * config.small_jitter * math.exp(-((omega[i] / 28.0) ** 2))
            tau *= jitter_boost
        if config.flick_guard > 1e-6 and tau > 0.0:
            # Preserve intentional fast flicks (> ~100 deg/s) symmetrically.
            flick = _smoothstep(90.0, 420.0, omega[i])
            tau *= max(0.05, 1.0 - 0.90 * config.flick_guard * flick)
        if config.shot_lock and lock_env[i] > 0.0 and tau > 0.0:
            tau *= max(0.04, 1.0 - 0.85 * config.shot_strength * lock_env[i])
        taus[i] = tau

    # Symmetrized forward-backward SO(3) SLERP:
    # Pass A = Bwd(Fwd(q)), Pass B = Fwd(Bwd(q)), output = slerp(A, B, 0.5).
    # Guaranteed strictly time-reversal symmetric (zero phase shift) even when tau[i] varies.
    if base_tau > 1e-6 and n > 1:
        def _fwd(src: Sequence[tuple[float, float, float, float]]) -> list[tuple[float, float, float, float]]:
            out = [src[0]] * n
            for i in range(1, n):
                tau_edge = 0.5 * (taus[i - 1] + taus[i])
                if tau_edge <= 1e-6:
                    out[i] = src[i]
                else:
                    dt = max(1, ticks[i] - ticks[i - 1]) / rate
                    a = 1.0 - math.exp(-dt / tau_edge)
                    out[i] = quat_slerp(out[i - 1], src[i], a)
            return out

        def _bwd(src: Sequence[tuple[float, float, float, float]]) -> list[tuple[float, float, float, float]]:
            out = [src[-1]] * n
            for i in range(n - 2, -1, -1):
                tau_edge = 0.5 * (taus[i] + taus[i + 1])
                if tau_edge <= 1e-6:
                    out[i] = src[i]
                else:
                    dt = max(1, ticks[i + 1] - ticks[i]) / rate
                    a = 1.0 - math.exp(-dt / tau_edge)
                    out[i] = quat_slerp(out[i + 1], src[i], a)
            return out

        q_fb = _bwd(_fwd(raw_q))
        q_bf = _fwd(_bwd(raw_q))
        smooth_q = [quat_slerp(q_fb[i], q_bf[i], 0.5) for i in range(n)]
    else:
        smooth_q = list(raw_q)

    # Apply direct shot-lock convergence toward exact raw aim at firing/cast ticks.
    if config.shot_lock and config.shot_strength > 1e-6 and lock_ticks:
        for i in range(n):
            pull = config.shot_strength * lock_env[i]
            if pull > 1e-6:
                smooth_q[i] = quat_slerp(smooth_q[i], raw_q[i], min(1.0, pull))

    # Optional zero-phase locomotion micro-couplings (steps, landing, strafe lean).
    add_pitch = [0.0] * n
    add_roll = [0.0] * n
    if config.steps > 1e-6:
        raw_speed = [
            (s.ground_speed if math.isfinite(s.ground_speed) else 0.0) if (s.state_flags & STATE_ON_GROUND) else 0.0
            for s in samples
        ]
        filt_speed = _zero_phase_scalar(raw_speed, ticks, rate, 0.08)
        stride_phase = 0.0
        for i in range(n):
            if i > 0:
                dt = max(1, ticks[i] - ticks[i - 1]) / rate
                stride_phase += (filt_speed[i] / 145.0) * dt * math.pi
            amp = config.steps * min(1.5, filt_speed[i] / 280.0)
            if amp > 1e-4:
                add_pitch[i] += amp * 0.45 * math.sin(2.0 * stride_phase)
                add_roll[i] += amp * 0.55 * math.sin(stride_phase)

    if config.landing > 1e-6:
        landings: list[tuple[int, float]] = []
        for i in range(1, n):
            was_air = (samples[i - 1].state_flags & STATE_ON_GROUND) == 0
            now_gnd = (samples[i].state_flags & STATE_ON_GROUND) != 0
            if was_air and now_gnd and samples[i - 1].vz < -120.0:
                mag = min(1.0, abs(samples[i - 1].vz) / 520.0)
                landings.append((ticks[i], config.landing * 3.0 * mag))
        if landings:
            # Tick-rate independent smooth Gaussian landing dip (sigma = 55 ms).
            sigma_ticks = max(1.0, 0.055 * rate)
            radius_ticks = int(math.ceil(3.5 * sigma_ticks))
            inv_2s2 = 0.5 / (sigma_ticks * sigma_ticks)
            ev_idx = 0
            m_land = len(landings)
            for i, tk in enumerate(ticks):
                while ev_idx + 1 < m_land and landings[ev_idx][0] + radius_ticks < tk:
                    ev_idx += 1
                j = ev_idx
                while j < m_land and landings[j][0] - radius_ticks <= tk:
                    dt_ticks = tk - landings[j][0]
                    if abs(dt_ticks) <= radius_ticks:
                        add_pitch[i] += landings[j][1] * math.exp(-(dt_ticks * dt_ticks) * inv_2s2)
                    j += 1

    if config.lean > 1e-6:
        raw_lat = [0.0] * n
        for i, s in enumerate(samples):
            yaw_rad = math.radians(s.yaw if math.isfinite(s.yaw) else 0.0)
            vx = s.vx if math.isfinite(s.vx) else 0.0
            vy = s.vy if math.isfinite(s.vy) else 0.0
            # Source 2 right vector in XY plane: (sin(yaw), -cos(yaw))
            v_right = vx * math.sin(yaw_rad) - vy * math.cos(yaw_rad)
            raw_lat[i] = math.tanh(v_right / 280.0) * 4.5 * config.lean
        filt_lat = _zero_phase_scalar(raw_lat, ticks, rate, 0.11)
        for i in range(n):
            add_roll[i] += filt_lat[i]

    # Combine micro-couplings and enforce hard geodesic limit_deg clamp from raw_q.
    result: list[tuple[int, float, float, float]] = []
    has_micro = config.steps > 1e-6 or config.landing > 1e-6 or config.lean > 1e-6
    for i in range(n):
        q_out = smooth_q[i]
        if has_micro and (abs(add_pitch[i]) > 1e-6 or abs(add_roll[i]) > 1e-6):
            p, y, r = quat_to_euler(q_out)
            q_out = euler_to_quat(max(-89.0, min(89.0, p + add_pitch[i])), y, wrap180(r + add_roll[i]))
        q_out = clamp_quat_deviation(raw_q[i], q_out, config.limit_deg)
        p, y, r = quat_to_euler(q_out)
        result.append((ticks[i], p, y, r))
    return result


def smooth_pov_track(
    track: PlayerViewTrack,
    config: PovSmoothConfig,
) -> list[tuple[int, float, float, float]]:
    """Smooth one extracted PlayerViewTrack into up to MAX_SIDECAR_SAMPLES samples."""
    fire_ticks = [ev.tick for ev in track.events if ev.kind == EVENT_WEAPON_FIRE]
    cast_ticks = [ev.tick for ev in track.events if ev.kind == EVENT_ABILITY_CAST]
    smoothed = smooth_angles(
        track.samples,
        config,
        fire_ticks=fire_ticks,
        cast_ticks=cast_ticks,
        tick_rate=track.tick_rate,
    )
    if len(smoothed) > MAX_SIDECAR_SAMPLES:
        # Uniform stride preserves the full match span within the 131,072-sample cap.
        step = (len(smoothed) - 1) / (MAX_SIDECAR_SAMPLES - 1)
        smoothed = [smoothed[int(round(i * step))] for i in range(MAX_SIDECAR_SAMPLES)]
    return smoothed


class PovSmoothSidecar:
    """Seqlocked Windows mmap publisher for ``Local\\DeadlockDollyNative_<token>.pov_smooth``."""

    def __init__(self, token: str) -> None:
        self.token = str(token)
        self._mapping: mmap.mmap | None = None
        self._sequence: int = 0
        self._generation: int = 0
        self._last_payload: bytes = b""

    @property
    def mapping_name(self) -> str:
        return sidecar_mapping_name(self.token)

    @property
    def sequence(self) -> int:
        return self._sequence

    @property
    def generation(self) -> int:
        return self._generation

    @property
    def last_payload(self) -> bytes:
        return self._last_payload

    def _next_even_seq(self) -> int:
        nxt = (self._sequence + 2) & 0xFFFFFFFF
        return 2 if nxt == 0 else nxt

    @staticmethod
    def _write_seq(mapping: mmap.mmap, value: int) -> None:
        mapping[8:12] = struct.pack("<I", value & 0xFFFFFFFF)

    def publish(
        self,
        samples: Sequence[tuple[int, float, float, float]],
        *,
        target_slot: int = 0,
        tick_rate: float = 60.0,
    ) -> dict[str, int | float | str]:
        """Publish smoothed samples into the DLYPVS01 sidecar and return wire metadata."""
        capped = samples[:MAX_SIDECAR_SAMPLES]
        seq = self._next_even_seq()
        first_tick = max(0, int(capped[0][0])) if capped else 0
        last_tick = max(0, int(capped[-1][0])) if capped else 0
        payload = pack_sidecar(
            capped,
            sequence=seq,
            target_slot=target_slot,
            first_tick=first_tick,
            tick_rate=tick_rate,
        )
        self._last_payload = payload

        if os.name == "nt" and self.token:
            mapping = self._mapping
            if mapping is None or len(mapping) < len(payload):
                if mapping is not None:
                    try:
                        mapping.close()
                    except OSError:
                        pass
                alloc = min(
                    MAX_SIDECAR_BYTES,
                    max(65536, ((len(payload) + 65535) // 65536) * 65536),
                )
                mapping = mmap.mmap(-1, alloc, tagname=self.mapping_name, access=mmap.ACCESS_WRITE)
                self._mapping = mapping
            self._write_seq(mapping, seq - 1)
            mapping[:8] = payload[:8]
            mapping[12:len(payload)] = payload[12:]
            self._write_seq(mapping, seq)

        self._sequence = seq
        self._generation = (self._generation + 1) & 0xFFFFFFFF
        return {
            "sequence": seq,
            "target_slot": int(target_slot),
            "curve_generation": self._generation,
            "sample_count": len(capped),
            "first_tick": first_tick,
            "last_tick": last_tick,
            "tick_rate": float(tick_rate),
            "sidecar_token": self.token,
        }

    def config_with_sidecar(self, config: PovSmoothConfig, meta: dict[str, int | float | str]) -> PovSmoothConfig:
        """Return config updated with published sidecar bounds and generation."""
        from dataclasses import replace as _replace
        ready = int(meta["sample_count"]) > 0
        slot = int(meta["target_slot"]) if "target_slot" in meta else config.target_slot
        return _replace(
            config,
            lookahead_ready=ready,
            use_sidecar=ready,
            target_slot=slot,
            sample_count=int(meta["sample_count"]),
            first_tick=int(meta["first_tick"]),
            last_tick=int(meta["last_tick"]),
            tick_rate=float(meta["tick_rate"]),
            curve_generation=int(meta["curve_generation"]),
            sidecar_token=str(meta["sidecar_token"])[:31],
        ).validate()

    def close(self) -> None:
        mapping = self._mapping
        if mapping is None:
            return
        try:
            seq = self._next_even_seq()
            self._write_seq(mapping, seq - 1)
            mapping[:8] = b"\x00" * 8
            self._write_seq(mapping, seq)
            self._sequence = seq
        except Exception:
            pass
        finally:
            self._mapping = None
            try:
                mapping.close()
            except Exception:
                pass

    def __enter__(self) -> "PovSmoothSidecar":
        return self

    def __exit__(self, *_exc) -> bool:
        self.close()
        return False
