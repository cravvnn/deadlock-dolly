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
import math
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import wave

from . import face_capture as fc, rig_pose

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

# (low edge Hz, high edge Hz) of the three speech bands.
_LOW_BAND = (150.0, 650.0)     # vowel openness (F1)
_MID_BAND = (650.0, 2200.0)    # mouth width vs. rounding (F2)
_HIGH_BAND = (2200.0, 6000.0)  # sibilants and fricatives

_PatchT = dict[str, dict[str, "float | int"]]


class AudioLipSyncError(RuntimeError):
    """A friendly, user-facing failure to read or analyze an audio file."""


@dataclass(frozen=True)
class AudioLipSyncResult:
    duration_s: float
    sample_rate: int
    waveform_peaks: tuple[float, ...]
    samples: list[tuple[float, _PatchT]] = field(default_factory=list)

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


# --------------------------------------------------------------------------- FFmpeg


def find_ffmpeg(configured: "str | Path | None" = None) -> "Path | None":
    """Locate FFmpeg the way Dolly's exporters do; returns None when absent."""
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


# --------------------------------------------------------------------------- WAV reading


def _pcm_to_mono(raw: bytes, width: int, channels: int) -> list[float]:
    """Decode little-endian PCM frames into mono floats in -1..1."""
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
    """Read ``path`` as mono float samples; returns ``(samples, sample_rate)``."""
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


# --------------------------------------------------------------------------- DSP helpers


def _downsample(samples: list[float], rate: int) -> tuple[list[float], int]:
    """Box-filter decimation toward ~16 kHz (enough for the 6 kHz top band)."""
    factor = int(round(rate / ANALYSIS_RATE))
    if factor <= 1:
        return samples, rate
    inv = 1.0 / factor
    n = len(samples) // factor
    return [sum(samples[i * factor:(i + 1) * factor]) * inv for i in range(n)], rate // factor


def _bandpass_coeffs(band: tuple[float, float], rate: int) -> tuple[float, float, float, float, float] | None:
    """RBJ constant-0-dB-peak band-pass biquad covering ``band`` (None above Nyquist)."""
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


def _band_energies(data: list[float], bounds: list[int], coeffs) -> list[float]:
    """Mean-square output of a band-pass biquad over each ``bounds`` segment (stateful)."""
    out = [0.0] * (len(bounds) - 1)
    if coeffs is None:
        return out
    b0, b2, a1, a2, _ = coeffs
    x1 = x2 = y1 = y2 = 0.0
    for f in range(len(bounds) - 1):
        a, z = bounds[f], bounds[f + 1]
        acc = 0.0
        for i in range(a, z):
            x = data[i]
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


def waveform_peaks(samples: list[float], bars: int = WAVEFORM_BARS) -> tuple[float, ...]:
    """``bars`` peak heights in 0..1 (normalized to the loudest bar)."""
    n = len(samples)
    if n == 0 or bars <= 0:
        return tuple(0.0 for _ in range(max(0, bars)))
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
    """Deterministic natural blink onsets every ~3.2-4.6 s (seeded by the clip length)."""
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
            # Fast close, short hold, slightly slower open.
            if u < 0.35:
                return 100.0 * (u / 0.35)
            if u < 0.55:
                return 100.0
            return 100.0 * (1.0 - (u - 0.55) / 0.45)
        if onset > t:
            break
    return 0.0


# --------------------------------------------------------------------------- analyzer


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
    """Analyze mono float ``samples`` into per-frame ``rig_pose`` patches."""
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
    frame_count = int(math.floor(duration * fps)) + 1 if samples else 0
    # Each frame owns the samples within half a frame of its time.
    bounds = [max(0, min(n, int(round((f - 0.5) / fps * rate)))) for f in range(frame_count + 1)]

    # Pass 1: raw per-frame features (loudness, band balance, zero crossings).
    bands = [_band_energies(data, bounds, _bandpass_coeffs(band, rate))
             for band in (_LOW_BAND, _MID_BAND, _HIGH_BAND)]
    rms_db: list[float] = []
    feats: list[tuple[float, float, float, float]] = []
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

    # Soft AGC: noise floor from the quiet frames, loud reference from the loud ones.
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
        # Sibilance: strong top band or a high zero-crossing rate while sounding.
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
) -> AudioLipSyncResult:
    """Read ``path`` and analyze it into a lip-sync take (see module docs)."""
    samples, rate = load_audio_mono(path, ffmpeg=ffmpeg)
    if not samples:
        raise AudioLipSyncError(f"“{Path(path).name}” contains no audio samples.")
    return analyze_samples(
        samples, rate, fps=fps, sensitivity=sensitivity, gain=gain, smoothing=smoothing,
        add_blinks=add_blinks, add_head_emphasis=add_head_emphasis,
    )


def route_patch(patch: _PatchT, *, drive_head: bool = True, drive_morphs: bool = True) -> _PatchT:
    """Drop the groups the Face Capture *Drive* checkboxes turned off."""
    return {
        "controls": dict(patch.get("controls") or {}) if drive_head else {},
        "face": dict(patch.get("face") or {}) if drive_morphs else {},
        "face_expr": dict(patch.get("face_expr") or {}) if drive_morphs else {},
    }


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
    """RDP-decimate ``result`` into Pose keys on ``timeline``; returns ``(timeline, keys)``."""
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
    "AudioLipSyncError", "AudioLipSyncResult", "FILE_TYPES", "SUPPORTED_SUFFIXES",
    "analyze_audio_lipsync", "analyze_samples", "blink_times", "find_ffmpeg", "load_audio_mono",
    "route_patch", "waveform_peaks", "write_audio_lipsync_to_timeline",
]
