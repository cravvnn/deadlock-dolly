"""Portable ``.dlypack`` shot bundler: deterministic, hash-verified ZIP packages.

A ``.dlypack`` bundles a Dolly shot/scene (``shot.json``) together with its
user-owned external assets — custom ``.cube`` Post-FX LUTs, timeline audio,
custom skybox panoramas, saved user poses, and optional scene prefabs — while
strictly excluding Valve/Deadlock game assets (``.vpk``, ``.vmdl_c``, ``.dem``,
etc.) and never leaking local user paths.

Archive layout (all paths forward-slash POSIX, sorted deterministically, fixed
ZIP timestamps so identical inputs yield byte-identical archives)::

    SHA256SUMS                    canonical "<sha256>  <path>\n" for every member
    assets/audio/<name>           timeline audio track (if referenced)
    assets/luts/<name>.cube       custom 3D Post-FX LUT (if referenced)
    assets/poses/poses.json       optional user pose library snapshot
    assets/prefabs/<name>.json    optional scene prefabs
    assets/sky/<name>             custom skybox panorama (if referenced)
    manifest.json                 bundle metadata, match_id/tick span, asset map
    shot.json                     Project JSON with portable relative asset paths

Every pack write is atomic (temp file + fsync + replace); every unpack verifies
member allowlists, symlink/zip-slip/encryption/size/ratio bounds, and full
``SHA256SUMS`` integrity before touching the destination directory.
"""
from __future__ import annotations

import copy
from dataclasses import dataclass, field
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import tempfile
from typing import Any, Mapping, Sequence
import zipfile

from . import __version__ as DOLLY_VERSION
from . import audio_lipsync, pose_library, post_fx, skybox
from .file_ops import _atomic_write, _plain_path, replace_retrying
from .path import MAX_PROJECT_BYTES, Project

PACK_EXTENSION = ".dlypack"
MANIFEST_FORMAT = "deadlock-dolly-shot-pack"
MANIFEST_VERSION = 1
DETERMINISTIC_ZIP_TIME = (2020, 1, 1, 0, 0, 0)

MAX_MEMBERS = 128
MAX_MEMBER_BYTES = 64 * 1024 * 1024        # 64 MiB per member
MAX_TOTAL_BYTES = 128 * 1024 * 1024        # 128 MiB uncompressed total
MAX_ARCHIVE_BYTES = 128 * 1024 * 1024      # 128 MiB compressed archive file
MAX_MANIFEST_BYTES = 2 * 1024 * 1024
MAX_SHA256SUMS_BYTES = 256 * 1024
MAX_PREFAB_BYTES = 4 * 1024 * 1024
_READ_CHUNK_BYTES = 256 * 1024

ASSET_KINDS = ("audio", "luts", "poses", "prefabs", "sky")
ALLOWED_ASSET_SUFFIXES: dict[str, tuple[str, ...]] = {
    "audio": audio_lipsync.SUPPORTED_SUFFIXES,
    "luts": (".cube",),
    "poses": (".json",),
    "prefabs": (".json",),
    "sky": skybox.CUSTOM_SUFFIXES,
}

# Valve / Source 2 / executable formats that must NEVER enter a portable pack.
FORBIDDEN_SUFFIXES = frozenset({
    ".vpk", ".vmdl", ".vmdl_c", ".vtex", ".vtex_c", ".vpcf", ".vpcf_c",
    ".vsnd", ".vsnd_c", ".vmat", ".vmat_c", ".vnmclip", ".vnmclip_c",
    ".vmap", ".vmap_c", ".vdata", ".vdata_c", ".vwrld", ".vwrld_c",
    ".vmesh", ".vmesh_c", ".vsndevts", ".vsndevts_c", ".vrman", ".vrman_c",
    ".dlysky", ".dem", ".bz2", ".exe", ".dll", ".bat", ".cmd", ".ps1", ".py",
})

_RESERVED_STEMS = frozenset({
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{i}" for i in range(1, 10)),
    *(f"LPT{i}" for i in range(1, 10)),
})
_BAD_FILENAME_CHARS = set('/\\:*?"<>|')
_MATCH_ID_RE = re.compile(r"(?:^|[^0-9])([0-9]{6,12})(?:[^0-9]|$)")
_SHA256_LINE_RE = re.compile(r"^([0-9a-f]{64})  ([^\r\n]+)$")
_GAME_DIR_MARKERS = frozenset({"citadel", "core", "steamapps"})


class ShotBundleError(ValueError):
    """Raised when packing, inspecting, or unpacking a ``.dlypack`` fails."""


@dataclass(frozen=True)
class PackResult:
    path: Path
    manifest: dict[str, Any]
    member_count: int
    total_bytes: int
    sha256: str
    warnings: tuple[str, ...] = ()


@dataclass(frozen=True)
class InspectResult:
    path: Path
    manifest: dict[str, Any]
    members: tuple[str, ...]
    checksums: dict[str, str]
    total_bytes: int


@dataclass(frozen=True)
class UnpackResult:
    project: Project
    manifest: dict[str, Any]
    shot_path: Path
    extracted_dir: Path
    assets: dict[str, Path] = field(default_factory=dict)
    imported_lut: str = ""
    imported_poses: int = 0
    prefabs: tuple[Path, ...] = ()
    warnings: tuple[str, ...] = ()


# --------------------------------------------------------------------------- guards


def _reject_json_constant(value: str) -> None:
    raise ShotBundleError(f"Non-finite JSON number is not permitted: {value}")


def _unique_json_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in pairs:
        if key in out:
            raise ShotBundleError(f"Duplicate JSON key: {key}")
        out[key] = value
    return out


def _loads_strict(raw: bytes, label: str) -> Any:
    try:
        return json.loads(
            raw.decode("utf-8"),
            parse_constant=_reject_json_constant,
            object_pairs_hook=_unique_json_pairs,
        )
    except (UnicodeDecodeError, json.JSONDecodeError, RecursionError) as exc:
        raise ShotBundleError(f"Invalid {label}: {exc}") from exc


def _dumps_canonical(obj: Any) -> bytes:
    return (json.dumps(obj, indent=2, sort_keys=True, ensure_ascii=False,
                       allow_nan=False) + "\n").encode("utf-8")


def _safe_filename(raw_name: str, fallback_stem: str, suffix: str) -> str:
    """Sanitize a filename into a flat, portable, Windows-safe asset name."""
    name = Path(str(raw_name)).name
    low_suffix = suffix.casefold()
    stem = name[:-len(low_suffix)] if name.casefold().endswith(low_suffix) else Path(name).stem
    stem = "".join(
        "_" if (ord(ch) < 0x20 or ord(ch) == 0x7F or ch in _BAD_FILENAME_CHARS) else ch
        for ch in stem
    )
    stem = stem.replace("..", "_").strip(" .") or fallback_stem
    if stem.split(".", 1)[0].upper() in _RESERVED_STEMS:
        stem = f"{fallback_stem}_{stem}"
    max_stem = max(8, 80 - len(low_suffix))
    stem = stem[:max_stem].rstrip(" .") or fallback_stem
    return stem + low_suffix


def _unique_asset_name(used: set[str], kind: str, preferred: str) -> str:
    member = f"assets/{kind}/{preferred}"
    if member.casefold() not in used:
        used.add(member.casefold())
        return member
    suffix = Path(preferred).suffix
    stem = preferred[:-len(suffix)] if suffix else preferred
    for index in range(2, 1000):
        candidate = f"assets/{kind}/{stem}-{index}{suffix}"
        if candidate.casefold() not in used:
            used.add(candidate.casefold())
            return candidate
    raise ShotBundleError(f"Too many bundled {kind} assets with name {preferred!r}")


def _is_game_asset_path(path: Path) -> bool:
    """Reject Valve/Deadlock install assets and compiled Source 2 files."""
    suffix = path.suffix.casefold()
    if suffix in FORBIDDEN_SUFFIXES:
        return True
    parts = [part.casefold() for part in path.parts]
    for index, part in enumerate(parts):
        if part == "deadlock" and index + 1 < len(parts) and parts[index + 1] == "game":
            return True
        if part == "game" and index + 1 < len(parts) and parts[index + 1] in ("citadel", "core"):
            return True
        if part.endswith(".vpk") or part == "pak01_dir.vpk":
            return True
    return False


def validate_member_name(name: str) -> PurePosixPath:
    """Validate one archive member path against strict zip-slip & allowlist rules."""
    if not isinstance(name, str) or not name:
        raise ShotBundleError("Archive contains an empty member name")
    if "\x00" in name or "\\" in name or name.startswith("/") or name.endswith("/"):
        raise ShotBundleError(f"Unsafe archive member path: {name!r}")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in name):
        raise ShotBundleError(f"Control character in archive member path: {name!r}")
    if len(name.encode("utf-8")) > 240:
        raise ShotBundleError(f"Archive member path is too long: {name!r}")
    parts = name.split("/")
    if any(not seg or seg in (".", "..") for seg in parts):
        raise ShotBundleError(f"Path traversal in archive member: {name!r}")
    if ":" in parts[0]:
        raise ShotBundleError(f"Drive-prefixed archive member: {name!r}")
    for seg in parts:
        if seg.endswith((" ", ".")) or any(ch in _BAD_FILENAME_CHARS for ch in seg):
            raise ShotBundleError(f"Illegal path segment in archive member: {name!r}")
        if seg.split(".", 1)[0].upper() in _RESERVED_STEMS:
            raise ShotBundleError(f"Reserved Windows name in archive member: {name!r}")

    if name in ("manifest.json", "shot.json", "SHA256SUMS"):
        return PurePosixPath(name)

    if len(parts) != 3 or parts[0] != "assets":
        raise ShotBundleError(f"Member outside allowlisted bundle layout: {name!r}")
    kind, filename = parts[1], parts[2]
    if kind not in ALLOWED_ASSET_SUFFIXES:
        raise ShotBundleError(f"Disallowed asset category in bundle: {name!r}")
    suffix = PurePosixPath(filename).suffix.casefold()
    if suffix in FORBIDDEN_SUFFIXES or suffix not in ALLOWED_ASSET_SUFFIXES[kind]:
        raise ShotBundleError(f"Disallowed file type in bundle: {name!r}")
    if kind == "poses" and filename != "poses.json":
        raise ShotBundleError(f"Unexpected poses member: {name!r}")
    if kind == "luts" and not post_fx.valid_lut_basename(filename):
        raise ShotBundleError(f"Invalid LUT filename in bundle: {name!r}")
    return PurePosixPath(name)


def _read_plain_file(path: Path, max_bytes: int, label: str) -> bytes:
    try:
        if not path.exists() or not _plain_path(path) or not path.is_file():
            raise ShotBundleError(f"{label} does not exist or is not a plain file: {path.name}")
        size = path.stat().st_size
        if size > max_bytes:
            raise ShotBundleError(f"{label} exceeds the {max_bytes // (1024 * 1024)} MiB limit")
        with path.open("rb") as handle:
            data = handle.read(max_bytes + 1)
    except OSError as exc:
        raise ShotBundleError(f"Could not read {label}: {exc}") from exc
    if len(data) > max_bytes:
        raise ShotBundleError(f"{label} exceeds the {max_bytes // (1024 * 1024)} MiB limit")
    return data


def _read_zip_member_bounded(zf: zipfile.ZipFile, info: zipfile.ZipInfo,
                             max_bytes: int, remaining_total: int) -> bytes:
    """Stream-read a ZIP entry enforcing exact per-member and total byte caps."""
    if info.flag_bits & 0x1:
        raise ShotBundleError(f"Encrypted archive member is not supported: {info.filename!r}")
    if info.is_dir():
        raise ShotBundleError(f"Directory entry not permitted in archive: {info.filename!r}")
    unix_mode = (info.external_attr >> 16) & 0o170000
    if unix_mode == stat.S_IFLNK:
        raise ShotBundleError(f"Symlink entry not permitted in archive: {info.filename!r}")
    limit = min(max_bytes, remaining_total)
    if info.file_size > limit:
        raise ShotBundleError(f"Archive member exceeds size limit: {info.filename!r}")
    chunks: list[bytes] = []
    total = 0
    with zf.open(info, "r") as stream:
        while True:
            chunk = stream.read(min(_READ_CHUNK_BYTES, limit - total + 1))
            if not chunk:
                break
            total += len(chunk)
            if total > limit:
                raise ShotBundleError(f"Archive member exceeds decoded size cap: {info.filename!r}")
            chunks.append(chunk)
    return b"".join(chunks)


def infer_match_id(replay_name: str | None) -> str | None:
    """Extract a numeric Deadlock match id from a replay basename when present."""
    if not replay_name or not isinstance(replay_name, str):
        return None
    stem = Path(replay_name).stem
    match = _MATCH_ID_RE.search(stem)
    return match.group(1) if match else None


def _compute_tick_span(project: Project) -> dict[str, Any]:
    tick_rate = float(project.tick_rate or 64.0)
    start_tick = int(project.start_tick or 0)
    cam_duration = float(project.duration) if (project.keyframes or project.tracks or project.cameras) else 0.0
    anim_duration = 0.0
    if isinstance(project.anim_timeline, dict) and project.anim_timeline:
        raw_dur = project.anim_timeline.get("duration_s")
        if isinstance(raw_dur, (int, float)) and math.isfinite(raw_dur) and raw_dur > 0:
            anim_duration = float(raw_dur)
    duration_s = round(max(cam_duration, anim_duration), 4)
    end_tick = start_tick + int(math.ceil(duration_s * tick_rate)) if duration_s > 0 else start_tick
    return {
        "start_tick": start_tick,
        "end_tick": end_tick,
        "tick_rate": tick_rate,
        "duration_s": duration_s,
    }


def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _format_sha256sums(members: Mapping[str, bytes]) -> bytes:
    lines = [f"{_sha256_hex(members[name])}  {name}\n" for name in sorted(members)]
    return "".join(lines).encode("utf-8")


def _parse_sha256sums(raw: bytes) -> dict[str, str]:
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ShotBundleError("SHA256SUMS is not valid UTF-8") from exc
    checksums: dict[str, str] = {}
    for line_no, line in enumerate(text.splitlines(), start=1):
        if not line:
            continue
        match = _SHA256_LINE_RE.match(line)
        if not match:
            raise ShotBundleError(f"Malformed SHA256SUMS line {line_no}")
        digest, name = match.group(1), match.group(2)
        if name == "SHA256SUMS":
            raise ShotBundleError("SHA256SUMS must not list itself")
        validate_member_name(name)
        if name in checksums:
            raise ShotBundleError(f"Duplicate SHA256SUMS entry: {name!r}")
        checksums[name] = digest
    return checksums


def _write_deterministic_zip(destination: Path, members: Mapping[str, bytes]) -> str:
    """Write a deterministic ZIP archive atomically and return its SHA-256."""
    destination.parent.mkdir(parents=True, exist_ok=True)
    fd, temp_name = tempfile.mkstemp(prefix=f".{destination.name}.", suffix=".tmp",
                                     dir=destination.parent)
    temp_path = Path(temp_name)
    try:
        os.close(fd)
        with zipfile.ZipFile(temp_path, mode="w", compression=zipfile.ZIP_DEFLATED,
                             compresslevel=6) as zf:
            for name in sorted(members):
                info = zipfile.ZipInfo(filename=name, date_time=DETERMINISTIC_ZIP_TIME)
                info.compress_type = zipfile.ZIP_DEFLATED
                info.create_system = 3  # Unix for reproducible external_attr
                info.external_attr = 0o100644 << 16
                zf.writestr(info, members[name])
        with temp_path.open("rb") as handle:
            hasher = hashlib.sha256()
            while True:
                chunk = handle.read(_READ_CHUNK_BYTES)
                if not chunk:
                    break
                hasher.update(chunk)
            digest = hasher.hexdigest()
        replace_retrying(temp_path, destination)
        return digest
    finally:
        try:
            if temp_path.exists():
                temp_path.unlink()
        except OSError:
            pass


# --------------------------------------------------------------------------- pack


def pack_shot(
    project: Project,
    destination: str | Path,
    *,
    match_id: int | str | None = None,
    replay_name: str | None = None,
    stage_map: str | None = None,
    lut_dir: str | Path | None = None,
    include_user_poses: bool = False,
    pose_store_dir: str | Path | None = None,
    prefabs: Sequence[str | Path | tuple[str, Mapping[str, Any]]] | None = None,
    strict_assets: bool = False,
) -> PackResult:
    """Bundle ``project`` and its user-owned assets into an atomic ``.dlypack``.

    Zero Valve/Deadlock files are ever embedded. Identical inputs produce
    byte-identical ``.dlypack`` archives.
    """
    if not isinstance(project, Project):
        raise ShotBundleError("pack_shot requires a Project instance")
    dest = Path(destination)
    if dest.suffix.casefold() != PACK_EXTENSION:
        raise ShotBundleError(f"Shot pack destination must end with {PACK_EXTENSION}")

    project_copy = copy.deepcopy(project)
    project_copy.validate()
    shot_dict = project_copy.to_dict()

    members: dict[str, bytes] = {}
    used_names: set[str] = set()
    asset_map: dict[str, Any] = {}
    warnings: list[str] = []
    total_bytes = 0

    def add_member(member: str, data: bytes) -> None:
        nonlocal total_bytes
        validate_member_name(member)
        if len(members) + 3 > MAX_MEMBERS:  # reserve manifest, shot, SHA256SUMS
            raise ShotBundleError(f"Shot pack exceeds maximum of {MAX_MEMBERS} members")
        if len(data) > MAX_MEMBER_BYTES:
            raise ShotBundleError(f"Asset exceeds {MAX_MEMBER_BYTES // (1024 * 1024)} MiB limit: {member}")
        if total_bytes + len(data) > MAX_TOTAL_BYTES:
            raise ShotBundleError(f"Shot pack exceeds {MAX_TOTAL_BYTES // (1024 * 1024)} MiB total limit")
        members[member] = data
        total_bytes += len(data)

    # 1. Custom Post-FX .cube LUT
    lut_file = project_copy.post_fx.lut_file if project_copy.post_fx else ""
    if lut_file:
        lut_root = Path(lut_dir) if lut_dir is not None else post_fx.lut_directory()
        lut_source = lut_root / lut_file
        if lut_source.is_file() and _plain_path(lut_source):
            if _is_game_asset_path(lut_source):
                raise ShotBundleError("Refusing to bundle a game-directory asset as a LUT")
            data = _read_plain_file(lut_source, post_fx.MAX_CUBE_FILE_BYTES, "Custom LUT")
            try:
                post_fx.parse_cube(data)
            except ValueError as exc:
                raise ShotBundleError(f"Invalid custom LUT {lut_file!r}: {exc}") from exc
            member = _unique_asset_name(used_names, "luts", lut_file)
            add_member(member, data)
            asset_map["lut"] = {"member": member, "basename": lut_file, "sha256": _sha256_hex(data)}
        elif strict_assets:
            raise ShotBundleError(f"Referenced custom LUT not found: {lut_file}")
        else:
            warnings.append(f"Custom LUT {lut_file!r} was not found in the local LUT folder and was omitted.")

    # 2. Anim Audio file & optional multi-bus clips
    if isinstance(shot_dict.get("anim_audio"), dict):
        if shot_dict["anim_audio"].get("path"):
            raw_audio = str(shot_dict["anim_audio"]["path"])
            audio_source = Path(raw_audio)
            if _is_game_asset_path(audio_source):
                raise ShotBundleError(f"Refusing to bundle Valve/game asset: {audio_source.name}")
            suffix = audio_source.suffix.casefold()
            if suffix not in ALLOWED_ASSET_SUFFIXES["audio"]:
                raise ShotBundleError(f"Unsupported audio file type for shot pack: {audio_source.name}")
            if audio_source.is_file() and _plain_path(audio_source):
                data = _read_plain_file(audio_source, MAX_MEMBER_BYTES, "Anim audio")
                safe_name = _safe_filename(audio_source.name, "audio", suffix)
                member = _unique_asset_name(used_names, "audio", safe_name)
                add_member(member, data)
                shot_dict["anim_audio"]["path"] = member
                asset_map["audio"] = {"member": member, "name": audio_source.name,
                                      "sha256": _sha256_hex(data)}
            elif strict_assets:
                raise ShotBundleError(f"Referenced audio file not found: {audio_source.name}")
            else:
                # Never leak local user path when an audio file is missing on disk.
                shot_dict["anim_audio"]["path"] = ""
                warnings.append(f"Anim audio {audio_source.name!r} was not found on disk and was omitted.")

        raw_clips = shot_dict["anim_audio"].get("clips")
        if isinstance(raw_clips, list) and raw_clips:
            bundled_clips: list[dict[str, Any]] = []
            clip_manifest: list[dict[str, Any]] = []
            for clip in raw_clips:
                if not isinstance(clip, dict) or not clip.get("path"):
                    continue
                clip_source = Path(str(clip["path"]))
                if _is_game_asset_path(clip_source):
                    raise ShotBundleError(f"Refusing to bundle Valve/game asset: {clip_source.name}")
                suffix = clip_source.suffix.casefold()
                if suffix not in ALLOWED_ASSET_SUFFIXES["audio"]:
                    raise ShotBundleError(f"Unsupported audio clip type for shot pack: {clip_source.name}")
                if clip_source.is_file() and _plain_path(clip_source):
                    data = _read_plain_file(clip_source, MAX_MEMBER_BYTES, "Anim audio clip")
                    safe_name = _safe_filename(clip_source.name, "clip", suffix)
                    member = _unique_asset_name(used_names, "audio", safe_name)
                    add_member(member, data)
                    copied = dict(clip)
                    copied["path"] = member
                    bundled_clips.append(copied)
                    clip_manifest.append({
                        "id": copied.get("id"),
                        "bus": copied.get("bus", "voice"),
                        "member": member,
                        "name": clip_source.name,
                        "sha256": _sha256_hex(data),
                    })
                elif strict_assets:
                    raise ShotBundleError(f"Referenced audio clip not found: {clip_source.name}")
                else:
                    warnings.append(f"Audio clip {clip_source.name!r} was not found on disk and was omitted.")
            if bundled_clips:
                shot_dict["anim_audio"]["clips"] = bundled_clips
                asset_map["audio_clips"] = clip_manifest
            else:
                shot_dict["anim_audio"].pop("clips", None)

    # 3. Custom Skybox image
    if (isinstance(shot_dict.get("weather"), dict)
            and shot_dict["weather"].get("sky") == skybox.SKY_CUSTOM
            and shot_dict["weather"].get("sky_path")):
        raw_sky = str(shot_dict["weather"]["sky_path"])
        sky_source = Path(raw_sky)
        if _is_game_asset_path(sky_source):
            raise ShotBundleError(f"Refusing to bundle Valve/game asset: {sky_source.name}")
        suffix = sky_source.suffix.casefold()
        if suffix not in ALLOWED_ASSET_SUFFIXES["sky"]:
            raise ShotBundleError(f"Unsupported skybox file type for shot pack: {sky_source.name}")
        if sky_source.is_file() and _plain_path(sky_source):
            data = _read_plain_file(sky_source, MAX_MEMBER_BYTES, "Custom skybox")
            safe_name = _safe_filename(sky_source.name, "sky", suffix)
            member = _unique_asset_name(used_names, "sky", safe_name)
            add_member(member, data)
            shot_dict["weather"]["sky_path"] = member
            asset_map["sky"] = {"member": member, "name": sky_source.name,
                                "sha256": _sha256_hex(data)}
        elif strict_assets:
            raise ShotBundleError(f"Referenced custom skybox not found: {sky_source.name}")
        else:
            shot_dict["weather"]["sky"] = skybox.SKY_OFF
            shot_dict["weather"]["sky_path"] = ""
            warnings.append(f"Custom skybox {sky_source.name!r} was not found on disk and was omitted.")

    # 4. Optional User Pose Library snapshot
    if include_user_poses:
        user_poses = [entry for entry in pose_library.list_poses(pose_store_dir) if not entry.get("builtin")]
        if user_poses:
            poses_payload = {
                "format": pose_library.FORMAT,
                "poses": [{"name": entry["name"], "pose": entry["pose"]} for entry in user_poses],
            }
            data = _dumps_canonical(poses_payload)
            member = "assets/poses/poses.json"
            used_names.add(member.casefold())
            add_member(member, data)
            asset_map["poses"] = {"member": member, "count": len(user_poses),
                                  "sha256": _sha256_hex(data)}

    # 5. Optional Scene Prefabs
    if prefabs:
        prefab_entries: list[dict[str, Any]] = []
        for index, item in enumerate(prefabs):
            if isinstance(item, tuple) and len(item) == 2:
                raw_name, payload = item
                if not isinstance(raw_name, str) or not isinstance(payload, Mapping):
                    raise ShotBundleError(f"Prefab {index} must be (name, mapping)")
                data = _dumps_canonical(dict(payload))
                if len(data) > MAX_PREFAB_BYTES:
                    raise ShotBundleError(f"Prefab {raw_name!r} exceeds size limit")
                safe_name = _safe_filename(raw_name, f"prefab_{index + 1}", ".json")
            else:
                prefab_path = Path(item)
                if _is_game_asset_path(prefab_path):
                    raise ShotBundleError(f"Refusing to bundle Valve/game asset: {prefab_path.name}")
                if prefab_path.suffix.casefold() != ".json":
                    raise ShotBundleError(f"Prefab must be a .json file: {prefab_path.name}")
                raw_bytes = _read_plain_file(prefab_path, MAX_PREFAB_BYTES, "Prefab")
                parsed = _loads_strict(raw_bytes, f"prefab {prefab_path.name}")
                data = _dumps_canonical(parsed)
                safe_name = _safe_filename(prefab_path.name, f"prefab_{index + 1}", ".json")
            member = _unique_asset_name(used_names, "prefabs", safe_name)
            add_member(member, data)
            prefab_entries.append({"member": member, "sha256": _sha256_hex(data)})
        if prefab_entries:
            asset_map["prefabs"] = prefab_entries

    # 6. Serialize shot.json
    shot_bytes = _dumps_canonical(shot_dict)
    if len(shot_bytes) > MAX_PROJECT_BYTES:
        raise ShotBundleError("Shot JSON exceeds the 8 MiB project limit")
    add_member("shot.json", shot_bytes)

    # 7. Build canonical manifest.json
    clean_replay = Path(replay_name).name if replay_name else None
    resolved_match = (str(match_id).strip() if match_id is not None and str(match_id).strip()
                      else infer_match_id(clean_replay))
    manifest: dict[str, Any] = {
        "format": MANIFEST_FORMAT,
        "version": MANIFEST_VERSION,
        "dolly_version": DOLLY_VERSION,
        "project_name": project_copy.name,
        "mode": "stage" if stage_map else "replay",
        "stage_map": stage_map or None,
        "replay_name": clean_replay,
        "match_id": resolved_match,
        "ticks": _compute_tick_span(project_copy),
        "shot_sha256": _sha256_hex(shot_bytes),
        "assets": asset_map,
        "warnings": warnings,
    }
    manifest_bytes = _dumps_canonical(manifest)
    if len(manifest_bytes) > MAX_MANIFEST_BYTES:
        raise ShotBundleError("Manifest exceeds size limit")
    add_member("manifest.json", manifest_bytes)

    # 8. Compute SHA256SUMS over all non-checksum members
    sums_bytes = _format_sha256sums(members)
    members["SHA256SUMS"] = sums_bytes
    total_bytes += len(sums_bytes)

    archive_sha256 = _write_deterministic_zip(dest, members)
    return PackResult(
        path=dest,
        manifest=manifest,
        member_count=len(members),
        total_bytes=total_bytes,
        sha256=archive_sha256,
        warnings=tuple(warnings),
    )


# --------------------------------------------------------------------------- inspect / unpack


def _read_and_verify_archive(pack_path: Path) -> tuple[dict[str, bytes], dict[str, Any], dict[str, str]]:
    """Read and fully verify a ``.dlypack`` archive in memory within strict caps."""
    if not pack_path.exists() or not _plain_path(pack_path) or not pack_path.is_file():
        raise ShotBundleError(f"Shot pack does not exist or is not a plain file: {pack_path}")
    if pack_path.stat().st_size > MAX_ARCHIVE_BYTES:
        raise ShotBundleError("Shot pack archive exceeds the 128 MiB limit")

    try:
        zf = zipfile.ZipFile(pack_path, mode="r")
    except (OSError, zipfile.BadZipFile) as exc:
        raise ShotBundleError(f"Not a valid .dlypack ZIP archive: {exc}") from exc

    with zf:
        infos = zf.infolist()
        if len(infos) > MAX_MEMBERS:
            raise ShotBundleError(f"Shot pack contains too many entries (max {MAX_MEMBERS})")
        seen: set[str] = set()
        for info in infos:
            validate_member_name(info.filename)
            low = info.filename.casefold()
            if low in seen:
                raise ShotBundleError(f"Duplicate archive member: {info.filename!r}")
            seen.add(low)

        names = {info.filename for info in infos}
        for required in ("manifest.json", "shot.json", "SHA256SUMS"):
            if required not in names:
                raise ShotBundleError(f"Shot pack is missing required file: {required}")

        info_by_name = {info.filename: info for info in infos}
        sums_raw = _read_zip_member_bounded(zf, info_by_name["SHA256SUMS"],
                                            MAX_SHA256SUMS_BYTES, MAX_TOTAL_BYTES)
        checksums = _parse_sha256sums(sums_raw)

        expected_members = names - {"SHA256SUMS"}
        if set(checksums) != expected_members:
            missing = sorted(expected_members - set(checksums))
            extra = sorted(set(checksums) - expected_members)
            detail = []
            if missing:
                detail.append(f"unlisted members: {', '.join(missing)}")
            if extra:
                detail.append(f"missing members: {', '.join(extra)}")
            raise ShotBundleError("SHA256SUMS mismatch (" + "; ".join(detail) + ")")

        remaining = MAX_TOTAL_BYTES - len(sums_raw)
        contents: dict[str, bytes] = {}
        for name in sorted(expected_members):
            cap = (MAX_MANIFEST_BYTES if name == "manifest.json"
                   else MAX_PROJECT_BYTES if name == "shot.json"
                   else MAX_MEMBER_BYTES)
            data = _read_zip_member_bounded(zf, info_by_name[name], cap, remaining)
            remaining -= len(data)
            actual = _sha256_hex(data)
            if actual != checksums[name]:
                raise ShotBundleError(f"SHA-256 verification failed for {name!r}")
            contents[name] = data

    manifest = _loads_strict(contents["manifest.json"], "manifest.json")
    if not isinstance(manifest, dict):
        raise ShotBundleError("manifest.json must be a JSON object")
    if manifest.get("format") != MANIFEST_FORMAT:
        raise ShotBundleError("Unsupported shot pack format")
    if manifest.get("version") != MANIFEST_VERSION:
        raise ShotBundleError(f"Unsupported shot pack version: {manifest.get('version')!r}")
    if manifest.get("shot_sha256") != checksums["shot.json"]:
        raise ShotBundleError("Manifest shot_sha256 does not match shot.json")

    return contents, manifest, checksums


def inspect_pack(pack_path: str | Path) -> InspectResult:
    """Validate a ``.dlypack`` and return its manifest and verified checksums without extracting."""
    path = Path(pack_path)
    contents, manifest, checksums = _read_and_verify_archive(path)
    total_bytes = sum(len(data) for data in contents.values())
    return InspectResult(
        path=path,
        manifest=manifest,
        members=tuple(sorted(contents)),
        checksums=checksums,
        total_bytes=total_bytes,
    )


def _merge_imported_poses(raw_poses: bytes, store_dir: str | Path | None) -> int:
    payload = _loads_strict(raw_poses, "assets/poses/poses.json")
    if not isinstance(payload, dict) or not isinstance(payload.get("poses"), list):
        raise ShotBundleError("Bundled poses.json is malformed")
    existing = pose_library.list_poses(store_dir)
    existing_signatures = {
        (entry["name"].casefold(), json.dumps(entry["pose"], sort_keys=True))
        for entry in existing
    }
    imported = 0
    for entry in payload["poses"]:
        if not isinstance(entry, dict) or "name" not in entry or "pose" not in entry:
            continue
        layers = pose_library.validate_layers(entry["pose"], "Bundled pose")
        if not layers:
            continue
        name = pose_library.clean_name(entry["name"])
        sig = (name.casefold(), json.dumps(layers, sort_keys=True))
        if sig in existing_signatures:
            continue
        try:
            pose_library.save_pose(name, layers, store_dir=store_dir)
            existing_signatures.add(sig)
            imported += 1
        except ValueError:
            break  # Pose library full; remaining poses stay in extracted assets/poses/poses.json
    return imported


def unpack_shot(
    pack_path: str | Path,
    destination_dir: str | Path,
    *,
    lut_dir: str | Path | None = None,
    pose_store_dir: str | Path | None = None,
    import_poses: bool = True,
) -> UnpackResult:
    """Verify and unpack a ``.dlypack`` into ``destination_dir``, rebinding all assets."""
    src = Path(pack_path)
    contents, manifest, _checksums = _read_and_verify_archive(src)
    shot_dict = _loads_strict(contents["shot.json"], "shot.json")
    if not isinstance(shot_dict, dict):
        raise ShotBundleError("shot.json must be a JSON object")

    dest_root = Path(destination_dir)
    dest_root.mkdir(parents=True, exist_ok=True)
    if not _plain_path(dest_root):
        raise ShotBundleError("Destination directory must not be a symlink")

    warnings: list[str] = []
    extracted_assets: dict[str, Path] = {}
    prefab_paths: list[Path] = []
    imported_lut = ""
    imported_poses = 0

    # Stage asset extraction in a temp directory beside destination so failures never leave partial state.
    staging = Path(tempfile.mkdtemp(prefix=".dlypack-unpack-", dir=dest_root))
    try:
        for member, data in sorted(contents.items()):
            if not member.startswith("assets/"):
                continue
            rel = validate_member_name(member)
            target = staging.joinpath(*rel.parts)
            target.parent.mkdir(parents=True, exist_ok=True)
            _atomic_write(target, data)

        # Validate any bundled LUTs before moving anything into place.
        lut_members = [m for m in sorted(contents) if m.startswith("assets/luts/")]
        for member in lut_members:
            try:
                post_fx.parse_cube(contents[member])
            except ValueError as exc:
                raise ShotBundleError(f"Bundled LUT {member!r} failed validation: {exc}") from exc

        # Move extracted assets into final destination directory.
        for member in sorted(contents):
            if not member.startswith("assets/"):
                continue
            rel = validate_member_name(member)
            staged_file = staging.joinpath(*rel.parts)
            final_file = dest_root.joinpath(*rel.parts)
            final_file.parent.mkdir(parents=True, exist_ok=True)
            replace_retrying(staged_file, final_file)
            extracted_assets[member] = final_file.resolve()
            if member.startswith("assets/prefabs/"):
                prefab_paths.append(final_file.resolve())

        # Import custom LUT into Dolly's LUT directory so the native loader can find it.
        lut_meta = manifest.get("assets", {}).get("lut") if isinstance(manifest.get("assets"), dict) else None
        lut_member = (lut_meta.get("member") if isinstance(lut_meta, dict) else None) or (
            lut_members[0] if lut_members else None
        )
        if lut_member and lut_member in extracted_assets:
            imported_lut = post_fx.import_cube_file(extracted_assets[lut_member], directory=lut_dir)
            if isinstance(shot_dict.get("post_fx"), dict) and isinstance(shot_dict["post_fx"].get("lut"), dict):
                shot_dict["post_fx"]["lut"]["file"] = imported_lut

        # Rebind Anim Audio & multi-bus clip paths to extracted local audio files.
        if isinstance(shot_dict.get("anim_audio"), dict):
            audio_ref = shot_dict["anim_audio"].get("path", "")
            if isinstance(audio_ref, str) and audio_ref in extracted_assets:
                shot_dict["anim_audio"]["path"] = str(extracted_assets[audio_ref])
            clips_list = shot_dict["anim_audio"].get("clips")
            if isinstance(clips_list, list):
                for clip in clips_list:
                    if isinstance(clip, dict):
                        clip_ref = clip.get("path", "")
                        if isinstance(clip_ref, str) and clip_ref in extracted_assets:
                            clip["path"] = str(extracted_assets[clip_ref])

        # Rebind custom Skybox path to the extracted local image.
        if isinstance(shot_dict.get("weather"), dict):
            sky_ref = shot_dict["weather"].get("sky_path", "")
            if isinstance(sky_ref, str) and sky_ref in extracted_assets:
                shot_dict["weather"]["sky_path"] = str(extracted_assets[sky_ref])

        # Merge optional bundled user poses into the local Pose Library.
        if import_poses and "assets/poses/poses.json" in contents:
            imported_poses = _merge_imported_poses(contents["assets/poses/poses.json"], pose_store_dir)

        # Validate the rebound Project before publishing shot.json.
        project = Project.from_dict(shot_dict)
        project.validate()

        shot_path = dest_root / "shot.json"
        _atomic_write(shot_path, _dumps_canonical(project.to_dict()))
        manifest_path = dest_root / "manifest.json"
        _atomic_write(manifest_path, contents["manifest.json"])

        return UnpackResult(
            project=project,
            manifest=manifest,
            shot_path=shot_path.resolve(),
            extracted_dir=dest_root.resolve(),
            assets=extracted_assets,
            imported_lut=imported_lut,
            imported_poses=imported_poses,
            prefabs=tuple(prefab_paths),
            warnings=tuple(warnings),
        )
    finally:
        shutil.rmtree(staging, ignore_errors=True)
