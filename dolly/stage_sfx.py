"""Reference SFX for Stage takes: a scratch ``.wav`` of the shot's stock sounds.

After a Stage take the editor can write, beside the video::

    <stem>_sfx_ref.wav    48 kHz, 16-bit, stereo PCM, peak-normalized
    <stem>_sfx_cues.json  the cue sheet (times, sources, .vsnd paths)

for an editor to line the shot's foley up in After Effects or Premiere. It is
a reference track, not the game's mix: no distance, no occlusion, no music.

Cues come from the Stage Anim timeline:

1. Clip strips: each clip's ``CNmTaggedSoundEvent`` tags
   (:mod:`dolly.vpk_clip_events`) resolved through the character model's
   ``TaggedSoundSettings_t.m_taggedSounds`` (stock models keep it in a KV3
   text string inside DATA; else the hero's own ``scripts/tagged_sounds/
   <hero>_anim_sounds.vdata``: tag -> ``m_soundEvent``) and the hero's
   ``soundevents/hero/<hero>.vsndevts`` (event -> ``vsnd_files``, ``volume``
   in dB), placed with the strip's start, trim, speed and loop.
2. Stage FX cues: a muzzle flash plays its hero's
   ``sounds/weapons/<hero>/*fire*`` sound; any other effect the
   ``sounds/abilities`` or ``sounds/weapons`` sound whose stem matches the
   effect's (exactly, else the longest shared ``_`` prefix of two or more
   words, preferring a cast / start / impact over a loop).

Every stock sound checked is MP3 (44.1 kHz) after the ``.vsnd_c`` blocks, a
few PCM16; ``RIFF`` WAV and PCM16 decode in pure Python (``wave``), MP3 and
Opus through FFmpeg when present. A cue that cannot be found or decoded is
skipped and counted; nothing here raises into a take. Times are shot seconds
divided by the take's play speed (the video clock).
"""
from __future__ import annotations

from array import array
from dataclasses import dataclass, field
import json
import logging
import math
import os
import re
from pathlib import Path, PurePosixPath
import sys
import subprocess
import tempfile
import wave

from . import source2_assets, stage_fx, vpk_clip_events

LOG = logging.getLogger("dolly")

SAMPLE_RATE = 48000
CHANNELS = 2
PEAK = 10 ** (-1.0 / 20.0)
MAX_SECONDS = 600.0
MAX_CUES = 2048
MAX_SOUND_SECONDS = 30.0
FORMAT = "deadlock-dolly-stage-sfx"
WAV_SUFFIX = "_sfx_ref.wav"
CUES_SUFFIX = "_sfx_cues.json"
_PREFERRED = ("_cast", "_start", "_fire", "_impact", "_explode", "_01", "_activate")
_LOOPS = ("_lp", "_loop", "_looping")
_TAGGED_VDATA = re.compile(r"scripts/tagged_sounds/[A-Za-z0-9_/]+\.vdata")


@dataclass
class SoundCue:
    time_s: float
    source: str
    label: str
    owner_uid: int = 0
    clip: str = ""
    tag: str = ""
    fx: str = ""
    event: str = ""
    vsnd: str = ""
    gain: float = 1.0
    mixed: bool = False
    reason: str = ""

    def sheet(self, speed: float, speed_map=None) -> dict:
        video_time = (speed_map.out_time(self.time_s) if speed_map is not None
                      else self.time_s / speed)
        row = {"time_s": round(self.time_s, 4), "video_time_s": round(video_time, 4),
               "source": self.source, "label": self.label}
        for name in ("clip", "tag", "fx", "event", "vsnd"):
            value = getattr(self, name)
            if value:
                row[name] = value
        if self.owner_uid:
            row["uid"] = self.owner_uid
        row["gain"] = round(self.gain, 4)
        row["mixed"] = self.mixed
        if self.reason:
            row["skipped"] = self.reason
        return row


def _volume_gain(value) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        return 1.0
    clamped = min(20.0, max(-200.0, float(value)))
    return min(4.0, max(0.0, 10 ** (clamped / 20.0)))


def _vsnd_path(value) -> str:
    path = str(value or "").replace("\\", "/").strip().casefold()
    if path.endswith(".vsnd"):
        path += "_c"
    return path if path.endswith(".vsnd_c") and path.startswith("sounds/") else ""


class StockSounds:

    def __init__(self, archive, decoder=None):
        self.archive = archive
        self.decoder = decoder
        self._clips: dict[str, object] = {}
        self._tags: dict[str, dict] = {}
        self._events: dict[str, dict] = {}
        self._event_files: dict[str, dict | None] = {}
        self._folders: dict[str, list[str]] = {}

    def _kv3(self, path, block="DATA", index=0):
        try:
            payload = self.archive.read(path)
        except (OSError, ValueError):
            return None
        return source2_assets.kv3_block(payload, block, index, self.decoder)

    def clip_events(self, clip_path):
        if clip_path not in self._clips:
            self._clips[clip_path] = vpk_clip_events.read_clip_events(
                self.archive, clip_path, self.decoder)
        return self._clips[clip_path]

    def tagged_sounds(self, model) -> dict:
        source = vpk_clip_events.model_source(model)
        if source in self._tags:
            return self._tags[source]
        result = {}
        root = self._kv3(source + "_c") if source else None
        settings = root.get("TaggedSoundSettings_t") if isinstance(root, dict) else None
        files = settings.get("m_taggedSounds") if isinstance(settings, dict) else None
        if (not isinstance(files, list) or not files) and root is not None:
            files = list(dict.fromkeys(_TAGGED_VDATA.findall(json.dumps(root))))
        if not isinstance(files, list) or not files:
            files = [f"scripts/tagged_sounds/{name}_anim_sounds.vdata"
                     for name in vpk_clip_events.hero_names(source)]
        for vdata in files:
            path = str(vdata or "").replace("\\", "/").casefold()
            if path.endswith(".vdata"):
                path += "_c"
            table = self._kv3(path) if path.endswith(".vdata_c") else None
            if not isinstance(table, dict):
                continue
            for tag, entry in table.items():
                if isinstance(entry, dict) and isinstance(entry.get("m_soundEvent"), str):
                    result.setdefault(tag.casefold(), entry["m_soundEvent"])
        self._tags[source] = result
        return result

    def _event_table(self, path) -> dict:
        if path not in self._event_files:
            root = self._kv3(path)
            self._event_files[path] = root if isinstance(root, dict) else None
        return self._event_files[path] or {}

    def sound_event(self, name, model=None) -> dict | None:
        if not isinstance(name, str) or not name:
            return None
        key = name.casefold()
        if key in self._events:
            return self._events[key]
        candidates = []
        hero = name.split(".", 1)[0].casefold()
        for stem in [hero, *vpk_clip_events.hero_names(model or "")]:
            path = f"soundevents/hero/{stem}.vsndevts_c"
            if path not in candidates and self.archive.exists(path):
                candidates.append(path)
        candidates += [path for path in self.archive.names("soundevents/hero/", ".vsndevts_c")
                       if path not in candidates]
        found = None
        for path in candidates:
            table = self._event_table(path)
            entry = next((value for event, value in table.items()
                          if event.casefold() == key and isinstance(value, dict)), None)
            if entry is None:
                continue
            files = entry.get("vsnd_files")
            files = [files] if isinstance(files, str) else files
            files = [p for p in (_vsnd_path(item) for item in files or ())
                     if p and self.archive.exists(p)]
            if files:
                found = {"files": files, "gain": _volume_gain(entry.get("volume"))}
                break
        self._events[key] = found
        return found

    def _folder_sounds(self, root, folder) -> list[str]:
        key = f"{root}{folder}/"
        if key not in self._folders:
            self._folders[key] = self.archive.names(key, ".vsnd_c")
        return self._folders[key]

    def fx_sound(self, fx_path, model=None) -> str:
        path = PurePosixPath(str(fx_path or "").casefold())
        parts = path.parts
        if len(parts) < 3 or parts[0] != "particles":
            return ""
        stem = path.stem
        folder = parts[-2]
        if parts[1] == "weapon_fx" and any(token in stem for token in ("muzzle", "firing", "fire")):
            for name in [folder, *vpk_clip_events.hero_names(model or "")]:
                sounds = [s for s in self._folder_sounds("sounds/weapons/", name)
                          if "fire" in PurePosixPath(s).stem]
                if sounds:
                    def rank(sound):
                        leaf = PurePosixPath(sound).stem
                        return (0 if leaf.endswith("_fire_01") else 1,
                                1 if any(t in leaf for t in ("first", "last", "_lp", "alt")) else 0,
                                len(leaf), leaf)
                    return min(sounds, key=rank)
            return ""
        pool = []
        for root in ("sounds/abilities/", "sounds/weapons/"):
            for name in dict.fromkeys([folder, *vpk_clip_events.hero_names(model or "")]):
                pool += self._folder_sounds(root, name)
        if not pool:
            return ""
        stems = {sound: PurePosixPath(sound).stem for sound in pool}
        words = stem.split("_")
        for count in range(len(words), 1, -1):
            prefix = "_".join(words[:count])
            exact = [s for s, leaf in stems.items() if leaf == prefix]
            if exact:
                return sorted(exact)[0]
            close = [s for s, leaf in stems.items() if leaf.startswith(prefix + "_")]
            if close:
                def rank(sound):
                    leaf = stems[sound][len(prefix):]
                    loop = any(token in leaf for token in _LOOPS)
                    preferred = next((i for i, token in enumerate(_PREFERRED) if token in leaf),
                                     len(_PREFERRED))
                    return (loop, preferred, len(leaf), sound)
                return min(close, key=rank)
        return ""


def _objects_by_uid(objects) -> dict:
    result = {}
    for obj in objects or ():
        uid = obj.get("uid") if isinstance(obj, dict) else getattr(obj, "uid", 0)
        if uid:
            result[int(uid)] = obj
    return result


def _model_of(obj) -> str:
    if obj is None:
        return ""
    return str(obj.get("model", "") if isinstance(obj, dict) else getattr(obj, "model", "") or "")


def has_sources(timeline) -> bool:
    timeline = timeline or {}
    return bool(timeline.get("clips") or timeline.get("fx"))


def collect_cues(timeline, objects, sounds: StockSounds, *, clip_paths=None) -> list[SoundCue]:
    timeline = timeline or {}
    owners = _objects_by_uid(objects)
    cues: list[SoundCue] = []
    rotation: dict[str, int] = {}

    def pick(files, key):
        index = rotation.get(key, 0)
        rotation[key] = index + 1
        return files[index % len(files)]

    for strip in timeline.get("clips", []):
        path = strip.get("path") or (clip_paths or {}).get(strip.get("clip_id"))
        if not path:
            continue
        events = sounds.clip_events(path)
        if events is None or not events.sounds:
            continue
        model = _model_of(owners.get(strip.get("uid")))
        tags = sounds.tagged_sounds(model) if model else {}
        label = vpk_clip_events.clip_label(path)
        for event in events.sounds:
            for time_s in vpk_clip_events.strip_times(strip, events.duration_s, event.time_s):
                cue = SoundCue(time_s, "clip", f"{label} - {event.name}",
                               owner_uid=int(strip.get("uid", 0)), clip=path, tag=event.name)
                name = tags.get(event.name.casefold())
                found = sounds.sound_event(name, model) if name else None
                if found:
                    cue.event = name
                    cue.vsnd = pick(found["files"], name)
                    cue.gain = found["gain"]
                else:
                    cue.reason = "no stock sound for this tag"
                cues.append(cue)
                if len(cues) >= MAX_CUES:
                    return sorted(cues, key=lambda c: c.time_s)
    for fx in timeline.get("fx", []):
        model = _model_of(owners.get(fx.get("uid"))) if fx.get("uid") else ""
        cue = SoundCue(float(fx["start_s"]), "fx", fx.get("name") or stage_fx.display_name(
            fx["path"]), owner_uid=int(fx.get("uid", 0)), fx=fx["path"])
        cue.vsnd = sounds.fx_sound(fx["path"], model)
        if not cue.vsnd:
            cue.reason = "no stock sound matches this effect"
        cues.append(cue)
    cues.sort(key=lambda c: (c.time_s, c.source, c.label))
    return cues[:MAX_CUES]


def _ffmpeg():
    try:
        from .clip_audio import _ffmpeg as find
        return find()
    except (RuntimeError, OSError, ImportError):
        return None


def _resample(samples: array, rate: int, channels: int) -> array:
    """Interleaved int16 ``samples`` as 48 kHz stereo (linear interpolation)."""
    if channels not in (1, 2) or rate <= 0:
        raise ValueError("Unsupported PCM layout")
    frames = len(samples) // channels
    if frames <= 0:
        return array("h")
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        native_i2 = "<i2" if sys.byteorder == "little" else ">i2"
        if isinstance(samples, array) and samples.typecode == "h":
            arr = np.frombuffer(samples, dtype=native_i2)
        else:
            arr = np.asarray(samples, dtype=np.int16)
        if channels == 1:
            left = arr[:frames]
            right = left
        else:
            stereo = arr[:frames * channels].reshape(frames, channels)
            left = stereo[:, 0]
            right = stereo[:, 1]
        if rate == SAMPLE_RATE:
            interleaved = np.empty((frames, 2), dtype=native_i2)
            interleaved[:, 0] = left
            interleaved[:, 1] = right
            out = array("h")
            out.frombytes(interleaved.tobytes())
            return out
        count = int(frames * SAMPLE_RATE / rate)
        if count <= 0:
            return array("h")
        pos = np.arange(count, dtype=np.float64) * (rate / SAMPLE_RATE)
        base = pos.astype(np.int64)
        frac = pos - base
        nxt = np.minimum(base + 1, frames - 1)
        l_f = left.astype(np.float64)
        out_l = (l_f[base] + (l_f[nxt] - l_f[base]) * frac).astype(native_i2)
        if channels == 1:
            out_r = out_l
        else:
            r_f = right.astype(np.float64)
            out_r = (r_f[base] + (r_f[nxt] - r_f[base]) * frac).astype(native_i2)
        interleaved = np.empty((count, 2), dtype=native_i2)
        interleaved[:, 0] = out_l
        interleaved[:, 1] = out_r
        out = array("h")
        out.frombytes(interleaved.tobytes())
        return out
    left = samples[0::channels][:frames]
    right = samples[1::channels][:frames] if channels == 2 else left
    if rate == SAMPLE_RATE:
        out = array("h", bytes(4 * frames))
        out[0::2] = array("h", left)
        out[1::2] = array("h", right)
        return out
    count = int(frames * SAMPLE_RATE / rate)
    out = array("h", bytes(4 * count))
    step = rate / SAMPLE_RATE
    for index in range(count):
        position = index * step
        base = int(position)
        frac = position - base
        nxt = min(base + 1, frames - 1)
        out[2 * index] = int(left[base] + (left[nxt] - left[base]) * frac)
        out[2 * index + 1] = int(right[base] + (right[nxt] - right[base]) * frac)
    return out


def _pcm_from_wav(data: bytes) -> array:
    import io
    try:
        with wave.open(io.BytesIO(data), "rb") as reader:
            if reader.getsampwidth() != 2:
                raise ValueError("Only 16-bit WAV sounds decode without FFmpeg")
            rate, channels = reader.getframerate(), reader.getnchannels()
            frames = reader.readframes(min(reader.getnframes(), int(rate * MAX_SOUND_SECONDS)))
    except wave.Error as exc:
        raise ValueError(f"WAV sound could not be decoded: {exc}") from exc
    samples = array("h")
    samples.frombytes(frames)
    return _resample(samples, rate, channels)


def _pcm_with_ffmpeg(data: bytes, ffmpeg) -> array:
    from .ffmpeg_run import run_ffmpeg
    from .runtime import external_program_environment
    with tempfile.TemporaryDirectory(prefix="dolly-sfx-") as folder:
        source = Path(folder) / "sound.bin"
        target = Path(folder) / "sound.raw"
        source.write_bytes(data)
        command = [str(ffmpeg), "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
                   "-i", str(source), "-t", str(MAX_SOUND_SECONDS), "-f", "s16le",
                   "-ac", str(CHANNELS), "-ar", str(SAMPLE_RATE), str(target)]
        with external_program_environment() as environment:
            result = run_ffmpeg(command, timeout=60.0, env=environment, partial=target)
        if result.returncode or not target.is_file():
            raise ValueError("FFmpeg could not decode the sound")
        samples = array("h")
        samples.frombytes(target.read_bytes())
        return samples


def decode_vsnd(payload, *, ffmpeg=None, decoder=None) -> array:
    """A ``.vsnd_c`` as interleaved 48 kHz stereo int16. ``ValueError`` when
    it cannot be decoded (no FFmpeg for MP3 / Opus, an unknown layout)."""
    audio = source2_assets.trailing_payload(payload)
    if not audio:
        raise ValueError("The sound has no audio stream")
    if audio[:4] == b"RIFF":
        try:
            return _pcm_from_wav(audio)
        except ValueError:
            if ffmpeg is not None:
                return _pcm_with_ffmpeg(audio, ffmpeg)
            raise
    compressed = audio[:3] == b"ID3" or audio[:4] == b"OggS" or (
        len(audio) > 1 and audio[0] == 0xFF and (audio[1] & 0xE0) == 0xE0)
    if not compressed:
        header = source2_assets.kv3_block(payload, "CTRL", 0, decoder)
        sound = header.get("m_vSound") if isinstance(header, dict) else None
        if isinstance(sound, dict) and sound.get("m_nFormat") == "PCM16":
            rate, channels = sound.get("m_nRate"), sound.get("m_nChannels")
            if isinstance(rate, int) and isinstance(channels, int) and rate > 0:
                samples = array("h")
                usable = len(audio) - len(audio) % (2 * max(1, channels))
                samples.frombytes(audio[:usable][:int(rate * MAX_SOUND_SECONDS) * 2 * channels])
                return _resample(samples, rate, channels)
    if ffmpeg is None:
        raise ValueError("FFmpeg is needed to decode this sound")
    return _pcm_with_ffmpeg(audio, ffmpeg)


def mix(placed, duration_s: float) -> tuple[array, float]:
    """``placed`` ``[(video_time_s, samples, gain), ...]`` summed into one
    float buffer of ``duration_s`` (48 kHz stereo), peak-normalized to
    -1 dBFS. Returns the int16 buffer and the gain applied."""
    raw_duration = float(duration_s)
    duration_s = min(MAX_SECONDS, max(0.0, raw_duration)) if math.isfinite(raw_duration) else 0.0
    frames = int(round(duration_s * SAMPLE_RATE))
    total = CHANNELS * frames
    if total == 0:
        return array("h"), 1.0
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        native_i2 = "<i2" if sys.byteorder == "little" else ">i2"
        buf = np.zeros(total, dtype=np.float32)
        for time_s, samples, gain in placed:
            t = float(time_s)
            g = float(gain)
            if not (math.isfinite(t) and math.isfinite(g)) or t < 0.0:
                continue
            start = int(round(t * SAMPLE_RATE)) * CHANNELS
            if start >= total:
                continue
            if isinstance(samples, array) and samples.typecode == "h":
                src = np.frombuffer(samples, dtype=native_i2)
            else:
                src = np.asarray(samples, dtype=np.int16)
            count = min(src.size, total - start)
            if count <= 0:
                continue
            scale = np.float32(g / 32768.0)
            buf[start:start + count] += src[:count].astype(np.float32) * scale
        peak = float(np.abs(buf).max())
        applied = PEAK / peak if peak > 0.0 else 1.0
        out = array("h")
        if peak > 0.0:
            factor = np.float32(applied * 32767.0)
            quant = np.clip(np.rint(buf * factor), -32768.0, 32767.0).astype(native_i2)
            out.frombytes(quant.tobytes())
        else:
            out.frombytes(bytes(2 * total))
        return out, applied
    buffer = array("f", [0.0]) * total
    for time_s, samples, gain in placed:
        t = float(time_s)
        g = float(gain)
        if not (math.isfinite(t) and math.isfinite(g)) or t < 0.0:
            continue
        start = int(round(t * SAMPLE_RATE)) * CHANNELS
        if start >= len(buffer):
            continue
        count = min(len(samples), len(buffer) - start)
        scale = g / 32768.0
        for index in range(count):
            buffer[start + index] += samples[index] * scale
    peak = max((abs(value) for value in buffer), default=0.0)
    applied = PEAK / peak if peak > 0 else 1.0
    out = array("h", [0]) * len(buffer)
    if peak > 0:
        factor = applied * 32767.0
        for index, value in enumerate(buffer):
            out[index] = max(-32768, min(32767, int(round(value * factor))))
    return out, applied


def write_wav(path, samples: array) -> None:
    target = Path(path)
    partial = target.with_name(target.name + ".partial")
    try:
        with wave.open(str(partial), "wb") as writer:
            writer.setnchannels(CHANNELS)
            writer.setsampwidth(2)
            writer.setframerate(SAMPLE_RATE)
            data = samples
            if data.itemsize != 2:
                raise ValueError("Reference SFX samples must be 16-bit")
            if sys.byteorder != "little":
                data = array("h", data)
                data.byteswap()
            writer.writeframes(data.tobytes())
        os.replace(partial, target)
    finally:
        if partial.exists():
            partial.unlink()


@dataclass
class Result:
    wav: Path | None = None
    cues: Path | None = None
    mixed: int = 0
    total: int = 0
    skipped: str = ""
    problems: list[str] = field(default_factory=list)

    def message(self) -> str:
        if self.skipped:
            return "Reference SFX skipped: " + self.skipped
        if self.wav is None:
            return f"Reference SFX: no stock sound decoded ({self.total} cues); cue sheet saved."
        return f"Reference SFX: mixed {self.mixed} of {self.total} cues into {self.wav.name}"


def export_reference(timeline, objects, video_path, *, duration_s, speed=1.0, vpk_path=None,
                     archive=None, decoder=None, ffmpeg="auto", clip_paths=None,
                     cancel=None, speed_map=None) -> Result:
    result = Result()
    try:
        if cancel is not None and cancel.is_set():
            result.skipped = "cancelled"
            return result
        if not has_sources(timeline):
            result.skipped = "no Stage clips or FX on the timeline"
            return result
        archive = archive if archive is not None else source2_assets.open_archive(vpk_path)
        if archive is None:
            result.skipped = "the stock Deadlock VPK was not found"
            return result
        speed = float(speed) if speed and math.isfinite(float(speed)) and speed > 0 else 1.0
        sounds = StockSounds(archive, decoder)
        cues = collect_cues(timeline, objects, sounds, clip_paths=clip_paths)
        result.total = len(cues)
        if ffmpeg == "auto":
            ffmpeg = _ffmpeg()
        decoded: dict[str, array | None] = {}
        placed = []
        for cue in cues:
            if cancel is not None and cancel.is_set():
                result.skipped = "cancelled"
                return result
            if not cue.vsnd:
                continue
            if cue.vsnd not in decoded:
                try:
                    decoded[cue.vsnd] = decode_vsnd(archive.read(cue.vsnd), ffmpeg=ffmpeg,
                                                    decoder=decoder)
                except (OSError, ValueError, OverflowError, wave.Error, RuntimeError,
                        subprocess.SubprocessError) as exc:
                    decoded[cue.vsnd] = None
                    result.problems.append(f"{cue.vsnd}: {exc}")
            samples = decoded[cue.vsnd]
            if samples is None:
                cue.reason = "the sound could not be decoded"
                continue
            placed.append((speed_map.out_time(cue.time_s) if speed_map is not None
                           else cue.time_s / speed, samples, cue.gain))
            cue.mixed = True
        if cancel is not None and cancel.is_set():
            result.skipped = "cancelled"
            return result
        result.mixed = len(placed)
        video = Path(video_path)
        stem = video.with_suffix("")
        raw_base = (speed_map.out_duration if speed_map is not None
                    else float(duration_s) / speed)
        base_len = raw_base if math.isfinite(raw_base) and raw_base > 0.0 else 0.0
        length = max([base_len]
                     + [t + len(s) / (CHANNELS * SAMPLE_RATE) for t, s, _g in placed
                        if math.isfinite(t) and t >= 0.0])
        length = min(MAX_SECONDS, max(0.0, length))
        if placed:
            samples, applied = mix(placed, length)
            target = stem.with_name(stem.name + WAV_SUFFIX)
            write_wav(target, samples)
            result.wav = target
        else:
            applied = 1.0
        sheet = {"format": FORMAT, "version": 1, "video": video.name,
                 "wav": result.wav.name if result.wav else None,
                 "sample_rate": SAMPLE_RATE, "channels": CHANNELS,
                 "duration_s": round(length, 4), "speed": speed,
                 "normalize_gain": round(applied, 6), "mixed": result.mixed,
                 "total": result.total, "cues": [cue.sheet(speed, speed_map) for cue in cues]}
        cues_target = stem.with_name(stem.name + CUES_SUFFIX)
        partial = cues_target.with_name(cues_target.name + ".partial")
        try:
            partial.write_text(json.dumps(sheet, indent=2) + "\n", encoding="utf-8")
            os.replace(partial, cues_target)
        finally:
            if partial.exists():
                partial.unlink()
        result.cues = cues_target
    except (OSError, ValueError, TypeError, KeyError, OverflowError, wave.Error,
            RuntimeError, MemoryError) as exc:
        LOG.warning("Reference SFX could not be written", exc_info=True)
        result.problems.append(str(exc))
        result.skipped = result.skipped or f"it could not be written ({exc})"
    return result


__all__ = [
    "CHANNELS", "CUES_SUFFIX", "FORMAT", "PEAK", "Result", "SAMPLE_RATE", "SoundCue",
    "StockSounds", "WAV_SUFFIX", "collect_cues", "decode_vsnd", "export_reference",
    "has_sources", "mix", "write_wav",
]
