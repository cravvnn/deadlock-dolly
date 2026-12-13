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
import subprocess
import sys
import threading
import time
import wave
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
WAVE_BINS = 2048
PLAYBACK_TARGET_RATE = 48000
MARKER_SAME_TIME = 0.05
SNAP_THRESHOLD = 0.12
TIME_LIMIT = 4200.0  # any stored time (offset + duration) stays inside this

HOP_S = 0.01
AUDIO_BUSES = ("voice", "sfx", "music")
BUS_LABELS = {"voice": "Voice", "sfx": "SFX", "music": "Music"}
DEFAULT_BUS = "music"
MAX_AUDIO_CLIPS = 64
DUCK_RANGE_DB = (-24.0, -3.0)
DUCK_DEFAULT_DB = -12.0
DUCK_PRESETS_DB = (-6.0, -12.0, -18.0, -24.0)
_CLIP_FIELDS = ("id", "path", "name", "bus", "start_s", "duration_s", "gain_db", "muted")
_FIELDS = ("path", "name", "duration_s", "offset_s", "gain_db", "muted", "snap_beats",
           "include_in_export", "bpm", "beats", "markers", "waveform_peaks",
           "bus", "clips", "export_stems", "auto_duck", "duck_amount_db",
           "bus_muted", "bus_solo")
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


def _bus(value, label: str = "Audio bus") -> str:
    if value is None or value == "":
        return DEFAULT_BUS
    if not isinstance(value, str):
        raise ValueError(f"{label} must be text")
    low = value.strip().casefold()
    if low not in AUDIO_BUSES:
        raise ValueError(f"{label} must be one of {', '.join(AUDIO_BUSES)}")
    return low


def _clips(values) -> list[dict]:
    if not values:
        return []
    if not isinstance(values, (list, tuple)):
        raise ValueError("Audio clips must be a list")
    out: list[dict] = []
    seen_ids: set[int] = set()
    next_id = 1
    for i, raw in enumerate(values[:MAX_AUDIO_CLIPS]):
        if not isinstance(raw, dict):
            raise ValueError(f"Audio clip {i} must be an object")
        extra = set(raw) - set(_CLIP_FIELDS)
        if extra:
            raise ValueError(f"Audio clip {i} has unknown fields: {', '.join(sorted(extra))}")
        path = raw.get("path", "")
        if not isinstance(path, str) or "\x00" in path or len(path) > 1024:
            raise ValueError(f"Audio clip {i} path must be text no longer than 1024 characters")
        path = path.strip()
        if not path:
            raise ValueError(f"Audio clip {i} is missing its file path")
        cid = raw.get("id")
        if cid is None:
            while next_id in seen_ids:
                next_id += 1
            cid = next_id
        if isinstance(cid, bool) or not isinstance(cid, int) or cid <= 0 or cid in seen_ids:
            raise ValueError(f"Audio clip {i} id must be a unique positive integer")
        seen_ids.add(cid)
        next_id = max(next_id, cid + 1)
        name = raw.get("name", "")
        if not isinstance(name, str):
            raise ValueError(f"Audio clip {i} name must be text")
        name = name.strip()[:128] or Path(path).name
        muted = raw.get("muted", False)
        if not isinstance(muted, bool):
            raise ValueError(f"Audio clip {i} muted must be true or false")
        out.append({
            "id": cid,
            "path": path,
            "name": name,
            "bus": _bus(raw.get("bus", "voice"), f"Audio clip {i} bus"),
            "start_s": round(_clamped(raw.get("start_s", 0.0), *OFFSET_RANGE,
                                      f"Audio clip {i} start"), 4) + 0.0,
            "duration_s": round(_clamped(raw.get("duration_s", 0.0), 0.0, DURATION_MAX,
                                         f"Audio clip {i} duration"), 4) + 0.0,
            "gain_db": round(_clamped(raw.get("gain_db", 0.0), *GAIN_RANGE,
                                      f"Audio clip {i} gain"), 2) + 0.0,
            "muted": muted,
        })
    return sorted(out, key=lambda c: (c["start_s"], c["id"]))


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
    clips = _clips(raw.get("clips", []))
    if not path and not markers and not clips:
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
    bus = _bus(raw.get("bus", DEFAULT_BUS), "Anim audio bus")
    export_stems = raw.get("export_stems", False)
    if not isinstance(export_stems, bool):
        raise ValueError("Anim audio export_stems must be true or false")
    auto_duck = raw.get("auto_duck", False)
    if not isinstance(auto_duck, bool):
        raise ValueError("Anim audio auto_duck must be true or false")
    duck_amount_db = round(
        _clamped(raw.get("duck_amount_db", DUCK_DEFAULT_DB), *DUCK_RANGE_DB,
                 "Anim audio duck amount"), 1,
    ) + 0.0
    raw_bus_muted = raw.get("bus_muted", [])
    if raw_bus_muted is None:
        raw_bus_muted = []
    if not isinstance(raw_bus_muted, (list, tuple, set)):
        raise ValueError("Anim audio bus_muted must be a list of bus names")
    bus_muted = [b for b in AUDIO_BUSES if b in {_bus(x, "Bus mute") for x in raw_bus_muted}]
    raw_bus_solo = raw.get("bus_solo", "")
    if raw_bus_solo is None:
        raw_bus_solo = ""
    if not isinstance(raw_bus_solo, str):
        raise ValueError("Anim audio bus_solo must be text")
    bus_solo = _bus(raw_bus_solo, "Bus solo") if raw_bus_solo.strip() else ""
    duration = round(_clamped(raw.get("duration_s", 0.0), 0.0, DURATION_MAX, "Anim audio duration"), 4)
    bpm = _finite(raw.get("bpm", 0.0), "Anim audio BPM")
    bpm = round(min(BPM_RANGE[1], max(BPM_RANGE[0], bpm)), 2) if bpm > 0.0 else 0.0
    peaks_raw = raw.get("waveform_peaks", [])
    if not isinstance(peaks_raw, (list, tuple)):
        raise ValueError("Anim audio waveform peaks must be a list")
    peaks = [round(_clamped(p, 0.0, 1.0, "Anim audio waveform peak"), 3) + 0.0
             for p in peaks_raw[:MAX_PEAKS]]
    result: dict = {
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
    # Keep additive multi-bus fields omitted at defaults so legacy shots stay bit-identical.
    if bus != DEFAULT_BUS:
        result["bus"] = bus
    if clips:
        result["clips"] = clips
    if export_stems:
        result["export_stems"] = True
    if auto_duck:
        result["auto_duck"] = True
    if duck_amount_db != DUCK_DEFAULT_DB:
        result["duck_amount_db"] = duck_amount_db
    if bus_muted:
        result["bus_muted"] = bus_muted
    if bus_solo:
        result["bus_solo"] = bus_solo
    return result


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


def _decode_wav_pcm(path: Path) -> tuple[array, int, int] | None:
    """Decode uncompressed PCM WAV natively preserving stereo & sample rate."""
    try:
        with wave.open(str(path), "rb") as wf:
            if wf.getcomptype() != "NONE":
                return None
            channels = wf.getnchannels()
            width = wf.getsampwidth()
            rate = wf.getframerate()
            frames = wf.getnframes()
            if channels <= 0 or rate <= 0 or frames <= 0 or width not in (1, 2, 3, 4):
                return None
            if rate not in PLAYBACK_RATES:
                return None
            raw = wf.readframes(frames)
    except (wave.Error, OSError, EOFError):
        return None
    out_ch = 2 if channels >= 2 else 1
    try:
        import numpy as np
    except ImportError:
        np = None
    if width == 2 and channels in (1, 2):
        pcm = array("h")
        pcm.frombytes(raw)
        if sys.byteorder == "big":
            pcm.byteswap()
        return pcm, rate, channels
    if np is not None:
        if width == 1:
            arr = (np.frombuffer(raw, dtype=np.uint8).astype(np.float32) - 128.0) / 128.0
        elif width == 2:
            arr = np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0
        elif width == 3:
            b = np.frombuffer(raw, dtype=np.uint8).reshape(-1, 3)
            vals = (b[:, 0].astype(np.int32)
                    | (b[:, 1].astype(np.int32) << 8)
                    | (b[:, 2].astype(np.int32) << 16))
            vals = np.where(vals >= 0x800000, vals - 0x1000000, vals)
            arr = vals.astype(np.float32) / 8388608.0
        else:
            arr = np.frombuffer(raw, dtype="<i4").astype(np.float32) / 2147483648.0
        arr = arr.reshape(-1, channels)
        if channels > 2:
            arr = arr[:, :2]
        scaled = np.clip(arr * 32767.0, -32767.0, 32767.0).astype("<i2").reshape(-1)
        pcm = array("h")
        pcm.frombytes(scaled.tobytes())
        return pcm, rate, out_ch
    # Pure-Python fallback for 1/3/4-byte or multi-channel WAV.
    samples_f = []
    if width == 1:
        samples_f = [(b - 128) / 128.0 for b in raw]
    elif width == 2:
        a = array("h")
        a.frombytes(raw)
        if sys.byteorder == "big":
            a.byteswap()
        samples_f = [v / 32768.0 for v in a]
    elif width == 3:
        for i in range(0, len(raw) - 2, 3):
            v = raw[i] | (raw[i + 1] << 8) | (raw[i + 2] << 16)
            if v >= 0x800000:
                v -= 0x1000000
            samples_f.append(v / 8388608.0)
    else:
        a = array("i")
        a.frombytes(raw)
        if sys.byteorder == "big":
            a.byteswap()
        samples_f = [v / 2147483648.0 for v in a]
    if channels > 2:
        trimmed = []
        for i in range(0, len(samples_f), channels):
            trimmed.append(samples_f[i])
            trimmed.append(samples_f[i + 1] if i + 1 < len(samples_f) else 0.0)
        samples_f = trimmed
    pcm = array("h", (max(-32767, min(32767, int(v * 32767.0))) for v in samples_f))
    return pcm, rate, out_ch


def _decode_ffmpeg_pcm(path: Path, ffmpeg: str, *, target_rate: int = PLAYBACK_TARGET_RATE,
                       channels: int = 2) -> tuple[array, int, int]:
    """Decode any audio file via FFmpeg at studio 48 kHz 16-bit stereo PCM."""
    cmd = [
        ffmpeg, "-v", "error", "-i", str(path),
        "-vn", "-sn", "-dn",
        "-ac", str(channels), "-ar", str(target_rate),
        "-f", "s16le", "-acodec", "pcm_s16le", "pipe:1",
    ]
    kwargs: dict = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE}
    if sys.platform == "win32":
        kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000)
    try:
        proc = subprocess.run(cmd, timeout=60, **kwargs)
    except OSError as exc:
        raise AnimAudioError(f"Could not launch FFmpeg: {exc}") from exc
    except subprocess.TimeoutExpired as exc:
        raise AnimAudioError("Audio decoding timed out") from exc
    if proc.returncode != 0:
        err = (proc.stderr or b"").decode("utf-8", errors="replace").strip()
        raise AnimAudioError(err or f"FFmpeg exited with code {proc.returncode}")
    raw = proc.stdout or b""
    usable = len(raw) - (len(raw) % (2 * channels))
    if usable <= 0:
        raise AnimAudioError("Decoded audio contains no samples")
    pcm = array("h")
    pcm.frombytes(raw[:usable])
    if sys.byteorder == "big":
        pcm.byteswap()
    return pcm, target_rate, channels


def load_audio_playback(path, *, ffmpeg=None,
                        target_rate: int = PLAYBACK_TARGET_RATE) -> tuple[array, int, int]:
    """Decode ``path`` as full-quality 16-bit PCM ``(pcm, sample_rate, channels)``.

    Native PCM WAV files keep their original sample rate and channel count
    (mono or stereo); compressed formats (MP3, FLAC, OGG, M4A, AAC, Opus, etc.)
    decode through FFmpeg at 48 kHz 16-bit stereo instead of 16 kHz speech mono.
    """
    src = Path(path)
    if not src.is_file():
        raise AnimAudioError(f"Audio file not found: {src}")
    if src.suffix.lower() == ".wav":
        decoded = _decode_wav_pcm(src)
        if decoded is not None:
            return decoded
    resolved = audio_lipsync._resolve_ffmpeg(ffmpeg)
    if resolved:
        return _decode_ffmpeg_pcm(src, resolved, target_rate=target_rate, channels=2)
    # Fallback to audio_lipsync mono decoder if FFmpeg isn't available.
    try:
        samples, rate = audio_lipsync.load_audio_mono(src, ffmpeg=ffmpeg)
    except audio_lipsync.AudioLipSyncError as exc:
        raise AnimAudioError(str(exc)) from exc
    pcm, out_rate = _resample_int16(samples, int(rate))
    return pcm, out_rate, 1


def compute_waveform_profile(pcm_or_samples, *, channels: int = 1,
                             num_bins: int = WAVE_BINS,
                             is_int16: bool = True) -> tuple[list[float], list[float]]:
    """High-resolution ``(peaks, rms)`` lists in ``0..1`` across the full track.

    Computed directly on the full-rate PCM so zoomed-in waveforms keep crisp
    transients and rich RMS body without blocky stair-stepped bins.
    """
    num_bins = max(1, min(WAVE_BINS, int(num_bins)))
    channels = max(1, int(channels))
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        if is_int16:
            arr = np.frombuffer(pcm_or_samples, dtype="<i2").astype(np.float32) * (1.0 / 32768.0)
        else:
            arr = np.asarray(pcm_or_samples, dtype=np.float32)
        total = arr.size // channels
        if total <= 0:
            return [0.0] * num_bins, [0.0] * num_bins
        if channels > 1:
            mono = arr[:total * channels].reshape(total, channels).mean(axis=1)
        else:
            mono = arr[:total]
        edges = np.linspace(0, total, num_bins + 1, dtype=np.int64)
        peaks = np.zeros(num_bins, dtype=np.float32)
        rms = np.zeros(num_bins, dtype=np.float32)
        abs_mono = np.abs(mono)
        sq_mono = mono * mono
        for i in range(num_bins):
            a = int(edges[i])
            b = int(edges[i + 1])
            if b <= a:
                b = min(total, a + 1)
            if a >= total:
                break
            peaks[i] = float(abs_mono[a:b].max())
            rms[i] = math.sqrt(float(sq_mono[a:b].mean()))
        top = float(peaks.max())
        if top > 1e-6:
            peaks = np.clip(peaks / top, 0.0, 1.0)
            rms = np.clip(rms / top, 0.0, 1.0)
        return [round(float(v), 4) for v in peaks], [round(float(v), 4) for v in rms]
    # Pure-Python fallback.
    scale = (1.0 / 32768.0) if is_int16 else 1.0
    total = len(pcm_or_samples) // channels
    if total <= 0:
        return [0.0] * num_bins, [0.0] * num_bins
    peaks_out = []
    rms_out = []
    for i in range(num_bins):
        a = int(i * total / num_bins)
        b = max(a + 1, int((i + 1) * total / num_bins))
        b = min(total, b)
        pk = 0.0
        sq = 0.0
        n = b - a
        for f in range(a, b):
            if channels == 1:
                v = pcm_or_samples[f] * scale
            else:
                base = f * channels
                v = 0.5 * (pcm_or_samples[base] + pcm_or_samples[base + 1]) * scale
            av = abs(v)
            if av > pk:
                pk = av
            sq += v * v
        peaks_out.append(pk)
        rms_out.append(math.sqrt(sq / n) if n else 0.0)
    top = max(peaks_out) if peaks_out else 0.0
    if top > 1e-6:
        peaks_out = [round(min(1.0, v / top), 4) for v in peaks_out]
        rms_out = [round(min(1.0, v / top), 4) for v in rms_out]
    return peaks_out, rms_out


def _pcm_to_analysis_mono(pcm: array, rate: int, channels: int,
                          analysis_rate: int = 16000) -> tuple[list[float], int]:
    """Fast mono downmix (at ~16 kHz) solely for beat detection."""
    channels = max(1, int(channels))
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        arr = np.frombuffer(pcm, dtype="<i2").astype(np.float32) * (1.0 / 32768.0)
        total = arr.size // channels
        if total <= 0:
            return [], max(1, rate)
        mono = arr[:total * channels].reshape(total, channels).mean(axis=1) if channels > 1 else arr[:total]
        stride = max(1, int(rate // analysis_rate)) if rate > analysis_rate else 1
        if stride > 1:
            mono = mono[::stride]
            rate = max(1, int(round(rate / stride)))
        return mono.tolist(), rate
    total = len(pcm) // channels
    stride = max(1, int(rate // analysis_rate)) if rate > analysis_rate else 1
    out_rate = max(1, int(round(rate / stride))) if stride > 1 else rate
    scale = 1.0 / 32768.0
    if channels == 1:
        mono_list = [pcm[i] * scale for i in range(0, total, stride)]
    else:
        mono_list = [0.5 * (pcm[i * channels] + pcm[i * channels + 1]) * scale for i in range(0, total, stride)]
    return mono_list, out_rate


def load_track_studio(track, path, *, ffmpeg=None, num_bars: int = MAX_PEAKS,
                      wave_bins: int = WAVE_BINS) -> tuple[dict, array, int, int, list[float], list[float]]:
    """Decode ``path`` once at 48 kHz stereo and compute beats + 2048-bin waveform.

    Returns ``(track_dict, pcm_int16, sample_rate, channels, wave_peaks, wave_rms)``.
    """
    base = _track(track)
    pcm, rate, channels = load_audio_playback(path, ffmpeg=ffmpeg)
    frames = len(pcm) // max(1, channels)
    duration = frames / rate if rate > 0 else 0.0
    wave_peaks, wave_rms = compute_waveform_profile(pcm, channels=channels, num_bins=wave_bins, is_int16=True)
    # Compact 256-bar preview for project JSON / legacy DLYAUD01 compatibility.
    bars = max(1, min(MAX_PEAKS, int(num_bars)))
    if len(wave_peaks) >= bars:
        step = len(wave_peaks) / bars
        preview_peaks = [
            round(max(wave_peaks[int(i * step):max(int(i * step) + 1, int((i + 1) * step))]), 3)
            for i in range(bars)
        ]
    else:
        preview_peaks = [round(v, 3) for v in wave_peaks]
    mono, mono_rate = _pcm_to_analysis_mono(pcm, rate, channels)
    bpm, beats = detect_beats(mono, mono_rate)
    analyzed = validate({
        "path": str(path), "name": Path(path).name,
        "duration_s": round(min(DURATION_MAX, duration), 4),
        "bpm": bpm, "beats": beats, "waveform_peaks": preview_peaks,
    }) or {}
    merged = _finish({**base, **{k: analyzed[k] for k in
                                 ("path", "name", "duration_s", "bpm", "beats", "waveform_peaks")}})
    return merged or {}, pcm, int(rate), int(channels), wave_peaks, wave_rms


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


def move_marker(track, index: int, time_s: float) -> dict | None:
    """Move marker ``index`` to ``time_s``, keeping its label."""
    value = _track(track)
    markers = [dict(m) for m in value["markers"]]
    if not 0 <= index < len(markers):
        raise IndexError("No marker at that index")
    moved = markers.pop(index)
    moved["time_s"] = round(_clamped(time_s, 0.0, TIME_LIMIT, "Marker time"), 4) + 0.0
    # Append moved last so if it lands within MARKER_SAME_TIME of another, the moved one wins cleanly.
    markers.append(moved)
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


def set_bus(track, bus: str) -> dict | None:
    """Assign the primary track's mixdown bus (``voice``, ``sfx``, or ``music``)."""
    return _finish({**_track(track), "bus": _bus(bus, "Anim audio bus")})


def toggle_export_stems(track, enabled: bool | None = None) -> dict | None:
    """Toggle exporting isolated 48 kHz WAV bus stems alongside the master mix."""
    value = _track(track)
    next_val = (not value.get("export_stems", False)) if enabled is None else bool(enabled)
    return _finish({**value, "export_stems": next_val})


def toggle_auto_duck(track, enabled: bool | None = None) -> dict | None:
    """Toggle FFmpeg sidechaincompress music ducking under Voice clips."""
    value = _track(track)
    next_val = (not value.get("auto_duck", False)) if enabled is None else bool(enabled)
    return _finish({**value, "auto_duck": next_val})


def set_duck_amount_db(track, duck_db: float) -> dict | None:
    """Set auto-duck attenuation depth in dB (``-24..-3``)."""
    return _finish({**_track(track),
                    "duck_amount_db": _clamped(duck_db, *DUCK_RANGE_DB, "Duck amount")})


def cycle_duck_amount_db(track) -> dict | None:
    """Cycle auto-duck attenuation through ``-6 / -12 / -18 / -24 dB`` and enable ducking."""
    value = _track(track)
    cur = float(value.get("duck_amount_db", DUCK_DEFAULT_DB))
    nxt = DUCK_PRESETS_DB[0]
    for idx, preset in enumerate(DUCK_PRESETS_DB):
        if abs(cur - preset) < 0.5:
            nxt = DUCK_PRESETS_DB[(idx + 1) % len(DUCK_PRESETS_DB)]
            break
    return _finish({**value, "auto_duck": True, "duck_amount_db": nxt})


def toggle_bus_mute(track, bus: str, muted: bool | None = None) -> dict | None:
    """Toggle mute on one audio bus (``music``, ``voice``, or ``sfx``)."""
    target = _bus(bus, "Bus mute")
    value = _track(track)
    cur = set(value.get("bus_muted", ()))
    is_muted = target in cur
    if target == "music" and value.get("bus", DEFAULT_BUS) == "music":
        is_muted = is_muted or bool(value.get("muted", False))
    want = (not is_muted) if muted is None else bool(muted)
    if want:
        cur.add(target)
    else:
        cur.discard(target)
    updated = {**value, "bus_muted": [b for b in AUDIO_BUSES if b in cur]}
    if target == "music" and value.get("bus", DEFAULT_BUS) == "music":
        updated["muted"] = want
    return _finish(updated)


def toggle_bus_solo(track, bus: str) -> dict | None:
    """Toggle solo on one audio bus (``music``, ``voice``, or ``sfx``)."""
    target = _bus(bus, "Bus solo")
    value = _track(track)
    nxt = "" if value.get("bus_solo", "") == target else target
    return _finish({**value, "bus_solo": nxt})


def bus_effective_muted(track, bus: str) -> bool:
    """True when ``bus`` is silenced either by explicit mute or another bus's solo."""
    value = validate(track)
    if not value:
        return False
    target = _bus(bus, "Bus")
    solo = value.get("bus_solo", "")
    if solo and solo != target:
        return True
    if target in value.get("bus_muted", ()):
        return True
    if target == "music" and value.get("bus", DEFAULT_BUS) == "music" and value.get("muted"):
        return True
    return False


def add_clip(
    track,
    path: str | Path,
    *,
    bus: str = "voice",
    start_s: float = 0.0,
    duration_s: float = 0.0,
    gain_db: float = 0.0,
    name: str = "",
) -> dict | None:
    """Append one bus-tagged audio clip to the timeline audio track."""
    value = _track(track)
    existing = [dict(c) for c in value.get("clips", ())]
    if len(existing) >= MAX_AUDIO_CLIPS:
        raise ValueError(f"A track holds at most {MAX_AUDIO_CLIPS} audio clips")
    next_id = max((c["id"] for c in existing), default=0) + 1
    p = str(path).strip()
    existing.append({
        "id": next_id,
        "path": p,
        "name": (name or Path(p).name).strip()[:128],
        "bus": _bus(bus, "Clip bus"),
        "start_s": _clamped(start_s, *OFFSET_RANGE, "Clip start"),
        "duration_s": _clamped(duration_s, 0.0, DURATION_MAX, "Clip duration"),
        "gain_db": _clamped(gain_db, *GAIN_RANGE, "Clip gain"),
        "muted": False,
    })
    return _finish({**value, "clips": existing})


def remove_clip(track, clip_id: int) -> dict | None:
    """Remove a bus-tagged clip by id."""
    value = _track(track)
    remaining = [dict(c) for c in value.get("clips", ()) if c["id"] != clip_id]
    return _finish({**value, "clips": remaining})


def update_clip(track, clip_id: int, **changes) -> dict | None:
    """Update one clip's bus, timing, gain, name, or mute state."""
    value = _track(track)
    clips = [dict(c) for c in value.get("clips", ())]
    found = False
    for clip in clips:
        if clip["id"] == clip_id:
            for k, v in changes.items():
                if k in ("path", "name", "bus", "start_s", "duration_s", "gain_db", "muted"):
                    clip[k] = v
            found = True
            break
    if not found:
        raise KeyError(f"No audio clip with id {clip_id}")
    return _finish({**value, "clips": clips})


def all_clips(track, *, include_muted: bool = False) -> list[dict]:
    """Unified flat list of primary track (if present) + all additional bus clips."""
    value = validate(track)
    if not value:
        return []
    out: list[dict] = []
    primary_bus = value.get("bus", DEFAULT_BUS)
    primary_silenced = value["muted"] or bus_effective_muted(value, primary_bus)
    if value["path"] and (include_muted or not primary_silenced):
        out.append({
            "id": 0,
            "path": value["path"],
            "name": value["name"],
            "bus": primary_bus,
            "start_s": value["offset_s"],
            "duration_s": value["duration_s"],
            "gain_db": value["gain_db"],
            "muted": primary_silenced,
            "primary": True,
        })
    for clip in value.get("clips", ()):
        silenced = clip["muted"] or bus_effective_muted(value, clip["bus"])
        if include_muted or not silenced:
            out.append({**clip, "muted": silenced, "primary": False})
    return out


def has_multibus_features(track) -> bool:
    """True when the track uses extra clips, stem export, or auto-ducking."""
    value = validate(track)
    if not value:
        return False
    return bool(
        value.get("clips")
        or value.get("export_stems")
        or value.get("auto_duck")
    )


def export_ready(track) -> bool:
    """The track has opted-in audible audio (primary or clips) whose files exist."""
    value = validate(track)
    if not value:
        return False
    if not (value["include_in_export"] or value.get("export_stems")):
        return False
    for clip in all_clips(value, include_muted=False):
        if clip["path"] and Path(clip["path"]).is_file():
            return True
    return False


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
    """One ``waveOut`` stream of 16-bit mono or stereo PCM buffers held in memory."""

    def __init__(self, sample_rate: int, channels: int = 1):
        channels = 2 if int(channels) >= 2 else 1
        block_align = channels * 2
        self._winmm = ctypes.WinDLL("winmm")  # type: ignore[attr-defined]
        self._handle = ctypes.c_void_p()
        self._channels = channels
        fmt = _WaveFormatEx(_WAVE_FORMAT_PCM, channels, sample_rate, sample_rate * block_align,
                            block_align, 16, 0)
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


def _default_output(sample_rate: int, channels: int = 1):
    if sys.platform != "win32":
        return None
    try:
        return WinMMOutput(sample_rate, channels=channels)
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


def playback_mix_key(track) -> str:
    """Stable key describing the audible multi-bus mix of ``track`` (Music + Voice + SFX)."""
    validated = validate(track)
    if not validated:
        return ""
    parts: list[str] = [
        f"duck={int(bool(validated.get('auto_duck')))}:{validated.get('duck_amount_db', DUCK_DEFAULT_DB):.1f}",
    ]
    if validated.get("path"):
        pbus = validated.get("bus", DEFAULT_BUS)
        pmuted = bool(validated.get("muted")) or bus_effective_muted(validated, pbus)
        parts.append(
            f"main={validated['path']}|{pbus}|{validated.get('offset_s', 0.0):.4f}|"
            f"{validated.get('gain_db', 0.0):.2f}|{int(pmuted)}"
        )
    for c in validated.get("clips", ()):
        cmuted = bool(c.get("muted")) or bus_effective_muted(validated, c["bus"])
        parts.append(
            f"clip={c['id']}|{c['path']}|{c['bus']}|{c['start_s']:.4f}|"
            f"{c['gain_db']:.2f}|{int(cmuted)}"
        )
    return "multibus::" + ";".join(parts)


def _cached_clip_pcm(path: str, *, ffmpeg=None, clip_cache: dict | None = None) -> tuple[array, int, int] | None:
    p = Path(path)
    try:
        st = p.stat()
    except OSError:
        return None
    cache_key = (str(p), st.st_size, st.st_mtime_ns)
    if clip_cache is not None and cache_key in clip_cache:
        return clip_cache[cache_key]
    try:
        pcm, rate, channels = load_audio_playback(str(p), ffmpeg=ffmpeg)
    except Exception:  # noqa: BLE001 - skip unreadable clip without blocking siblings
        return None
    val = (pcm, int(rate), int(channels))
    if clip_cache is not None:
        if len(clip_cache) > 96:
            clip_cache.clear()
        clip_cache[cache_key] = val
    return val


def _to_stereo_48k_float(pcm: array, rate: int, channels: int):
    """Convert int16 PCM at ``rate``/``channels`` into float32 (N, 2) at PLAYBACK_TARGET_RATE."""
    import numpy as np
    arr = np.frombuffer(pcm, dtype="<i2").astype(np.float32)
    ch = max(1, int(channels))
    frames = len(arr) // ch
    if frames <= 0:
        return np.zeros((0, 2), dtype=np.float32)
    arr = arr[:frames * ch].reshape(frames, ch)
    if ch == 1:
        stereo = np.repeat(arr, 2, axis=1)
    else:
        stereo = arr[:, :2]
    if rate != PLAYBACK_TARGET_RATE and rate > 0:
        out_frames = max(1, int(round(frames * PLAYBACK_TARGET_RATE / float(rate))))
        xs = np.linspace(0.0, frames - 1, out_frames, dtype=np.float32)
        idx = np.arange(frames, dtype=np.float32)
        left = np.interp(xs, idx, stereo[:, 0]).astype(np.float32)
        right = np.interp(xs, idx, stereo[:, 1]).astype(np.float32)
        stereo = np.stack((left, right), axis=1)
    return stereo


def mix_track_playback(
    track,
    *,
    ffmpeg=None,
    clip_cache: dict | None = None,
) -> tuple[array, int, int]:
    """Mix all unmuted Music, Voice, and SFX sources into one 48 kHz stereo PCM buffer.

    Returned PCM starts at timeline ``t = 0.0 s`` with all offsets, clip gains,
    bus mute/solo flags, and Music auto-ducking under Voice clips baked in.
    """
    validated = validate(track)
    if not validated:
        return array("h"), PLAYBACK_TARGET_RATE, 2
    entries: list[tuple[str, str, float, float]] = []  # (path, bus, start_s, gain_db)
    if validated.get("path"):
        pbus = validated.get("bus", DEFAULT_BUS)
        if not validated.get("muted") and not bus_effective_muted(validated, pbus):
            entries.append((
                validated["path"], pbus,
                float(validated.get("offset_s", 0.0)),
                float(validated.get("gain_db", 0.0)),
            ))
    for c in validated.get("clips", ()):
        if not c.get("muted") and not bus_effective_muted(validated, c["bus"]):
            entries.append((c["path"], c["bus"], float(c["start_s"]), float(c["gain_db"])))
    if not entries:
        return array("h"), PLAYBACK_TARGET_RATE, 2

    decoded: list[tuple[str, float, float, array, int, int]] = []
    max_end_s = 0.0
    voice_spans: list[tuple[float, float]] = []
    for path, bus, start_s, gain_db in entries:
        item = _cached_clip_pcm(path, ffmpeg=ffmpeg, clip_cache=clip_cache)
        if item is None:
            continue
        pcm, rate, ch = item
        dur_s = (len(pcm) // max(1, ch)) / float(max(1, rate))
        end_s = start_s + dur_s
        if end_s <= 0.0:
            continue
        max_end_s = max(max_end_s, min(end_s, float(MAX_RENDER_S)))
        if bus == "voice":
            voice_spans.append((max(0.0, start_s), min(end_s, float(MAX_RENDER_S))))
        decoded.append((bus, start_s, gain_db, pcm, rate, ch))
    if not decoded or max_end_s <= 0.0:
        return array("h"), PLAYBACK_TARGET_RATE, 2

    total_frames = max(1, int(math.ceil(max_end_s * PLAYBACK_TARGET_RATE)))
    auto_duck = bool(validated.get("auto_duck")) and bool(voice_spans)
    duck_scale = 10.0 ** (float(validated.get("duck_amount_db", DUCK_DEFAULT_DB)) / 20.0) if auto_duck else 1.0

    try:
        import numpy as np
    except ImportError:
        np = None

    if np is not None:
        mix = np.zeros((total_frames, 2), dtype=np.float32)
        duck_env = None
        if auto_duck:
            duck_env = np.ones(total_frames, dtype=np.float32)
            att = int(round(0.04 * PLAYBACK_TARGET_RATE))
            rel = int(round(0.24 * PLAYBACK_TARGET_RATE))
            for s0, s1 in voice_spans:
                f0 = max(0, int(round(s0 * PLAYBACK_TARGET_RATE)))
                f1 = min(total_frames, int(round(s1 * PLAYBACK_TARGET_RATE)))
                if f1 > f0:
                    duck_env[f0:f1] = np.minimum(duck_env[f0:f1], duck_scale)
                a0 = max(0, f0 - att)
                if f0 > a0:
                    u = np.linspace(0.0, 1.0, f0 - a0, dtype=np.float32)
                    g = 1.0 - (1.0 - duck_scale) * (u * u * (3.0 - 2.0 * u))
                    duck_env[a0:f0] = np.minimum(duck_env[a0:f0], g)
                r1 = min(total_frames, f1 + rel)
                if r1 > f1:
                    u = np.linspace(0.0, 1.0, r1 - f1, dtype=np.float32)
                    g = duck_scale + (1.0 - duck_scale) * (u * u * (3.0 - 2.0 * u))
                    duck_env[f1:r1] = np.minimum(duck_env[f1:r1], g)
        for bus, start_s, gain_db, pcm, rate, ch in decoded:
            stereo = _to_stereo_48k_float(pcm, rate, ch)
            if len(stereo) == 0:
                continue
            dst_start = int(round(start_s * PLAYBACK_TARGET_RATE))
            src_start = 0
            if dst_start < 0:
                src_start = -dst_start
                dst_start = 0
            take = min(len(stereo) - src_start, total_frames - dst_start)
            if take <= 0:
                continue
            chunk = stereo[src_start:src_start + take] * float(10.0 ** (gain_db / 20.0))
            if bus == "music" and duck_env is not None:
                chunk = chunk * duck_env[dst_start:dst_start + take, None]
            mix[dst_start:dst_start + take] += chunk
        np.clip(mix, -32767.0, 32767.0, out=mix)
        out = array("h")
        out.frombytes(mix.astype("<i2").tobytes())
        return out, PLAYBACK_TARGET_RATE, 2

    # Pure-Python fallback when NumPy is absent.
    mix_buf = [0.0] * (total_frames * 2)
    for bus, start_s, gain_db, pcm, rate, ch in decoded:
        k = 10.0 ** (gain_db / 20.0)
        ch_n = max(1, int(ch))
        src_frames = len(pcm) // ch_n
        dst_start = int(round(start_s * PLAYBACK_TARGET_RATE))
        for i in range(src_frames):
            df = dst_start + int(round(i * PLAYBACK_TARGET_RATE / float(max(1, rate))))
            if 0 <= df < total_frames:
                l = pcm[i * ch_n] * k
                r = pcm[i * ch_n + (1 if ch_n > 1 else 0)] * k
                mix_buf[df * 2] += l
                mix_buf[df * 2 + 1] += r
    out = array("h", (max(-32767, min(32767, int(v))) for v in mix_buf))
    return out, PLAYBACK_TARGET_RATE, 2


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
        self._channels = 1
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
    def channels(self) -> int:
        return self._channels

    @property
    def sample_rate(self) -> int:
        return self._rate

    @property
    def duration_s(self) -> float:
        denom = self._rate * max(1, self._channels)
        return len(self._pcm) / denom if denom else 0.0

    def load(self, path, *, ffmpeg=None) -> None:
        pcm, rate, channels = load_audio_playback(path, ffmpeg=ffmpeg)
        self.load_pcm(pcm, rate, channels=channels, path=str(path))

    def load_pcm(self, pcm: array, sample_rate: int, *, channels: int = 1, path: str = "") -> None:
        ch = 2 if int(channels) >= 2 else 1
        buf = pcm if isinstance(pcm, array) and pcm.typecode == "h" else array("h", pcm)
        usable = len(buf) - (len(buf) % ch)
        if usable != len(buf):
            buf = buf[:usable]
        with self._lock:
            self.stop()
            self._pcm, self._rate, self._channels, self._path = buf, int(sample_rate), ch, path
            self._gain_cache = None

    def load_samples(self, samples, sample_rate: int, *, path: str = "") -> None:
        pcm, rate = _resample_int16(samples, int(sample_rate))
        with self._lock:
            self.stop()
            self._pcm, self._rate, self._channels, self._path = pcm, rate, 1, path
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
        """16-bit PCM (mono or interleaved stereo) of timeline span ``[t0, t1)``."""
        rate = self._rate
        ch = max(1, self._channels)
        if rate <= 0 or t1 <= t0:
            return b""
        t1 = min(float(t1), float(t0) + MAX_RENDER_S)
        start_frame = int(round((t0 - offset_s) * rate))
        count_frames = int(round((t1 - t0) * rate))
        pcm = self._gained(gain_db)
        total_frames = len(pcm) // ch
        out = array("h")
        if start_frame < 0:
            pad = min(count_frames, -start_frame)
            out.extend(array("h", bytes(2 * ch * pad)))
            count_frames -= pad
            start_frame = 0
        if count_frames > 0 and start_frame < total_frames:
            take = min(count_frames, total_frames - start_frame)
            piece = pcm[start_frame * ch:(start_frame + take) * ch]
            out.extend(piece)
            count_frames -= take
        if count_frames > 0:
            out.extend(array("h", bytes(2 * ch * count_frames)))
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
        try:
            output = self._factory(self._rate, self._channels)
        except TypeError:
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
    "AUDIO_BUSES", "AnimAudioError", "AnimAudioPlayer", "BUS_LABELS", "DEFAULT_BUS",
    "DUCK_DEFAULT_DB", "DUCK_PRESETS_DB", "DUCK_RANGE_DB", "MAX_AUDIO_CLIPS", "WinMMOutput",
    "add_clip", "add_marker", "all_clips", "analyze_anim_audio", "analyze_samples",
    "beat_times_on_timeline", "bus_effective_muted", "clear_audio", "compute_face_activity_bars",
    "compute_waveform_profile", "cycle_duck_amount_db", "detect_beats", "energy_envelope", "export_ready",
    "has_multibus_features", "load_audio_playback", "load_track", "load_track_studio",
    "mix_track_playback", "move_marker", "novelty_curve", "pick_onsets", "playback_mix_key",
    "remove_clip", "remove_marker",
    "rename_marker", "set_bus", "set_duck_amount_db", "set_gain_db", "set_offset_s",
    "shutdown_all_players", "snap_time", "toggle_auto_duck", "toggle_bus_mute", "toggle_bus_solo",
    "toggle_export", "toggle_export_stems", "toggle_mute", "toggle_snap_beats", "update_clip", "validate",
]
