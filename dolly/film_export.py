"""Multi-Shot Film export: Queue DAG compiler, FFmpeg stitcher, OTIO & CMX 3600 EDL (Drop 5: C4-5).

Pure, zero-Tk module providing:
- ``compile_film_to_queue_specs``: preflights a ``Film`` and emits one
  ``film_shot`` QueueItemSpec per enabled shot plus a terminal ``film_stitch``
  QueueItemSpec depending on all shot items.
- ``stitch_film_outputs``: atomic ``<stem>.partial<suffix>`` FFmpeg stitcher
  supporting lossless all-cuts ``concat`` stream copy (with automatic re-encode
  fallback) and normalized ``xfade`` + ``acrossfade`` filtergraphs with
  ``anullsrc`` synthesis for mixed silent/audio clips.
- ``export_otio``: pure-Python OpenTimelineIO (``.otio``) JSON writer.
- ``export_edl``: pure-Python CMX 3600 (``.edl``) non-drop-frame writer.
"""
from __future__ import annotations

from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass
import json
import logging
import math
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import tempfile
import threading
from typing import Any

from . import encoder_select, file_ops, video_export
from .ffmpeg_run import last_line, remove_partial, run_ffmpeg, scaled_timeout
from .film import (
    Film,
    FilmShot,
    VALID_TRANSITIONS,
    effective_duration_s,
    preflight_film,
    resolve_film_asset_path,
)
from .render_queue import QueueItemSpec
from .runtime import external_program_environment
from .video_export import partial_video_path, safe_stem

LOG = logging.getLogger("dolly")

XFADE_TRANSITION_MAP: dict[str, str] = {
    "dissolve": "dissolve",
    "fade": "fade",
    "wipeleft": "wipeleft",
    "wiperight": "wiperight",
}

_DURATION_RE = re.compile(r"Duration:\s*(\d+):(\d+):(\d+(?:\.\d+)?)")
_VIDEO_STREAM_RE = re.compile(
    r"Stream\s+#\d+:\d+[^\n]*?:\s*Video:\s*([A-Za-z0-9_]+)(?:[^\n]*?,\s*(\d{2,5})x(\d{2,5}))?(?:[^\n]*?(\d+(?:\.\d+)?)\s*(?:fps|tbr))?"
)
_AUDIO_STREAM_RE = re.compile(
    r"Stream\s+#\d+:\d+[^\n]*?:\s*Audio:\s*([A-Za-z0-9_]+)(?:[^\n]*?,\s*(\d+)\s*Hz)?"
)


@dataclass(frozen=True)
class ClipMediaInfo:
    path: Path
    duration_s: float
    has_video: bool
    video_codec: str = ""
    width: int = 0
    height: int = 0
    fps: float = 0.0
    has_audio: bool = False
    audio_codec: str = ""
    sample_rate: int = 48000


@dataclass(frozen=True)
class StitchClip:
    path: Path
    transition_in: str = "cut"
    transition_duration_s: float = 0.0
    audio_gain: float = 1.0
    duration_s: float | None = None
    shot_id: str = ""
    label: str = ""


def resolve_stitch_ffmpeg(ffmpeg_path: str | Path | None = None) -> Path:
    """Resolve an FFmpeg binary via explicit path, DOLLY_FFMPEG, bundled/PATH, or imageio-ffmpeg."""
    for candidate in (
        video_export.resolve_ffmpeg(Path(ffmpeg_path)) if ffmpeg_path else None,
        video_export.resolve_ffmpeg(Path(os.environ["DOLLY_FFMPEG"])) if os.environ.get("DOLLY_FFMPEG") else None,
        video_export.default_ffmpeg_path(),
    ):
        if candidate is not None:
            return candidate
    try:
        import imageio_ffmpeg  # type: ignore[import-not-found]

        exe = Path(imageio_ffmpeg.get_ffmpeg_exe())
        if exe.is_file():
            return exe
    except (ImportError, RuntimeError, OSError):
        pass
    raise RuntimeError(
        "FFmpeg not found for film stitching. Configure FFmpeg in Settings, set DOLLY_FFMPEG, "
        "or install ffmpeg on PATH."
    )


def _find_ffprobe(ffmpeg: Path) -> Path | None:
    suffix = ".exe" if os.name == "nt" else ""
    sibling = ffmpeg.with_name("ffprobe" + suffix)
    if sibling.is_file():
        return sibling
    found = shutil.which("ffprobe")
    if found:
        p = Path(found)
        if p.is_file():
            return p
    return None


def _parse_ratio_fps(raw: str) -> float:
    text = str(raw or "").strip()
    if not text or text == "0/0":
        return 0.0
    if "/" in text:
        num, den = text.split("/", 1)
        try:
            d = float(den)
            return float(num) / d if d > 0 else 0.0
        except ValueError:
            return 0.0
    try:
        return float(text)
    except ValueError:
        return 0.0


def probe_clip_media(clip_path: str | Path, *, ffmpeg_path: str | Path | None = None) -> ClipMediaInfo:
    """Probe a media clip's duration, video geometry/codec/fps, and audio stream presence."""
    clip = Path(clip_path)
    if not clip.is_file():
        raise FileNotFoundError(f"Clip file not found: {clip}")
    ffmpeg = resolve_stitch_ffmpeg(ffmpeg_path)
    ffprobe = _find_ffprobe(ffmpeg)

    if ffprobe is not None:
        try:
            with external_program_environment() as env:
                res = subprocess.run(
                    [
                        str(ffprobe),
                        "-v",
                        "error",
                        "-print_format",
                        "json",
                        "-show_format",
                        "-show_streams",
                        str(clip),
                    ],
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    stdin=subprocess.DEVNULL,
                    timeout=20,
                    env=env,
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                )
            if res.returncode == 0 and res.stdout.strip():
                data = json.loads(res.stdout)
                fmt = data.get("format") or {}
                streams = data.get("streams") or []
                vstream = next((s for s in streams if s.get("codec_type") == "video"), None)
                astream = next((s for s in streams if s.get("codec_type") == "audio"), None)
                dur = float(fmt.get("duration") or 0.0)
                if dur <= 0.0 and vstream is not None:
                    dur = float(vstream.get("duration") or 0.0)
                return ClipMediaInfo(
                    path=clip,
                    duration_s=max(0.0, dur),
                    has_video=vstream is not None,
                    video_codec=str((vstream or {}).get("codec_name") or "").lower(),
                    width=int((vstream or {}).get("width") or 0),
                    height=int((vstream or {}).get("height") or 0),
                    fps=_parse_ratio_fps(
                        str((vstream or {}).get("avg_frame_rate") or (vstream or {}).get("r_frame_rate") or "")
                    ),
                    has_audio=astream is not None,
                    audio_codec=str((astream or {}).get("codec_name") or "").lower(),
                    sample_rate=int((astream or {}).get("sample_rate") or 48000),
                )
        except Exception as exc:
            LOG.debug("ffprobe fallback to ffmpeg -i for %s: %s", clip, exc)

    # Fallback: parse `ffmpeg -hide_banner -i <clip>` stderr (works when only ffmpeg is bundled).
    with external_program_environment() as env:
        res = subprocess.run(
            [str(ffmpeg), "-hide_banner", "-i", str(clip)],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            stdin=subprocess.DEVNULL,
            timeout=20,
            env=env,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    text = (res.stderr or "") + "\n" + (res.stdout or "")
    dur = 0.0
    dm = _DURATION_RE.search(text)
    if dm:
        dur = int(dm.group(1)) * 3600.0 + int(dm.group(2)) * 60.0 + float(dm.group(3))
    vm = _VIDEO_STREAM_RE.search(text)
    am = _AUDIO_STREAM_RE.search(text)
    return ClipMediaInfo(
        path=clip,
        duration_s=max(0.0, dur),
        has_video=vm is not None,
        video_codec=(vm.group(1).lower() if vm else ""),
        width=(int(vm.group(2)) if vm and vm.group(2) else 0),
        height=(int(vm.group(3)) if vm and vm.group(3) else 0),
        fps=(float(vm.group(4)) if vm and vm.group(4) else 0.0),
        has_audio=am is not None,
        audio_codec=(am.group(1).lower() if am else ""),
        sample_rate=(int(am.group(2)) if am and am.group(2) else 48000),
    )


def _atomic_write_text(path: Path, text: str) -> Path:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    raw = text.encode("utf-8")
    tmp = target.with_name(f".{target.name}.{secrets.token_hex(8)}.tmp")
    try:
        with tmp.open("wb") as handle:
            handle.write(raw)
            handle.flush()
            os.fsync(handle.fileno())
        file_ops.replace_retrying(tmp, target)
    finally:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass
    return target


def compile_film_to_queue_specs(
    film: Film,
    *,
    output_path: str | Path,
    film_path: str | Path | None = None,
    clips_dir: str | Path | None = None,
    passes: Sequence[str] = ("color",),
    export_otio: bool = True,
    export_edl: bool = True,
    base_dir: str | Path | None = None,
    staged_custom_map: Any = None,
) -> list[QueueItemSpec]:
    """Preflight *film* and compile it into a render-queue DAG (N ``film_shot`` + 1 ``film_stitch``)."""
    eff_base = (
        Path(base_dir).resolve()
        if base_dir is not None
        else (Path(film_path).resolve().parent if film_path is not None else None)
    )
    report = preflight_film(film, base_dir=eff_base, staged_custom_map=staged_custom_map)
    if not report.ok:
        details = "\n".join(f"  - {msg}" for msg in report.error_messages())
        raise ValueError(f"Film '{film.name}' failed preflight:\n{details}")

    out_path = Path(output_path).resolve()
    ext = out_path.suffix.lstrip(".").lower() or "mp4"
    cdir = Path(clips_dir).resolve() if clips_dir is not None else (out_path.parent / f"{out_path.stem}_clips")
    norm_passes = tuple(str(p) for p in passes) or ("color",)
    film_p = Path(film_path).resolve() if film_path is not None else None

    enabled = film.enabled_shots()
    specs: list[QueueItemSpec] = []
    shot_item_ids: list[str] = []
    stitch_clips: list[dict[str, Any]] = []

    for idx, shot in enumerate(enabled, start=1):
        resolved_shot = resolve_film_asset_path(shot.shot_path, base_dir=eff_base, field_name="shot_path")
        resolved_demo = (
            resolve_film_asset_path(shot.demo_path, base_dir=eff_base, field_name="demo_path")
            if shot.demo_path
            else None
        )
        clip_name = f"{idx:03d}_{safe_stem(shot.shot_id, fallback='shot')}.{ext}"
        clip_out = cdir / clip_name
        item_id = f"film-shot-{idx:03d}-{safe_stem(shot.shot_id, fallback='shot')}"
        shot_item_ids.append(item_id)

        eff_dur = effective_duration_s(shot, resolved_duration_s=report.resolved_durations.get(shot.shot_id))
        specs.append(
            QueueItemSpec(
                item_id=item_id,
                shot_path=resolved_shot,
                output_path=clip_out,
                shot_name=shot.label or shot.shot_id,
                kind="film_shot",
                mode=shot.mode,
                film_path=film_p,
                demo_path=resolved_demo,
                codec=film.codec,
                fps=int(film.fps),
                resolution=film.resolution,
                passes=norm_passes,
                trim_in_s=shot.trim_in_s if (shot.trim_in_s > 0.0 or shot.trim_out_s is not None) else None,
                trim_out_s=shot.trim_out_s,
                overrides={
                    "film_shot_id": shot.shot_id,
                    "stage_map": shot.stage_map or "",
                    "transition_in": shot.transition_in,
                    "transition_duration_s": shot.transition_duration_s,
                    "audio_gain": shot.audio_gain,
                },
                enabled=True,
            )
        )
        stitch_clips.append(
            {
                "shot_id": shot.shot_id,
                "label": shot.label or shot.shot_id,
                "path": str(clip_out),
                "transition_in": shot.transition_in if idx > 1 else "cut",
                "transition_duration_s": shot.transition_duration_s if (idx > 1 and shot.transition_in != "cut") else 0.0,
                "audio_gain": shot.audio_gain,
                "duration_s": eff_dur,
            }
        )

    stitch_id = f"film-stitch-{safe_stem(film.name, fallback='film')}"
    if stitch_id in shot_item_ids:
        stitch_id = f"{stitch_id}-final"
    specs.append(
        QueueItemSpec(
            item_id=stitch_id,
            shot_path=None,
            output_path=out_path,
            shot_name=f"Stitch: {film.name}",
            kind="film_stitch",
            mode=enabled[-1].mode,
            film_path=film_p,
            codec=film.codec,
            fps=int(film.fps),
            resolution=film.resolution,
            passes=("color",),
            depends_on=tuple(shot_item_ids),
            overrides={
                "film_stitch": {
                    "clips": stitch_clips,
                    "fps": int(film.fps),
                    "codec": film.codec,
                    "resolution": film.resolution,
                    "export_otio": bool(export_otio),
                    "export_edl": bool(export_edl),
                    "film_dict": film.to_dict(),
                }
            },
            enabled=True,
        )
    )
    return specs


def _normalize_stitch_clips(
    clips: Sequence[str | Path | Mapping[str, Any] | StitchClip],
    *,
    film: Film | None = None,
    transitions: Sequence[tuple[str, float]] | None = None,
    audio_gains: Sequence[float] | None = None,
) -> list[StitchClip]:
    enabled_shots = film.enabled_shots() if film is not None else []
    out: list[StitchClip] = []
    for idx, entry in enumerate(clips):
        shot = enabled_shots[idx] if idx < len(enabled_shots) else None
        default_trans = shot.transition_in if (shot is not None and idx > 0) else "cut"
        default_tdur = (
            shot.transition_duration_s
            if (shot is not None and idx > 0 and shot.transition_in != "cut")
            else 0.0
        )
        default_gain = shot.audio_gain if shot is not None else 1.0
        if transitions is not None and idx < len(transitions):
            default_trans, default_tdur = transitions[idx]
        if audio_gains is not None and idx < len(audio_gains):
            default_gain = float(audio_gains[idx])

        if isinstance(entry, StitchClip):
            out.append(entry)
        elif isinstance(entry, Mapping):
            tname = str(entry.get("transition_in", default_trans) or "cut").lower()
            tdur = float(entry.get("transition_duration_s", default_tdur) or 0.0)
            if idx == 0 or tname == "cut":
                tname = "cut"
                tdur = 0.0
            out.append(
                StitchClip(
                    path=Path(entry["path"]),
                    transition_in=tname,
                    transition_duration_s=tdur,
                    audio_gain=float(entry.get("audio_gain", default_gain)),
                    duration_s=float(entry["duration_s"]) if entry.get("duration_s") is not None else None,
                    shot_id=str(entry.get("shot_id", shot.shot_id if shot else f"clip-{idx + 1:03d}")),
                    label=str(entry.get("label", shot.label if shot else Path(entry["path"]).stem)),
                )
            )
        else:
            p = Path(entry)
            tname = default_trans if idx > 0 else "cut"
            tdur = default_tdur if (idx > 0 and tname != "cut") else 0.0
            out.append(
                StitchClip(
                    path=p,
                    transition_in=tname,
                    transition_duration_s=tdur,
                    audio_gain=default_gain,
                    duration_s=(effective_duration_s(shot) if shot is not None else None),
                    shot_id=(shot.shot_id if shot is not None else f"clip-{idx + 1:03d}"),
                    label=(shot.label if shot is not None else p.stem),
                )
            )
    return out


def _can_stream_copy(
    clips: Sequence[StitchClip],
    probes: Sequence[ClipMediaInfo],
    *,
    fps: int | None = None,
    resolution: str = "",
) -> bool:
    if not clips or len(clips) != len(probes):
        return False
    for idx, clip in enumerate(clips):
        if idx > 0 and clip.transition_in != "cut":
            return False
        if abs(clip.audio_gain - 1.0) > 1e-3:
            return False
    first = probes[0]
    if not first.has_video or not first.video_codec:
        return False
    req_wh = _parse_resolution_tuple(resolution)
    if req_wh is not None and (first.width, first.height) != req_wh:
        return False
    if fps is not None and fps > 0 and first.fps > 0 and abs(first.fps - float(fps)) > 0.25:
        return False
    for info in probes[1:]:
        if not info.has_video:
            return False
        if info.video_codec != first.video_codec:
            return False
        if (info.width, info.height) != (first.width, first.height):
            return False
        if first.fps > 0 and info.fps > 0 and abs(info.fps - first.fps) > 0.25:
            return False
        if info.has_audio != first.has_audio:
            return False
        if first.has_audio and info.audio_codec != first.audio_codec:
            return False
    return True


def _resolve_video_encoders(codec: str, ffmpeg: Path) -> list[str]:
    available = video_export.ffmpeg_encoder_names(ffmpeg)
    requested = str(codec or "auto").strip().lower()
    candidates: list[str] = []
    if requested == "auto":
        auto_codec, _label = encoder_select.auto_encoder(ffmpeg=ffmpeg)
        candidates.extend([auto_codec, "libx264", "h264_mf", "libopenh264", "mpeg4"])
    elif requested == "lossless":
        candidates.extend(["ffv1", "libx264"])
    elif requested == "builtin":
        candidates.extend(["h264_mf", "libx264", "mpeg4"])
    else:
        candidates.extend([requested, "libx264", "h264_mf", "mpeg4"])

    dedup: list[str] = []
    for name in candidates:
        if not name or name in dedup:
            continue
        if available is not None and name not in available:
            continue
        dedup.append(name)
    return dedup or ["libx264"]


def _escape_concat_path(path: Path) -> str:
    return path.resolve().as_posix().replace("'", r"'\''")


def _parse_resolution_tuple(resolution: str) -> tuple[int, int] | None:
    if not resolution or "x" not in resolution.lower():
        return None
    w_s, h_s = resolution.lower().split("x", 1)
    try:
        w, h = int(w_s), int(h_s)
        return (w, h) if w > 0 and h > 0 else None
    except ValueError:
        return None


def build_xfade_filtergraph(
    clips: Sequence[StitchClip],
    probes: Sequence[ClipMediaInfo],
    *,
    fps: int = 60,
    resolution: str = "",
) -> tuple[str, bool, float]:
    """Build normalized FFmpeg filter_complex graph for video xfade + audio acrossfade/anullsrc.

    Returns ``(filter_complex, include_audio, estimated_total_duration_s)``.
    """
    if not clips:
        raise ValueError("Cannot build filtergraph with zero clips.")
    target_wh = _parse_resolution_tuple(resolution)
    if target_wh is None:
        w = max((p.width for p in probes if p.width > 0), default=1280)
        h = max((p.height for p in probes if p.height > 0), default=720)
        target_wh = (w, h)
    # Keep even dimensions for yuv420p compatibility.
    target_w = max(2, target_wh[0] - (target_wh[0] % 2))
    target_h = max(2, target_wh[1] - (target_wh[1] % 2))

    durations: list[float] = []
    for clip, info in zip(clips, probes):
        d = info.duration_s if info.duration_s > 0.0 else (clip.duration_s or 1.0)
        durations.append(max(0.05, float(d)))

    any_audio = any(p.has_audio for p in probes)
    parts: list[str] = []

    for idx, (clip, info, dur) in enumerate(zip(clips, probes, durations)):
        parts.append(
            f"[{idx}:v]scale={target_w}:{target_h}:force_original_aspect_ratio=decrease,"
            f"pad={target_w}:{target_h}:(ow-iw)/2:(oh-ih)/2,setsar=1,format=yuv420p,"
            f"setpts=PTS-STARTPTS,fps={fps}[v{idx}]"
        )
        if any_audio:
            if info.has_audio:
                gain = max(0.0, min(2.0, float(clip.audio_gain)))
                parts.append(
                    f"[{idx}:a]aformat=sample_fmts=fltp:sample_rates=48000:channel_layouts=stereo,"
                    f"volume={gain:.4f},apad=whole_dur={dur:.6f},atrim=0:{dur:.6f},asetpts=PTS-STARTPTS[a{idx}]"
                )
            else:
                # Synthesize matching silent stereo track so mixed silent/audio films never fail.
                parts.append(
                    f"anullsrc=channel_layout=stereo:sample_rate=48000,"
                    f"atrim=0:{dur:.6f},asetpts=PTS-STARTPTS[a{idx}]"
                )

    cur_v = "v0"
    cur_a = "a0"
    acc_dur = durations[0]

    for idx in range(1, len(clips)):
        clip = clips[idx]
        next_dur = durations[idx]
        trans = clip.transition_in.lower() if clip.transition_in else "cut"
        tdur = float(clip.transition_duration_s) if trans != "cut" else 0.0
        next_v = f"vx{idx}"
        next_a = f"ax{idx}"

        if trans == "cut" or tdur <= 0.0 or trans not in XFADE_TRANSITION_MAP:
            parts.append(
                f"[{cur_v}][v{idx}]concat=n=2:v=1:a=0,setpts=PTS-STARTPTS,fps={fps}[{next_v}]"
            )
            if any_audio:
                parts.append(f"[{cur_a}][a{idx}]concat=n=2:v=0:a=1[{next_a}]")
            acc_dur += next_dur
        else:
            safe_tdur = min(tdur, min(acc_dur, next_dur) * 0.49)
            offset = max(0.0, acc_dur - safe_tdur)
            xfade_name = XFADE_TRANSITION_MAP[trans]
            parts.append(
                f"[{cur_v}][v{idx}]xfade=transition={xfade_name}:"
                f"duration={safe_tdur:.6f}:offset={offset:.6f},fps={fps}[{next_v}]"
            )
            if any_audio:
                parts.append(f"[{cur_a}][a{idx}]acrossfade=d={safe_tdur:.6f}:c1=tri:c2=tri[{next_a}]")
            acc_dur = offset + next_dur

        cur_v = next_v
        cur_a = next_a

    # Alias final labels cleanly to [vout] / [aout]
    parts.append(f"[{cur_v}]null[vout]")
    if any_audio:
        parts.append(f"[{cur_a}]anull[aout]")

    return ";".join(parts), any_audio, acc_dur


def _synth_film_from_clips(clips: Sequence[StitchClip], probes: Sequence[ClipMediaInfo], *, fps: int, codec: str) -> Film:
    shots: list[FilmShot] = []
    for idx, (clip, info) in enumerate(zip(clips, probes)):
        dur = max(0.05, info.duration_s if info.duration_s > 0.0 else (clip.duration_s or 1.0))
        shots.append(
            FilmShot(
                shot_id=clip.shot_id or f"shot-{idx + 1:03d}",
                shot_path=str(clip.path),
                label=clip.label or clip.path.stem,
                mode="replay",
                duration_s=dur,
                transition_in=clip.transition_in if idx > 0 else "cut",
                transition_duration_s=clip.transition_duration_s if (idx > 0 and clip.transition_in != "cut") else 0.0,
                audio_gain=clip.audio_gain,
                enabled=True,
            )
        )
    return Film(name="Stitched Film", fps=fps, codec=codec, shots=shots)


def stitch_film_outputs(
    clips: Sequence[str | Path | Mapping[str, Any] | StitchClip],
    output_path: str | Path,
    *,
    fps: int = 60,
    codec: str = "auto",
    resolution: str = "",
    ffmpeg_path: str | Path | None = None,
    export_otio: bool = True,
    export_edl: bool = True,
    film: Film | None = None,
    transitions: Sequence[tuple[str, float]] | None = None,
    audio_gains: Sequence[float] | None = None,
    on_progress: Callable[[float], None] | None = None,
    cancel_event: threading.Event | None = None,
) -> dict[str, Any]:
    """Stitch shot clips into a single output video atomically via ``<stem>.partial<suffix>``."""
    out_path = Path(output_path).resolve()
    partial_path = partial_video_path(out_path)
    clip_entries = _normalize_stitch_clips(clips, film=film, transitions=transitions, audio_gains=audio_gains)
    if not clip_entries:
        raise ValueError("Cannot stitch film with zero clips.")

    if cancel_event is not None and cancel_event.is_set():
        remove_partial(partial_path)
        return {"state": "cancelled", "output_path": str(out_path)}

    ffmpeg = resolve_stitch_ffmpeg(ffmpeg_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    remove_partial(partial_path)

    if on_progress is not None:
        on_progress(0.05)

    probes = [probe_clip_media(c.path, ffmpeg_path=ffmpeg) for c in clip_entries]
    total_dur_est = sum(max(0.1, p.duration_s or c.duration_s or 1.0) for c, p in zip(clip_entries, probes))
    timeout_s = scaled_timeout(120.0, 6.0, total_dur_est)
    is_mp4_like = out_path.suffix.lower() in (".mp4", ".mov", ".m4v")
    stitch_mode = ""

    if cancel_event is not None and cancel_event.is_set():
        remove_partial(partial_path)
        return {"state": "cancelled", "output_path": str(out_path)}

    try:
        # 1. All-cuts fast path: lossless concat demuxer stream copy (-c copy).
        if _can_stream_copy(clip_entries, probes, fps=fps, resolution=resolution):
            if on_progress is not None:
                on_progress(0.25)
            list_fd, list_name = tempfile.mkstemp(prefix=".dolly-concat-", suffix=".txt", dir=out_path.parent)
            list_path = Path(list_name)
            try:
                with os.fdopen(list_fd, "w", encoding="utf-8", newline="\n") as handle:
                    for clip in clip_entries:
                        handle.write(f"file '{_escape_concat_path(clip.path)}'\n")
                cmd = [
                    str(ffmpeg),
                    "-hide_banner",
                    "-loglevel",
                    "error",
                    "-y",
                    "-f",
                    "concat",
                    "-safe",
                    "0",
                    "-i",
                    str(list_path),
                    "-c",
                    "copy",
                ]
                if is_mp4_like:
                    cmd += ["-movflags", "+faststart"]
                cmd.append(str(partial_path))
                with external_program_environment() as env:
                    res = run_ffmpeg(
                        cmd,
                        timeout=timeout_s,
                        env=env,
                        partial=partial_path,
                        timeout_message="FFmpeg timed out during lossless film concat.",
                    )
                if res.returncode == 0 and partial_path.is_file() and partial_path.stat().st_size > 0:
                    stitch_mode = "concat_copy"
                else:
                    LOG.warning("Lossless concat copy failed (%s); falling back to re-encode.", last_line(res))
                    remove_partial(partial_path)
            finally:
                try:
                    list_path.unlink(missing_ok=True)
                except OSError:
                    pass

        # 2. Transitions / normalized re-encode path (xfade + acrossfade + anullsrc synthesis).
        if not stitch_mode:
            if cancel_event is not None and cancel_event.is_set():
                remove_partial(partial_path)
                return {"state": "cancelled", "output_path": str(out_path)}
            if on_progress is not None:
                on_progress(0.35)
            filter_complex, has_audio, _est = build_xfade_filtergraph(
                clip_entries,
                probes,
                fps=int(fps),
                resolution=resolution or (film.resolution if film is not None else ""),
            )
            encoders = _resolve_video_encoders(codec, ffmpeg)
            last_err = "unknown error"
            for enc in encoders:
                remove_partial(partial_path)
                cmd = [str(ffmpeg), "-hide_banner", "-loglevel", "error", "-y"]
                for clip in clip_entries:
                    cmd += ["-i", str(clip.path)]
                cmd += ["-filter_complex", filter_complex, "-map", "[vout]"]
                if has_audio:
                    cmd += ["-map", "[aout]"]
                cmd += ["-c:v", enc]
                if enc in ("libx264", "libx265"):
                    cmd += ["-preset", "medium", "-crf", "18", "-pix_fmt", "yuv420p"]
                elif enc != "ffv1":
                    cmd += ["-pix_fmt", "yuv420p"]
                if has_audio:
                    cmd += ["-c:a", "aac", "-b:a", "192k"]
                else:
                    cmd += ["-an"]
                if is_mp4_like:
                    cmd += ["-movflags", "+faststart"]
                cmd.append(str(partial_path))

                with external_program_environment() as env:
                    res = run_ffmpeg(
                        cmd,
                        timeout=timeout_s,
                        env=env,
                        partial=partial_path,
                        timeout_message="FFmpeg timed out during film xfade stitch.",
                    )
                if res.returncode == 0 and partial_path.is_file() and partial_path.stat().st_size > 0:
                    stitch_mode = "xfade_reencode"
                    break
                last_err = last_line(res)
                LOG.warning("Film stitch encoder %s failed (%s); trying next fallback.", enc, last_err)
                remove_partial(partial_path)

            if not stitch_mode:
                raise RuntimeError(f"FFmpeg film stitch failed: {last_err}")

        if cancel_event is not None and cancel_event.is_set():
            remove_partial(partial_path)
            return {"state": "cancelled", "output_path": str(out_path)}

        file_ops.replace_retrying(partial_path, out_path)
        if on_progress is not None:
            on_progress(0.9)

        effective_film = film if film is not None else _synth_film_from_clips(
            clip_entries, probes, fps=int(fps), codec=codec
        )
        clip_paths = [c.path for c in clip_entries]
        otio_written: Path | None = None
        edl_written: Path | None = None
        if export_otio:
            otio_written = export_otio_timeline(
                effective_film, clip_paths, out_path.with_suffix(".otio"), fps=int(fps)
            )
        if export_edl:
            edl_written = export_edl_timeline(
                effective_film, clip_paths, out_path.with_suffix(".edl"), fps=int(fps)
            )

        if on_progress is not None:
            on_progress(1.0)
        return {
            "state": "completed",
            "output_path": str(out_path),
            "stitch_mode": stitch_mode,
            "clip_count": len(clip_entries),
            "otio_path": str(otio_written) if otio_written else None,
            "edl_path": str(edl_written) if edl_written else None,
        }
    except BaseException:
        remove_partial(partial_path)
        raise


def _rational_time(frames: float, fps: int) -> dict[str, Any]:
    return {
        "OTIO_SCHEMA": "RationalTime.1",
        "rate": float(fps),
        "value": float(round(frames)),
    }


def _time_range(start_frames: float, duration_frames: float, fps: int) -> dict[str, Any]:
    return {
        "OTIO_SCHEMA": "TimeRange.1",
        "start_time": _rational_time(start_frames, fps),
        "duration": _rational_time(duration_frames, fps),
    }


def export_otio(
    film: Film,
    clip_paths: Sequence[str | Path],
    dest_path: str | Path,
    *,
    fps: int | None = None,
    clips_are_trimmed: bool = True,
) -> Path:
    """Export an OpenTimelineIO (``.otio``) v1 JSON timeline with zero external dependencies."""
    rate = int(fps if fps is not None else film.fps)
    enabled = film.enabled_shots()
    if len(clip_paths) < len(enabled):
        raise ValueError(
            f"export_otio requires at least {len(enabled)} clip_paths (got {len(clip_paths)})."
        )

    video_children: list[dict[str, Any]] = []
    audio_children: list[dict[str, Any]] = []

    for idx, shot in enumerate(enabled):
        clip_p = Path(clip_paths[idx])
        try:
            target_url = clip_p.resolve().as_uri()
        except ValueError:
            target_url = clip_p.as_posix()

        if idx > 0 and shot.transition_in != "cut" and shot.transition_duration_s > 0.0:
            total_t_frames = max(1, int(round(shot.transition_duration_s * rate)))
            in_off = total_t_frames // 2
            out_off = total_t_frames - in_off
            t_type = "SMPTE_Dissolve" if shot.transition_in in ("dissolve", "fade") else "Custom_Transition"
            transition_obj = {
                "OTIO_SCHEMA": "Transition.1",
                "name": shot.transition_in,
                "transition_type": t_type,
                "in_offset": _rational_time(in_off, rate),
                "out_offset": _rational_time(out_off, rate),
                "metadata": {
                    "dolly": {
                        "transition_in": shot.transition_in,
                        "duration_s": shot.transition_duration_s,
                    }
                },
            }
            video_children.append(transition_obj)
            audio_children.append(dict(transition_obj))

        eff_dur = effective_duration_s(shot)
        src_start_frames = 0 if clips_are_trimmed else int(round(shot.trim_in_s * rate))
        src_dur_frames = max(1, int(round(eff_dur * rate)))
        avail_frames = (
            src_dur_frames
            if clips_are_trimmed
            else max(src_start_frames + src_dur_frames, int(round(shot.duration_s * rate)))
        )
        provenance = {
            "dolly": {
                "shot_id": shot.shot_id,
                "shot_path": shot.shot_path,
                "mode": shot.mode,
                "demo_path": shot.demo_path,
                "stage_map": shot.stage_map,
                "trim_in_s": shot.trim_in_s,
                "trim_out_s": shot.trim_out_s,
                "audio_gain": shot.audio_gain,
            }
        }
        clip_obj = {
            "OTIO_SCHEMA": "Clip.2",
            "name": shot.label or shot.shot_id,
            "source_range": _time_range(src_start_frames, src_dur_frames, rate),
            "media_reference": {
                "OTIO_SCHEMA": "ExternalReference.1",
                "target_url": target_url,
                "available_range": _time_range(0, avail_frames, rate),
                "metadata": {},
            },
            "effects": [],
            "markers": [],
            "metadata": provenance,
        }
        video_children.append(clip_obj)
        audio_children.append(dict(clip_obj))

    timeline = {
        "OTIO_SCHEMA": "Timeline.1",
        "name": film.name,
        "global_start_time": _rational_time(0, rate),
        "metadata": {
            "dolly": {
                "format": film.format,
                "version": film.version,
                "fps": rate,
                "codec": film.codec,
                "resolution": film.resolution,
                "total_duration_s": film.total_duration_s(),
            }
        },
        "tracks": {
            "OTIO_SCHEMA": "Stack.1",
            "name": "tracks",
            "children": [
                {
                    "OTIO_SCHEMA": "Track.1",
                    "name": "Video 1",
                    "kind": "Video",
                    "children": video_children,
                    "effects": [],
                    "markers": [],
                    "metadata": {},
                },
                {
                    "OTIO_SCHEMA": "Track.1",
                    "name": "Audio 1",
                    "kind": "Audio",
                    "children": audio_children,
                    "effects": [],
                    "markers": [],
                    "metadata": {},
                },
            ],
            "effects": [],
            "markers": [],
            "metadata": {},
        },
    }
    return _atomic_write_text(Path(dest_path), json.dumps(timeline, indent=2, ensure_ascii=False) + "\n")


# Internal alias so stitch_film_outputs does not shadow its own boolean parameter `export_otio`.
export_otio_timeline = export_otio


def seconds_to_timecode(seconds: float, fps: int) -> str:
    """Convert *seconds* to frame-accurate non-drop-frame SMPTE timecode ``HH:MM:SS:FF``."""
    rate = max(1, int(fps))
    total_frames = max(0, int(round(max(0.0, float(seconds)) * rate)))
    ff = total_frames % rate
    total_secs = total_frames // rate
    ss = total_secs % 60
    mm = (total_secs // 60) % 60
    hh = total_secs // 3600
    return f"{hh:02d}:{mm:02d}:{ss:02d}:{ff:02d}"


def _edl_reel_name(shot_id: str, idx: int) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9]", "", shot_id or "").upper()
    return (cleaned[:8] or f"AX{idx:03d}")


def export_edl(
    film: Film,
    clip_paths: Sequence[str | Path],
    dest_path: str | Path,
    *,
    fps: int | None = None,
    clips_are_trimmed: bool = True,
) -> Path:
    """Export a CMX 3600 (``.edl``) non-drop-frame edit decision list."""
    rate = int(fps if fps is not None else film.fps)
    enabled = film.enabled_shots()
    if len(clip_paths) < len(enabled):
        raise ValueError(
            f"export_edl requires at least {len(enabled)} clip_paths (got {len(clip_paths)})."
        )

    cuts = film.cut_points()
    lines: list[str] = [
        f"TITLE: {film.name}",
        "FCM: NON-DROP FRAME",
        "",
    ]

    for idx, (shot, cp) in enumerate(zip(enabled, cuts), start=1):
        clip_name = Path(clip_paths[idx - 1]).name
        reel = _edl_reel_name(shot.shot_id, idx)
        track = "V" if shot.audio_gain <= 0.0 else "AA/V"
        eff_dur = effective_duration_s(shot)
        src_start_s = 0.0 if clips_are_trimmed else shot.trim_in_s
        src_in = seconds_to_timecode(src_start_s, rate)
        src_out = seconds_to_timecode(src_start_s + eff_dur, rate)
        rec_in = seconds_to_timecode(cp.timeline_start_s, rate)
        rec_out = seconds_to_timecode(cp.timeline_end_s, rate)

        if idx > 1 and cp.transition_in != "cut" and cp.transition_duration_s > 0.0:
            dur_frames = max(1, int(round(cp.transition_duration_s * rate)))
            edit_col = f"D    {dur_frames:03d}"
            lines.append(f"{idx:03d}  {reel:<8s} {track:<5s} {edit_col} {src_in} {src_out} {rec_in} {rec_out}")
            lines.append(f"* FROM CLIP NAME: {clip_name}")
            lines.append(f"* DOLLY TRANSITION: {cp.transition_in} ({cp.transition_duration_s:.3f}s)")
        else:
            lines.append(f"{idx:03d}  {reel:<8s} {track:<5s} C        {src_in} {src_out} {rec_in} {rec_out}")
            lines.append(f"* FROM CLIP NAME: {clip_name}")
        lines.append("")

    return _atomic_write_text(Path(dest_path), "\n".join(lines))


export_edl_timeline = export_edl


__all__ = (
    "ClipMediaInfo",
    "StitchClip",
    "XFADE_TRANSITION_MAP",
    "build_xfade_filtergraph",
    "compile_film_to_queue_specs",
    "export_edl",
    "export_otio",
    "probe_clip_media",
    "resolve_stitch_ffmpeg",
    "seconds_to_timecode",
    "stitch_film_outputs",
)
