"""Audio-driven lip-sync: turn a voice recording into ``rig_pose`` face keys.

Pure standard library. ``.wav`` (8/16/24/32-bit PCM, any channel count, any
sample rate) is read directly with :mod:`wave`; other formats (``.mp3``,
``.ogg``, ``.flac``, ``.m4a``, ``.aac`` and float WAVs) are decoded to a
temporary 16 kHz mono WAV through Dolly's FFmpeg.

The analyzer works frame by frame at the Anim frame rate:

* an RMS loudness envelope, normalized against an estimated noise floor and a
  robust loud reference (soft AGC), so quiet and hot recordings animate alike;
* three band-pass biquad energies (low 150-650 Hz vowel openness, mid
  650-2200 Hz mouth width vs. rounding, high 2200-6000 Hz sibilants and
  fricatives) plus the zero-crossing rate;
* a mapping onto the ``rig_pose`` patch format (``controls`` head emphasis,
  ``face`` jaw/smile/brows/blink, ``face_expr`` pucker/squint/sneer), smoothed
  with :class:`dolly.face_capture.OneEuroFilter`;
* deterministic natural blinks.

``AudioLipSyncResult.samples`` feeds straight into
:func:`dolly.face_capture.record_face_take_to_timeline`, which RDP-decimates the
dense frames into editable Pose keys.
"""
from __future__ import annotations

from array import array
from dataclasses import dataclass, field
import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import wave

from . import face_capture as fc, process_job, rig_pose

WAV_SUFFIXES = (".wav", ".wave")
DECODED_SUFFIXES = (".mp3", ".ogg", ".oga", ".opus", ".flac", ".m4a", ".aac", ".wma")
SUPPORTED_SUFFIXES = WAV_SUFFIXES + DECODED_SUFFIXES
FILE_TYPES = (
    ("Audio files", " ".join(f"*{s}" for s in SUPPORTED_SUFFIXES)),
    ("WAV audio", "*.wav *.wave"),
    ("All files", "*.*"),
)

ANALYSIS_RATE = 16000
WAVEFORM_BARS = 180
MAX_DURATION_S = 15 * 60.0
DECODE_TIMEOUT_S = 180.0
RHUBARB_TIMEOUT_S = 180.0
RHUBARB_MAX_OUTPUT_BYTES = 16 * 1024 * 1024
BACKENDS = ("biquad", "rhubarb")
RHUBARB_SHAPES = ("X", "A", "B", "C", "D", "E", "F", "G", "H")
_RHUBARB_DIR_ENV = "DOLLY_RHUBARB"

RHUBARB_VISEMES: dict[str, dict[str, float]] = {
    "X": {"jaw": 0.0, "smile": 0.0, "pucker": 0.0, "sneer": 0.0, "tongue": 0.0,
          "upper_lip": 0.0, "lower_lip": 0.0, "activity": 0.0},
    "A": {"jaw": 0.0, "smile": -6.0, "pucker": 10.0, "sneer": 0.0, "tongue": 0.0,
          "upper_lip": -45.0, "lower_lip": -35.0, "activity": 0.35},
    "B": {"jaw": 22.0, "smile": 36.0, "pucker": -22.0, "sneer": 14.0, "tongue": 0.0,
          "upper_lip": 12.0, "lower_lip": 18.0, "activity": 0.65},
    "C": {"jaw": 58.0, "smile": 24.0, "pucker": -10.0, "sneer": 6.0, "tongue": 0.0,
          "upper_lip": 18.0, "lower_lip": 32.0, "activity": 0.85},
    "D": {"jaw": 92.0, "smile": 10.0, "pucker": -15.0, "sneer": 4.0, "tongue": 0.0,
          "upper_lip": 22.0, "lower_lip": 45.0, "activity": 1.0},
    "E": {"jaw": 48.0, "smile": -10.0, "pucker": 48.0, "sneer": 0.0, "tongue": 0.0,
          "upper_lip": 10.0, "lower_lip": 24.0, "activity": 0.8},
    "F": {"jaw": 20.0, "smile": -18.0, "pucker": 85.0, "sneer": 0.0, "tongue": 0.0,
          "upper_lip": 8.0, "lower_lip": 14.0, "activity": 0.7},
    "G": {"jaw": 16.0, "smile": 8.0, "pucker": 12.0, "sneer": 20.0, "tongue": 0.0,
          "upper_lip": 30.0, "lower_lip": -55.0, "activity": 0.65},
    "H": {"jaw": 42.0, "smile": 14.0, "pucker": -6.0, "sneer": 4.0, "tongue": 35.0,
          "upper_lip": 15.0, "lower_lip": 20.0, "activity": 0.75},
}

_LOW_BAND = (150.0, 650.0)
_MID_BAND = (650.0, 2200.0)
_HIGH_BAND = (2200.0, 6000.0)

_PatchT = dict[str, dict[str, "float | int"]]


class AudioLipSyncError(RuntimeError):
    """A friendly, user-facing failure to read or analyze an audio file."""


@dataclass(frozen=True)
class VisemeCue:
    start_s: float
    end_s: float
    value: str


@dataclass(frozen=True)
class AudioLipSyncResult:
    duration_s: float
    sample_rate: int
    waveform_peaks: tuple[float, ...]
    samples: list[tuple[float, _PatchT]] = field(default_factory=list)
    backend: str = "biquad"
    viseme_cues: tuple[VisemeCue, ...] = ()

    @property
    def frame_count(self) -> int:
        return len(self.samples)

    def patch_at(self, t_s: float) -> _PatchT:
        """The analyzed patch nearest ``t_s`` (seconds from the clip start)."""
        if not self.samples:
            return {"controls": {}, "face": {}, "face_expr": {}}
        lo, hi = 0, len(self.samples) - 1
        while lo < hi:
            mid = (lo + hi) // 2
            if self.samples[mid][0] < t_s:
                lo = mid + 1
            else:
                hi = mid
        if lo > 0 and abs(self.samples[lo - 1][0] - t_s) <= abs(self.samples[lo][0] - t_s):
            lo -= 1
        return self.samples[lo][1]


def find_ffmpeg(configured: "str | Path | None" = None) -> "Path | None":
    from .video_export import bundled_ffmpeg_path, resolve_ffmpeg

    for candidate in (configured, os.environ.get("DOLLY_FFMPEG")):
        found = resolve_ffmpeg(candidate or None)
        if found is not None:
            return found
    bundled = bundled_ffmpeg_path()
    if bundled is not None:
        return bundled
    on_path = shutil.which("ffmpeg")
    if on_path:
        return Path(on_path)
    try:
        import imageio_ffmpeg
        return Path(imageio_ffmpeg.get_ffmpeg_exe())
    except (ImportError, RuntimeError, OSError):
        return None


def _decode_with_ffmpeg(path: Path, ffmpeg: "str | Path | None") -> tuple[list[float], int]:
    exe = find_ffmpeg(ffmpeg)
    if exe is None:
        raise AudioLipSyncError(
            f"“{path.name}” needs FFmpeg to decode.\n\n"
            "Pick a .wav file instead, or set up FFmpeg in Settings → Video "
            "(Dolly's bundled FFmpeg works too)."
        )
    from .ffmpeg_run import last_line, run_ffmpeg

    tmp_dir = tempfile.mkdtemp(prefix="dolly-lipsync-")
    out = Path(tmp_dir) / "decoded.wav"
    try:
        command = [
            str(exe), "-hide_banner", "-nostdin", "-loglevel", "error", "-y",
            "-i", str(path), "-vn", "-ac", "1", "-ar", str(ANALYSIS_RATE),
            "-t", str(int(MAX_DURATION_S)), "-c:a", "pcm_s16le", "-f", "wav", str(out),
        ]
        try:
            result = run_ffmpeg(command, timeout=DECODE_TIMEOUT_S, partial=out,
                                timeout_message="FFmpeg took too long decoding the audio file.")
        except OSError as exc:
            raise AudioLipSyncError(f"Could not start FFmpeg: {exc}") from exc
        except RuntimeError as exc:
            raise AudioLipSyncError(str(exc)) from exc
        if result.returncode != 0 or not out.is_file():
            raise AudioLipSyncError(f"FFmpeg could not decode “{path.name}”: {last_line(result)}")
        return _read_wav(out)
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


def _as_float32_array(samples):
    import numpy as np
    if isinstance(samples, np.ndarray):
        return samples.astype(np.float32, copy=False)
    if isinstance(samples, array) and samples.typecode == "f":
        native_f4 = "<f4" if sys.byteorder == "little" else ">f4"
        return np.frombuffer(samples, dtype=native_f4)
    return np.asarray(samples, dtype=np.float32)


def _pcm_to_mono(raw: bytes, width: int, channels: int):
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        if width == 1:
            arr = (np.frombuffer(raw, dtype=np.uint8).astype(np.float32) - np.float32(128.0)) * np.float32(1.0 / 128.0)
        elif width == 2:
            usable = len(raw) - len(raw) % 2
            arr = np.frombuffer(raw[:usable], dtype="<i2").astype(np.float32) * np.float32(1.0 / 32768.0)
        elif width == 3:
            usable = len(raw) - len(raw) % 3
            b = np.frombuffer(raw[:usable], dtype=np.uint8).reshape(-1, 3)
            vals = (b[:, 0].astype(np.int32)
                    | (b[:, 1].astype(np.int32) << 8)
                    | (b[:, 2].astype(np.int32) << 16))
            vals = np.where(vals >= 0x800000, vals - 0x1000000, vals)
            arr = vals.astype(np.float32) * np.float32(1.0 / 8388608.0)
        elif width == 4:
            usable = len(raw) - len(raw) % 4
            arr = np.frombuffer(raw[:usable], dtype="<i4").astype(np.float32) * np.float32(1.0 / 2147483648.0)
        else:
            raise _WavFormatError(f"Unsupported WAV sample width: {width * 8}-bit.")
        if channels > 1:
            frames = arr.size // channels
            arr = arr[:frames * channels].reshape(frames, channels).mean(axis=1, dtype=np.float32)
        native_f4 = "<f4" if sys.byteorder == "little" else ">f4"
        out = array("f")
        out.frombytes(np.ascontiguousarray(arr, dtype=native_f4).tobytes())
        return out
    if width == 1:
        values = [(b - 128) / 128.0 for b in raw]
    elif width == 2:
        data = array("h")
        data.frombytes(raw[: len(raw) - len(raw) % 2])
        if sys.byteorder == "big":
            data.byteswap()
        values = [v / 32768.0 for v in data]
    elif width == 3:
        usable = len(raw) - len(raw) % 3
        values = []
        append = values.append
        for i in range(0, usable, 3):
            v = raw[i] | (raw[i + 1] << 8) | (raw[i + 2] << 16)
            if v & 0x800000:
                v -= 0x1000000
            append(v / 8388608.0)
    elif width == 4:
        data = array("i")
        if data.itemsize != 4:  # pragma: no cover - exotic platforms
            count = len(raw) // 4
            values = [v / 2147483648.0 for v in struct.unpack(f"<{count}i", raw[: count * 4])]
        else:
            data.frombytes(raw[: len(raw) - len(raw) % 4])
            if sys.byteorder == "big":
                data.byteswap()
            values = [v / 2147483648.0 for v in data]
    else:
        raise _WavFormatError(f"Unsupported WAV sample width: {width * 8}-bit.")
    if channels <= 1:
        return values
    frames = len(values) // channels
    inv = 1.0 / channels
    return [sum(values[i * channels:(i + 1) * channels]) * inv for i in range(frames)]


def _read_wav(path: Path) -> tuple[list[float], int]:
    try:
        with wave.open(str(path), "rb") as wav:
            channels = wav.getnchannels()
            width = wav.getsampwidth()
            rate = wav.getframerate()
            frames = min(wav.getnframes(), int(MAX_DURATION_S * max(1, rate)))
            raw = wav.readframes(frames)
    except (wave.Error, EOFError) as exc:
        raise _WavFormatError(str(exc)) from exc
    except OSError as exc:
        raise AudioLipSyncError(f"Could not read “{path.name}”:\n{exc}") from exc
    if rate <= 0 or channels <= 0:
        raise _WavFormatError("invalid WAV header")
    return _pcm_to_mono(raw, width, channels), rate


class _WavFormatError(AudioLipSyncError):
    """A WAV the stdlib reader cannot handle (float, ADPCM…); FFmpeg may still decode it."""


def load_audio_mono(path: "str | Path", *, ffmpeg: "str | Path | None" = None) -> tuple[list[float], int]:
    p = Path(path)
    if not p.is_file():
        raise AudioLipSyncError(f"Audio file not found:\n{p}")
    suffix = p.suffix.lower()
    if suffix in WAV_SUFFIXES:
        try:
            return _read_wav(p)
        except _WavFormatError as exc:
            if find_ffmpeg(ffmpeg) is None:
                raise AudioLipSyncError(
                    f"“{p.name}” is not a plain PCM WAV ({exc}).\n\n"
                    "Re-export it as 16-bit PCM WAV, or set up FFmpeg in Settings → Video."
                ) from exc
    return _decode_with_ffmpeg(p, ffmpeg)


def _downsample(samples, rate: int):
    """Box-filter decimation toward ~16 kHz (enough for the 6 kHz top band)."""
    factor = int(round(rate / ANALYSIS_RATE))
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        arr = _as_float32_array(samples)
        if factor <= 1:
            return arr, rate
        n = arr.size // factor
        if n <= 0:
            return np.empty(0, dtype=np.float32), rate // factor
        return arr[:n * factor].reshape(n, factor).mean(axis=1, dtype=np.float32), rate // factor
    if factor <= 1:
        return samples, rate
    inv = 1.0 / factor
    n = len(samples) // factor
    return [sum(samples[i * factor:(i + 1) * factor]) * inv for i in range(n)], rate // factor


def _bandpass_coeffs(band: tuple[float, float], rate: int) -> tuple[float, float, float, float, float] | None:
    lo, hi = band
    hi = min(hi, rate * 0.45)
    if hi <= lo * 1.05:
        return None
    f0 = math.sqrt(lo * hi)
    q = f0 / (hi - lo)
    w0 = 2.0 * math.pi * f0 / rate
    alpha = math.sin(w0) / (2.0 * q)
    a0 = 1.0 + alpha
    return (alpha / a0, -alpha / a0, -2.0 * math.cos(w0) / a0, (1.0 - alpha) / a0, 1.0)


def _band_energies(data, bounds: list[int], coeffs) -> list[float]:
    n_frames = len(bounds) - 1
    if coeffs is None or n_frames <= 0:
        return [0.0] * max(0, n_frames)
    b0, b2, a1, a2, _ = coeffs
    try:
        import numpy as np
        from scipy.signal import lfilter
    except ImportError:
        lfilter = None
        np = None
    if lfilter is not None and np is not None:
        arr = np.asarray(data, dtype=np.float64)
        if arr.size == 0:
            return [0.0] * n_frames
        y = lfilter(
            np.array([b0, 0.0, b2], dtype=np.float64),
            np.array([1.0, a1, a2], dtype=np.float64),
            arr,
        )
        np.multiply(y, y, out=y)
        cs = np.empty(y.size + 1, dtype=np.float64)
        cs[0] = 0.0
        np.cumsum(y, out=cs[1:])
        b_arr = np.asarray(bounds, dtype=np.int64)
        starts = b_arr[:-1]
        ends = b_arr[1:]
        counts = np.maximum(1, ends - starts)
        return ((cs[ends] - cs[starts]) / counts).tolist()
    seq = data.tolist() if hasattr(data, "tolist") else data
    out = [0.0] * n_frames
    x1 = x2 = y1 = y2 = 0.0
    for f in range(n_frames):
        a, z = bounds[f], bounds[f + 1]
        acc = 0.0
        for i in range(a, z):
            x = seq[i]
            y = b0 * x + b2 * x2 - a1 * y1 - a2 * y2
            x2, x1 = x1, x
            y2, y1 = y1, y
            acc += y * y
        out[f] = acc / max(1, z - a)
    return out


def _percentile(values: list[float], q: float) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    idx = max(0, min(len(ordered) - 1, int(round(q * (len(ordered) - 1)))))
    return ordered[idx]


def _clamp(v: float, lo: float, hi: float) -> float:
    return lo if v < lo else hi if v > hi else v


def waveform_peaks(samples, bars: int = WAVEFORM_BARS) -> tuple[float, ...]:
    n = len(samples)
    if n == 0 or bars <= 0:
        return tuple(0.0 for _ in range(max(0, bars)))
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        arr = _as_float32_array(samples)
        starts = (np.arange(bars, dtype=np.int64) * n) // bars
        abs_arr = np.abs(arr)
        if n >= bars:
            peaks_arr = np.maximum.reduceat(abs_arr, starts)
        else:
            peaks_arr = abs_arr[np.minimum(starts, n - 1)]
        top = float(peaks_arr.max())
        if top <= 1e-6:
            return tuple(0.0 for _ in range(bars))
        norm = np.clip(peaks_arr / np.float32(top), 0.0, 1.0)
        return tuple(round(float(p), 4) for p in norm.tolist())
    peaks = []
    for b in range(bars):
        a = b * n // bars
        z = max(a + 1, (b + 1) * n // bars)
        chunk = samples[a:z]
        step = max(1, len(chunk) // 256)
        peaks.append(max((abs(v) for v in chunk[::step]), default=0.0))
    top = max(peaks)
    if top <= 1e-6:
        return tuple(0.0 for _ in peaks)
    return tuple(round(min(1.0, p / top), 4) for p in peaks)


def blink_times(duration_s: float) -> list[float]:
    state = (int(round(duration_s * 1000.0)) * 2654435761 + 12345) & 0xFFFFFFFF

    def rand() -> float:
        nonlocal state
        state = (1664525 * state + 1013904223) & 0xFFFFFFFF
        return state / 4294967296.0

    times: list[float] = []
    t = 0.9 + rand() * 1.1
    while t < duration_s - 0.15:
        times.append(round(t, 4))
        t += 3.2 + rand() * 1.4
    return times


_BLINK_LEN = 0.13


def _blink_value(t: float, onsets: list[float]) -> float:
    for onset in onsets:
        u = (t - onset) / _BLINK_LEN
        if 0.0 <= u <= 1.0:
            if u < 0.35:
                return 100.0 * (u / 0.35)
            if u < 0.55:
                return 100.0
            return 100.0 * (1.0 - (u - 0.55) / 0.45)
        if onset > t:
            break
    return 0.0


def _det(name: str, value: float) -> int:
    lo, hi = rig_pose.DETAIL_RANGES[name]
    return int(round(_clamp(value, float(lo), float(hi))))


def analyze_samples(
    samples: list[float],
    sample_rate: int,
    *,
    fps: float = 30.0,
    sensitivity: float = 1.0,
    gain: float = 1.0,
    smoothing: float = 0.45,
    add_blinks: bool = True,
    add_head_emphasis: bool = True,
) -> AudioLipSyncResult:
    if sample_rate <= 0:
        raise AudioLipSyncError("Invalid sample rate.")
    duration = len(samples) / float(sample_rate)
    peaks = waveform_peaks(samples)
    fps = _clamp(float(fps), 5.0, 120.0)
    sens = _clamp(float(sensitivity), 0.25, 3.0)
    g = _clamp(float(gain), 0.0, 2.5)
    smooth = _clamp(float(smoothing), 0.0, 1.0)

    data, rate = _downsample(samples, sample_rate)
    n = len(data)
    frame_count = int(math.floor(duration * fps)) + 1 if len(samples) > 0 else 0
    bounds = [max(0, min(n, int(round((f - 0.5) / fps * rate)))) for f in range(frame_count + 1)]

    bands = [_band_energies(data, bounds, _bandpass_coeffs(band, rate))
             for band in (_LOW_BAND, _MID_BAND, _HIGH_BAND)]
    rms_db: list[float] = []
    feats: list[tuple[float, float, float, float]] = []
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None and isinstance(data, np.ndarray) and frame_count > 0:
        data_f64 = data.astype(np.float64, copy=False)
        cs_x = np.empty(n + 1, dtype=np.float64)
        cs_x[0] = 0.0
        np.cumsum(data_f64, out=cs_x[1:])
        cs_x2 = np.empty(n + 1, dtype=np.float64)
        cs_x2[0] = 0.0
        np.cumsum(data_f64 * data_f64, out=cs_x2[1:])
        b_arr = np.asarray(bounds, dtype=np.int64)
        starts = b_arr[:-1]
        ends = b_arr[1:]
        counts = ends - starts
        safe_counts = np.maximum(1, counts)
        means = (cs_x[ends] - cs_x[starts]) / safe_counts
        variances = np.maximum(0.0, (cs_x2[ends] - cs_x2[starts]) / safe_counts - means * means)
        rms_arr = np.sqrt(variances)
        b0, b1, b2 = bands[0], bands[1], bands[2]
        means_list = means.tolist()
        rms_list = rms_arr.tolist()
        for f in range(frame_count):
            a = int(bounds[f])
            z = int(bounds[f + 1])
            count = z - a
            if count <= 1:
                rms_db.append(-120.0)
                feats.append((0.0, 0.0, 0.0, 0.0))
                continue
            rms = rms_list[f]
            rms_db.append(20.0 * math.log10(max(rms, 1e-6)))
            chunk = data_f64[a:z]
            below = chunk < means_list[f]
            crossings = int(np.count_nonzero(below[:-1] != below[1:]))
            zcr = crossings / float(count - 1)
            lo_p, mid_p, hi_p = b0[f], b1[f], b2[f]
            total = lo_p + mid_p + hi_p
            if rms < 1e-5 or total <= 1e-12:
                feats.append((0.0, 0.0, 0.0, zcr))
            else:
                feats.append((lo_p / total, mid_p / total, hi_p / total, zcr))
    else:
        for f in range(frame_count):
            a, z = bounds[f], bounds[f + 1]
            count = z - a
            if count <= 1:
                rms_db.append(-120.0)
                feats.append((0.0, 0.0, 0.0, 0.0))
                continue
            chunk = data[a:z]
            mean = sum(chunk) / count
            energy = sum((v - mean) * (v - mean) for v in chunk) / count
            rms = math.sqrt(energy)
            rms_db.append(20.0 * math.log10(max(rms, 1e-6)))
            crossings = sum(1 for i in range(1, count) if (chunk[i - 1] < mean) != (chunk[i] < mean))
            zcr = crossings / float(count - 1)
            lo_p, mid_p, hi_p = bands[0][f], bands[1][f], bands[2][f]
            total = lo_p + mid_p + hi_p
            if rms < 1e-5 or total <= 1e-12:
                feats.append((0.0, 0.0, 0.0, zcr))
            else:
                feats.append((lo_p / total, mid_p / total, hi_p / total, zcr))

    floor_db = max(-80.0, _percentile(rms_db, 0.10))
    loud_db = _percentile(rms_db, 0.95)
    span = loud_db - floor_db
    silent_clip = loud_db < -60.0 or span < 4.0
    gate_db = floor_db + max(3.0, min(9.0, span * 0.18))
    ref_span = max(12.0, loud_db - gate_db)

    levels: list[float] = []
    for db in rms_db:
        if silent_clip:
            levels.append(0.0)
            continue
        x = (db - gate_db) / ref_span
        x = _clamp(x, 0.0, 1.25)
        levels.append(_clamp((x ** 0.75) * sens, 0.0, 1.0))

    min_cutoff = 4.0 - smooth * 3.55
    filters = {
        key: fc.OneEuroFilter(min_cutoff=min_cutoff * scale, beta=0.25, d_cutoff=1.0)
        for key, scale in (
            ("jaw", 1.6), ("smile", 1.0), ("pucker", 1.0), ("sneer", 1.2), ("squint", 0.7),
            ("brows", 0.6), ("pitch", 0.5), ("yaw", 0.35),
        )
    }
    onsets = blink_times(duration) if add_blinks else []
    slow = 0.0
    slow_alpha = 1.0 - math.exp(-1.0 / (fps * 0.45))
    phase = (duration * 7.31) % (2.0 * math.pi)

    out: list[tuple[float, _PatchT]] = []
    for f in range(frame_count):
        t = round(f / fps, 4)
        level = levels[f]
        rl, rm, rh, zcr = feats[f]
        voiced = level > 0.02
        sib = _clamp(max((rh - 0.38) * 2.4, (zcr - 0.22) * 3.0), 0.0, 1.0) if voiced else 0.0
        openness = _clamp(0.35 + rl * 0.95 + rm * 0.35 - rh * 0.6, 0.18, 1.0)
        jaw = level * openness * (1.0 - 0.6 * sib) * 100.0
        width = _clamp((rm - 0.3) * 2.2, -0.25, 1.0)
        smile = level * (width * 55.0 + sib * 22.0)
        rounding = _clamp((rl - rm - 0.35) * 1.8, 0.0, 1.0) * (1.0 - sib)
        pucker = level * (rounding * 70.0 - sib * 18.0)
        sneer = level * sib * 38.0
        slow += slow_alpha * (level - slow)
        stress = _clamp((level - slow) * 2.6, 0.0, 1.0) if voiced else 0.0
        squint = stress * 18.0
        brows = stress * 32.0

        def smooth_val(key: str, value: float) -> float:
            return filters[key].filter(value, t)

        face = {
            "jaw": _det("jaw", smooth_val("jaw", jaw) * g),
            "smile": _det("smile", smooth_val("smile", smile) * g),
            "brows": _det("brows", smooth_val("brows", brows) * g),
            "blink": _det("blink", _blink_value(t, onsets)),
        }
        expr = {
            "pucker": _det("pucker", smooth_val("pucker", pucker) * g),
            "squint": _det("squint", smooth_val("squint", squint) * g),
            "sneer": _det("sneer", smooth_val("sneer", sneer) * g),
        }
        controls: dict[str, float] = {}
        if add_head_emphasis:
            activity = _clamp(slow * 1.6, 0.0, 1.0)
            pitch = smooth_val("pitch", stress * 3.2 + activity * 0.6)
            yaw = smooth_val("yaw", math.sin(2.0 * math.pi * t / 5.3 + phase) * 2.2 * activity)
            controls = {
                "head_pitch": round(_clamp(pitch, *rig_pose.CONTROL_RANGES["head_pitch"]), 2),
                "head_yaw": round(_clamp(yaw, *rig_pose.CONTROL_RANGES["head_yaw"]), 2),
            }
        out.append((t, {"controls": controls, "face": face, "face_expr": expr}))

    return AudioLipSyncResult(
        duration_s=round(duration, 4),
        sample_rate=int(sample_rate),
        waveform_peaks=peaks,
        samples=out,
    )


def find_rhubarb(configured: "str | Path | None" = None) -> "Path | None":
    """Locate an opt-in MIT Rhubarb Lip Sync CLI executable, or None when absent."""
    candidates: list[str | Path] = []
    if configured:
        candidates.append(configured)
    env_path = os.environ.get(_RHUBARB_DIR_ENV)
    if env_path:
        candidates.append(env_path)
    base = os.environ.get("LOCALAPPDATA")
    exe_name = "rhubarb.exe" if os.name == "nt" else "rhubarb"
    if base:
        candidates.append(Path(base) / "DeadlockDolly" / "tools" / "rhubarb" / exe_name)
    for raw in candidates:
        candidate = Path(str(raw).strip().strip('"'))
        if candidate.is_dir():
            candidate = candidate / exe_name
        if candidate.is_file():
            return candidate
    on_path = shutil.which("rhubarb")
    return Path(on_path) if on_path else None


def viseme_to_facs24(shape: str) -> dict[str, "float | tuple[float, float]"]:
    v = RHUBARB_VISEMES.get(str(shape or "X").upper(), RHUBARB_VISEMES["X"])
    jaw = _clamp(v["jaw"] / 100.0, 0.0, 1.0)
    smile = _clamp(v["smile"] / 100.0, 0.0, 1.0)
    frown = _clamp(-v["smile"] / 100.0, 0.0, 1.0)
    pucker = _clamp(v["pucker"] / 100.0, 0.0, 1.0)
    stretch = _clamp(-v["pucker"] / 100.0, 0.0, 1.0)
    sneer = _clamp(v["sneer"] / 100.0, 0.0, 1.0)
    upper = v["upper_lip"] / 100.0
    lower = v["lower_lip"] / 100.0
    return {
        "eyeClosedAndLidRaiser": (0.0, 0.0),
        "eyeClosed": (0.0, 0.0),
        "upperLidRaiser": (0.0, 0.0),
        "innerBrowRaiser": (0.0, 0.0),
        "outerBrowRaiser": (0.0, 0.0),
        "browLowerer": (0.0, 0.0),
        "innerBrowLowerer": (0.0, 0.0),
        "squint": (0.0, 0.0),
        "cheekRaiser": (smile * 0.35, smile * 0.35),
        "lipCornerPuller": (smile, smile),
        "lipCornerDepressor": (frown, frown),
        "lipStretcher": (stretch, stretch),
        "chinRaiser": (_clamp(-lower, 0.0, 1.0) * 0.7, _clamp(-lower, 0.0, 1.0) * 0.7),
        "upperLipRaiser": (_clamp(upper, 0.0, 1.0), _clamp(upper, 0.0, 1.0)),
        "noseWrinkler": (sneer, sneer),
        "nostrilDilator": (sneer * 0.5, sneer * 0.5),
        "lipPuckerer": (pucker, pucker),
        "upperLipTightener": (_clamp(-upper, 0.0, 1.0), _clamp(-upper, 0.0, 1.0)),
        "lowerLipTightener": (_clamp(-lower, 0.0, 1.0), _clamp(-lower, 0.0, 1.0)),
        "upperLipForward": (pucker * 0.85, pucker * 0.85),
        "lowerLipForward": (pucker * 0.75, pucker * 0.75),
        "lowerLipDepressor": (_clamp(lower, 0.0, 1.0), _clamp(lower, 0.0, 1.0)),
        "jawOpen": jaw,
        "jawSuckAndThrust": _clamp(pucker * 0.25 - _clamp(-lower, 0.0, 1.0) * 0.2, -1.0, 1.0),
    }


def parse_rhubarb_json(raw_text: str) -> tuple[float, tuple[VisemeCue, ...]]:
    if not isinstance(raw_text, str) or len(raw_text.encode("utf-8")) > RHUBARB_MAX_OUTPUT_BYTES:
        raise AudioLipSyncError("Rhubarb output is empty or exceeds the size limit.")
    try:
        payload = json.loads(raw_text)
    except json.JSONDecodeError as exc:
        raise AudioLipSyncError(f"Rhubarb produced invalid JSON: {exc}") from exc
    if not isinstance(payload, dict) or not isinstance(payload.get("mouthCues"), list):
        raise AudioLipSyncError("Rhubarb output is missing mouthCues.")

    cues: list[VisemeCue] = []
    for index, raw in enumerate(payload["mouthCues"]):
        if not isinstance(raw, dict):
            raise AudioLipSyncError(f"Rhubarb cue {index} is malformed.")
        start = raw.get("start")
        end = raw.get("end")
        val = str(raw.get("value", "")).strip().upper()
        if (isinstance(start, bool) or not isinstance(start, (int, float))
                or isinstance(end, bool) or not isinstance(end, (int, float))
                or not math.isfinite(start) or not math.isfinite(end)
                or start < 0.0 or end < start):
            raise AudioLipSyncError(f"Rhubarb cue {index} has invalid timestamps.")
        if val not in RHUBARB_VISEMES:
            val = "X"
        cues.append(VisemeCue(start_s=round(float(start), 4), end_s=round(float(end), 4), value=val))

    cues.sort(key=lambda c: (c.start_s, c.end_s))
    meta = payload.get("metadata") if isinstance(payload.get("metadata"), dict) else {}
    raw_dur = meta.get("duration")
    if isinstance(raw_dur, (int, float)) and not isinstance(raw_dur, bool) and math.isfinite(raw_dur) and raw_dur >= 0:
        duration_s = float(raw_dur)
    else:
        duration_s = cues[-1].end_s if cues else 0.0
    if duration_s > MAX_DURATION_S:
        raise AudioLipSyncError(f"Audio is longer than {int(MAX_DURATION_S // 60)} minutes.")
    return round(duration_s, 4), tuple(cues)


def _write_pcm16_wav(path: Path, samples, rate: int) -> None:
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        arr = _as_float32_array(samples)
        pcm_bytes = np.clip(np.rint(np.clip(arr, -1.0, 1.0) * 32767.0), -32768.0, 32767.0).astype("<i2").tobytes()
    else:
        pcm = array("h", (int(round(_clamp(s, -1.0, 1.0) * 32767.0)) for s in samples))
        if sys.byteorder != "little":
            pcm.byteswap()
        pcm_bytes = pcm.tobytes()
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(int(rate))
        wf.writeframes(pcm_bytes)


def run_rhubarb_cues(
    audio_path: "str | Path",
    *,
    rhubarb: "str | Path | None" = None,
    transcript: "str | None" = None,
    samples: "list[float] | None" = None,
    sample_rate: "int | None" = None,
    ffmpeg: "str | Path | None" = None,
    timeout: float = RHUBARB_TIMEOUT_S,
) -> tuple[float, tuple[VisemeCue, ...]]:
    """Execute opt-in MIT Rhubarb CLI inside a kill-on-close Job Object."""
    exe = find_rhubarb(rhubarb)
    if exe is None:
        raise AudioLipSyncError(
            "Rhubarb Lip Sync was not found.\n\n"
            "Download the MIT Rhubarb release and select rhubarb.exe, set DOLLY_RHUBARB, "
            "or place it in %LOCALAPPDATA%\\DeadlockDolly\\tools\\rhubarb\\rhubarb.exe."
        )
    src = Path(audio_path)
    with tempfile.TemporaryDirectory(prefix="dolly-rhubarb-") as tmp:
        tmp_dir = Path(tmp)
        input_wav: Path
        if samples is not None and sample_rate is not None:
            input_wav = tmp_dir / "input.wav"
            _write_pcm16_wav(input_wav, samples, sample_rate)
        elif src.is_file() and src.suffix.lower() in (".wav", ".wave", ".ogg"):
            input_wav = src
        else:
            pcm, rate = load_audio_mono(src, ffmpeg=ffmpeg)
            input_wav = tmp_dir / "input.wav"
            _write_pcm16_wav(input_wav, pcm, rate)

        cmd = [str(exe), "-f", "json", "--extendedShapes", "GHX", "--machineReadable"]
        clean_transcript = (transcript or "").strip()
        if clean_transcript:
            dialog_path = tmp_dir / "dialog.txt"
            dialog_path.write_text(clean_transcript + "\n", encoding="utf-8")
            cmd.extend(["--dialogFile", str(dialog_path)])
        cmd.append(str(input_wav))

        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
        try:
            proc = process_job.run_in_job(
                cmd,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=max(5.0, float(timeout)),
                creationflags=flags,
            )
        except subprocess.TimeoutExpired as exc:
            raise AudioLipSyncError("Rhubarb timed out analyzing this clip.") from exc
        except OSError as exc:
            raise AudioLipSyncError(f"Could not launch Rhubarb:\n{exc}") from exc

        if proc.returncode != 0:
            err = (proc.stderr or proc.stdout or "").strip().splitlines()
            tail = err[-1] if err else f"exit code {proc.returncode}"
            raise AudioLipSyncError(f"Rhubarb failed to analyze “{src.name}”:\n{tail}")
        return parse_rhubarb_json(proc.stdout or "")


def analyze_rhubarb_cues(
    cues: "tuple[VisemeCue, ...] | list[VisemeCue]",
    duration_s: float,
    sample_rate: int = ANALYSIS_RATE,
    peaks: "tuple[float, ...] | None" = None,
    *,
    fps: float = 30.0,
    gain: float = 1.0,
    smoothing: float = 0.45,
    add_blinks: bool = True,
    add_head_emphasis: bool = True,
) -> AudioLipSyncResult:
    if sample_rate <= 0:
        raise AudioLipSyncError("Invalid sample rate.")
    duration = max(0.0, float(duration_s))
    fps = _clamp(float(fps), 5.0, 120.0)
    g = _clamp(float(gain), 0.0, 2.5)
    smooth = _clamp(float(smoothing), 0.0, 1.0)
    ordered = tuple(sorted(cues, key=lambda c: (c.start_s, c.end_s)))
    frame_count = int(math.floor(duration * fps)) + 1 if duration > 0.0 else 0

    min_cutoff = 5.5 - smooth * 4.5
    filters = {
        key: fc.OneEuroFilter(min_cutoff=min_cutoff * scale, beta=0.35, d_cutoff=1.0)
        for key, scale in (
            ("jaw", 1.8), ("smile", 1.1), ("pucker", 1.2), ("sneer", 1.2),
            ("tongue", 1.2), ("upper_lip", 1.4), ("lower_lip", 1.4),
            ("brows", 0.6), ("squint", 0.7), ("pitch", 0.5), ("yaw", 0.35),
        )
    }
    onsets = blink_times(duration) if add_blinks else []
    slow = 0.0
    slow_alpha = 1.0 - math.exp(-1.0 / (fps * 0.45))
    phase = (duration * 7.31) % (2.0 * math.pi)
    cue_idx = 0
    out: list[tuple[float, _PatchT]] = []

    for f in range(frame_count):
        t = round(f / fps, 4)
        while cue_idx < len(ordered) and ordered[cue_idx].end_s <= t + 1e-6:
            cue_idx += 1
        shape = "X"
        if cue_idx < len(ordered) and ordered[cue_idx].start_s <= t + 1e-6:
            shape = ordered[cue_idx].value
        target = RHUBARB_VISEMES.get(shape, RHUBARB_VISEMES["X"])
        act = target["activity"]
        slow += slow_alpha * (act - slow)
        stress = _clamp((act - slow) * 2.2, 0.0, 1.0) if act > 0.05 else 0.0

        def sv(key: str, raw: float) -> float:
            return filters[key].filter(raw, t)

        jaw = sv("jaw", target["jaw"]) * g
        smile = sv("smile", target["smile"]) * g
        pucker = sv("pucker", target["pucker"]) * g
        sneer = sv("sneer", target["sneer"]) * g
        tongue = sv("tongue", target["tongue"]) * g
        upper_lip = sv("upper_lip", target["upper_lip"]) * g
        lower_lip = sv("lower_lip", target["lower_lip"]) * g
        brows = sv("brows", stress * 28.0) * g
        squint = sv("squint", stress * 16.0) * g

        face = {
            "jaw": _det("jaw", jaw),
            "smile": _det("smile", smile),
            "brows": _det("brows", brows),
            "blink": _det("blink", _blink_value(t, onsets)),
        }
        expr = {
            "pucker": _det("pucker", pucker),
            "squint": _det("squint", squint),
            "sneer": _det("sneer", sneer),
            "tongue": _det("tongue", tongue),
        }
        face_lr = {
            "upper_lip": _det("upper_lip", upper_lip),
            "lower_lip": _det("lower_lip", lower_lip),
        }
        controls: dict[str, float] = {}
        if add_head_emphasis:
            head_act = _clamp(slow * 1.4, 0.0, 1.0)
            pitch = sv("pitch", stress * 3.0 + head_act * 0.5)
            yaw = sv("yaw", math.sin(2.0 * math.pi * t / 5.3 + phase) * 2.0 * head_act)
            controls = {
                "head_pitch": round(_clamp(pitch, *rig_pose.CONTROL_RANGES["head_pitch"]), 2),
                "head_yaw": round(_clamp(yaw, *rig_pose.CONTROL_RANGES["head_yaw"]), 2),
            }
        out.append((t, {"controls": controls, "face": face, "face_expr": expr, "face_lr": face_lr}))

    return AudioLipSyncResult(
        duration_s=round(duration, 4),
        sample_rate=int(sample_rate),
        waveform_peaks=peaks if peaks is not None else tuple(0.0 for _ in range(WAVEFORM_BARS)),
        samples=out,
        backend="rhubarb",
        viseme_cues=ordered,
    )


def analyze_audio_lipsync(
    path: "str | Path",
    *,
    fps: float = 30.0,
    sensitivity: float = 1.0,
    add_blinks: bool = True,
    add_head_emphasis: bool = True,
    gain: float = 1.0,
    smoothing: float = 0.45,
    ffmpeg: "str | Path | None" = None,
    backend: str = "biquad",
    rhubarb: "str | Path | None" = None,
    transcript: "str | None" = None,
) -> AudioLipSyncResult:
    mode = str(backend or "biquad").strip().lower()
    if mode not in BACKENDS:
        raise AudioLipSyncError(f"Unsupported lip-sync backend: {backend!r}")
    samples, rate = load_audio_mono(path, ffmpeg=ffmpeg)
    if len(samples) == 0:
        raise AudioLipSyncError(f"“{Path(path).name}” contains no audio samples.")
    if mode == "rhubarb":
        duration_s, cues = run_rhubarb_cues(
            path, rhubarb=rhubarb, transcript=transcript,
            samples=samples, sample_rate=rate, ffmpeg=ffmpeg,
        )
        duration = max(duration_s, len(samples) / float(rate))
        return analyze_rhubarb_cues(
            cues, duration, rate, waveform_peaks(samples),
            fps=fps, gain=gain, smoothing=smoothing,
            add_blinks=add_blinks, add_head_emphasis=add_head_emphasis,
        )
    return analyze_samples(
        samples, rate, fps=fps, sensitivity=sensitivity, gain=gain, smoothing=smoothing,
        add_blinks=add_blinks, add_head_emphasis=add_head_emphasis,
    )


def route_patch(patch: _PatchT, *, drive_head: bool = True, drive_morphs: bool = True) -> _PatchT:
    out: _PatchT = {
        "controls": dict(patch.get("controls") or {}) if drive_head else {},
        "face": dict(patch.get("face") or {}) if drive_morphs else {},
        "face_expr": dict(patch.get("face_expr") or {}) if drive_morphs else {},
    }
    if patch.get("face_lr") is not None:
        out["face_lr"] = dict(patch.get("face_lr") or {}) if drive_morphs else {}
    return out


def write_audio_lipsync_to_timeline(
    timeline: dict | None,
    uid: int,
    result: AudioLipSyncResult,
    *,
    base_pose: dict | None = None,
    start_time_s: float = 0.0,
    epsilon: float = 3.0,
    drive_head: bool = True,
    drive_morphs: bool = True,
) -> tuple[dict, int]:
    samples = result.samples
    skip = max(0.0, -float(start_time_s))
    if skip > 0.0:
        samples = [(t - skip, p) for t, p in samples if t >= skip - 1e-6]
        start_time_s = 0.0
    if not (drive_head and drive_morphs):
        samples = [(t, route_patch(p, drive_head=drive_head, drive_morphs=drive_morphs))
                   for t, p in samples]
    return fc.record_face_take_to_timeline(
        timeline, uid, samples, base_pose=base_pose, start_time_s=start_time_s, epsilon=epsilon,
    )


__all__ = [
    "AudioLipSyncError", "AudioLipSyncResult", "BACKENDS", "FILE_TYPES",
    "RHUBARB_SHAPES", "RHUBARB_VISEMES", "SUPPORTED_SUFFIXES", "VisemeCue",
    "analyze_audio_lipsync", "analyze_rhubarb_cues", "analyze_samples", "blink_times",
    "find_ffmpeg", "find_rhubarb", "load_audio_mono", "parse_rhubarb_json",
    "route_patch", "run_rhubarb_cues", "viseme_to_facs24", "waveform_peaks",
    "write_audio_lipsync_to_timeline",
]
