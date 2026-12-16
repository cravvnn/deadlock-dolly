"""Normal-scene MP4 recording through the session's native DirectX 11 bridge.

Recording follows real time at the current game resolution. This module does
not change replay timing or claim fixed-step/offline rendering. UI mutations
run on Dolly's operation worker; status reads only inspect bridge telemetry.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
from datetime import datetime
import logging
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
import time

from . import encoder_select, file_ops, player_layer, shutter
from .console import ConsoleTimeout
from .ffmpeg_run import last_line, remove_partial, run_ffmpeg, scaled_timeout
from .runtime import external_program_environment
from .display import client_size


ACTIVE_STATES = frozenset(("starting", "recording", "finalizing"))
TERMINAL_STATES = frozenset(("idle", "completed", "cancelled", "failed"))
# Matches kFinalizeHardCapMs in native/include/dolly_video_math.hpp: the native
# encoder keeps waiting while FFmpeg still makes progress, up to this bound.
NATIVE_FINALIZE_LIMIT_S = 20 * 60
# How the native recorder's error starts when it discards a take with missing
# frames (its error code is 0x8007000D).
LOST_FRAMES_ERROR = "Export lost frames and was discarded"
BITRATE_PRESETS = {"10 Mbps": 10_000_000, "20 Mbps": 20_000_000, "40 Mbps": 40_000_000}
# Output containers offered by the Export tab. The lossless codec and the
# built-in Media Foundation writer each force their own container.
CONTAINER_CHOICES = (("mp4", "MP4 video"), ("mkv", "Matroska video (MKV)"),
                     ("mov", "QuickTime movie (MOV)"))
CONTAINER_LABEL_TO_KEY = {label: key for key, label in CONTAINER_CHOICES}
CONTAINER_KEYS = frozenset(key for key, _label in CONTAINER_CHOICES)
DEFAULT_CONTAINER = "mp4"

# key -> (label, native encoder, native codec, requires ffmpeg). The numeric
# encoder/codec values match dolly::video::Encoder/Codec in dolly_video.hpp.
# "auto" prefers hardware FFmpeg (NVENC) when an ffmpeg path is available and
# otherwise uses the built-in Media Foundation encoder.
CODEC_CHOICES = (
    ("auto", "Auto (hardware when available)", 0, 0, False),
    ("h264_nvenc", "NVIDIA H.264 (NVENC)", 1, 1, True),
    ("hevc_nvenc", "NVIDIA HEVC (NVENC)", 1, 2, True),
    ("h264_qsv", "Intel H.264 (Quick Sync)", 1, 6, True),
    ("hevc_qsv", "Intel HEVC (Quick Sync)", 1, 7, True),
    ("h264_amf", "AMD H.264 (AMF)", 1, 8, True),
    ("hevc_amf", "AMD HEVC (AMF)", 1, 9, True),
    ("h264_mf", "H.264 via ffmpeg Media Foundation", 1, 3, True),
    ("libx264", "Software H.264 (x264, GPL build)", 1, 4, True),
    ("libx265", "Software HEVC (x265, GPL build)", 1, 5, True),
    ("lossless", "Lossless FFV1 (.mkv)", 1, 10, True),
    ("builtin", "Built-in Windows Media Foundation", 0, 0, False),
)
CODEC_BY_KEY = {key: (label, enc, codec, needs) for key, label, enc, codec, needs in CODEC_CHOICES}
CODEC_LABEL_TO_KEY = {label: key for key, label, *_ in CODEC_CHOICES}
DEFAULT_CODEC_KEY = "auto"
LOSSLESS_CODEC_ID = 10
QUALITY_RANGE = (0, 51)
PRESET_RANGE = (0, 7)
# Depth preview encoding maps the native codec id to a bundled-ffmpeg encoder.
# libx264/libx265 are not in the LGPL bundle; libopenh264/hevc_mf stand in.
PREVIEW_CODECS = {1: "h264_nvenc", 2: "hevc_nvenc", 3: "h264_mf", 4: "libopenh264",
                  5: "hevc_mf", 6: "h264_qsv", 7: "hevc_qsv", 8: "h264_amf",
                  9: "hevc_amf", 10: "ffv1"}
LOG = logging.getLogger(__name__)


def _session_key(controller):
    """The replay (or ``stage:`` map) a take belongs to, beside its game session."""
    key = getattr(controller, "_session_key", None)
    return key() if callable(key) else getattr(controller, "_demo", None)


def resolve_ffmpeg(configured: "Path | None") -> "Path | None":
    """Return a usable ffmpeg.exe path or None; never raises."""
    if not configured:
        return None
    try:
        candidate = Path(configured).expanduser()
        return candidate if candidate.is_file() else None
    except (OSError, TypeError, ValueError):
        return None


def bundled_ffmpeg_path() -> "Path | None":
    """Locate the pinned FFmpeg shipped with a packaged Dolly, if present."""
    try:
        from .runtime import resource_root
        root = resource_root()
    except (ImportError, OSError, ValueError):
        return None
    for candidate in (root / "third_party" / "ffmpeg" / "bin" / "ffmpeg.exe",
                      root / "_internal" / "third_party" / "ffmpeg" / "bin" / "ffmpeg.exe"):
        try:
            if candidate.is_file():
                return candidate
        except OSError:
            continue
    return None


def default_ffmpeg_path() -> "Path | None":
    """Return bundled FFmpeg if present, else an ``ffmpeg`` executable on PATH."""
    bundled = bundled_ffmpeg_path()
    if bundled is not None:
        return bundled
    found = shutil.which("ffmpeg")
    if found:
        try:
            candidate = Path(found)
            if candidate.is_file():
                return candidate
        except OSError:
            pass
    return None


_ENCODER_LIST_CACHE: dict[tuple[str, int], "frozenset[str] | None"] = {}


def ffmpeg_encoder_names(ffmpeg: "Path | None") -> "frozenset[str] | None":
    """Read the encoder names a configured FFmpeg actually provides.

    Returns None when the list cannot be read; callers must not treat that as
    "the encoder is missing", because the native writer may still handle it.
    """
    if ffmpeg is None:
        return None
    try:
        path = Path(ffmpeg)
        key = (str(path), path.stat().st_mtime_ns)
    except (OSError, TypeError, ValueError):
        return None
    if key in _ENCODER_LIST_CACHE:
        return _ENCODER_LIST_CACHE[key]
    names: "set[str] | None" = None
    try:
        result = subprocess.run(
            [str(path), "-hide_banner", "-encoders"],
            capture_output=True, text=True, timeout=15,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    except (OSError, subprocess.SubprocessError):
        names = None
    else:
        if result.returncode == 0:
            names = set()
            for line in result.stdout.splitlines():
                fields = line.split()
                if len(fields) >= 2 and fields[0].startswith("V"):
                    names.add(fields[1])
    value = frozenset(names) if names is not None else None
    _ENCODER_LIST_CACHE[key] = value
    return value


AUTO_CODECS = frozenset({codec for codec, _label in encoder_select.VENDOR_ENCODERS.values()}
                        | {encoder_select.FALLBACK_CODEC})


def _auto_key(options: "VideoOptions") -> str:
    """Auto's encoder key: the one validated() stored, else resolved now."""
    if options.auto_codec in AUTO_CODECS:
        return options.auto_codec
    return encoder_select.auto_encoder(ffmpeg=options.ffmpeg_path)[0]


def resolve_backend(options: "VideoOptions") -> tuple[int, int]:
    """Choose the native (encoder, codec) pair for validated options.

    Auto maps the machine's GPU vendor to that vendor's FFmpeg encoder instead
    of assuming NVENC, and keeps the built-in encoder when FFmpeg is absent.
    """
    _label, encoder, codec_id, needs_ffmpeg = CODEC_BY_KEY[options.codec]
    if options.codec == "auto":
        if not options.ffmpeg_path:
            return 0, 0
        _key_label, encoder, codec_id, _needs = CODEC_BY_KEY[_auto_key(options)]
        return encoder, codec_id
    if needs_ffmpeg and not options.ffmpeg_path:
        return 0, 0
    return encoder, codec_id


def resolve_container(codec_key: str, container: str | None = None, *,
                      ffmpeg_available: bool = True) -> str:
    """The container actually used for a codec, never an invalid combination."""
    _label, _encoder, codec_id, _needs = CODEC_BY_KEY.get(codec_key, CODEC_BY_KEY[DEFAULT_CODEC_KEY])
    if codec_id == LOSSLESS_CODEC_ID:
        return "mkv"
    if codec_key == "builtin" or (codec_key == "auto" and not ffmpeg_available):
        # The built-in Media Foundation writer only creates MP4 files.
        return "mp4"
    return container if container in CONTAINER_KEYS else DEFAULT_CONTAINER


def video_suffix(codec_key: str, container: str | None = None, *,
                 ffmpeg_available: bool = True) -> str:
    """Container suffix for a codec and optional chosen container."""
    return "." + resolve_container(codec_key, container, ffmpeg_available=ffmpeg_available)


# Characters Windows refuses in a filename, plus unpaired surrogates, which no
# filesystem path can encode. Everything else (accents, combining marks, CJK,
# emoji) is kept as typed.
_UNSAFE_STEM = re.compile('[<>:"/\\\\|?*\x00-\x1f\ud800-\udfff]')
# Opening one of these names (with any extension) reaches a device, not a file.
_DEVICE_NAMES = frozenset(("CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$",
                           *(f"{port}{number}" for port in ("COM", "LPT")
                             for number in "0123456789¹²³")))


def safe_stem(name: str, fallback: str = "shot") -> str:
    """A filename stem from a shot name that Windows saves as an ordinary file."""
    stem = _UNSAFE_STEM.sub("_", str(name)).strip(" .")
    if not stem:
        return fallback
    if stem.split(".", 1)[0].rstrip(" ").upper() in _DEVICE_NAMES:
        stem = "_" + stem
    return stem


def partial_video_path(path: Path) -> Path:
    """Where a take records until it is complete (the native recorder renames it)."""
    path = Path(path)
    return path.with_name(path.stem + ".partial" + path.suffix)


def _name_taken(path: Path) -> bool:
    partial = partial_video_path(path)
    return path.exists() or path.is_symlink() or partial.exists() or partial.is_symlink()


def default_video_path(shot_name: str, directory: Path | None = None, *, now: datetime | None = None) -> Path:
    """Choose an unused filename without creating directories or files."""
    if directory is None:
        videos = Path.home() / "Videos"
        directory = videos if videos.is_dir() else Path.home()
    name = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", str(shot_name)).strip(" .")[:80] or "Dolly"
    # Prefixing with Dolly avoids Windows device basenames such as CON.mp4.
    stamp = (now or datetime.now()).strftime("%Y%m%d_%H%M%S")
    stem = f"Dolly_{name}_{stamp}"
    candidate = Path(directory) / (stem + ".mp4")
    sequence = 2
    while _name_taken(candidate):
        candidate = Path(directory) / f"{stem}_{sequence}.mp4"
        sequence += 1
    return candidate


def templated_video_path(
    template: str,
    directory: Path | None = None,
    *,
    shot_name: str = "Untitled",
    demo_name: str = "",
    match_id: str = "",
    hero_name: str = "",
    tick: int = 0,
    pass_name: str = "color",
    resolution: str = "",
    fps: int = 60,
    suffix: str = ".mp4",
    now: datetime | None = None,
) -> Path:
    """Resolve an allowlisted output path template safely inside ``directory``."""
    if directory is None:
        videos = Path.home() / "Videos"
        directory = videos if videos.is_dir() else Path.home()
    stamp = (now or datetime.now()).strftime("%Y%m%d_%H%M%S")
    clean_demo = Path(demo_name).stem if demo_name else ""
    resolved_match = str(match_id or "").strip()
    if not resolved_match and clean_demo:
        m = re.search(r"(\d{6,})", clean_demo)
        if m:
            resolved_match = m.group(1)
    context = {
        "demo": clean_demo or "stage",
        "match": resolved_match or "nomatch",
        "shot": shot_name or "shot",
        "hero": hero_name or "camera",
        "tick": str(max(0, int(tick or 0))),
        "pass": pass_name or "color",
        "res": resolution or "native",
        "fps": str(int(fps or 60)),
        "date": stamp,
    }
    return file_ops.resolve_output_template(template, directory, context, suffix=suffix, auto_take=True)


def finalize_take_sidecar(
    output_path: str | Path,
    *,
    folder: str | Path | None = None,
    keep_timing_sidecar: bool = False,
    project=None,
    save_project_copy: bool = False,
) -> dict[str, Path | None]:
    """Finalize export timing sidecars and optional reloadable shot copy after post-processing.

    Runs only after internal consumers (fixed-step movie audio, layer matte
    combiner, and take audit) have finished reading the native ``.shot.json``:
      * When ``keep_timing_sidecar`` is False (default), removes bare
        ``shot.json`` / ``<video>.shot.json`` so users never mistake the NLE
        timing sidecar for a reloadable Dolly project.
      * When ``keep_timing_sidecar`` is True, moves the timing sidecar cleanly
        to ``metadata/<stem>_timing.json``.
      * When ``save_project_copy`` is True and ``project`` is provided, writes
        a reloadable ``.dolly.json`` project into ``project/<stem>.dolly.json``
        (for take folders) or beside the exported video.
    """
    video = Path(output_path)
    root = Path(folder) if folder is not None else video.parent
    is_take_folder = folder is not None and Path(folder).is_dir()
    stem = file_ops.sanitize_path_segment(video.stem, fallback="take", max_len=80)

    candidates = []
    if is_take_folder:
        candidates.append(root / "shot.json")
    candidates.append(Path(str(video) + ".shot.json"))

    timing_dest: Path | None = None
    for sidecar in candidates:
        if not sidecar.is_file() or not file_ops._plain_path(sidecar):
            continue
        try:
            if keep_timing_sidecar and timing_dest is None:
                meta_dir = root / "metadata"
                meta_dir.mkdir(parents=True, exist_ok=True)
                target = meta_dir / f"{stem}_timing.json"
                file_ops.replace_retrying(sidecar, target)
                timing_dest = target
            else:
                sidecar.unlink()
        except OSError as exc:
            LOG.warning("Could not finalize timing sidecar %s: %s", sidecar, exc)

    if is_take_folder:
        for layer in ("world", "players", "effects", "sky"):
            layer_sidecar = root / layer / "shot.json"
            if not layer_sidecar.is_file() or not file_ops._plain_path(layer_sidecar):
                continue
            try:
                if keep_timing_sidecar:
                    meta_dir = root / "metadata"
                    meta_dir.mkdir(parents=True, exist_ok=True)
                    file_ops.replace_retrying(layer_sidecar, meta_dir / f"{stem}_{layer}_timing.json")
                else:
                    layer_sidecar.unlink()
            except OSError as exc:
                LOG.warning("Could not finalize layer timing sidecar %s: %s", layer_sidecar, exc)

    project_dest: Path | None = None
    if save_project_copy and project is not None:
        try:
            proj_dir = (root / "project") if is_take_folder else root
            proj_dir.mkdir(parents=True, exist_ok=True)
            proj_name = file_ops.suggest_shot_filename(stem, pack=False)
            proj_path = proj_dir / proj_name
            project.save(proj_path)
            project_dest = proj_path
        except Exception as exc:  # noqa: BLE001 - best-effort companion copy must never fail a render
            LOG.warning("Could not save reloadable shot project beside export: %s", exc)

    return {"timing_sidecar": timing_dest, "project_copy": project_dest}


# Windows MAX_PATH: a file path holds at most 259 characters and a new folder
# 247 (CreateDirectoryW keeps 12 for an 8.3 name). The game's recorder and
# Dolly's own take-folder writes use plain paths, not \\?\ long paths.
MAX_FILE_PATH = 259
MAX_FOLDER_PATH = 247


def take_folder_entries(folder: Path, name: str, options: "VideoOptions") -> list[tuple[Path, bool]]:
    """The longest paths a take creates in its folder, as (path, is_folder)."""
    suffix = Path(name).suffix
    entries = [(folder, True), (folder / (name + ".shot.json"), False)]
    if options.camera_track:
        entries.append((folder / (name + ".camera-track.json.pending-4294967295-18446744073709551615"), False))
    if options.depth:
        depth = folder / "depth"
        entries += [(depth, True), (depth / "manifest.json.part", False),
                    (depth / "preview_65535x65535.raw", False)]
        if options.depth_exr:
            entries += [(depth / "exr", True), (depth / "exr" / "00000000.exr.part", False)]
    for layer in options.layers:
        layer_dir = folder / layer
        entries += [(layer_dir, True), (layer_dir / (layer + "_white" + suffix + ".shot.json"), False),
                    (layer_dir / (layer + ".partial.mov"), False)]
        if layer == "players":
            # player_encode stages the master under a uuid4 hex token.
            entries.append((layer_dir / ("players." + "0" * 32 + ".partial.mov"), False))
    if options.bundle_audio:
        mux = folder / "dolly-mux-xxxxxxxx"  # tempfile's eight-character name
        entries += [(mux, True), (mux / ("with_audio" + suffix), False)]
    return entries


def _check_take_folder_length(folder: Path, name: str, options: "VideoOptions") -> None:
    """Refuse a take whose folder files would exceed MAX_PATH mid-export."""
    limit = min((MAX_FOLDER_PATH if is_folder else MAX_FILE_PATH) - (len(str(entry)) - len(str(folder)))
                for entry, is_folder in take_folder_entries(folder, name, options))
    if len(str(folder)) > limit:
        raise ValueError(
            f"The take folder path is too long for Windows ({len(str(folder))} characters; "
            f"at most {limit} for this export): {folder}. Choose a shorter filename or "
            "save to a folder closer to the drive root.")


@dataclass(frozen=True)
class VideoOptions:
    path: Path
    fps: int = 60
    bitrate: int = 20_000_000
    codec: str = DEFAULT_CODEC_KEY
    quality: int = 0
    preset: int = 0
    ffmpeg_path: "Path | None" = None
    fixed_step: bool = True
    # Replay slow-motion for fixed-step export (same range as playback speed).
    speed: float = 1.0
    # Paired depth master. When on, the take records into its own folder: the
    # color video plus one subfolder per layer, with the depth layer holding
    # depth.mov, manifest.json and preview.mp4. Off by default; requires a
    # frame-paired game capture with a verified scene sample per frame.
    depth: bool = False
    # Also write the float EXR precision master under the depth layer's exr/.
    # Off by default: the depth.mov is the deliverable, the EXRs are for VFX.
    depth_exr: bool = False
    # Additional isolated layer takes recorded beside the color take, one per
    # selected layer ("world", "players", "effects"). Each layer records its
    # own video in a subfolder of the take; fixed-step keeps them aligned with
    # the color take frame for frame.
    layers: tuple[str, ...] = ()
    # Matte pass for a layer take: force the engine's color clear to white so
    # the black and white passes can be combined into a real alpha channel.
    white_clear: bool = False
    # Capture only frames that carry a replay time (set automatically for
    # depth/layer takes; the white matte pass sets it explicitly).
    shot_only: bool = False
    # Inherited by the extra passes of a depth take so their geometry matches.
    full_resolution: bool = False
    # Group the video and optional audio deliverables in one take folder.
    bundle_audio: bool = False
    # Optional hard native admission cap for bounded checks; 0 is unlimited.
    max_frames: int = 0
    players_scratch: "Path | None" = None
    camera_track: bool = False
    # Output container: "mp4", "mkv" or "mov". Empty keeps the historical
    # codec-derived choice; validated() records the resolved container.
    container: str = ""
    camera_only: bool = False
    # Auto's encoder, resolved once by validated() and reused for the take.
    auto_codec: str = ""
    # The plate this pass records: "color", "world", "players", "effects_black",
    # "effects_white" or "depth". Native passes such as weather follow it.
    plate: str = "color"
    # Exclude Lens Rain and ReShade on the World plate (B-03).
    clean_world_plate: bool = False
    # Sub-frame motion blur (B-18, fixed-step only): 1 off, 4/8/16/32 sub-frames
    # blended, the shutter angle 90/180/360 setting the engine frames per frame.
    shutter_samples: int = 1
    shutter_angle: int = 180
    # The slowest speed of the take for the engine-rate cap: a speed curve's
    # minimum (B-10, shutter.min_speed); 0 uses Export speed.
    shutter_min_speed: float = 0.0
    # Opt-in NLE timing sidecar (metadata/<take>_timing.json); off by default so
    # users do not mistake bare shot.json for a reloadable Dolly project.
    write_timing_sidecar: bool = False
    # Opt-in reloadable .dolly.json project copy saved beside the finished render.
    save_project_copy: bool = False

    @property
    def shutter_plan(self) -> shutter.Plan:
        return shutter.plan(self.shutter_samples, self.shutter_angle)

    def _validated_shutter(self, speed: float) -> None:
        if type(self.shutter_samples) is not int or self.shutter_samples not in shutter.SAMPLES:
            raise ValueError("Motion blur samples must be Off, 4, 8, 16 or 32.")
        if type(self.shutter_angle) is not int or self.shutter_angle not in shutter.ANGLES:
            raise ValueError("Shutter angle must be 90, 180 or 360 degrees.")
        minimum = self.shutter_min_speed
        if (isinstance(minimum, bool) or not isinstance(minimum, (int, float))
                or not math.isfinite(minimum) or minimum < 0 or minimum > 16):
            # A speed curve (keys up to 4x) at Export speed up to 4x: 16x at most.
            raise ValueError("The slowest export speed must be a number between 0 and 16.")
        if self.shutter_samples == 1:
            return
        if not self.fixed_step:
            raise ValueError("Motion blur requires fixed-step export.")
        if self.camera_only:
            raise ValueError("Motion blur does not apply to a camera-only export.")
        if "players" in self.layers:
            raise ValueError("Motion blur cannot be combined with the Players layer. "
                             "Turn one of them off.")
        plan = self.shutter_plan
        engine = shutter.engine_fps(self.fps, minimum or speed, plan.sub_steps)
        if engine > shutter.MAX_ENGINE_FPS + 1e-6:
            raise ValueError(shutter.RATE_MESSAGE % (round(engine), shutter.MAX_ENGINE_FPS))
        movie_fps = float(self.fps) * float(plan.sub_steps)
        if movie_fps > shutter.MAX_MOVIE_FPS + 1e-6:
            raise ValueError(shutter.RATE_MESSAGE % (round(movie_fps), shutter.MAX_MOVIE_FPS))

    def validated(self) -> VideoOptions:
        if self.camera_only and self.shutter_samples != 1:
            raise ValueError("Motion blur does not apply to a camera-only export.")
        if self.plate not in ("color", "world", "players", "effects_black", "effects_white", "depth"):
            raise ValueError("Unknown recording plate.")
        if type(self.camera_only) is not bool:
            raise ValueError("Camera-only capture must be on or off.")
        if self.camera_only:
            from .media_wire import pack_command
            path = Path(self.path).expanduser().absolute()
            if (self.speed != 1 or self.layers or self.bundle_audio or self.container
                    or self.codec != "auto" or self.ffmpeg_path is not None
                    or not path.parent.is_dir() or path.exists() or path.is_symlink()):
                raise ValueError("Camera-only export requires normal speed, no media/layers, and a new JSON path.")
            pack_command(2, "start_video", path=str(path), fps=self.fps,
                         bitrate=self.bitrate, fixed_step=self.fixed_step,
                         shot_only=self.shot_only, camera_track=self.camera_track,
                         camera_only=True, max_frames=self.max_frames, depth=self.depth,
                         depth_exr=self.depth_exr, white_clear=self.white_clear)
            return replace(self, path=path)
        if type(self.camera_track) is not bool:
            raise ValueError("Camera track must be on or off.")
        if type(self.max_frames) is not int or not 0 <= self.max_frames <= 65535:
            raise ValueError("Video frame limit must be an integer between 0 and 65535.")
        if type(self.fps) is not int or self.fps not in (30, 60, 120, 300, 600):
            raise ValueError("Choose a video frame rate of 30, 60, 120, 300 or 600 FPS.")
        if type(self.bitrate) is not int or self.bitrate not in BITRATE_PRESETS.values():
            raise ValueError("Choose a video bitrate of 10, 20, or 40 Mbps.")
        if self.codec not in CODEC_BY_KEY:
            raise ValueError("Choose a supported video codec.")
        _label, _encoder, codec_id, needs_ffmpeg = CODEC_BY_KEY[self.codec]
        if type(self.quality) is not int or not QUALITY_RANGE[0] <= self.quality <= QUALITY_RANGE[1]:
            raise ValueError("Choose a video quality between 0 and 51.")
        if type(self.preset) is not int or not PRESET_RANGE[0] <= self.preset <= PRESET_RANGE[1]:
            raise ValueError("Choose a supported encoder preset.")
        raw = str(self.path)
        if not raw.strip() or any(ord(char) < 32 for char in raw):
            raise ValueError("Choose an output file without control characters.")
        path = Path(self.path).expanduser().absolute()
        ffmpeg = resolve_ffmpeg(self.ffmpeg_path)
        container = resolve_container(self.codec, self.container, ffmpeg_available=bool(ffmpeg))
        suffix = "." + container
        if path.suffix.lower() != suffix:
            raise ValueError(f"The output filename must end in {suffix}.")
        if not path.parent.is_dir() and not ((self.depth or self.layers)
                                             and path.parent.parent.is_dir()):
            raise ValueError("Choose an existing output folder.")
        if path.exists() or path.is_symlink():
            raise ValueError("That output file already exists. Choose a new filename.")
        partial = partial_video_path(path)
        if partial.exists() or partial.is_symlink():
            raise ValueError(f"An unfinished take named {partial.name} is in the way. "
                             "Rename or delete it, or choose a new filename.")
        if type(self.fixed_step) is not bool:
            raise ValueError("Fixed-step export must be on or off.")
        if type(self.depth) is not bool:
            raise ValueError("Depth export must be on or off.")
        if type(self.depth_exr) is not bool:
            raise ValueError("Depth EXR export must be on or off.")
        if self.depth_exr and not self.depth:
            raise ValueError("Choose the depth master before adding its EXR sequence.")
        if type(self.layers) is not tuple or any(type(name) is not str for name in self.layers):
            raise ValueError("Layer exports must be a tuple of layer names.")
        if len(set(self.layers)) != len(self.layers):
            raise ValueError("Choose each layer export once.")
        unknown = sorted(set(self.layers) - {"world", "players", "effects", "sky"})
        if unknown:
            raise ValueError("Unknown layer export: " + ", ".join(unknown))
        if self.layers and not self.fixed_step:
            raise ValueError("Layer exports need Fixed-step export so every take stays aligned.")
        if type(self.clean_world_plate) is not bool:
            raise ValueError("Clean World plate must be on or off.")
        if type(self.white_clear) is not bool:
            raise ValueError("The white matte background must be on or off.")
        if type(self.full_resolution) is not bool:
            raise ValueError("Full-resolution export must be on or off.")
        if type(self.bundle_audio) is not bool:
            raise ValueError("Audio folder export must be on or off.")
        # Fixed-step audio is supported by the engine's wav-only movie recorder:
        # DollyNative splits its engine-frame clock from its WAV clock, so the
        # reference is frame-locked to the slow-motion video.
        if type(self.shot_only) is not bool:
            raise ValueError("Shot-only capture must be on or off.")
        if isinstance(self.speed, bool) or not isinstance(self.speed, (int, float)):
            raise ValueError("Export speed must be a number between 0.05 and 4.")
        speed = float(self.speed)
        if not 0.05 <= speed <= 4:
            raise ValueError("Export speed must be between 0.05 and 4.")
        self._validated_shutter(speed)
        if needs_ffmpeg and not ffmpeg:
            raise ValueError("Select an ffmpeg.exe for the chosen encoder.")
        # The native writer also creates the file exclusively. This early
        # check gives a useful error; it is not the overwrite safety boundary.
        scratch = self.players_scratch
        if 'players' in self.layers:
            from .player_scratch import checked_directory
            scratch = checked_directory(scratch or path.parent)
        result = VideoOptions(path, self.fps, self.bitrate, self.codec, self.quality, self.preset,
                              ffmpeg, self.fixed_step, speed, self.depth, self.depth_exr,
                              self.layers, self.white_clear, self.shot_only,
                              self.full_resolution or self.depth or ("players" in self.layers),
                              self.bundle_audio, self.max_frames, scratch, self.camera_track,
                              container=container, plate=self.plate,
                              clean_world_plate=self.clean_world_plate,
                              shutter_samples=self.shutter_samples,
                              shutter_angle=self.shutter_angle,
                              shutter_min_speed=float(self.shutter_min_speed))
        if ffmpeg is not None:
            # Reject an encoder the configured FFmpeg does not provide before
            # the replay is reloaded and the native recorder is armed. The
            # bundled LGPL build intentionally omits libx264/libx265, but the
            # encoder list is still offered; failing here leaves the game
            # untouched instead of stopping the FFmpeg pipe on frame one.
            resolved_key = None
            if self.codec == "auto":
                resolved_key = self.auto_codec if self.auto_codec in AUTO_CODECS else None
                if resolved_key is None:
                    adapters = encoder_select.gpu_adapters()
                    vendor = encoder_select.detect_vendor(adapters)
                    # Never wait on Tk for the test encode; prewarm answers it early.
                    resolved_key, _label = encoder_select.auto_encoder(vendor, ffmpeg=ffmpeg, wait=False)
                    LOG.info("Auto encoder: %s selected for %s (vendor=%s).", resolved_key,
                             encoder_select.describe_adapters(adapters), vendor or "unknown")
                result = replace(result, auto_codec=resolved_key)
            elif CODEC_BY_KEY[self.codec][3]:
                resolved_key = self.codec
            if resolved_key is not None:
                encoder_name = "ffv1" if resolved_key == "lossless" else resolved_key
                available = ffmpeg_encoder_names(ffmpeg)
                if available is not None and encoder_name not in available:
                    raise ValueError(
                        f"The selected encoder '{encoder_name}' is not available in the "
                        "configured FFmpeg build. Choose Auto, a hardware encoder, or the "
                        "built-in writer, or point Dolly at an FFmpeg build that includes it.")
        if resolve_backend(result)[0] == 0 and self.fps > 120:
            raise ValueError(
                f"Built-in Windows Media Foundation does not support {self.fps} FPS H.264. "
                f"Choose 30, 60, or 120 FPS, or install/select FFmpeg (included in the Windows "
                f"release ZIP) for {self.fps} FPS export.")
        if self.depth:
            encoder, _codec_id = resolve_backend(result)
            if encoder != 1:
                raise ValueError("The depth master needs an FFmpeg encoder; choose Auto or a "
                                 "hardware encoder, or clear the depth master.")
        if self.layers:
            encoder, _codec_id = resolve_backend(result)
            if encoder != 1 or ffmpeg is None:
                raise ValueError("Layer exports need an FFmpeg encoder for the alpha matte; "
                                 "choose Auto or a hardware encoder.")
        if self.depth or self.layers or self.bundle_audio:
            folder = path.with_suffix("")
            if folder.exists() or folder.is_symlink():
                raise ValueError("A take folder with this name already exists. Choose a new filename.")
            _check_take_folder_length(folder, path.name, result)
        return result


# --------------------------------------------------------------------------- Anim audio mux

ANIM_AUDIO_CONTAINERS = (".mp4", ".mov", ".mkv")
_AUDIO_STREAM = re.compile(r"^\s*Stream #0:\d+(?:\[[^\]]*\])?(?:\([^)]*\))?: Audio:", re.MULTILINE)


def build_anim_audio_mux_args(video_path, audio_track, output_path, *, duration_s=None,
                              ffmpeg="ffmpeg", video_audio_streams: int = 0) -> list[str]:
    """FFmpeg arguments that add the Anim audio track to a finished video.

    Returns ``[]`` when the track is empty, muted or not opted into export.
    Video time 0 is Anim timeline time 0: a positive ``offset_s`` delays the
    track (``adelay``), a negative one skips into the file (``-ss``).
    ``gain_db`` becomes a ``volume`` filter. With existing audio streams the
    track is mixed into the first one (the others are copied); otherwise it
    becomes the only audio stream, padded or cut to ``duration_s``. The video
    stream is always copied.
    """
    from . import anim_audio

    track = anim_audio.validate(audio_track)
    if not track or not track["include_in_export"] or track["muted"] or not track["path"]:
        return []
    offset = track["offset_s"]
    streams = max(0, int(video_audio_streams))
    command = [str(ffmpeg), "-hide_banner", "-nostdin", "-loglevel", "error", "-y",
               "-i", str(video_path)]
    if offset < 0:
        command += ["-ss", f"{-offset:.3f}"]
    command += ["-i", track["path"]]
    chain = ["aresample=48000", "aformat=channel_layouts=stereo"]
    delay_ms = round(offset * 1000)
    if delay_ms > 0:
        chain.append(f"adelay={delay_ms}:all=1")
    if track["gain_db"] != 0.0:
        chain.append(f"volume={track['gain_db']:.1f}dB")
    if streams:
        graph = (f"[1:a:0]{','.join(chain)}[anim];"
                 "[0:a:0]aresample=48000,aformat=channel_layouts=stereo[game];"
                 "[game][anim]amix=inputs=2:duration=first:dropout_transition=0:normalize=0[aout]")
    else:
        if duration_s:
            chain.append("apad")
        graph = f"[1:a:0]{','.join(chain)}[aout]"
    command += ["-filter_complex", graph, "-map", "0:v:0", "-map", "[aout]"]
    for index in range(1, streams):
        command += ["-map", f"0:a:{index}"]
    if streams > 1:
        command += ["-c:v", "copy", "-c:a:0", "aac", "-b:a:0", "256k"]
        for index in range(1, streams):
            command += [f"-c:a:{index}", "copy"]
    else:
        command += ["-c:v", "copy", "-c:a", "aac", "-b:a", "256k"]
    if not streams:
        if duration_s:
            command += ["-t", f"{float(duration_s):.3f}"]
        else:
            command.append("-shortest")
    command.append(str(output_path))
    return command


def _count_audio_streams(ffmpeg: Path, video: Path) -> int:
    """Audio streams in ``video`` (FFmpeg prints them while probing ``-i``)."""
    try:
        with external_program_environment() as environment:
            result = run_ffmpeg([str(ffmpeg), "-hide_banner", "-nostdin", "-i", str(video)],
                                timeout=60.0, env=environment)
    except (OSError, subprocess.SubprocessError, RuntimeError):
        return 0
    return len(_AUDIO_STREAM.findall(result.stderr or ""))


def mux_anim_audio(video, audio_track, *, ffmpeg: "Path | None" = None,
                   duration_s: "float | None" = None) -> bool:
    """Add the opted-in Anim audio track to ``video`` in place.

    When multi-bus clips, stem export, or music auto-ducking are enabled on
    ``audio_track``, renders 48 kHz isolated stems (when requested) and a
    sidechain-ducked master WAV through :func:`dolly.movie_audio.export_audio_stems`
    before muxing into ``video``. Writes a sibling temporary file and replaces
    the video only after FFmpeg succeeded, so a failure never touches the
    finished export. Returns True when the video now carries the track;
    failures are logged, not raised.
    """
    from . import anim_audio

    video = Path(video)
    if not anim_audio.export_ready(audio_track):
        return False
    if video.suffix.lower() not in ANIM_AUDIO_CONTAINERS or not video.is_file():
        LOG.warning("Anim audio was not added: %s is not an MP4, MOV or MKV video.", video.name)
        return False
    from .audio_lipsync import find_ffmpeg

    exe = find_ffmpeg(ffmpeg)
    if exe is None:
        LOG.warning("Anim audio was not added: FFmpeg is unavailable.")
        return False

    validated = anim_audio.validate(audio_track)
    if validated and anim_audio.has_multibus_features(validated):
        from . import movie_audio
        effective_dur = float(duration_s or 0.0)
        if effective_dur <= 0.0:
            clips = anim_audio.all_clips(validated, include_muted=False)
            effective_dur = max(
                (max(0.0, float(c["start_s"])) + max(0.1, float(c["duration_s"] or 1.0)) for c in clips),
                default=1.0,
            )
        write_stems = bool(validated.get("export_stems", False))
        try:
            stem_dir = video.parent if write_stems else Path(tempfile.mkdtemp(prefix=".dolly-mix-", dir=video.parent))
            try:
                stem_res = movie_audio.export_audio_stems(
                    validated, stem_dir, video.stem,
                    duration_s=effective_dur,
                    ffmpeg=exe,
                    write_stems=write_stems,
                )
                if not validated["include_in_export"] or stem_res.master_wav is None:
                    return bool(stem_res.stems)
                mux_track = {
                    "path": str(stem_res.master_wav),
                    "name": stem_res.master_wav.name,
                    "offset_s": 0.0,
                    "gain_db": 0.0,
                    "include_in_export": True,
                    "muted": False,
                }
                target = video.with_name(f".{video.stem}.anim-audio-{os.getpid()}{video.suffix}")
                command = build_anim_audio_mux_args(
                    video, mux_track, target, duration_s=duration_s,
                    ffmpeg=exe, video_audio_streams=_count_audio_streams(exe, video),
                )
                if not command:
                    return bool(stem_res.stems)
                with external_program_environment() as environment:
                    result = run_ffmpeg(command, timeout=scaled_timeout(120.0, 2.0, duration_s or 0.0),
                                        env=environment, partial=target,
                                        timeout_message="FFmpeg timed out adding the Anim audio mix")
                if result.returncode != 0 or not target.is_file() or target.stat().st_size == 0:
                    LOG.warning("Anim audio mix was not added: %s", last_line(result))
                    remove_partial(target)
                    return False
                os.replace(target, video)
                LOG.info("Multi-bus Anim audio added to %s (stems=%d, auto_duck=%s)",
                         video, len(stem_res.stems), stem_res.auto_duck_applied)
                return True
            finally:
                if not write_stems:
                    shutil.rmtree(stem_dir, ignore_errors=True)
        except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
            LOG.warning("Multi-bus Anim audio failed; the exported video is unchanged: %s", exc)
            return False

    target = video.with_name(f".{video.stem}.anim-audio-{os.getpid()}{video.suffix}")
    command = build_anim_audio_mux_args(video, audio_track, target, duration_s=duration_s,
                                        ffmpeg=exe,
                                        video_audio_streams=_count_audio_streams(exe, video))
    if not command:
        return False
    try:
        with external_program_environment() as environment:
            result = run_ffmpeg(command, timeout=scaled_timeout(120.0, 2.0, duration_s or 0.0),
                                env=environment, partial=target,
                                timeout_message="FFmpeg timed out adding the Anim audio track")
        if result.returncode != 0 or not target.is_file() or target.stat().st_size == 0:
            LOG.warning("Anim audio was not added: %s", last_line(result))
            remove_partial(target)
            return False
        os.replace(target, video)
    except (OSError, subprocess.SubprocessError, RuntimeError) as exc:
        LOG.warning("Anim audio was not added; the exported video is unchanged: %s", exc)
        remove_partial(target)
        return False
    LOG.info("Anim audio track added to %s", video)
    return True


def _anim_audio_for_take(options: "VideoOptions", project) -> "dict | None":
    """The Anim audio track a take should carry, or None.

    Only a normal-speed color take of a shot whose track is opted in, audible
    and on disk. Takes that bundle game audio are skipped: their clip audio
    mux runs later and keeps only the video stream and the game tracks.
    """
    from . import anim_audio

    track = getattr(project, "anim_audio", None) if project is not None else None
    if not anim_audio.export_ready(track):
        return None
    # A speed curve ramps the picture; music cannot follow it without pitch
    # artefacts, so it is treated like a slow-motion take.
    if (options.speed != 1.0 or options.plate != "color" or options.white_clear
            or options.camera_only or options.bundle_audio
            or getattr(project, "speed_keys", None)):
        LOG.info("Anim audio is not added to this take (slow motion, layer pass or game audio).")
        return None
    return anim_audio.validate(track)


def _anim_audio_for_bundled_take(options: "VideoOptions", project) -> "dict | None":
    """The Anim audio track a take that bundles game audio should carry
    after its clip audio mux (normal-speed color takes only), or None."""
    from . import anim_audio

    track = getattr(project, "anim_audio", None) if project is not None else None
    if not getattr(options, "bundle_audio", False) or not anim_audio.export_ready(track):
        return None
    if (options.speed != 1.0 or options.plate != "color" or options.white_clear
            or options.camera_only or getattr(project, "speed_keys", None)):
        return None
    return anim_audio.validate(track)


def recording_ready(status: dict) -> bool:
    return bool(status.get("connected") and status.get("game_running")
                and status.get("camera_backend") == "native"
                and status.get("startup_stage") in ("editing_ready", "replay_ready"))


def format_video_status(status: dict) -> str:
    state = str(status.get("state", "idle"))
    if state == "failed":
        return "Recording failed: " + str(status.get("error") or "Native recording stopped unexpectedly.")
    if state in ACTIVE_STATES and status.get("status_unavailable"):
        return str(status.get("message") or "Recorder status unavailable; finish or discard to retry.")
    if state == "idle":
        return "Ready to record."
    if state == "starting":
        return str(status.get("message") or "Starting recorder…")
    if state == "finalizing":
        return "Finishing MP4…"
    if state == "cancelled":
        return "Recording discarded."
    if state not in ("recording", "completed"):
        return "Video recorder unavailable."
    if state == 'recording' and status.get('capture_waiting') in ('storage', 'gpu', 'finishing'):
        label = {'storage': 'Waiting for storage', 'gpu': 'Waiting for GPU readback',
                 'finishing': 'Finishing Players capture'}[status['capture_waiting']]
        return (f"{label} · {int(status.get('frames_written', 0)):,} / "
                f"{int(status.get('capture_total', 0)):,} frames · {int(status.get('fps', 0))} FPS output")
    duration = max(0.0, float(status.get("duration", 0)))
    frames = max(0, int(status.get("frames_written", 0)))
    dropped = max(0, int(status.get("frames_dropped", status.get("dropped", 0))))
    width, height = int(status.get("width", 0)), int(status.get("height", 0))
    details = [f"{duration:.1f} s", f"{frames:,} frames"]
    if width > 0 and height > 0:
        details.append(f"{width} × {height}")
    if dropped:
        details.append(f"{dropped:,} missed frames")
    codec = str(status.get("codec") or "").strip()
    if codec:
        details.append(codec)
    return ("Recording · " if state == "recording" else "Saved · ") + " · ".join(details)


class VideoExport:
    """Small lifecycle adapter; the native encoder owns the output file."""

    def __init__(self, controller):
        self.controller = controller
        self._bridge = None
        self._lock = threading.RLock()
        self._last = {"state": "idle"}
        self._start_pending = False
        self._start_ack = None
        self._capture_only = False
        self._capture_stop_request: str | None = None
        self._capture_cancel_pending = False
        session, demo = getattr(controller, "_session", None), _session_key(controller)
        self._runtime_context = (session, demo) if session is not None and demo is not None else None
        self._depth_options: VideoOptions | None = None
        self._finish_pending = False
        self._finished_status: dict | None = None
        self.output_path: Path | None = None
        # The folder that receives new takes (the take folder's parent when a
        # layered take created one) and the current layered folder, if any.
        self.output_directory: Path | None = None
        self._layer_folder: Path | None = None
        # The opted-in Anim audio track muxed into this take when it finishes.
        self._anim_audio: dict | None = None
        # The same for a take that bundles game audio: mixed in by the
        # desktop after its clip audio mux (mux_bundled_anim_audio).
        self._bundled_anim_audio: dict | None = None
        self._anim_audio_ffmpeg: "Path | None" = None

    @property
    def finish_pending(self) -> bool:
        """The operation worker still owns output finishing or restoration."""
        timing = getattr(self.controller, "_export_timing", None)
        with self._lock:
            return self._finish_pending or (isinstance(timing, dict) and bool(timing.get("restore_pending")))

    def status(self) -> dict:
        with self._lock:
            bridge = self._bridge
            last = dict(self._last)
            pending, start_ack = self._start_pending, self._start_ack
        if bridge is None:
            if self._capture_only and self.controller.status().get("game_running") is False:
                if not self._same_export_owner():
                    return {**last, "error": "Players capture cleanup is pending because its editing session changed."}
                self._capture_only = False
                self.controller.mark_recording_pending(False)
                self._last = {"state": "failed", "error": "Deadlock closed during player capture."}
                return dict(self._last)
            if self._capture_only and self._same_export_owner():
                report = player_layer.capture_pacing(self.controller.deployment_directory(), self._capture_stop_request)
                if report and report['pid'] == self.controller.game_pid():
                    last.update(capture_waiting=None if report['error'] else report['stage'], frames_written=report['written'],
                                capture_total=report['cap'], scratch_bytes=report['bytes'])
                    if report['error']:
                        last.update(state="failed", error="Players capture failed; finishing GPU cleanup. Incomplete output will not be exported.")
                        with self._lock:
                            self._last = dict(last)
                            self._finish_pending = True
            return last
        try:
            current = dict(bridge.video_status())
            if current.get("state") not in ACTIVE_STATES | TERMINAL_STATES:
                raise RuntimeError("The native recorder returned an unsupported state.")
            if pending:
                if current.get("ack") == start_ack and current.get("state") not in ACTIVE_STATES:
                    # A timed-out start may still execute later. Old idle or
                    # completed telemetry cannot authorize a second start.
                    current = last
                elif current.get("command_error"):
                    current = {**current, "state": "failed", "error": str(current.get("command_message") or "The native recorder rejected the request.")}
                    with self._lock:
                        self._start_pending = False
                else:
                    with self._lock:
                        self._start_pending = False
            elif (current.get("command_error") and last.get("state") == "failed"
                  and current.get("ack") == last.get("ack")):
                current = last
            if (current.get("state") in ACTIVE_STATES
                    and self.controller.status().get("game_running") is False):
                with self._lock:
                    self._start_pending = False
                raise RuntimeError("Deadlock closed before MP4 finalization was confirmed. The recording may be incomplete.")
        except (RuntimeError, ValueError, OSError) as exc:
            with self._lock:
                uncertain = self._start_pending
            if uncertain:
                current = {**last, "state": "starting", "error": str(exc),
                           "message": "Recorder status unavailable. Finish or discard before recording again."}
            elif last.get("state") in ACTIVE_STATES:
                try:
                    exited = self.controller.status().get("game_running") is False
                except (RuntimeError, ValueError, OSError):
                    exited = False  # Unreadable ownership is not native completion.
                current = {**last, "state": "failed" if exited else last["state"],
                           "error": str(exc), "status_unavailable": not exited,
                           "message": "Recorder status unavailable. Finish or discard before recording again."}
            else:
                return last
        with self._lock:
            if current.get("state") == "completed" and self._finished_status is not None:
                for key in ("depth_preview", "audit"):
                    if key in self._finished_status:
                        current[key] = self._finished_status[key]
            if last.get("codec"):
                current.setdefault("codec", last["codec"])
            newly_failed = (current.get("state") in ("failed", "cancelled")
                            and last.get("state") != current.get("state"))
            self._last = current
            pending = self._start_pending
        if newly_failed:
            # The popup is the only other record; diagnostics need the reason.
            LOG.warning("Recording %s after %s frames: %s", current.get("state"),
                        current.get("frames_written", "?"),
                        current.get("error") or current.get("message") or "no reason reported")
        if not pending and current.get("state") in TERMINAL_STATES:
            mark = getattr(self.controller, "mark_recording_pending", None)
            if callable(mark):
                mark(False)
        return dict(current)

    def _set_export_timing(self, fps, speed, plan: shutter.Plan = shutter.OFF, *, rate_speed=None):
        setter = getattr(self.controller, "set_export_timing", None)
        if callable(setter):
            if plan.active:
                kwargs = {"shutter_plan": plan}
                if rate_speed is not None and rate_speed != speed:
                    kwargs["rate_speed"] = rate_speed
                setter(fps, speed, plan.sub_steps, **kwargs)
            else:
                setter(fps, speed)

    def _clear_export_timing(self, *, required=False):
        clear = getattr(self.controller, "clear_export_timing", None)
        if callable(clear):
            try:
                clear()
            except (RuntimeError, ValueError, OSError):
                if required:
                    raise

    def _clear_export_resolution(self):
        clear = getattr(self.controller, "clear_export_resolution", None)
        if callable(clear):
            clear()

    def start(self, options: VideoOptions, project=None, *, frozen=False,
              before_record=None, capture_only=False, pov=False, start_time=0.0,
              duration_seconds=None) -> dict:
        if self.status().get("state") in ACTIVE_STATES or self.finish_pending:
            raise RuntimeError("Finish the current recording before starting another.")
        try:
            return self._start(options, project, frozen=frozen, before_record=before_record,
                               capture_only=capture_only, pov=pov, start_time=start_time,
                               duration_seconds=duration_seconds)
        except Exception:
            try:
                self._clear_export_resolution()
            finally:
                if pov:
                    self._clear_export_timing()
                    self.controller.finish_pov_recording()
            raise

    def _resolve_recording_backend(self, options: VideoOptions) -> tuple[int, int, str]:
        """Resolve the encoder for this take and log the automatic choice."""
        encoder, codec_id = resolve_backend(options)
        codec_name = CODEC_BY_KEY[options.codec][0]
        if options.codec != "auto":
            return encoder, codec_id, codec_name
        if encoder == 0:
            return encoder, codec_id, "Auto → Built-in Windows Media Foundation"
        return encoder, codec_id, f"Auto → {CODEC_BY_KEY[_auto_key(options)][0]}"

    def _start(self, options: VideoOptions, project=None, *, frozen=False,
               before_record=None, capture_only=False, pov=False, start_time=0.0,
               duration_seconds=None) -> dict:
        options = options.validated()
        if options.camera_only and (project is None or frozen or capture_only or pov
                                    or getattr(project, "speed_keys", None)):
            raise ValueError("Camera-only export requires a normal-speed native camera path.")
        if options.shutter_samples > 1 and (frozen or capture_only):
            # A frozen take plays on the wall clock, never host_framerate.
            LOG.info("Motion blur is skipped for a frozen replay take.")
            options = replace(options, shutter_samples=1)
        timing_rate_speed = None
        if options.shutter_samples > 1 and project is not None and not pov:
            # The engine-rate cap holds at a speed curve's slowest trough (B-10).
            slowest = shutter.min_speed(project, options.speed)
            engine = shutter.engine_fps(options.fps, slowest, options.shutter_plan.sub_steps)
            if engine > shutter.MAX_ENGINE_FPS + 1e-6:
                raise ValueError(shutter.RATE_MESSAGE % (round(engine), shutter.MAX_ENGINE_FPS))
            if getattr(project, "speed_keys", None):
                timing_rate_speed = slowest
        plan = options.shutter_plan
        if self.status().get("state") in ACTIVE_STATES or self.finish_pending:
            raise RuntimeError("Finish the current recording before starting another.")
        if not recording_ready(self.controller.status()):
            raise RuntimeError("Launch a DirectX 11 replay through Dolly and wait for the native editor before recording.")
        bridge = self.controller._native_bridge()
        if bridge is None:
            raise RuntimeError("The native recorder is not connected.")
        encoder, codec_id, codec_name = (0, 0, "")
        if not capture_only and not options.camera_only:
            encoder, codec_id, codec_name = self._resolve_recording_backend(options)
        if "players" in options.layers:
            # Reject an impossible Players pass before spending time on Color,
            # Depth and World. Recheck measured dimensions/frame count at the
            # actual handoff: this estimate cannot reserve future disk space.
            deployment = self.controller.deployment_directory()
            dimensions = client_size(self.controller.game_pid())
            if deployment is None or dimensions is None or project is None:
                raise RuntimeError("Could not check Players temporary space. Show the game window "
                                   "and choose a camera path before exporting.")
            from . import speed_curve
            if duration_seconds is not None and duration_seconds > 0:
                end_time = float(start_time) + float(duration_seconds)
                if getattr(project, "speed_keys", None):
                    out_sec = speed_curve.window_seconds(project, float(start_time), end_time, options.speed)
                    frames = math.ceil(out_sec * options.fps - 1e-6) + 2
                else:
                    frames = math.ceil(float(duration_seconds) * options.fps / options.speed - 1e-6) + 2
            else:
                speed_map = speed_curve.project_map(project, options.speed)
                frames = (math.ceil(speed_map.out_duration * options.fps - 1e-6) + 2
                          if speed_map is not None else
                          math.ceil(project.duration * options.fps / options.speed - 1e-6) + 2)
            player_layer.check_capture_space(options.players_scratch or deployment, *dimensions, frames)
        prepare = getattr(self.controller, "prepare_native_recording", None)
        self._pov = bool(pov)
        if pov:
            self.controller.prepare_pov_recording(project)
        elif callable(prepare):
            if start_time:
                prepare(project, frozen=frozen, start_time=start_time)
            else:
                prepare(project, frozen=frozen)
        session, demo = getattr(self.controller, "_session", None), _session_key(self.controller)
        self._runtime_context = (session, demo) if session is not None and demo is not None else None
        if options.full_resolution:
            self.controller.set_export_resolution()
        # Read the recorder's acknowledgement before this take creates its
        # folder or applies fixed-step timing, so a failed read leaves neither.
        initial_ack = None if capture_only else bridge.video_status().get("ack")
        # Layered and audio takes keep their video and sidecars in one folder.
        folder = options.path.with_suffix("") if (options.depth or options.layers or options.bundle_audio) else None
        color_path = options.path
        if folder is not None:
            try:
                folder.mkdir()
            except FileExistsError as exc:
                raise RuntimeError("A take folder with this name already exists. Choose a new filename.") from exc
            except OSError as exc:
                raise RuntimeError("The recording folder could not be created: " + str(exc)) from exc
            color_path = folder / options.path.name
        if options.fixed_step:
            self._set_export_timing(options.fps, options.speed, plan, rate_speed=timing_rate_speed)
        try:
            if before_record is not None:
                before_record()
        except Exception:
            self._clear_export_timing()
            if folder is not None:
                try:
                    folder.rmdir()
                except OSError:
                    pass
            raise
        if capture_only:
            # The arm callback created this request. Pin it now, before a later
            # marker replacement could be mistaken for this capture at Stop.
            try:
                capture_request = player_layer.capture_request_id(
                    self.controller.deployment_directory())
            except (RuntimeError, ValueError, OSError, TypeError):
                capture_request = None
            with self._lock:
                self._finish_pending = False
                self._finished_status = None
                self._capture_only = True
                self._capture_stop_request = capture_request
                self._capture_cancel_pending = False
                self._bridge = None
                self._last = {"state": "recording", "fps": options.fps}
                self.output_path = options.path.with_suffix(".mov")
                self.output_directory = options.path.parent
                self._layer_folder = None
            self.controller.mark_recording_pending(True, player_layer=True)
            return self.status()
        self._capture_only = False
        with self._lock:
            self._bridge = bridge
            self._last = {"state": "starting", "codec": codec_name}
            self.output_path = color_path
            self.output_directory = folder.parent if folder is not None else color_path.parent
            self._layer_folder = folder
            self._start_pending = True
            self._start_ack = initial_ack
            self._depth_options = options if options.depth else None
            # A constant-speed fixed-step take lets the audit check the step rate.
            self._audit_speed = (options.speed if options.fixed_step and not frozen and not pov
                                 and not getattr(project, "speed_keys", None) else None)
            self._finish_pending = True
            self._finished_status = None
            self._anim_audio = _anim_audio_for_take(options, project)
            self._bundled_anim_audio = _anim_audio_for_bundled_take(options, project)
            self._anim_audio_ffmpeg = options.ffmpeg_path
        mark = getattr(self.controller, "mark_recording_pending", None)
        if callable(mark):
            mark(True)
        try:
            limited = {"max_frames": options.max_frames} if options.max_frames else {}
            if options.camera_track:
                limited["camera_track"] = True
            if options.camera_only:
                limited["camera_only"] = True
            if options.plate != "color":  # the color take keeps the original request
                limited["plate"] = options.plate
            if options.clean_world_plate:
                limited["clean_world_plate"] = True
            if plan.active:
                # Only with motion blur, so the colour take's command stays
                # byte-identical otherwise and existing bridge fakes keep working.
                limited["shutter_samples"] = plan.samples
                limited["shutter_angle_deg"] = float(options.shutter_angle)
            bridge.start_video(str(color_path), fps=options.fps, bitrate=options.bitrate,
                               encoder=encoder, codec=codec_id, quality=options.quality,
                               preset=options.preset,
                               ffmpeg_path=str(options.ffmpeg_path) if encoder == 1 and options.ffmpeg_path else "",
                               fixed_step=options.fixed_step, depth=options.depth,
                               depth_exr=options.depth_exr,
                               shot_only=bool(options.depth or options.layers or options.shot_only
                                              or (project is not None and not frozen)),
                               white_clear=options.white_clear, **limited)
        except Exception as exc:
            if folder is not None:
                try:
                    folder.rmdir()
                except OSError:
                    pass
            self._clear_export_timing()
            with self._lock:
                self._last = {"state": "starting", "error": str(exc),
                              "message": "Start not confirmed. Finish or discard before recording again."}
            raise
        with self._lock:
            self._start_pending = False
        return self.status()

    def _same_export_owner(self) -> bool:
        context = self._runtime_context
        return (context is not None and getattr(self.controller, "_session", None) is context[0]
                and _session_key(self.controller) == context[1])

    def _require_export_context(self, *, capture_readback: bool = False) -> None:
        """Never restore this take's runtime values into another session/replay."""
        if not self._same_export_owner():
            raise RuntimeError("The recording's editing session or selected replay changed; its runtime restoration is pending.")
        if self.controller.status().get("game_running") is False:
            return  # The same originating game exited; its restore methods do no writes.
        if capture_readback:
            # The renderer may be draining Players writes and unable to answer
            # netcon. Validate the same owned replay through its native readback
            # before the file stop request; use console checks after draining.
            bridge = self.controller._native_bridge()
            if bridge is None:
                raise RuntimeError("Players capture stop is pending: the native bridge is unavailable.")
            self.controller._require_native_demo(bridge.status(), allow_idle=True)
        else:
            self.controller._require_demo(require_tick=False)
        if not self._same_export_owner():
            raise RuntimeError("The recording's editing session or selected replay changed during verification; restoration is pending.")
        if self._capture_only or self._capture_stop_request is not None:
            self._require_player_stop_marker(self.controller.deployment_directory())

    def _require_player_stop_marker(self, deployment) -> Path:
        pending = "Players capture stop is pending: "
        if deployment is None:
            raise RuntimeError(pending + "the capture directory is unavailable while Deadlock is running.")
        if self._capture_stop_request is None:
            raise RuntimeError(pending + "the request identity was not confirmed when it started.")
        marker = Path(deployment) / player_layer.MARKER_NAME
        if marker.is_file():
            if self._capture_stop_request != player_layer.capture_request_id(deployment):
                raise RuntimeError(pending + "the request changed; no stop or restoration was sent to the new capture.")
        return marker

    def _request_player_stop(self, deployment) -> None:
        marker = self._require_player_stop_marker(deployment)
        if marker.is_file():
            player_layer.request_stop(deployment)

    def _confirm_player_stop(self, timeout: float, *, cancel: bool) -> str | None:
        """Keep capture ownership until this exact request finishes draining."""
        from . import player_layer

        self._capture_cancel_pending = self._capture_cancel_pending or cancel
        with self._lock:
            self._finish_pending = True

        def game_exited():
            try:
                return self.controller.status().get("game_running") is False
            except (RuntimeError, ValueError, OSError):
                return False

        self._require_export_context(capture_readback=True)
        if game_exited():
            return
        try:
            deployment = self.controller.deployment_directory()
            self._request_player_stop(deployment)
            status = player_layer.wait_for_capture(
                deployment, timeout=max(0.0, min(float(timeout), 5.0 if cancel else 120.0)),
                request_id=self._capture_stop_request)
            terminal = status.startswith(("complete", "failed"))
            if status.startswith("rejected"):
                # A local scratch-ack validation error can also say rejected
                # while native capture is still armed. Only a native rejection
                # stamped with this request can acknowledge shutdown.
                terminal = "request " + self._capture_stop_request in status.splitlines()
            if not terminal:
                raise RuntimeError("The native capture has not acknowledged stop" +
                                   (": " + status if status else "."))
            self._require_export_context(capture_readback=True)
            return status
        except (RuntimeError, ValueError, OSError) as exc:
            if game_exited():
                return
            raise RuntimeError("Players capture stop is pending: " + str(exc) +
                               " Raw capture data is kept. Finish or discard again to retry; "
                               "a new capture is blocked until cleanup is confirmed.") from exc

    def _wait_player_restore_context(self) -> None:
        """After stop acknowledgement, let a busy console recover before writes.

        Keep the reservation and originals across at most three read attempts.
        Each attempt first verifies native ownership and the pinned request;
        every non-timeout error remains an immediate refusal. Existing console
        query timeouts bound each attempt, on the operation worker, not Tk.
        """
        for attempt in range(3):
            self._require_export_context(capture_readback=True)
            try:
                self._require_export_context()
                return
            except ConsoleTimeout as exc:
                last_timeout = exc
                if attempt < 2:
                    time.sleep(.1)
        raise RuntimeError(
            "Players capture acknowledged stop, but replay verification is still unavailable: "
            + str(last_timeout) + " Raw capture data and restoration settings are kept. "
            "Use Finish or discard again after Deadlock responds.") from last_timeout

    def stop(self, *, cancel: bool = False,
             timeout: float = NATIVE_FINALIZE_LIMIT_S + 60.0) -> dict:
        """Request shutdown and wait on the operation worker, never on Tk.

        The native encoder keeps waiting for FFmpeg to finalize a large take
        while it still makes progress, up to NATIVE_FINALIZE_LIMIT_S, before it
        reports a terminal state, so the desktop wait must not give up sooner.
        """
        stop_error = None
        try:
            with self._lock:
                bridge = self._bridge
            if self._capture_only:
                capture_cancel = cancel or self._capture_cancel_pending
                capture_status = self._confirm_player_stop(timeout, cancel=capture_cancel)
                self._wait_player_restore_context()
                with self._lock:
                    self._capture_only = False
                    failure = (capture_status if capture_status and capture_status.startswith(("failed", "rejected"))
                               else self._last.get("error") if self._last.get("state") == "failed" else None)
                    self._last = ({"state": "failed", "error": failure} if failure else
                                  {"state": "cancelled" if capture_cancel else "completed"})
                    self._capture_cancel_pending = False
                self.controller.mark_recording_pending(False)
                self._require_export_context()
                current = self.controller.status()
                if current.get("game_running") is True and current.get("playing") is False:
                    restoration = self.controller._finish_native_playback()
                    if restoration:
                        raise RuntimeError(restoration)
                return self.status()
            current = self.status()
            if bridge is None:
                return current
            if current.get("state") not in ACTIVE_STATES:
                return self._finish_terminal(current, cancel=cancel)
            bridge.stop_video(cancel=cancel)
            with self._lock:
                self._start_pending = False
            deadline = time.monotonic() + timeout
            while True:
                current = self.status()
                if current.get("state") not in ACTIVE_STATES:
                    if current.get("state") == "failed":
                        self._depth_options = None
                        self._discard_empty_layer_folder()
                        raise RuntimeError(str(current.get("error") or "MP4 finalization failed."))
                    return self._finish_terminal(current, cancel=cancel)
                if time.monotonic() >= deadline:
                    raise RuntimeError("The video recorder is still finishing. Wait for its status before starting another recording or closing the game.")
                time.sleep(0.05)
        except Exception as exc:
            stop_error = exc
            raise
        finally:
            # An unacknowledged capture still owns timing, size and camera.
            # Keep originals and reservation for retry, including normal Finish.
            with self._lock:
                unconfirmed = (self._capture_only or self._start_pending
                               or self._last.get("state") in ACTIVE_STATES)
            restorations = [] if unconfirmed else [
                ("timing", lambda: self._clear_export_timing(required=True),
                 lambda: getattr(self.controller, "_export_timing", None) is not None),
                ("render scale", self._clear_export_resolution,
                 lambda: getattr(self.controller, "_export_resolution", None) is not None),
            ]
            if not unconfirmed and getattr(self, "_pov", False):
                restorations.append(("POV", self.controller.finish_pov_recording,
                                     lambda: getattr(self.controller, "_pov_active", False)))
            restoration_errors = []
            for label, restore, pending in restorations:
                try:
                    if pending():
                        self._require_export_context()
                    restore()
                except Exception as exc:
                    restoration_errors.append(label + ": " + str(exc))
            if restoration_errors:
                with self._lock:
                    self._finish_pending = True
                message = "Export restoration remains pending: " + " ".join(restoration_errors)
                if stop_error is not None:
                    message = str(stop_error) + " " + message
                raise RuntimeError(message) from stop_error
            with self._lock:
                if not self._capture_only and not self._start_pending and self._last.get("state") in TERMINAL_STATES:
                    self._capture_stop_request = None
                    self._finish_pending = False

    def _finish_terminal(self, status: dict, *, cancel: bool) -> dict:
        # A native frame cap or shutdown can finish before Stop is requested.
        # Run desktop finishing on the worker in that case too, exactly once.
        if status.get("state") == "completed" and not cancel:
            with self._lock:
                finished = self._finished_status
            if finished is not None:
                return {**status, **finished}
            self._finish_layered_sidecar()
            status = self._encode_depth_preview(status)
            status = self._mux_anim_audio(status)
            status = self._audit_take(status)
            with self._lock:
                self._finished_status = dict(status)
        else:
            self._depth_options = None
            self._anim_audio = None
            self._bundled_anim_audio = None
            if cancel or status.get("state") in ("cancelled", "failed"):
                self._discard_empty_layer_folder()
        return status

    def mux_bundled_anim_audio(self, status: dict, video=None) -> dict:
        """After a take's bundled game audio was muxed in, also mix in the
        shot's opted-in Anim audio track (best-effort, never raises)."""
        with self._lock:
            track = getattr(self, "_bundled_anim_audio", None)
            self._bundled_anim_audio = None
            output = Path(video) if video is not None else self.output_path
        return self._mux_track(status, track, output)

    def _mux_anim_audio(self, status: dict) -> dict:
        """Add the shot's opted-in Anim audio track to the finished color video.

        Best-effort like the depth preview: a failure is logged and the
        exported video stays exactly as the recorder wrote it.
        """
        with self._lock:
            track, self._anim_audio = getattr(self, "_anim_audio", None), None
            output = self.output_path
        return self._mux_track(status, track, output)

    def _mux_track(self, status: dict, track, output) -> dict:
        if track is None or output is None:
            return status
        frames, fps = status.get("frames_written"), status.get("fps")
        duration = status.get("duration")
        try:
            duration = float(duration) if duration else (
                int(frames) / int(fps) if frames and fps else None)
        except (TypeError, ValueError, ZeroDivisionError):
            duration = None
        if duration is not None and not (math.isfinite(duration) and duration > 0):
            duration = None
        ffmpeg = resolve_ffmpeg(getattr(self, "_anim_audio_ffmpeg", None))
        if mux_anim_audio(output, track, ffmpeg=ffmpeg, duration_s=duration):
            return {**status, "anim_audio": True}
        return status

    def _audit_take(self, status: dict) -> dict:
        """Attach a read-only take-folder validation report to the status.

        Diagnostics only: findings are logged for support and surfaced by the
        UI, but a validator problem can never fail a finished recording.
        """
        folder = self._layer_folder
        if folder is None:
            return status
        from .export_audit import audit_take
        try:
            if not folder.is_dir():
                return status
            report = audit_take(folder, speed=getattr(self, "_audit_speed", None))
        except Exception:  # noqa: BLE001 - diagnostics must never fail an export
            LOG.exception("Take audit could not run")
            return status
        for finding in report["findings"]:
            LOG.warning("Take audit finding: %s", finding)
        result = dict(status)
        result["audit"] = report
        return result

    def _discard_empty_layer_folder(self):
        """Remove only a take folder this session created and left empty."""
        with self._lock:
            folder = self._layer_folder
        if folder is None:
            return
        try:
            if folder.is_dir() and not any(folder.iterdir()):
                folder.rmdir()
        except OSError:
            pass

    def _finish_layered_sidecar(self):
        """Move the native sidecar next to the color video's take-folder root."""
        with self._lock:
            output = self.output_path
            folder = self._layer_folder
        if output is None or folder is None:
            return
        sidecar = Path(str(output) + ".shot.json")
        try:
            if sidecar.is_file() and not (folder / "shot.json").exists():
                os.replace(sidecar, folder / "shot.json")
        except OSError as exc:
            LOG.warning("Shot metadata could not be moved into the take folder: %s", exc)

    def _encode_depth_preview(self, status: dict) -> dict:
        """Encode the depth layer's normalized raw stream into a preview video.

        The depth.mov is the master and the optional EXR sequence is the float
        precision master. The preview is best-effort: a missing encoder or
        failure only logs, and the raw stream is kept for diagnosis.
        """
        with self._lock:
            options, self._depth_options = self._depth_options, None
            output = self.output_path
        if options is None or output is None:
            return status
        directory = Path(str(output)).parent / "depth"
        raw = None
        try:
            for candidate in directory.iterdir():
                match = re.fullmatch(r"preview_(\d+)x(\d+)\.raw", candidate.name)
                if match:
                    raw = (candidate, int(match.group(1)), int(match.group(2)))
                    break
        except OSError:
            return status
        if raw is None:
            return status
        source, width, height = raw
        ffmpeg = resolve_ffmpeg(options.ffmpeg_path) or bundled_ffmpeg_path()
        if ffmpeg is None:
            LOG.warning("Depth preview skipped: ffmpeg is unavailable; depth.mov and any EXR sequence are complete.")
            return status
        encoder, codec_id = resolve_backend(options)
        if encoder == 0:
            codec_id = 3  # Media Foundation built-in: encode the preview via ffmpeg MF.
        codec = PREVIEW_CODECS.get(codec_id, "h264_mf")
        suffix = ".mkv" if codec == "ffv1" else ".mp4"
        target = directory / ("preview" + suffix)
        args = [str(ffmpeg), "-hide_banner", "-loglevel", "error", "-y",
                "-f", "rawvideo", "-pixel_format", "gray",
                "-video_size", f"{width}x{height}", "-framerate", str(options.fps),
                "-i", str(source), "-c:v", codec]
        if codec != "ffv1":
            # The native preview is half the scene size and can be odd; yuv420p needs even.
            args += ["-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2",
                     "-pix_fmt", "yuv420p", "-b:v", str(options.bitrate)]
        args.append(str(target))
        try:
            frames = max(1, source.stat().st_size // max(1, width * height))
            with external_program_environment() as environment:
                # A failed or killed encoder leaves no empty or truncated preview.
                result = run_ffmpeg(args, timeout=scaled_timeout(120.0, 0.5, frames),
                                    env=environment, partial=target)
            encoded = result.returncode == 0 and target.is_file()
        except (OSError, subprocess.SubprocessError) as exc:
            LOG.warning("Depth preview could not be encoded: %s", exc)
            remove_partial(target)
            return status
        if not encoded:
            LOG.warning("Depth preview encoder failed: %s", last_line(result))
            return status
        try:
            source.unlink()
        except OSError:
            LOG.warning("Depth preview encoded but its raw stream could not be removed: %s", source)
        LOG.info("Depth preview saved to %s", target)
        return {**status, "depth_preview": str(target)}
