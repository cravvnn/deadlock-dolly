"""S2FM-style Feathered Curve Sculpting & 6 SO(3) Quaternion Filters.

Bit-for-bit Python mirror of ``native/include/dolly_curve_sculpt.hpp`` and
``native/src/dolly_curve_sculpt.cpp`` so the 60 fps live C++ preview in the
Kara Curves dock produces the exact same result as the atomic Python Undo commit.
"""
from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Sequence

from . import anim_layers

FALLOFF_KINDS = ("smoothstep", "linear", "ease_in", "ease_out", "bell")
FILTER_KINDS = (
    "frechet_smooth",
    "jitter",
    "geodesic_rdp",
    "round",
    "blend_default",
    "blend_playhead",
)
SCULPT_TARGETS = ("camera", "move", "bone", "face")

FACE_LR_CHANNELS = (
    "blink_delta", "smile_delta", "brows_delta", "squint_delta",
    "cheek_l", "cheek_r", "upper_lip", "lower_lip",
)

_DEG_TO_RAD = math.pi / 180.0
_RAD_TO_DEG = 180.0 / math.pi


@dataclass(frozen=True)
class FeatherWindow:
    t0: float = 0.0
    t1: float = 0.25
    t2: float = 0.75
    t3: float = 1.0
    falloff: str = "smoothstep"


def _clamp01(v: float) -> float:
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else float(v))


def _shape(u: float, kind: str) -> float:
    u = _clamp01(u)
    if kind == "linear":
        return u
    if kind == "ease_in":
        return u * u
    if kind == "ease_out":
        return 1.0 - (1.0 - u) * (1.0 - u)
    if kind == "bell":
        return 0.5 - 0.5 * math.cos(math.pi * u)
    return u * u * (3.0 - 2.0 * u)


def feather_weight(t: float, window: FeatherWindow) -> float:
    t0 = min(window.t0, window.t1)
    t1 = max(window.t0, window.t1)
    t2 = max(t1, window.t2)
    t3 = max(t2, window.t3)
    if t <= t0 or t >= t3:
        return 0.0
    if t >= t1 and t <= t2:
        return 1.0
    if t < t1:
        span = t1 - t0
        return 1.0 if span <= 1e-9 else _shape((t - t0) / span, window.falloff)
    span = t3 - t2
    return 1.0 if span <= 1e-9 else _shape((t3 - t) / span, window.falloff)


def unwrap_euler_deg(euler_samples: list[list[float]]) -> list[list[float]]:
    """Continuous Euler unwrap along a sequence of [pitch, yaw, roll] samples
    so Curves dock never shows ±180 deg wrap jumps."""
    out = [list(s) for s in euler_samples]
    for i in range(1, len(out)):
        for axis in range(3):
            diff = out[i][axis] - out[i - 1][axis]
            while diff > 180.0:
                out[i][axis] -= 360.0
                diff -= 360.0
            while diff < -180.0:
                out[i][axis] += 360.0
                diff += 360.0
    return out


def _dot_q(a: tuple[float, float, float, float], b: tuple[float, float, float, float]) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]


def _normalize_q(q: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    length = math.sqrt(_dot_q(q, q))
    if length <= 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    return (q[0] / length, q[1] / length, q[2] / length, q[3] / length)


def geodesic_angle_rad(a: tuple[float, float, float, float],
                       b: tuple[float, float, float, float]) -> float:
    d = abs(_dot_q(_normalize_q(a), _normalize_q(b)))
    return 2.0 * math.acos(min(1.0, max(0.0, d)))


def _frechet_mean(quats: Sequence[tuple[float, float, float, float]],
                  weights: Sequence[float]) -> tuple[float, float, float, float]:
    if not quats:
        return (0.0, 0.0, 0.0, 1.0)
    mean = _normalize_q(quats[0])
    for _ in range(6):
        acc_x = acc_y = acc_z = w_sum = 0.0
        inv_m = (-mean[0], -mean[1], -mean[2], mean[3])
        for q_raw, w in zip(quats, weights):
            if w <= 0.0:
                continue
            q = _normalize_q(q_raw)
            if _dot_q(q, mean) < 0.0:
                q = (-q[0], -q[1], -q[2], -q[3])
            rel = anim_layers.quat_mul(inv_m, q)
            v_len = math.sqrt(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2])
            if v_len > 1e-7:
                theta = 2.0 * math.atan2(v_len, max(-1.0, min(1.0, rel[3])))
                s = (theta / v_len) * w
                acc_x += rel[0] * s
                acc_y += rel[1] * s
                acc_z += rel[2] * s
            w_sum += w
        if w_sum <= 1e-9:
            break
        acc_x /= w_sum
        acc_y /= w_sum
        acc_z /= w_sum
        step_angle = math.sqrt(acc_x * acc_x + acc_y * acc_y + acc_z * acc_z)
        if step_angle < 1e-6:
            break
        half = 0.5 * step_angle
        s = math.sin(half) / step_angle
        delta = (acc_x * s, acc_y * s, acc_z * s, math.cos(half))
        mean = anim_layers.quat_mul(mean, delta)
    return mean


def _hash_signed(seed: int, index: int, channel: int) -> float:
    x = (seed ^ ((index * 0x9E3779B1) & 0xFFFFFFFF) ^ ((channel * 0x85EBCA6B) & 0xFFFFFFFF)) & 0xFFFFFFFF
    x ^= (x >> 16)
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x ^= (x >> 15)
    x = (x * 0x846CA68B) & 0xFFFFFFFF
    x ^= (x >> 16)
    return (float(x & 0xFFFFFF) / float(0x800000)) - 1.0


def _rdp_quat(samples: list[tuple[float, tuple[float, float, float, float]]],
              lo: int, hi: int, tol_rad: float, keep: list[bool]) -> None:
    if hi <= lo + 1:
        return
    t_lo, q_lo = samples[lo]
    t_hi, q_hi = samples[hi]
    span = t_hi - t_lo
    max_err = -1.0
    max_idx = lo
    for i in range(lo + 1, hi):
        u = (samples[i][0] - t_lo) / span if span > 1e-9 else 0.0
        interp = anim_layers.quat_slerp(q_lo, q_hi, u)
        err = geodesic_angle_rad(samples[i][1], interp)
        if err > max_err:
            max_err = err
            max_idx = i
    if max_err > tol_rad and max_idx > lo:
        keep[max_idx] = True
        _rdp_quat(samples, lo, max_idx, tol_rad, keep)
        _rdp_quat(samples, max_idx, hi, tol_rad, keep)


def _rdp_scalar(samples: list[tuple[float, float]], lo: int, hi: int,
                tol: float, keep: list[bool]) -> None:
    if hi <= lo + 1:
        return
    t_lo, v_lo = samples[lo]
    t_hi, v_hi = samples[hi]
    span = t_hi - t_lo
    max_err = -1.0
    max_idx = lo
    for i in range(lo + 1, hi):
        u = (samples[i][0] - t_lo) / span if span > 1e-9 else 0.0
        interp = v_lo + (v_hi - v_lo) * u
        err = abs(samples[i][1] - interp)
        if err > max_err:
            max_err = err
            max_idx = i
    if max_err > tol and max_idx > lo:
        keep[max_idx] = True
        _rdp_scalar(samples, lo, max_idx, tol, keep)
        _rdp_scalar(samples, max_idx, hi, tol, keep)


def _sample_quat_at(samples: list[tuple[float, tuple[float, float, float, float]]],
                    time_s: float) -> tuple[float, float, float, float]:
    if not samples:
        return (0.0, 0.0, 0.0, 1.0)
    if time_s <= samples[0][0]:
        return samples[0][1]
    if time_s >= samples[-1][0]:
        return samples[-1][1]
    for i in range(len(samples) - 1):
        if samples[i][0] <= time_s <= samples[i + 1][0]:
            span = samples[i + 1][0] - samples[i][0]
            u = (time_s - samples[i][0]) / span if span > 1e-9 else 0.0
            return anim_layers.quat_slerp(samples[i][1], samples[i + 1][1], u)
    return samples[-1][1]


def _sample_scalar_at(samples: list[tuple[float, float]], time_s: float) -> float:
    if not samples:
        return 0.0
    if time_s <= samples[0][0]:
        return samples[0][1]
    if time_s >= samples[-1][0]:
        return samples[-1][1]
    for i in range(len(samples) - 1):
        if samples[i][0] <= time_s <= samples[i + 1][0]:
            span = samples[i + 1][0] - samples[i][0]
            u = (time_s - samples[i][0]) / span if span > 1e-9 else 0.0
            return samples[i][1] + (samples[i + 1][1] - samples[i][1]) * u
    return samples[-1][1]


def apply_quat_filter(
    samples: list[tuple[float, tuple[float, float, float, float]]],
    filter_kind: str,
    window: FeatherWindow,
    strength: float,
    *,
    playhead_time: float = 0.0,
    seed: int = 1337,
) -> tuple[list[tuple[float, tuple[float, float, float, float]]], list[int]]:
    """Apply one of the 6 SO(3) filters over `window`. Returns `(result, kept_indices)`."""
    n = len(samples)
    if n == 0:
        return [], []
    if filter_kind == "geodesic_rdp":
        tol_deg = max(0.1, min(30.0, float(strength)))
        tol_rad = tol_deg * _DEG_TO_RAD
        keep = [False] * n
        first_in = n
        last_in = 0
        for i, (t, _q) in enumerate(samples):
            if feather_weight(t, window) <= 1e-5:
                keep[i] = True
            else:
                if first_in == n:
                    first_in = i
                last_in = i
        if first_in < n:
            keep[first_in] = True
            keep[last_in] = True
            _rdp_quat(samples, first_in, last_in, tol_rad, keep)
        kept = [i for i, k in enumerate(keep) if k]
        return [samples[i] for i in kept], kept

    alpha_scale = _clamp01(float(strength))
    ref_q = _sample_quat_at(samples, playhead_time) if filter_kind == "blend_playhead" else (0.0, 0.0, 0.0, 1.0)
    out = list(samples)
    for i, (t, q_cur) in enumerate(samples):
        fw = feather_weight(t, window)
        if fw <= 1e-6:
            continue
        w = fw * alpha_scale
        if filter_kind == "frechet_smooth":
            radius = max(1, min(6, int(round(1.0 + alpha_scale * 4.0))))
            lo = max(0, i - radius)
            hi = min(n - 1, i + radius)
            nbrs = []
            wts = []
            sigma = max(0.75, radius * 0.6)
            for j in range(lo, hi + 1):
                d = float(j - i)
                nbrs.append(samples[j][1])
                wts.append(math.exp(-0.5 * (d * d) / (sigma * sigma)))
            avg = _frechet_mean(nbrs, wts)
            out[i] = (t, anim_layers.quat_slerp(q_cur, avg, fw))
        elif filter_kind == "jitter":
            amp_deg = float(strength) * 15.0 * fw
            dp = _hash_signed(seed, i, 1) * amp_deg
            dy = _hash_signed(seed, i, 2) * amp_deg
            dr = _hash_signed(seed, i, 3) * amp_deg
            dq = anim_layers.euler_deg_to_quat(dp, dy, dr)
            out[i] = (t, anim_layers.quat_mul(q_cur, dq))
        elif filter_kind == "round":
            p, y, r = anim_layers.quat_to_euler_deg(q_cur)
            step = max(1.0, min(45.0, float(strength) * 15.0))
            qp = round(p / step) * step
            qy = round(y / step) * step
            qr = round(r / step) * step
            q_snap = anim_layers.euler_deg_to_quat(qp, qy, qr)
            out[i] = (t, anim_layers.quat_slerp(q_cur, q_snap, fw))
        elif filter_kind in ("blend_default", "blend_playhead"):
            out[i] = (t, anim_layers.quat_slerp(q_cur, ref_q, w))
    return out, list(range(n))


def apply_scalar_filter(
    samples: list[tuple[float, float]],
    filter_kind: str,
    window: FeatherWindow,
    strength: float,
    *,
    default_value: float = 0.0,
    playhead_time: float = 0.0,
    seed: int = 1337,
) -> tuple[list[tuple[float, float]], list[int]]:
    n = len(samples)
    if n == 0:
        return [], []
    if filter_kind == "geodesic_rdp":
        tol = max(0.05, min(50.0, float(strength)))
        keep = [False] * n
        first_in = n
        last_in = 0
        for i, (t, _v) in enumerate(samples):
            if feather_weight(t, window) <= 1e-5:
                keep[i] = True
            else:
                if first_in == n:
                    first_in = i
                last_in = i
        if first_in < n:
            keep[first_in] = True
            keep[last_in] = True
            _rdp_scalar(samples, first_in, last_in, tol, keep)
        kept = [i for i, k in enumerate(keep) if k]
        return [samples[i] for i in kept], kept

    alpha_scale = _clamp01(float(strength))
    ref_v = _sample_scalar_at(samples, playhead_time) if filter_kind == "blend_playhead" else float(default_value)
    out = list(samples)
    for i, (t, v_cur) in enumerate(samples):
        fw = feather_weight(t, window)
        if fw <= 1e-6:
            continue
        w = fw * alpha_scale
        if filter_kind == "frechet_smooth":
            radius = max(1, min(6, int(round(1.0 + alpha_scale * 4.0))))
            lo = max(0, i - radius)
            hi = min(n - 1, i + radius)
            sigma = max(0.75, radius * 0.6)
            acc = w_sum = 0.0
            for j in range(lo, hi + 1):
                d = float(j - i)
                gw = math.exp(-0.5 * (d * d) / (sigma * sigma))
                acc += samples[j][1] * gw
                w_sum += gw
            avg = acc / w_sum if w_sum > 1e-9 else v_cur
            out[i] = (t, v_cur + (avg - v_cur) * fw)
        elif filter_kind == "jitter":
            amp = float(strength) * 10.0 * fw
            out[i] = (t, v_cur + _hash_signed(seed, i, 7) * amp)
        elif filter_kind == "round":
            step = max(0.5, min(25.0, float(strength) * 10.0))
            snapped = round(v_cur / step) * step
            out[i] = (t, v_cur + (snapped - v_cur) * fw)
        elif filter_kind in ("blend_default", "blend_playhead"):
            out[i] = (t, v_cur + (ref_v - v_cur) * w)
    return out, list(range(n))


def pack_curve_sculpt_word(
    target_kind: int,
    filter_kind: int,
    falloff_kind: int,
    channel_idx: int,
    strength: float,
) -> int:
    """Pack ``SceneCurveSculpt`` (Action 276) ``pose[0]`` uint32 bitfield."""
    scale = 100.0 if int(filter_kind) == 2 else 1000.0
    milli = max(0, min(4095, int(round(float(strength) * scale))))
    return (
        (int(target_kind) & 0xF)
        | ((int(filter_kind) & 0xF) << 4)
        | ((int(falloff_kind) & 0xF) << 8)
        | ((int(channel_idx) & 0xFF) << 12)
        | ((milli & 0xFFF) << 20)
    )


def unpack_curve_sculpt_word(word: int) -> tuple[int, int, int, int, float]:
    """Unpack ``SceneCurveSculpt`` ``pose[0]`` into
    ``(target_kind, filter_kind, falloff_kind, channel_idx, strength)``."""
    bits = int(word)
    target_kind = bits & 0xF
    filter_kind = (bits >> 4) & 0xF
    falloff_kind = (bits >> 8) & 0xF
    channel_idx = (bits >> 12) & 0xFF
    strength_milli = (bits >> 20) & 0xFFF
    strength = (strength_milli / 100.0) if filter_kind == 2 else (strength_milli / 1000.0)
    return target_kind, filter_kind, falloff_kind, channel_idx, strength
