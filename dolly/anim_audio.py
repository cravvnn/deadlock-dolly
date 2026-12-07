"""Anim timeline audio track: model, waveform, beats, markers and live playback.

The project stores one optional music / dialogue track beside the Anim
timeline as ``project["anim_audio"]``, omitted while it holds neither a file
nor a marker, so older shots load (and save) exactly as before::

    {"path": "C:/music/take.wav", "name": "take.wav", "duration_s": 32.5,
     "offset_s": 0.0, "gain_db": 0.0, "muted": false, "snap_beats": true,
     "include_in_export": false, "bpm": 120.0, "beats": [0.5, 1.0, ...],
     "markers": [{"time_s": 4.0, "label": "Drop"}],
     "waveform_peaks": [0.12, 0.8, ...]}

Times in ``beats`` are seconds into the audio file; ``offset_s`` places the
file on the Anim timeline (timeline time = audio time + ``offset_s``).
``markers`` are timeline times, so a marker placed without any audio keeps its
spot when a file is added later.

Decoding reuses :func:`dolly.audio_lipsync.load_audio_mono` (``.wav`` natively,
other formats through Dolly's FFmpeg). Beat detection is pure standard
library: a 10 ms energy envelope, its positive flux as the novelty curve,
adaptive-threshold onset picking, tempo autocorrelation over 60-190 BPM and a
phase-aligned beat grid snapped onto the strong onsets.

The editing helpers return new validated dicts (the project keeps the previous
one for Undo). :class:`AnimAudioPlayer` plays the track in sync with the Anim
playhead through ``winmm`` ``waveOut`` and no-ops off Windows or without an
audio device.
"""
from __future__ import annotations

from array import array
import atexit
import ctypes
import math
from pathlib import Path
import sys
import threading
import time
import weakref

from . import audio_lipsync, rig_pose

DURATION_MAX = 3600.0
OFFSET_RANGE = (-600.0, 3600.0)
GAIN_RANGE = (-36.0, 12.0)
BPM_RANGE = (40.0, 240.0)
TEMPO_SEARCH = (60.0, 190.0)
MAX_BEATS = 512
MAX_MARKERS = 64
MARKER_LABEL_MAX = 32
MAX_PEAKS = 256
MARKER_SAME_TIME = 0.05
SNAP_THRESHOLD = 0.12
TIME_LIMIT = 4200.0  # any stored time (offset + duration) stays inside this

HOP_S = 0.01
_FIELDS = ("path", "name", "duration_s", "offset_s", "gain_db", "muted", "snap_beats",
           "include_in_export", "bpm", "beats", "markers", "waveform_peaks")
_FLAGS = ("muted", "snap_beats", "include_in_export")
# Face detail values that read as expression (gaze and head follow do not).
_FACE_ACTIVITY_SKIP = frozenset(("look_at", "head_follow", "eye_yaw", "eye_pitch", "preset"))
# face_lr carries Face Capture's left / right splits (blink, smile, brows, cheeks, lips).
_FACE_GROUPS = ("face", "face_expr", "face_lr", "facs", "morphs")


class AnimAudioError(RuntimeError):
    """The audio file cannot be read or analyzed."""


# --------------------------------------------------------------------------- validation


def _finite(value, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{label} must be a number")
    value = float(value)
    if not math.isfinite(value):
        raise ValueError(f"{label} must be finite")
    return value


def _clamped(value, low: float, high: float, label: str) -> float:
    return min(high, max(low, _finite(value, label)))


def _label(value, label: str) -> str:
    if not isinstance(value, str):
        raise ValueError(f"{label} must be text")
    text = "".join(ch for ch in value if ch >= " " and not "\ud800" <= ch <= "\udfff").strip()
    return text[:MARKER_LABEL_MAX]


def _times(values, label: str, limit: int, low: float, high: float) -> list[float]:
    if not isinstance(values, (list, tuple)):
        raise ValueError(f"{label} must be a list")
    out = sorted({round(_clamped(v, low, high, label), 4) for v in values})
    deduped: list[float] = []
    for t in out:
        if not deduped or t - deduped[-1] > 1e-3:
            deduped.append(t + 0.0)
    return deduped[:limit]


def _markers(values) -> list[dict]:
    if not isinstance(values, (list, tuple)):
        raise ValueError("Audio markers must be a list")
    rows = []
    for i, raw in enumerate(values):
        if not isinstance(raw, dict):
            raise ValueError(f"Audio marker {i} must be an object")
        extra = set(raw) - {"time_s", "label"}
        if extra:
            raise ValueError(f"Audio marker {i} has unknown fields: {', '.join(sorted(extra))}")
        if "time_s" not in raw:
            raise ValueError(f"Audio marker {i} is missing its time")
        t = round(_clamped(raw["time_s"], 0.0, TIME_LIMIT, f"Audio marker {i} time"), 4) + 0.0
        rows.append({"time_s": t, "label": _label(raw.get("label", ""), f"Audio marker {i} label")})
    rows.sort(key=lambda row: row["time_s"])
    merged: list[dict] = []
    for row in rows:
        if merged and row["time_s"] - merged[-1]["time_s"] < MARKER_SAME_TIME:
            merged[-1] = row  # the later entry of two coincident markers wins
        else:
            merged.append(row)
    return merged[:MAX_MARKERS]


def validate(raw) -> dict | None:
    """A normalized copy of an anim audio track, or ``None`` when it is empty.

    Wrong types raise ``ValueError``; numbers outside their range are clamped.
    """
    if not raw:
        return None
    if not isinstance(raw, dict):
        raise ValueError("Anim audio must be an object")
    extra = set(raw) - set(_FIELDS)
    if extra:
        raise ValueError(f"Anim audio has unknown fields: {', '.join(sorted(extra))}")
    path = raw.get("path", "")
    if not isinstance(path, str) or "\x00" in path or len(path) > 1024:
        raise ValueError("Anim audio path must be text no longer than 1024 characters")
    path = path.strip()
    markers = _markers(raw.get("markers", []))
    if not path and not markers:
        return None
    name = raw.get("name", "")
    if not isinstance(name, str):
        raise ValueError("Anim audio name must be text")
    name = name.strip()[:128] or (Path(path).name if path else "")
    flags = {}
    for flag in _FLAGS:
        value = raw.get(flag, False)
        if not isinstance(value, bool):
            raise ValueError(f"Anim audio {flag} must be true or false")
        flags[flag] = value
    duration = round(_clamped(raw.get("duration_s", 0.0), 0.0, DURATION_MAX, "Anim audio duration"), 4)
    bpm = _finite(raw.get("bpm", 0.0), "Anim audio BPM")
    bpm = round(min(BPM_RANGE[1], max(BPM_RANGE[0], bpm)), 2) if bpm > 0.0 else 0.0
    peaks_raw = raw.get("waveform_peaks", [])
    if not isinstance(peaks_raw, (list, tuple)):
        raise ValueError("Anim audio waveform peaks must be a list")
    peaks = [round(_clamped(p, 0.0, 1.0, "Anim audio waveform peak"), 3) + 0.0
             for p in peaks_raw[:MAX_PEAKS]]
    return {
        "path": path,
        "name": name,
        "duration_s": duration + 0.0,
        "offset_s": round(_clamped(raw.get("offset_s", 0.0), *OFFSET_RANGE, "Anim audio offset"), 4) + 0.0,
        "gain_db": round(_clamped(raw.get("gain_db", 0.0), *GAIN_RANGE, "Anim audio gain"), 2) + 0.0,
        **flags,
        "bpm": bpm,
        "beats": _times(raw.get("beats", []), "Anim audio beats", MAX_BEATS, 0.0, DURATION_MAX),
        "markers": markers,
        "waveform_peaks": peaks,
    }


def _track(track) -> dict:
    """The validated track, or an empty marker-only shell to edit."""
    value = validate(track)
    if value is not None:
        return value
    return {"path": "", "name": "", "duration_s": 0.0, "offset_s": 0.0, "gain_db": 0.0,
            "muted": False, "snap_beats": False, "include_in_export": False, "bpm": 0.0,
            "beats": [], "markers": [], "waveform_peaks": []}


def _finish(track: dict) -> dict | None:
    return validate(track)


# --------------------------------------------------------------------------- analysis


def _decimate_stride(rate: int) -> int:
    """A sample stride that keeps >= ~11 kHz for the energy envelope."""
    return max(1, int(rate // 11025))


def energy_envelope(samples, sample_rate: int, hop_s: float = HOP_S) -> list[float]:
    """Per-hop RMS energy (default 10 ms hops)."""
    if sample_rate <= 0 or not samples:
        return []
    stride = _decimate_stride(sample_rate)
    hop = max(1, int(round(sample_rate * hop_s)))
    out = []
    n = len(samples)
    for a in range(0, n - hop + 1 if n >= hop else 1, hop):
        chunk = samples[a:a + hop:stride]
        if not chunk:
            break
        out.append(math.sqrt(sum(v * v for v in chunk) / len(chunk)))
    return out


def _moving_average(values: list[float], radius: int) -> list[float]:
    n = len(values)
    if n == 0:
        return []
    prefix = [0.0]
    for v in values:
        prefix.append(prefix[-1] + v)
    out = []
    for i in range(n):
        a, z = max(0, i - radius), min(n, i + radius + 1)
        out.append((prefix[z] - prefix[a]) / (z - a))
    return out


def novelty_curve(envelope: list[float]) -> list[float]:
    """Positive half-wave rectified log-energy flux, mean-removed and >= 0."""
    if len(envelope) < 2:
        return [0.0] * len(envelope)
    top = max(envelope)
    if top <= 1e-9:
        return [0.0] * len(envelope)
    scale = 1000.0 / top
    compressed = [math.log1p(scale * e) for e in envelope]
    flux = [0.0] + [max(0.0, compressed[i] - compressed[i - 1]) for i in range(1, len(compressed))]
    local = _moving_average(flux, 25)  # ~0.5 s window
    return [max(0.0, f - m) for f, m in zip(flux, local)]


def pick_onsets(novelty: list[float], *, hop_s: float = HOP_S, min_gap_s: float = 0.1) -> list[int]:
    """Frames of novelty peaks above an adaptive moving-average threshold."""
    n = len(novelty)
    if n < 3:
        return []
    top = max(novelty)
    if top <= 1e-9:
        return []
    mean = _moving_average(novelty, 15)
    floor = 0.08 * top
    gap = max(1, int(round(min_gap_s / hop_s)))
    onsets: list[int] = []
    for i in range(1, n - 1):
        v = novelty[i]
        if v < floor or v < 1.5 * mean[i]:
            continue
        a, z = max(0, i - 3), min(n, i + 4)
        if v < max(novelty[a:z]) or (i > 0 and novelty[i - 1] == v):
            continue
        if onsets and i - onsets[-1] < gap:
            if v > novelty[onsets[-1]]:
                onsets[-1] = i
            continue
        onsets.append(i)
    return onsets


def _tempo_lag(novelty: list[float], hop_s: float) -> float:
    """The dominant beat period in frames (fractional), or 0.0 when none."""
    n = len(novelty)
    low = int(math.floor(60.0 / (TEMPO_SEARCH[1] * hop_s)))
    high = int(math.ceil(60.0 / (TEMPO_SEARCH[0] * hop_s)))
    if n < 2 * high:
        high = n // 2
    if high <= low + 2:
        return 0.0
    mean = sum(novelty) / n
    centered = [v - mean for v in novelty]
    energy = sum(v * v for v in centered)
    if energy <= 1e-12:
        return 0.0

    def ac(lag: int) -> float:
        if lag <= 0 or lag >= n:
            return 0.0
        return sum(centered[i] * centered[i + lag] for i in range(n - lag)) / (n - lag)

    raw = {lag: ac(lag) for lag in range(max(1, low - 1), high + 2)}
    best_lag, best_score = 0, 0.0
    for lag in range(low, high + 1):
        bpm = 60.0 / (lag * hop_s)
        # Mild log-tempo prior around 120 BPM breaks octave ties.
        prior = math.exp(-0.5 * (math.log2(bpm / 120.0) / 1.0) ** 2)
        score = (raw[lag] + 0.5 * ac(2 * lag)) * prior
        if score > best_score:
            best_lag, best_score = lag, score
    if best_lag == 0 or raw[best_lag] <= 0.0:
        return 0.0
    # Parabolic refinement for a sub-frame period.
    y0, y1, y2 = raw.get(best_lag - 1, 0.0), raw[best_lag], raw.get(best_lag + 1, 0.0)
    denom = y0 - 2.0 * y1 + y2
    shift = 0.5 * (y0 - y2) / denom if abs(denom) > 1e-12 else 0.0
    return best_lag + max(-0.5, min(0.5, shift))


def detect_beats(samples, sample_rate: int) -> tuple[float, list[float]]:
    """``(bpm, beat_times_s)`` of a mono signal; ``(0.0, [])`` without a pulse."""
    envelope = energy_envelope(samples, sample_rate)
    novelty = novelty_curve(envelope)
    onsets = pick_onsets(novelty)
    if len(onsets) < 4:
        return 0.0, [round(i * HOP_S, 4) for i in onsets]
    period = _tempo_lag(novelty, HOP_S)
    if period <= 0.0:
        return 0.0, [round(i * HOP_S, 4) for i in onsets][:MAX_BEATS]
    n = len(novelty)

    def near(frame: float) -> float:
        k = int(round(frame))
        return max(novelty[max(0, k - 1):min(n, k + 2)] or [0.0])

    # Phase: the grid offset that collects the most novelty.
    best_phase, best_score = 0.0, -1.0
    steps = max(1, int(math.ceil(period)))
    for s in range(steps):
        phase = s * period / steps
        score, f = 0.0, phase
        while f < n:
            score += near(f)
            f += period
        if score > best_score:
            best_phase, best_score = phase, score
    first, last = onsets[0], onsets[-1]
    k0 = int(math.ceil((first - 0.5 * period - best_phase) / period))
    grid = []
    f = best_phase + max(0, k0) * period
    while f <= last + 0.5 * period and f < n:
        grid.append(f)
        f += period
    # Snap grid beats onto nearby strong onsets for crisp timestamps.
    strengths = [novelty[i] for i in onsets]
    strong_cut = 0.35 * max(strengths)
    snap = max(2, int(round(0.05 / HOP_S)))
    strong = [i for i in onsets if novelty[i] >= strong_cut]
    beats = []
    j = 0
    for g in grid:
        while j < len(strong) and strong[j] < g - snap:
            j += 1
        if j < len(strong) and abs(strong[j] - g) <= snap:
            beats.append(float(strong[j]))
        else:
            beats.append(g)
    # Plus off-grid accents: very strong onsets far from every grid beat.
    accent_cut = 0.8 * max(strengths)
    for i in onsets:
        if novelty[i] >= accent_cut and all(abs(i - b) > 0.25 * period for b in beats):
            beats.append(float(i))
    times = sorted({round(b * HOP_S, 4) for b in beats})
    bpm = 60.0 / (period * HOP_S)
    return round(bpm, 2), times[:MAX_BEATS]


def analyze_samples(samples, sample_rate: int, *, num_bars: int = MAX_PEAKS) -> dict:
    """Duration, waveform peaks and beats of decoded mono samples."""
    num_bars = max(1, min(MAX_PEAKS, int(num_bars)))
    duration = len(samples) / sample_rate if sample_rate > 0 else 0.0
    peaks = [round(p, 3) for p in audio_lipsync.waveform_peaks(list(samples), num_bars)]
    bpm, beats = detect_beats(samples, sample_rate)
    return {"duration_s": round(min(DURATION_MAX, duration), 4), "bpm": bpm, "beats": beats,
            "waveform_peaks": peaks}


def analyze_anim_audio(path, *, ffmpeg=None, num_bars: int = MAX_PEAKS) -> dict:
    """Decode ``path`` and return a validated track dict with peaks and beats."""
    try:
        samples, rate = audio_lipsync.load_audio_mono(path, ffmpeg=ffmpeg)
    except audio_lipsync.AudioLipSyncError as exc:
        raise AnimAudioError(str(exc)) from exc
    result = analyze_samples(samples, rate, num_bars=num_bars)
    return validate({"path": str(path), "name": Path(path).name, **result}) or {}


def load_track_with_samples(track, path, *, ffmpeg=None, num_bars: int = MAX_PEAKS) -> tuple[dict, list[float], int]:
    """``load_track`` plus the decoded mono samples so callers avoid a second decode."""
    base = _track(track)
    try:
        samples, rate = audio_lipsync.load_audio_mono(path, ffmpeg=ffmpeg)
    except audio_lipsync.AudioLipSyncError as exc:
        raise AnimAudioError(str(exc)) from exc
    result = analyze_samples(samples, rate, num_bars=num_bars)
    analyzed = validate({"path": str(path), "name": Path(path).name, **result}) or {}
    merged = _finish({**base, **{k: analyzed[k] for k in
                                 ("path", "name", "duration_s", "bpm", "beats", "waveform_peaks")}})
    return merged or {}, samples, int(rate)


def load_track(track, path, *, ffmpeg=None, num_bars: int = MAX_PEAKS) -> dict:
    """``track`` with a new audio file analyzed in; markers and settings stay."""
    merged, _samples, _rate = load_track_with_samples(track, path, ffmpeg=ffmpeg, num_bars=num_bars)
    return merged


# --------------------------------------------------------------------------- editing


def add_marker(track, time_s: float, label: str = "") -> dict:
    """Add a marker at ``time_s`` (or update the one within 0.05 s)."""
    value = _track(track)
    t = round(_clamped(time_s, 0.0, TIME_LIMIT, "Marker time"), 4) + 0.0
    text = _label(label, "Marker label")
    markers = [dict(m) for m in value["markers"]]
    for m in markers:
        if abs(m["time_s"] - t) < MARKER_SAME_TIME:
            m["time_s"] = t
            if text:
                m["label"] = text
            return _finish({**value, "markers": markers})
    if len(markers) >= MAX_MARKERS:
        raise ValueError(f"A track holds at most {MAX_MARKERS} markers")
    if not text:
        used = {m["label"] for m in markers}
        n = 1
        while f"M{n}" in used:
            n += 1
        text = f"M{n}"
    markers.append({"time_s": t, "label": text})
    return _finish({**value, "markers": markers})


def remove_marker(track, time_s_or_index) -> dict | None:
    """Remove a marker by index (int) or by time (float, nearest within 0.05 s)."""
    value = _track(track)
    markers = list(value["markers"])
    if isinstance(time_s_or_index, int) and not isinstance(time_s_or_index, bool):
        if not 0 <= time_s_or_index < len(markers):
            return _finish(value)
        del markers[time_s_or_index]
    else:
        t = _finite(time_s_or_index, "Marker time")
        near = [(abs(m["time_s"] - t), i) for i, m in enumerate(markers)
                if abs(m["time_s"] - t) < MARKER_SAME_TIME]
        if not near:
            return _finish(value)
        del markers[min(near)[1]]
    return _finish({**value, "markers": markers})


def rename_marker(track, index: int, label: str) -> dict | None:
    value = _track(track)
    markers = [dict(m) for m in value["markers"]]
    if not 0 <= index < len(markers):
        raise IndexError("No marker at that index")
    markers[index]["label"] = _label(label, "Marker label") or markers[index]["label"]
    return _finish({**value, "markers": markers})


def beat_times_on_timeline(track) -> list[float]:
    """Beat times shifted onto the Anim timeline by ``offset_s``."""
    value = validate(track)
    if not value:
        return []
    return [round(b + value["offset_s"], 4) for b in value["beats"]]


def snap_time(track, time_s: float, threshold_s: float = SNAP_THRESHOLD) -> float:
    """``time_s`` snapped to the nearest beat or marker when Snap is on."""
    value = validate(track)
    t = _finite(time_s, "Time")
    if not value or not value["snap_beats"]:
        return t
    candidates = beat_times_on_timeline(value) + [m["time_s"] for m in value["markers"]]
    best = min(candidates, key=lambda c: abs(c - t), default=None)
    if best is not None and abs(best - t) <= threshold_s:
        return best
    return t


def set_gain_db(track, gain_db: float) -> dict | None:
    return _finish({**_track(track), "gain_db": _clamped(gain_db, *GAIN_RANGE, "Gain")})


def set_offset_s(track, offset_s: float) -> dict | None:
    return _finish({**_track(track), "offset_s": _clamped(offset_s, *OFFSET_RANGE, "Offset")})


def _toggle(track, flag: str) -> dict | None:
    value = _track(track)
    return _finish({**value, flag: not value[flag]})


def toggle_mute(track) -> dict | None:
    return _toggle(track, "muted")


def toggle_snap_beats(track) -> dict | None:
    return _toggle(track, "snap_beats")


def toggle_export(track) -> dict | None:
    return _toggle(track, "include_in_export")


def clear_audio(track, keep_markers: bool = False) -> dict | None:
    """Drop the audio file (and its analysis); optionally keep the markers."""
    value = _track(track)
    if not keep_markers:
        return None
    return _finish({**_track(None), "markers": value["markers"]})


def export_ready(track) -> bool:
    """The track is opted into export, audible and its file exists."""
    value = validate(track)
    return bool(value and value["include_in_export"] and not value["muted"]
                and value["path"] and Path(value["path"]).is_file())


# --------------------------------------------------------------------------- face activity


def _face_activity(pose) -> float:
    if not isinstance(pose, dict):
        return 0.0
    best = 0.0
    for group in _FACE_GROUPS:
        block = pose.get(group)
        if not isinstance(block, dict):
            continue
        for name, raw in block.items():
            if name in _FACE_ACTIVITY_SKIP or isinstance(raw, bool) or not isinstance(raw, (int, float)):
                continue
            if not math.isfinite(raw):
                continue
            if name == "strength" and group == "face_expr" and block.get("preset", "none") in ("none", 0):
                continue
            low, high = rig_pose.DETAIL_RANGES.get(name, (0, 100)) \
                if group in ("face", "face_expr", "face_lr") else (0, 100 if raw > 1.0 else 1)
            span = max(abs(low), abs(high)) or 1.0
            best = max(best, min(1.0, abs(float(raw)) / span))
    return best


def compute_face_activity_bars(anim_timeline, uid: int, duration_s: float,
                               num_bars: int = 128) -> tuple[list[float], list[tuple[float, float]]]:
    """A ``0..1`` facial activity contour of ``uid``'s Pose keys and its active spans.

    Values interpolate linearly between keys and hold beyond the first and last
    key. Spans are contiguous runs of bars above a small threshold.
    """
    num_bars = max(1, int(num_bars))
    duration = max(0.0, float(duration_s or 0.0))
    poses = anim_timeline.get("poses", []) if isinstance(anim_timeline, dict) else []
    keys = sorted(((float(p.get("time_s", 0.0)), _face_activity(p.get("pose")))
                   for p in poses if isinstance(p, dict) and p.get("uid") == uid
                   and isinstance(p.get("pose"), dict)
                   and any(g in p["pose"] for g in _FACE_GROUPS)),
                  key=lambda row: row[0])
    if not keys or duration <= 0.0:
        return [0.0] * num_bars, []

    def at(t: float) -> float:
        if t <= keys[0][0]:
            return keys[0][1]
        if t >= keys[-1][0]:
            return keys[-1][1]
        for (t0, v0), (t1, v1) in zip(keys, keys[1:]):
            if t0 <= t <= t1:
                return v0 if t1 - t0 <= 1e-9 else v0 + (v1 - v0) * (t - t0) / (t1 - t0)
        return 0.0

    width = duration / num_bars
    bars = [round(max(at(i * width), at((i + 0.5) * width), at(min(duration, (i + 1) * width))), 3)
            for i in range(num_bars)]
    spans: list[tuple[float, float]] = []
    start = None
    for i, v in enumerate(bars + [0.0]):
        if v > 0.02 and start is None:
            start = i
        elif v <= 0.02 and start is not None:
            spans.append((round(start * width, 4), round(min(duration, i * width), 4)))
            start = None
    return bars, spans


# --------------------------------------------------------------------------- live playback


_WAVE_MAPPER = 0xFFFFFFFF
_WAVE_FORMAT_PCM = 1
_WHDR_BEGINLOOP = 0x4
_WHDR_ENDLOOP = 0x8
_LOOP_FOREVER = 0x7FFFFFFF
PLAYBACK_RATES = (8000, 11025, 16000, 22050, 32000, 44100, 48000)


class _WaveFormatEx(ctypes.Structure):
    _fields_ = [("wFormatTag", ctypes.c_ushort), ("nChannels", ctypes.c_ushort),
                ("nSamplesPerSec", ctypes.c_uint32), ("nAvgBytesPerSec", ctypes.c_uint32),
                ("nBlockAlign", ctypes.c_ushort), ("wBitsPerSample", ctypes.c_ushort),
                ("cbSize", ctypes.c_ushort)]


class _WaveHdr(ctypes.Structure):
    pass


_WaveHdr._fields_ = [("lpData", ctypes.c_void_p), ("dwBufferLength", ctypes.c_uint32),
                     ("dwBytesRecorded", ctypes.c_uint32), ("dwUser", ctypes.c_size_t),
                     ("dwFlags", ctypes.c_uint32), ("dwLoops", ctypes.c_uint32),
                     ("lpNext", ctypes.POINTER(_WaveHdr)), ("reserved", ctypes.c_size_t)]


class WinMMOutput:
    """One ``waveOut`` stream of 16-bit mono PCM buffers held in memory."""

    def __init__(self, sample_rate: int):
        self._winmm = ctypes.WinDLL("winmm")  # type: ignore[attr-defined]
        self._handle = ctypes.c_void_p()
        fmt = _WaveFormatEx(_WAVE_FORMAT_PCM, 1, sample_rate, sample_rate * 2, 2, 16, 0)
        open_ = self._winmm.waveOutOpen
        open_.argtypes = [ctypes.POINTER(ctypes.c_void_p), ctypes.c_uint,
                          ctypes.POINTER(_WaveFormatEx), ctypes.c_size_t, ctypes.c_size_t,
                          ctypes.c_uint32]
        open_.restype = ctypes.c_uint
        for name in ("waveOutPrepareHeader", "waveOutUnprepareHeader", "waveOutWrite"):
            fn = getattr(self._winmm, name)
            fn.argtypes = [ctypes.c_void_p, ctypes.POINTER(_WaveHdr), ctypes.c_uint]
            fn.restype = ctypes.c_uint
        for name in ("waveOutReset", "waveOutClose"):
            fn = getattr(self._winmm, name)
            fn.argtypes = [ctypes.c_void_p]
            fn.restype = ctypes.c_uint
        result = open_(ctypes.byref(self._handle), _WAVE_MAPPER, ctypes.byref(fmt), 0, 0, 0)
        if result != 0:
            raise OSError(f"waveOutOpen failed ({result})")
        self._headers: list[tuple[_WaveHdr, ctypes.Array]] = []

    def write(self, pcm: bytes, *, loops: int = 0) -> None:
        if not pcm:
            return
        buffer = ctypes.create_string_buffer(pcm, len(pcm))
        header = _WaveHdr()
        header.lpData = ctypes.cast(buffer, ctypes.c_void_p)
        header.dwBufferLength = len(pcm)
        if loops:
            header.dwFlags = _WHDR_BEGINLOOP | _WHDR_ENDLOOP
            header.dwLoops = loops
        size = ctypes.sizeof(_WaveHdr)
        if self._winmm.waveOutPrepareHeader(self._handle, ctypes.byref(header), size) != 0:
            raise OSError("waveOutPrepareHeader failed")
        self._headers.append((header, buffer))
        if self._winmm.waveOutWrite(self._handle, ctypes.byref(header), size) != 0:
            raise OSError("waveOutWrite failed")

    def close(self) -> None:
        if not self._handle:
            return
        handle, self._handle = self._handle, ctypes.c_void_p()
        self._winmm.waveOutReset(handle)
        size = ctypes.sizeof(_WaveHdr)
        for header, _buffer in self._headers:
            self._winmm.waveOutUnprepareHeader(handle, ctypes.byref(header), size)
        self._headers.clear()
        self._winmm.waveOutClose(handle)


def _default_output(sample_rate: int):
    if sys.platform != "win32":
        return None
    try:
        return WinMMOutput(sample_rate)
    except (OSError, AttributeError, ValueError):
        return None  # no device, or winmm unavailable


_PLAYERS: "weakref.WeakSet[AnimAudioPlayer]" = weakref.WeakSet()
_PLAYERS_LOCK = threading.Lock()


def shutdown_all_players() -> None:
    """Stop every live player (registered with ``atexit``)."""
    with _PLAYERS_LOCK:
        players = list(_PLAYERS)
    for player in players:
        try:
            player.close()
        except Exception:  # noqa: BLE001 - shutdown must never raise
            pass


atexit.register(shutdown_all_players)


MAX_RENDER_S = 600.0


def _resample_int16(samples, rate: int) -> tuple[array, int]:
    """Mono int16 PCM at a rate every waveOut device accepts."""
    target = min(PLAYBACK_RATES, key=lambda r: abs(r - rate)) if rate > 0 else 16000
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        arr = np.asarray(samples, dtype=np.float32)
        if target != rate and rate > 0 and arr.size > 0:
            ratio = rate / target
            count = int(arr.size / ratio)
            if count > 0:
                idx = np.minimum(arr.size - 1, (np.arange(count, dtype=np.float64) * ratio).astype(np.int64))
                arr = arr[idx]
            else:
                arr = arr[:0]
        scaled = np.clip(arr * 32767.0, -32767.0, 32767.0).astype("<i2")
        pcm = array("h")
        pcm.frombytes(scaled.tobytes())
        return pcm, target
    if target != rate and rate > 0:
        ratio = rate / target
        count = int(len(samples) / ratio)
        samples = [samples[min(len(samples) - 1, int(i * ratio))] for i in range(count)]
    pcm = array("h", (max(-32767, min(32767, int(v * 32767.0))) for v in samples))
    return pcm, target


class AnimAudioPlayer:
    """Plays the Anim audio track in sync with the timeline playhead.

    ``play`` renders PCM from the playhead (timeline seconds) through the loop
    end or the end of the audio, then optionally a looping loop segment, with
    ``gain_db`` baked in. Gain and mute changes while playing restart the
    stream at the current playhead. Without Windows or an audio device every
    call is a harmless no-op.
    """

    def __init__(self, output_factory=None):
        self._factory = output_factory or _default_output
        self._lock = threading.RLock()
        self._pcm = array("h")
        self._rate = 0
        self._path = ""
        self._output = None
        self._gain_cache: tuple[float, array] | None = None
        self._state: dict | None = None
        self._closed = False
        with _PLAYERS_LOCK:
            _PLAYERS.add(self)

    # -- state
    @property
    def loaded(self) -> bool:
        return self._rate > 0 and len(self._pcm) > 0

    @property
    def playing(self) -> bool:
        return self._state is not None

    @property
    def path(self) -> str:
        return self._path

    @property
    def duration_s(self) -> float:
        return len(self._pcm) / self._rate if self._rate else 0.0

    def load(self, path, *, ffmpeg=None) -> None:
        samples, rate = audio_lipsync.load_audio_mono(path, ffmpeg=ffmpeg)
        self.load_samples(samples, rate, path=str(path))

    def load_samples(self, samples, sample_rate: int, *, path: str = "") -> None:
        pcm, rate = _resample_int16(samples, int(sample_rate))
        with self._lock:
            self.stop()
            self._pcm, self._rate, self._path = pcm, rate, path
            self._gain_cache = None

    # -- rendering
    def _gained(self, gain_db: float) -> array:
        gain_db = round(float(gain_db), 1)
        if gain_db == 0.0:
            return self._pcm
        if self._gain_cache is not None and self._gain_cache[0] == gain_db:
            return self._gain_cache[1]
        k = 10.0 ** (gain_db / 20.0)
        try:
            import numpy as np
        except ImportError:
            np = None
        if np is not None:
            raw = np.frombuffer(self._pcm, dtype="<i2").astype(np.float32)
            scaled_np = np.clip(raw * k, -32767.0, 32767.0).astype("<i2")
            scaled = array("h")
            scaled.frombytes(scaled_np.tobytes())
        else:
            scaled = array("h", (max(-32767, min(32767, int(v * k))) for v in self._pcm))
        self._gain_cache = (gain_db, scaled)
        return scaled

    def render(self, t0: float, t1: float, *, offset_s: float = 0.0, gain_db: float = 0.0) -> bytes:
        """16-bit PCM of timeline span ``[t0, t1)``, silence outside the audio."""
        rate = self._rate
        if rate <= 0 or t1 <= t0:
            return b""
        t1 = min(float(t1), float(t0) + MAX_RENDER_S)
        start = int(round((t0 - offset_s) * rate))
        count = int(round((t1 - t0) * rate))
        pcm = self._gained(gain_db)
        out = array("h")
        if start < 0:
            pad = min(count, -start)
            out.extend(array("h", bytes(2 * pad)))
            count -= pad
            start = 0
        if count > 0 and start < len(pcm):
            piece = pcm[start:start + count]
            out.extend(piece)
            count -= len(piece)
        if count > 0:
            out.extend(array("h", bytes(2 * count)))
        return out.tobytes()

    # -- transport
    def play(self, playhead_s: float, *, offset_s: float = 0.0, gain_db: float = 0.0,
             muted: bool = False, loop_start: float | None = None,
             loop_end: float | None = None) -> bool:
        """Start playback at ``playhead_s``; returns True when audio is audible."""
        with self._lock:
            self.stop()
            if self._closed or not self.loaded:
                return False
            playhead = max(0.0, float(playhead_s))
            looping = (loop_start is not None and loop_end is not None
                       and float(loop_end) - float(loop_start) > 0.05)
            if looping and not float(loop_start) <= playhead < float(loop_end):
                playhead = float(loop_start)
            self._state = {"playhead": playhead, "started": time.monotonic(),
                           "offset_s": float(offset_s), "gain_db": float(gain_db),
                           "muted": bool(muted),
                           "loop": (float(loop_start), float(loop_end)) if looping else None}
            return self._start_output()

    def _start_output(self) -> bool:
        state = self._state
        if state is None or state["muted"]:
            return False
        playhead, offset, gain = state["playhead"], state["offset_s"], state["gain_db"]
        loop = state["loop"]
        end = loop[1] if loop else offset + self.duration_s
        head = self.render(playhead, end, offset_s=offset, gain_db=gain)
        if not head and not loop:
            return False
        output = self._factory(self._rate)
        if output is None:
            return False
        self._output = output
        try:
            output.write(head)
            if loop:
                output.write(self.render(loop[0], loop[1], offset_s=offset, gain_db=gain),
                             loops=_LOOP_FOREVER)
        except OSError:
            self._close_output()
            return False
        return True

    def _close_output(self) -> None:
        output, self._output = self._output, None
        if output is not None:
            try:
                output.close()
            except OSError:
                pass

    def position_s(self) -> float | None:
        """The playhead the stream is at now (timeline seconds), or None."""
        with self._lock:
            state = self._state
            if state is None:
                return None
            t = state["playhead"] + (time.monotonic() - state["started"])
            loop = state["loop"]
            if loop and t >= loop[1]:
                t = loop[0] + (t - loop[1]) % (loop[1] - loop[0])
            return t

    def _restart(self, **changes) -> None:
        with self._lock:
            state = self._state
            if state is None:
                return
            now = self.position_s()
            self._close_output()
            state.update(changes, playhead=now, started=time.monotonic())
            self._start_output()

    def set_muted(self, muted: bool) -> None:
        self._restart(muted=bool(muted))

    def set_gain_db(self, gain_db: float) -> None:
        self._restart(gain_db=min(GAIN_RANGE[1], max(GAIN_RANGE[0], float(gain_db))))

    def stop(self) -> None:
        with self._lock:
            self._state = None
            self._close_output()

    def close(self) -> None:
        with self._lock:
            self.stop()
            self._closed = True
            self._pcm = array("h")
            self._gain_cache = None
            self._rate = 0
        with _PLAYERS_LOCK:
            _PLAYERS.discard(self)

    def __del__(self):  # pragma: no cover - best effort
        try:
            self._close_output()
        except Exception:  # noqa: BLE001
            pass


__all__ = [
    "AnimAudioError", "AnimAudioPlayer", "WinMMOutput", "add_marker", "analyze_anim_audio",
    "analyze_samples", "beat_times_on_timeline", "clear_audio", "compute_face_activity_bars",
    "detect_beats", "energy_envelope", "export_ready", "load_track", "novelty_curve",
    "pick_onsets", "remove_marker", "rename_marker", "set_gain_db", "set_offset_s",
    "shutdown_all_players", "snap_time", "toggle_export", "toggle_mute", "toggle_snap_beats",
    "validate",
]
