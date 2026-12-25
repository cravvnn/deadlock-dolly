"""High-resolution stills: one settled frame of color, depth and the players layer.

A still is a very short fixed-step layered take of the current paused view.
The camera holds one pose while the replay creeps forward at a slow
export speed, so temporal anti-aliasing and other history-based effects settle
on frames from one near-frozen moment. One settled frame is then pulled out of
each pass and written as Photoshop-ready files:

- ``plate.png``          the normal game frame (8-bit RGB)
- ``hero_alpha.png``     the players-only coverage matte (16-bit grayscale)
- ``hero_rgba.png``      the plate with that matte as its alpha (16-bit RGBA)
- ``hero_isolated.png``  the players layer rendered alone, Reinhard preview
                         tonemap with straight alpha (8-bit RGBA)
- ``depth.exr``          float scene depth in game units (optional)

Resolution follows the game's backbuffer, exactly like video export. Launch
the game windowed at a larger size (for example ``-windowed -w 7680 -h 4320``)
to render stills larger than the monitor.
"""
from __future__ import annotations

from dataclasses import dataclass
from copy import deepcopy
from datetime import datetime
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import secrets
import struct
import zlib

from . import player_layer
from .ffmpeg_run import last_line, run_ffmpeg
from .path import Keyframe, Project
from .runtime import external_program_environment

STILL_FPS = 60
# Stay within the Players capture's 600 Hz engine clock while keeping each
# frame near the captured moment: the replay advances ~1/600 s per frame.
STILL_SPEED = 0.1
STILL_FRAMES = 12
SETTLED_INDEX = 8
STILL_DURATION = STILL_FRAMES * STILL_SPEED / STILL_FPS
STILL_CODEC = "lossless"
MAX_DIMENSION = 16384

RENDER_SIZES = (
    ("Game window (no change)", None),
    ("2560 x 1440", (2560, 1440)),
    ("3840 x 2160 (4K)", (3840, 2160)),
    ("5120 x 2880 (5K)", (5120, 2880)),
    ("7680 x 4320 (8K)", (7680, 4320)),
    ("15360 x 8640 (16K tiled)", (15360, 8640)),
)
RENDER_SIZE_LABELS = tuple(label for label, _size in RENDER_SIZES)

OUTPUT_NAMES = ("plate.png", "hero_alpha.png", "hero_rgba.png", "hero_isolated.png", "depth.exr")


@dataclass
class StillRun:
    project: Project
    options: object
    depth: bool

    @property
    def take_folder(self) -> Path:
        return Path(self.options.path).with_suffix("")


def default_still_path(shot_name: str, directory: Path, *, now: datetime | None = None) -> Path:
    name = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", str(shot_name)).strip(" .")[:80] or "Dolly"
    stamp = (now or datetime.now()).strftime("%Y%m%d_%H%M%S")
    stem = f"Dolly_Still_{name}_{stamp}"
    candidate = Path(directory) / (stem + ".mkv")
    sequence = 2
    while any(p.exists() or p.is_symlink() for p in (candidate, candidate.with_suffix(""))):
        candidate = Path(directory) / f"{stem}_{sequence}.mkv"
        sequence += 1
    return candidate


def _bake_anim_objects(base: Project, anim_time: float | None):
    objects = deepcopy(getattr(base, "objects", None) or [])
    timeline = getattr(base, "anim_timeline", None)
    if anim_time is None or not timeline or not objects:
        return objects
    from . import anim_timeline
    t = float(anim_time)
    for obj in objects:
        uid = getattr(obj, "uid", 0)
        if not uid:
            continue
        move = anim_timeline.evaluate_move(timeline, uid, t)
        if move is not None:
            obj.position = tuple(move["position"])
            obj.angles = tuple(move["angles"])
            obj.scale = float(move["scale"])
            obj.visible = bool(move["visible"])
            if move.get("light") and getattr(obj, "is_light", False):
                obj.intensity = float(move["intensity"])
                obj.color = tuple(move["color"])
                obj.radius = float(move["radius"])
                obj.inner_cone = float(move["inner_cone"])
                obj.outer_cone = float(move["outer_cone"])
                obj.softness = float(move["softness"])
        pose_eval = anim_timeline.evaluate_pose(timeline, uid, t)
        cloth_eval = anim_timeline.evaluate_cloth(timeline, uid, t)
        if pose_eval is not None or cloth_eval is not None:
            rig = deepcopy(getattr(obj, "rig_pose", None) or {})
            if pose_eval is not None:
                for layer in anim_timeline.POSE_LAYERS:
                    if layer in pose_eval:
                        rig[layer] = deepcopy(pose_eval[layer])
                    else:
                        rig.pop(layer, None)
            if cloth_eval is not None:
                rig["cloth"] = deepcopy(cloth_eval)
            obj.rig_pose = rig
    return objects


def still_project(base: Project, key: Keyframe, tick: int, *, anim_time: float | None = None) -> Project:
    if isinstance(tick, bool) or not isinstance(tick, int) or tick < 0:
        raise ValueError("The screenshot needs the paused replay tick.")
    first = Keyframe(**{**key.__dict__, "time": 0.0, "source": "free", "attach": None,
                        "source_blend": 0.0})
    last = Keyframe(**{**first.__dict__, "time": STILL_DURATION})
    from dataclasses import replace as _dc_replace
    cinema = getattr(base, "cinema", None)
    still_cinema = _dc_replace(cinema, shake_preset="off") if cinema is not None else None
    kwargs = {}
    if still_cinema is not None:
        kwargs["cinema"] = still_cinema
    project = Project(
        name=(base.name or "Untitled") + " still", keyframes=[first, last],
        interpolation="linear", start_tick=tick, tick_rate=base.tick_rate,
        setup_values=dict(base.setup_values), standard_aspect=base.standard_aspect,
        lens_interpolation="step", confetti_enabled=base.confetti_enabled,
        confetti_spawn_height=base.confetti_spawn_height,
        confetti_despawn_on_ground=base.confetti_despawn_on_ground,
        particles_preset=base.particles_preset, particles_intensity=base.particles_intensity,
        weather=base.weather, post_fx=base.post_fx, optical_dof=base.optical_dof,
        objects=_bake_anim_objects(base, anim_time), **kwargs)
    project.validate()
    return project


def apply_render_size(launch_options: str, size: tuple[int, int] | None) -> str:
    tokens = shlex.split(launch_options or "", posix=True)
    kept: list[str] = []
    index = 0
    while index < len(tokens):
        flag = tokens[index].casefold()
        if flag in ("-w", "-width", "-h", "-height"):
            index += 2
            continue
        if size is not None and flag in ("-fullscreen", "-windowed", "-window", "-sw", "-noborder"):
            index += 1
            continue
        kept.append(tokens[index])
        index += 1
    if size is not None:
        width, height = size
        if not (320 <= width <= MAX_DIMENSION and 200 <= height <= MAX_DIMENSION):
            raise ValueError("Choose a render size up to %d x %d." % (MAX_DIMENSION, MAX_DIMENSION))
        kept += ["-windowed", "-noborder", "-w", str(width), "-h", str(height)]
    return " ".join(kept)


def render_size_label(launch_options: str) -> str:
    tokens = [t.casefold() for t in shlex.split(launch_options or "", posix=True)]
    size = []
    for flag in (("-w", "-width"), ("-h", "-height")):
        for i, token in enumerate(tokens[:-1]):
            if token in flag and tokens[i + 1].isdigit():
                size.append(int(tokens[i + 1]))
                break
    if len(size) == 2:
        for label, preset in RENDER_SIZES:
            if preset == tuple(size):
                return label
    return RENDER_SIZE_LABELS[0]


def settled_index(take_folder: Path, video_name: str) -> int:
    try:
        data = json.loads((Path(take_folder) / "shot.json").read_text(encoding="utf-8"))
        frames = data.get("frames_written") if data.get("video_file") == video_name else None
    except (OSError, ValueError, AttributeError):
        frames = None
    if type(frames) is not int or frames < 1:
        raise RuntimeError("The screenshot's color take has no frame metadata.")
    return min(SETTLED_INDEX, frames - 1)


SHORT_CAPTURE_STATUS = "failed player capture missed shot frames"
# A fixed-step capture can also stop because the scratch drive could not keep
# up. A still only needs its settled frame, so both shorthands share the same
# alignment check.
SHORT_CAPTURE_STATUSES = (
    SHORT_CAPTURE_STATUS,
    "failed players capture could not write to the scratch drive fast enough",
)
FRAME_TIME_TOLERANCE = 1e-6


def players_frame_time(meta: Path, index: int) -> float | None:
    try:
        data = Path(meta).read_bytes()
    except OSError:
        return None
    for offset in range(64, len(data) - 63, 64):
        frame, bits = struct.unpack_from("<2Q", data, offset)
        if frame == index:
            return struct.unpack("<d", struct.pack("<Q", bits))[0]
    return None


def color_frame_time(take_folder: Path, index: int) -> float | None:
    try:
        data = json.loads((Path(take_folder) / "shot.json").read_text(encoding="utf-8"))
        for sample in data.get("clock_samples", ()):
            if sample.get("frame") == index:
                return float(sample["phase"])
    except (OSError, ValueError, AttributeError, KeyError, TypeError):
        pass
    return None


def settled_frame_aligned(meta: Path, take_folder: Path, index: int) -> bool:
    players, color = players_frame_time(meta, index), color_frame_time(take_folder, index)
    return players is not None and color is not None and abs(players - color) <= FRAME_TIME_TOLERANCE


def _png(path: Path, width: int, height: int, depth: int, color: int, rows) -> None:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))
    temporary = path.with_name(".dolly-png-" + secrets.token_hex(16) + ".tmp")
    compressor = zlib.compressobj(6)
    stream = temporary.open("xb")
    try:
        with stream as out:
            out.write(b"\x89PNG\r\n\x1a\n")
            out.write(chunk(b"IHDR", struct.pack(">2I5B", width, height, depth, color, 0, 0, 0)))
            pending = bytearray()
            for row in rows:
                pending += compressor.compress(b"\0" + bytes(row))
                if len(pending) >= 1 << 20:
                    out.write(chunk(b"IDAT", bytes(pending)))
                    pending.clear()
            pending += compressor.flush()
            out.write(chunk(b"IDAT", bytes(pending)))
            out.write(chunk(b"IEND", b""))
        os.replace(temporary, path)
    finally:
        try:
            temporary.unlink(missing_ok=True)
        except OSError:
            pass  # An owned leftover must not hide the PNG write result.


def read_bundle_frame(bundle: Path, index: int) -> tuple[int, int, bytes]:
    with Path(bundle).open("rb") as source:
        header = source.read(64)
        if len(header) != 64:
            raise RuntimeError("The players capture is empty.")
        magic, width, height, draws, _, _, _, bpp = struct.unpack("<8Q", header)
        if (magic != player_layer.BUNDLE_MAGIC or not 0 < width <= MAX_DIMENSION
                or not 0 < height <= MAX_DIMENSION or bpp != 8):
            raise RuntimeError("The players capture is not a reviewed bundle.")
        size = width * height * 8
        source.seek(index * (64 + size))
        header = source.read(64)
        if len(header) != 64:
            raise RuntimeError("The players capture does not contain the settled frame.")
        frame = struct.unpack("<8Q", header)
        if (frame[:3] != (magic, width, height) or frame[7] != 8
                or (not frame[3] and (frame[4] or frame[5]))):
            raise RuntimeError("The settled players frame is not a reviewed capture.")
        pixels = source.read(size)
        if len(pixels) != size:
            raise RuntimeError("The players capture is truncated.")
        if not frame[3] and any(pixels):
            raise RuntimeError("The players empty scene frame contains unexpected pixels.")
        return width, height, pixels


def write_hero_hdr_exr(width: int, height: int, pixels: bytes, folder: Path,
                       *, compression: str = "zip") -> Path:
    """Write ``hero_hdr.exr`` directly from the raw premultiplied RGBA16F player frame."""
    from . import exr_io

    rgba16f = player_layer.validate_linear_rgba16f(width, height, pixels)
    out_path = Path(folder) / "hero_hdr.exr"
    return exr_io.write_rgba16f_exr(
        out_path,
        rgba16f,
        include_alpha=True,
        compression=compression,
        string_attrs={
            "dollyColorSpace": "lin_rec709",
            "dollyPremultipliedAlpha": "1",
            "dollyAovPass": "players_hdr_still",
        },
        write_rec709=True,
    )


def write_hero_stills(width: int, height: int, pixels: bytes, folder: Path) -> tuple[Path, Path]:
    import math
    folder = Path(folder)
    alpha_path = folder / "hero_alpha.png"
    isolated_path = folder / "hero_isolated.png"
    preview = player_layer._preview_channel
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        arr = np.frombuffer(pixels, dtype="<f2", count=width * height * 4).reshape(height, width, 4)
        matte_buf = np.zeros((height, width), dtype=">u2")
        color_buf = np.zeros((height, width, 4), dtype=np.uint8)
        strip_rows = 256
        for y0 in range(0, height, strip_rows):
            y1 = min(height, y0 + strip_rows)
            strip = arr[y0:y1]
            alpha = strip[:, :, 3].astype(np.float64)
            if not bool(np.all(np.isfinite(alpha) & (alpha >= 0.0) & (alpha <= 1.0))):
                raise ValueError("Invalid Players alpha.")
            vis = alpha > 0.0
            if not bool(np.any(vis)):
                continue
            rgb = strip[:, :, :3].astype(np.float64)
            vis_rgb = rgb[vis]
            if not bool(np.all(np.isfinite(vis_rgb))):
                raise ValueError("Invalid Players color.")
            vis_a = np.minimum(alpha[vis], 1.0)
            matte_scaled = vis_a * 65535.0
            matte_u16 = np.rint(matte_scaled).astype(">u2")
            matte_strip = matte_buf[y0:y1]
            matte_strip[vis] = matte_u16
            unpremul = np.maximum(0.0, vis_rgb / vis_a[:, None])
            mapped = unpremul / (1.0 + unpremul)
            low = mapped <= 0.0031308
            mapped = np.where(low, mapped * 12.92, 1.055 * np.power(mapped, 1.0 / 2.4) - 0.055)
            mapped = np.clip(mapped, 0.0, 1.0) * 255.0
            rgb8 = np.rint(mapped).astype(np.uint8)
            near = np.abs(mapped - (np.floor(mapped) + 0.5)) < 1e-10
            if bool(np.any(near)):
                raw_unpremul = vis_rgb / vis_a[:, None]
                for idx in np.argwhere(near):
                    rgb8[idx[0], idx[1]] = preview(float(raw_unpremul[idx[0], idx[1]]))
            a8 = np.rint(vis_a * 255.0).astype(np.uint8)
            color_strip = color_buf[y0:y1]
            color_strip[vis, :3] = rgb8
            color_strip[vis, 3] = a8
        _png(alpha_path, width, height, 16, 0, (memoryview(matte_buf[y]) for y in range(height)))
        _png(isolated_path, width, height, 8, 6, (memoryview(color_buf[y]) for y in range(height)))
        return alpha_path, isolated_path

    row_format = struct.Struct("<%de" % (width * 4))
    stride = width * 8
    empty_alpha = bytes(width * 2)
    empty_rgba = bytes(width * 4)
    matte_rows: list[bytes] = []
    color_rows: list[bytes] = []
    for y in range(height):
        values = row_format.unpack_from(pixels, y * stride)
        alphas = values[3::4]
        if any(not math.isfinite(a) or not 0 <= a <= 1 for a in alphas):
            raise ValueError("Invalid Players alpha.")
        if not any(alphas):
            matte_rows.append(empty_alpha)
            color_rows.append(empty_rgba)
            continue
        matte = bytearray(width * 2)
        color = bytearray(width * 4)
        for x, alpha in enumerate(alphas):
            if alpha <= 0:
                continue
            alpha = min(alpha, 1.0)
            struct.pack_into(">H", matte, x * 2, round(alpha * 65535))
            r, g, b = values[x * 4:x * 4 + 3]
            if not all(math.isfinite(v) for v in (r, g, b)):
                raise ValueError("Invalid Players color.")
            color[x * 4:x * 4 + 4] = bytes((preview(r / alpha), preview(g / alpha),
                                            preview(b / alpha), round(alpha * 255)))
        matte_rows.append(bytes(matte))
        color_rows.append(bytes(color))
    _png(alpha_path, width, height, 16, 0, matte_rows)
    _png(isolated_path, width, height, 8, 6, color_rows)
    return alpha_path, isolated_path


def _ffmpeg(ffmpeg: Path, *args: str, timeout: float = 300.0) -> None:
    command = [str(ffmpeg), "-hide_banner", "-loglevel", "error", "-y", *args]
    with external_program_environment() as environment:
        result = run_ffmpeg(command, timeout=timeout, env=environment, partial=Path(args[-1]),
                            timeout_message="FFmpeg timed out")
    if result.returncode != 0:
        raise RuntimeError("FFmpeg failed: " + last_line(result))


def extract_plate(ffmpeg: Path, video: Path, index: int, output: Path) -> Path:
    _ffmpeg(ffmpeg, "-i", str(video), "-vf", "select=eq(n\\,%d)" % index, "-vsync", "0",
            "-frames:v", "1", "-pix_fmt", "rgb24", str(output))
    if not Path(output).is_file():
        raise RuntimeError("The color take has no frame %d." % index)
    return Path(output)


def merge_hero_rgba(ffmpeg: Path, plate: Path, alpha: Path, output: Path) -> Path:
    """Plate color with the players matte as a straight 16-bit alpha channel.

    ``alphamerge`` would round the matte through 8 bits; merging planes keeps
    every 16-bit coverage value exact.
    """
    _ffmpeg(ffmpeg, "-i", str(plate), "-i", str(alpha), "-filter_complex",
            "[0:v]format=gbrp16le,setsar=1[c];[1:v]format=gray16le,setsar=1[a];"
            "[c][a]mergeplanes=map0s=0:map0p=0:map1s=0:map1p=1:map2s=0:map2p=2:"
            "map3s=1:map3p=0:format=gbrap16le,format=rgba64be[out]",
            "-map", "[out]", "-frames:v", "1", str(output))
    return Path(output)


def copy_depth(take_folder: Path, index: int, output: Path) -> Path:
    source = Path(take_folder) / "depth" / "exr" / ("%08d.exr" % index)
    if not source.is_file():
        raise RuntimeError("The depth pass has no EXR for frame %d." % index)
    shutil.copyfile(source, output)
    return Path(output)


def finish(ffmpeg: Path, run: StillRun) -> list[Path]:
    folder = run.take_folder
    video = folder / Path(run.options.path).name
    index = settled_index(folder, video.name)
    outputs = [extract_plate(ffmpeg, video, index, folder / "plate.png")]
    alpha, isolated = folder / "hero_alpha.png", folder / "hero_isolated.png"
    if not alpha.is_file() or not isolated.is_file():
        raise RuntimeError("The players stills were not written.")
    outputs += [alpha, merge_hero_rgba(ffmpeg, outputs[0], alpha, folder / "hero_rgba.png"), isolated]
    if run.depth:
        outputs.append(copy_depth(folder, index, folder / "depth.exr"))
    cleanup(folder, video)
    return outputs


def cleanup(folder: Path, video: Path) -> None:
    for path in (video, folder / "shot.json", Path(str(video) + ".shot.json")):
        try:
            path.unlink(missing_ok=True)
        except OSError:
            pass
    from .file_ops import _plain_path

    def discard(directory, names, pattern=None):
        for path in directory.iterdir():
            try:
                if ((path.name in names or pattern and re.fullmatch(pattern, path.name))
                        and _plain_path(path) and path.is_file()):
                    path.unlink()
            except OSError:
                pass
        try:
            directory.rmdir()
        except OSError:
            pass

    for sub in (folder / "depth", folder / "players"):
        try:
            if not _plain_path(sub) or not sub.is_dir():
                continue
            if sub.name == "depth":
                exr = sub / "exr"
                if exr.exists() and _plain_path(exr) and exr.is_dir():
                    discard(exr, (), r"[0-9]{8}\.exr")
                discard(sub, ("depth.mov", "depth.mov.shot.json", "shot.json",
                              "manifest.json", "camera.json", "preview.mp4", "preview.mkv"),
                        r"preview_[0-9]+x[0-9]+\.raw")
            else:
                discard(sub, ("players.mov", "players.mov.shot.json", "players.mp4",
                              "players.mp4.shot.json", "players.mkv", "players.mkv.shot.json",
                              "shot.json"))
        except OSError:
            pass
