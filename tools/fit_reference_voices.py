"""Calibrate captured source voices to a temporary game loopback recording.

This produces a source-only assembly and a per-use editor sheet. The reference
is used to estimate voice timing and stereo gain; it is never included in the
assembled WAV. Calibration is specific to the measured replay scene.
"""

import argparse
import csv
import json
import math
import shutil
from pathlib import Path

import numpy as np
import soundfile as sf


def _next_fast_len(n: int) -> int:
    """Smallest 5-smooth length >= n for fast pocketfft RFFT (pure NumPy, no external FFT deps)."""
    if n <= 2:
        return max(1, int(n))
    best = 1 << (n - 1).bit_length()
    p5 = 1
    while p5 < best:
        p35 = p5
        while p35 < best:
            rem = (n + p35 - 1) // p35
            p2 = 1 << (rem - 1).bit_length() if rem > 1 else 1
            cand = p35 * p2
            if cand < best:
                best = cand
            p35 *= 3
        p5 *= 5
    return best


def _pearson_correlation(a: np.ndarray, b: np.ndarray) -> float:
    """Chunked Pearson correlation avoiding full 2xN temporary copies."""
    af = a.ravel()
    bf = b.ravel()
    n = af.size
    if n == 0:
        return 0.0
    mean_a = float(af.mean(dtype=np.float64))
    mean_b = float(bf.mean(dtype=np.float64))
    sum_aa = 0.0
    sum_bb = 0.0
    sum_ab = 0.0
    chunk = 262144
    for start in range(0, n, chunk):
        stop = min(n, start + chunk)
        da = af[start:stop].astype(np.float64, copy=False) - mean_a
        db = bf[start:stop].astype(np.float64, copy=False) - mean_b
        sum_aa += float(np.dot(da, da))
        sum_bb += float(np.dot(db, db))
        sum_ab += float(np.dot(da, db))
    if sum_aa <= 0.0 or sum_bb <= 0.0:
        return 0.0
    return max(-1.0, min(1.0, sum_ab / math.sqrt(sum_aa * sum_bb)))


def _fft_correlate_valid(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    """Exact valid-mode cross-correlation via real FFT (pure NumPy)."""
    a = np.asarray(a, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    n_a, n_b = a.shape[0], b.shape[0]
    if n_b == 0 or n_a < n_b:
        return np.empty(0, dtype=np.float64)
    n_out = n_a - n_b + 1
    n_fft = _next_fast_len(n_a)
    prod = np.fft.rfft(a, n=n_fft) * np.conj(np.fft.rfft(b, n=n_fft))
    return np.fft.irfft(prod, n=n_fft)[:n_out]


def resample_poly(x: np.ndarray, up: int, down: int, axis: int = 0) -> np.ndarray:
    """Kaiser-windowed polyphase rational resampler (pure NumPy, matches scipy defaults)."""
    arr = np.asarray(x, dtype=np.float64)
    up, down = int(up), int(down)
    if up <= 0 or down <= 0:
        raise ValueError("Resample factors must be positive integers")
    g = math.gcd(up, down)
    up //= g
    down //= g
    if up == down or arr.size == 0:
        return arr.astype(x.dtype, copy=True) if hasattr(x, "dtype") else arr.copy()
    moved = np.moveaxis(arr, axis, 0)
    orig_shape = moved.shape
    n_in = orig_shape[0]
    flat = moved.reshape(n_in, -1)
    max_rate = max(up, down)
    f_c = 1.0 / max_rate
    half_len = 10 * max_rate
    t = np.arange(-half_len, half_len + 1, dtype=np.float64)
    h = np.sinc(f_c * t) * np.kaiser(2 * half_len + 1, 5.0)
    h *= up / np.sum(h)
    pad_l = (up - (half_len % up)) % up
    center_taps = (half_len + pad_l) // up
    total_len = len(h) + pad_l
    pad_r = (up - (total_len % up)) % up
    h_pad = np.pad(h, (pad_l, pad_r))
    taps = len(h_pad) // up
    poly = h_pad.reshape(taps, up)
    padded = np.pad(flat, ((center_taps, taps), (0, 0)), mode="constant")
    n_out = (n_in * up + down - 1) // down
    out = np.empty((n_out, flat.shape[1]), dtype=np.float64)
    tap_offsets = np.arange(taps, dtype=np.int64)
    chunk = 16384
    for start in range(0, n_out, chunk):
        stop = min(n_out, start + chunk)
        u = np.arange(start, stop, dtype=np.int64) * down
        q = u // up
        p = u % up
        idx = (q + 2 * center_taps)[:, None] - tap_offsets[None, :]
        # padded[j + center_taps] == flat[j], so j = q + center_taps - t maps to
        # q + 2 * center_taps - t; mask out-of-range tail indices cleanly.
        valid = (idx >= 0) & (idx < padded.shape[0])
        safe_idx = np.where(valid, idx, 0)
        weights = np.where(valid, poly[:, p].T, 0.0)
        out[start:stop] = np.einsum("ij,ijk->ik", weights, padded[safe_idx])
    result = out.reshape((n_out,) + orig_shape[1:])
    result = np.moveaxis(result, 0, axis)
    return result.astype(x.dtype, copy=False) if hasattr(x, "dtype") else result


def fit(args):
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "sounds").mkdir(exist_ok=True)

    reference, sr = sf.read(args.reference_wav, always_2d=True, dtype="float32")
    if sr != 48000 or reference.shape[1] != 2:
        raise ValueError("Reference must be 48 kHz stereo")
    if not np.isfinite(reference).all():
        raise ValueError("Reference audio contains nonfinite samples")
    reference = reference.astype(np.float64)
    engine_start = getattr(args, "engine_start", None)
    speed = float(getattr(args, "speed", 1.0) or 1.0)
    if engine_start is None:
        if not getattr(args, "reference_json", None):
            raise ValueError("A reference JSON is required for loopback audio.")
        meta = json.loads(args.reference_json.read_text(encoding="utf-8"))
        origin = meta["first_block_end_monotonic"] - meta["loopback_block_frames"] / sr
        qpc_frequency = int(meta.get("qpc_frequency", 10_000_000))
    else:
        meta = None
        origin = 0.0
        qpc_frequency = 10_000_000
    rates = {}
    with args.state_csv.open(newline="", encoding="utf-8") as stream:
        for row in csv.DictReader(stream):
            rate = float(row["slot_20"])
            if 0.25 <= rate <= 4:
                rates.setdefault(row["voice_id"], []).append(rate)

    cache = {}
    voices = []
    with (args.source_dir / "audio_usage.csv").open(newline="", encoding="utf-8") as stream:
        usage = list(csv.DictReader(stream))
    for row in usage:
        asset = (row.get("source_wav") or "").strip()
        if not asset:
            continue
        asset_path = args.source_dir / asset
        if asset not in cache:
            if not asset_path.is_file():
                continue
            wave, source_rate = sf.read(asset_path, always_2d=True, dtype="float32")
            if source_rate != sr:
                wave = resample_poly(wave, sr, source_rate, axis=0)
            if wave.shape[1] == 1:
                wave = np.repeat(wave, 2, axis=1)
            if not np.isfinite(wave[:, :2]).all():
                raise ValueError("Source audio contains nonfinite samples")
            cache[asset] = wave[:, :2]
        source = cache[asset]
        if engine_start is not None:
            start_engine = row.get("start_engine_seconds") or ""
            if not start_engine:
                continue
            raw = round(((float(start_engine) - float(engine_start)) / speed) * sr)
            stop_engine = row.get("stop_engine_seconds") or ""
            end = (round(((float(stop_engine) - float(engine_start)) / speed) * sr)
                   if stop_engine else len(reference))
            rate = speed
            # The engine WAV is frame-locked, so the onset can land exactly on
            # the event sample. Search a little before it instead of assuming
            # the loopback device's output delay.
            lo = max(0, raw - round(.015 * sr))
        else:
            raw = round((int(row["start_qpc"]) / qpc_frequency - origin) * sr)
            end = (round((int(row["stop_qpc"]) / qpc_frequency - origin) * sr)
                   if row["stop_qpc"] else len(reference))
            rate = float(np.median(rates.get(row["voice_id"], [1.0])))
            lo = max(0, raw + round(.015 * sr))
        hi = min(len(reference) - 500, raw + round(.16 * sr))
        if hi <= lo or (engine_start is None and end < lo):
            continue
        source_offset = max(0, -raw) * rate
        if engine_start is not None:
            n = min(len(reference) - hi,
                    int((len(source) - source_offset) / rate), round(8 * sr))
        else:
            n = min(end - lo, len(reference) - hi,
                    int((len(source) - source_offset) / rate), round(8 * sr))
        if n < 512:
            continue
        positions = source_offset + np.arange(n) * rate
        wave = np.column_stack([
            np.interp(positions, np.arange(len(source)), source[:, channel])
            for channel in range(2)
        ]).astype(np.float32)
        energy = np.sum(wave.astype(np.float64) ** 2, axis=0)
        if np.sum(energy) < 1e-9:
            continue
        hi_bound = min(hi, len(reference) - n)
        if hi_bound <= lo:
            continue
        section_len = (hi_bound + n) - lo
        n_fft = _next_fast_len(section_len)
        wave_fft_conj = np.conj(np.fft.rfft(wave, n=n_fft, axis=0)).astype(np.complex64, copy=False)
        voices.append({"row": row, "lo": lo, "hi": hi_bound, "wave": wave,
                       "n_fft": n_fft, "wave_fft_conj": wave_fft_conj,
                       "energy": energy, "place": None, "gain": np.zeros(2),
                       "rate": rate, "source_offset": source_offset})

    residual = reference.copy()
    max_gain = float(getattr(args, "max_gain", 1.0))
    progress = []
    for iteration in range(args.passes):
        for voice in voices:
            wave = voice["wave"]
            n = len(wave)
            if voice["place"] is not None:
                at = voice["place"]
                residual[at:at + n] += wave * voice["gain"]
            lo = voice["lo"]
            hi = voice["hi"]
            section = residual[lo:hi + n].astype(np.float32, copy=False)
            n_fft = voice["n_fft"]
            n_out = hi - lo + 1
            sec_fft = np.fft.rfft(section, n=n_fft, axis=0).astype(np.complex64, copy=False)
            cov = np.fft.irfft(sec_fft * voice["wave_fft_conj"], n=n_fft, axis=0)[:n_out].astype(np.float64, copy=False)
            gains = np.clip(np.divide(cov, voice["energy"], out=np.zeros_like(cov),
                                      where=voice["energy"] > 0), 0.0, max_gain)
            score = np.sum(2.0 * gains * cov - gains * gains * voice["energy"], axis=1)
            index = int(np.argmax(score))
            voice["place"] = lo + index
            voice["gain"] = gains[index]
            at = voice["place"]
            residual[at:at + n] -= wave * voice["gain"]
        assembled = reference - residual
        correlation = _pearson_correlation(reference, assembled)
        progress.append(correlation)
        print(f"pass {iteration + 1}: correlation={correlation:.6f}", flush=True)

    offset = round(args.clip_offset * sr)
    finish = (min(len(reference), offset + round(args.clip_duration * sr))
              if args.clip_duration is not None else len(reference))
    if not 0 <= offset < finish:
        raise ValueError("Invalid clip interval")
    assembled = reference - residual
    clip_reference = reference[offset:finish]
    clip_assembled = assembled[offset:finish]
    clip_residual = residual[offset:finish]
    sf.write(args.output / "reconstructed.wav", clip_assembled, sr, subtype="FLOAT")

    rows = []
    copied = set()
    for voice in voices:
        at = voice["place"]
        if at is None or max(voice["gain"]) < 1e-5:
            continue
        stop = at + len(voice["wave"])
        if stop <= offset or at >= finish:
            continue
        row = voice["row"]
        asset = row["source_wav"]
        if asset not in copied:
            destination = args.output / asset
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(args.source_dir / asset, destination)
            copied.add(asset)
        start_in_clip = max(at, offset)
        rows.append({
            "voice_id": row["voice_id"],
            "soundevent": row["soundevent"],
            "source_wav": asset,
            "start_seconds": f"{(start_in_clip - offset) / sr:.9f}",
            "end_seconds": f"{(min(stop, finish) - offset) / sr:.9f}",
            "asset_offset_seconds": f"{(voice['source_offset'] + (start_in_clip - at) * voice['rate']) / sr:.9f}",
            "playback_rate": f"{voice['rate']:.9f}",
            "gain_left": f"{voice['gain'][0]:.9f}",
            "gain_right": f"{voice['gain'][1]:.9f}",
            "native_start_qpc": row["start_qpc"],
            "native_stop_qpc": row["stop_qpc"],
            "stop_reason": row["stop_reason"],
        })
    rows.sort(key=lambda row: (float(row["start_seconds"]), row["voice_id"]))
    columns = ("voice_id", "soundevent", "source_wav", "start_seconds", "end_seconds",
               "asset_offset_seconds", "playback_rate", "gain_left", "gain_right",
               "native_start_qpc", "native_stop_qpc", "stop_reason")
    with (args.output / "fitted_usage.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)
    correlation = _pearson_correlation(clip_reference, clip_assembled)
    ref_energy = float(np.mean(clip_reference ** 2))
    explained = 1.0 - float(np.mean(clip_residual ** 2) / ref_energy) if ref_energy > 0.0 else 0.0
    report = {
        "measurement": "Pearson waveform correlation of interleaved stereo samples",
        "correlation": correlation,
        "explained_reference_energy": explained,
        "reference_rms": float(np.sqrt(np.mean(clip_reference ** 2))),
        "difference_rms": float(np.sqrt(np.mean(clip_residual ** 2))),
        "sample_rate": sr,
        "clip_offset_seconds": offset / sr,
        "duration_seconds": len(clip_reference) / sr,
        "fitted_uses": len(rows),
        "unique_source_wavs": len(copied),
        "pass_correlations_full_capture": progress,
        "calibration": "Per-voice start offset and stereo gain fitted to this reference recording; playback rate measured from soundsystem voice slots.",
    }
    print(json.dumps(report, indent=2))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, required=True)
    parser.add_argument("--reference-wav", type=Path, required=True)
    parser.add_argument("--reference-json", type=Path)
    parser.add_argument("--state-csv", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--clip-offset", type=float, default=0.0)
    parser.add_argument("--clip-duration", type=float)
    parser.add_argument("--passes", type=int, default=6)
    parser.add_argument("--max-gain", type=float, default=1.0)
    parser.add_argument("--engine-start", type=float,
                        help="Replay seconds at the first movie WAV sample")
    parser.add_argument("--speed", type=float, default=1.0,
                        help="Movie export speed (0.5 = half-speed reference)")
    args = parser.parse_args()
    fit(args)


if __name__ == "__main__":
    main()
