"""Custom Source 2 .vpk map inspection, mod-policy screening, and session staging.

Custom maps are staged strictly inside ``citadel_dolly_<id>/cvar_unlocker`` —
the overlay directory already mounted at the top of Deadlock's search path by
``make_gameinfo()`` — so stock ``gameinfo.gi`` incurs zero extra byte drift and
the user's source ``.vpk`` files are never mutated.

Two VPK packaging layouts are supported:
- Format A (``map_vpk``): a standalone compiled map pack such as
  ``my_arena.vpk`` containing ``maps/<slug>/world.vwrld_c`` (or
  ``maps/<slug>.vwrld_c``), staged as ``cvar_unlocker/maps/<slug>.vpk``.
- Format B (``asset_pack``): a multi-archive pack ``<name>_dir.vpk`` with
  optional ``<name>_000.vpk`` .. ``<name>_NNN.vpk`` shards, staged as
  ``cvar_unlocker/pak05_dir.vpk`` (+ ``pak05_NNN.vpk`` shards) with empty VPK
  v2 placeholders at ``pak03_dir.vpk`` and ``pak04_dir.vpk`` when absent so
  Source 2's contiguous ``pakNN`` auto-mount chain reaches ``pak05``.
"""
from __future__ import annotations

from dataclasses import dataclass
import logging
import os
from pathlib import Path
import re
import shutil
import struct

from . import mod_policy, panorama_assets
from .file_ops import _atomic_write, _plain_path
from .settings import settings_path

LOG = logging.getLogger("dolly")

CUSTOM_MAP_PAK_PREFIX = "pak05"
CUSTOM_MAP_SUBDIR = "custom_maps"
WEATHER_MAP_NAME_MAX = 31
MAX_MAP_NAME_LEN = 64

_MAP_SLUG_RE = re.compile(r"[a-z0-9_]{1,64}\Z", re.ASCII)
_SHARD_NAME_RE = re.compile(r"^(.+)_([0-9]{3})\.vpk\Z", re.IGNORECASE)
_WORLD_DIR_ENTRY_RE = re.compile(r"^maps/([a-z0-9_]{1,64})/world\.vwrld_c\Z", re.ASCII)
_WORLD_FLAT_ENTRY_RE = re.compile(r"^maps/([a-z0-9_]{1,64})\.vwrld_c\Z", re.ASCII)
_STAGED_RELPATH_RE = re.compile(
    r"^(?:cvar_unlocker/maps/[a-z0-9_]{1,64}\.vpk|cvar_unlocker/pak05(?:_dir|_[0-9]{3})\.vpk)\Z",
    re.ASCII,
)


class CustomMapError(ValueError):
    """Invalid, unreadable, or unsafe custom map VPK."""


class CustomMapPolicyError(CustomMapError):
    """Custom map VPK contains denied override roots without allow_mod_overrides."""

    def __init__(self, message: str, evidence: tuple[str, ...] = ()):
        super().__init__(message)
        self.evidence = tuple(evidence)


@dataclass(frozen=True)
class CustomMapSpec:
    map_name: str
    source_path: Path
    format_kind: str  # "map_vpk" | "asset_pack"
    shard_paths: tuple[Path, ...]
    weather_supported: bool
    weather_note: str
    mod_evidence: tuple[str, ...] = ()

    @property
    def display_label(self) -> str:
        return f"{self.map_name} (Custom)"


def custom_maps_library_dir(base_dir: str | os.PathLike[str] | None = None) -> Path:
    if base_dir is not None:
        return Path(base_dir)
    return settings_path().parent / CUSTOM_MAP_SUBDIR


def validate_custom_map_name(name: str) -> str:
    if not isinstance(name, str) or not _MAP_SLUG_RE.fullmatch(name):
        raise CustomMapError(
            "Custom map names must be 1 to 64 lowercase ASCII letters, digits, or underscores."
        )
    return name


def validate_staged_custom_map_relpath(relpath: str) -> bool:
    return isinstance(relpath, str) and _STAGED_RELPATH_RE.fullmatch(relpath) is not None


def weather_note_for_map_name(map_name: str) -> tuple[bool, str]:
    if len(map_name) <= WEATHER_MAP_NAME_MAX:
        return True, ""
    return (
        False,
        f"Map name '{map_name}' is {len(map_name)} characters (weather collision baking requires "
        f"<= {WEATHER_MAP_NAME_MAX} characters); the map loads normally without baked weather collisions.",
    )


def _extract_map_slug(tree_bytes: bytes, source: Path) -> tuple[str, set[int]]:
    world_slugs: list[str] = []
    archive_indices: set[int] = set()
    for key, _crc, _preload, archive_index, _offset, _length in panorama_assets._iter_vpk_tree(tree_bytes):
        if archive_index != 0x7FFF:
            archive_indices.add(int(archive_index))
        norm = key.replace("\\", "/").lstrip("/").casefold()
        match = _WORLD_DIR_ENTRY_RE.fullmatch(norm) or _WORLD_FLAT_ENTRY_RE.fullmatch(norm)
        if match:
            slug = match.group(1)
            if slug not in world_slugs:
                world_slugs.append(slug)
    if not world_slugs:
        raise CustomMapError(
            f"{source.name} does not contain a compiled Source 2 world (maps/<name>/world.vwrld_c)."
        )
    if len(world_slugs) > 1:
        stem = source.stem.casefold()
        if stem.endswith("_dir"):
            stem = stem[:-4]
        chosen = stem if stem in world_slugs else sorted(world_slugs)[0]
    else:
        chosen = world_slugs[0]
    return validate_custom_map_name(chosen), archive_indices


def _collect_asset_pack_shards(dir_vpk: Path, needed_archives: set[int]) -> tuple[Path, ...]:
    stem_lower = dir_vpk.name.casefold()
    if not stem_lower.endswith("_dir.vpk"):
        return ()
    prefix = dir_vpk.name[:-len("_dir.vpk")]
    prefix_cf = prefix.casefold()
    by_index: dict[int, Path] = {}
    try:
        entries = sorted(dir_vpk.parent.iterdir(), key=lambda p: p.name.casefold())
    except OSError as exc:
        raise CustomMapError(f"Could not inspect shards beside {dir_vpk.name}: {exc}") from exc
    for child in entries:
        match = _SHARD_NAME_RE.fullmatch(child.name)
        if not match or match.group(1).casefold() != prefix_cf:
            continue
        if not _plain_path(child) or not child.is_file():
            raise CustomMapError(f"Custom map shard is a link or unreadable: {child.name}")
        by_index[int(match.group(2))] = child
    missing = sorted(idx for idx in needed_archives if idx not in by_index)
    if missing:
        names = ", ".join(f"{prefix}_{idx:03d}.vpk" for idx in missing[:4])
        raise CustomMapError(f"{dir_vpk.name} references missing archive shard(s): {names}")
    return tuple(by_index[idx] for idx in sorted(by_index))


def _read_any_vpk_tree(vpk_path: Path, max_tree_bytes: int) -> bytes:
    """Read a VPK v1/v2 directory tree from either a Format A map .vpk or Format B *_dir.vpk."""
    with vpk_path.open("rb") as stream:
        header = stream.read(12)
        if len(header) != 12:
            raise ValueError("Truncated VPK header.")
        signature, version, tree_size = struct.unpack("<III", header)
        if signature != 0x55AA1234 or version not in (1, 2) or not 1 <= tree_size <= max_tree_bytes:
            raise ValueError("Unsupported or invalid VPK header.")
        if version == 2 and len(stream.read(16)) != 16:
            raise ValueError("Truncated VPK v2 header.")
        tree = stream.read(tree_size)
        if len(tree) != tree_size:
            raise ValueError("Truncated VPK directory tree.")
    return tree


def _scan_vpk_tree_policy(pack_name: str, tree_bytes: bytes) -> list[str]:
    """Apply mod_policy's exact root screening rules over any parsed VPK directory tree."""
    evidence: list[str] = []
    for key, _crc, _preload, _archive, _offset, _length in panorama_assets._iter_vpk_tree(tree_bytes):
        raw_parts = [part for part in key.replace("\\", "/").split("/") if part]
        if not raw_parts:
            continue
        if any(part in (".", "..") for part in raw_parts):
            if len(evidence) < mod_policy.MAX_EVIDENCE:
                evidence.append(f"{pack_name}: unsafe relative path ({key})")
            continue
        if len(raw_parts) < 2:
            if len(evidence) < mod_policy.MAX_EVIDENCE:
                evidence.append(f"{pack_name}: root-level override ({key})")
            continue
        reason = mod_policy._reason(raw_parts)
        if reason and len(evidence) < mod_policy.MAX_EVIDENCE:
            evidence.append(f"{pack_name}: {reason} ({key})")
    return evidence


def inspect_custom_map_vpk(
    path: str | os.PathLike[str],
    *,
    allow_mod_overrides: bool = False,
) -> CustomMapSpec:
    """Validate a custom Source 2 map VPK without mutating it or loading payloads."""
    if not path:
        raise CustomMapError("Choose a custom .vpk map file first.")
    raw_source = Path(path)
    if not _plain_path(raw_source):
        raise CustomMapError(f"Custom map must be an existing plain file (not a link): {raw_source}")
    source = raw_source.resolve()
    if source.suffix.casefold() != ".vpk":
        raise CustomMapError(f"Custom map must be a .vpk file: {source.name}")
    if not _plain_path(source) or not source.is_file():
        raise CustomMapError(f"Custom map must be an existing plain file (not a link): {source}")
    if _SHARD_NAME_RE.fullmatch(source.name):
        raise CustomMapError(
            f"Select the matching *_dir.vpk directory file instead of archive shard {source.name}."
        )
    try:
        tree = _read_any_vpk_tree(source, mod_policy.MAX_VPK_TREE_BYTES)
        evidence = _scan_vpk_tree_policy(source.name, tree)
    except (OSError, ValueError) as exc:
        raise CustomMapError(f"{source.name} is not a valid readable VPK: {exc}") from exc
    if evidence and not allow_mod_overrides:
        detail = "; ".join(evidence[:2])
        raise CustomMapPolicyError(
            f"Custom map {source.name} overrides restricted game content ({detail}). "
            "Enable mixed mod overrides if you trust this pack.",
            tuple(evidence),
        )

    map_name, archive_indices = _extract_map_slug(tree, source)
    is_dir_pack = source.name.casefold().endswith("_dir.vpk")
    if is_dir_pack:
        shards = _collect_asset_pack_shards(source, archive_indices)
        format_kind = "asset_pack"
    else:
        if archive_indices:
            raise CustomMapError(
                f"{source.name} references external archive shards; rename or package it as "
                "<name>_dir.vpk beside its <name>_000.vpk shard files."
            )
        shards = ()
        format_kind = "map_vpk"

    weather_ok, weather_note = weather_note_for_map_name(map_name)
    if format_kind == "asset_pack" and weather_ok:
        weather_ok = False
        weather_note = (
            "Multi-archive asset pack maps (pak05_dir.vpk) load normally without baked weather collisions."
        )
    return CustomMapSpec(
        map_name=map_name,
        source_path=source,
        format_kind=format_kind,
        shard_paths=shards,
        weather_supported=weather_ok,
        weather_note=weather_note,
        mod_evidence=tuple(evidence),
    )


def planned_staged_files(spec: CustomMapSpec) -> list[str]:
    """Compute the exact validated list of overlay-relative files staged for *spec*."""
    if spec.format_kind == "map_vpk":
        rel = f"cvar_unlocker/maps/{spec.map_name}.vpk"
        if not validate_staged_custom_map_relpath(rel):
            raise CustomMapError(f"Refused invalid staged map path: {rel}")
        return [rel]
    if spec.format_kind == "asset_pack":
        staged = [f"cvar_unlocker/{CUSTOM_MAP_PAK_PREFIX}_dir.vpk"]
        for shard in spec.shard_paths:
            match = _SHARD_NAME_RE.fullmatch(shard.name)
            if not match:
                raise CustomMapError(f"Invalid shard filename: {shard.name}")
            rel = f"cvar_unlocker/{CUSTOM_MAP_PAK_PREFIX}_{match.group(2)}.vpk"
            if not validate_staged_custom_map_relpath(rel):
                raise CustomMapError(f"Refused invalid staged shard path: {rel}")
            staged.append(rel)
        return sorted(staged)
    raise CustomMapError(f"Unsupported custom map format: {spec.format_kind}")


def stage_custom_map(
    overlay_unlocker_dir: str | os.PathLike[str],
    spec: CustomMapSpec,
    *,
    native_dll_present: bool = True,
) -> dict:
    """Copy a vetted custom map into ``citadel_dolly_<id>/cvar_unlocker``.

    Never modifies ``spec.source_path`` or its shards (always copies to an
    independent file inside the temporary overlay) and ensures the contiguous
    ``pak01..pak05`` chain exists for Format B packs.
    """
    unlocker = Path(overlay_unlocker_dir)
    unlocker.mkdir(parents=True, exist_ok=True)
    staged_files = planned_staged_files(spec)

    if spec.format_kind == "map_vpk":
        maps_dir = unlocker / "maps"
        maps_dir.mkdir(parents=True, exist_ok=True)
        dest = maps_dir / f"{spec.map_name}.vpk"
        shutil.copyfile(spec.source_path, dest)
    elif spec.format_kind == "asset_pack":
        from . import vpk_models

        # Source 2 stops auto-mounting pakNN_dir.vpk at the first gap.
        # Fill any missing pak01..pak04 slots (all in session_cleanup.GENERATED_FILES)
        # so pak05_dir.vpk mounts cleanly whether or not native_dll is staged.
        placeholders = (
            ("pak03_dir.vpk", "pak04_dir.vpk")
            if native_dll_present
            else ("pak01_dir.vpk", "pak02_dir.vpk", "pak03_dir.vpk", "pak04_dir.vpk")
        )
        for placeholder in placeholders:
            target = unlocker / placeholder
            if not target.is_file():
                _atomic_write(target, vpk_models._pack_vpk_v2({}))
        dir_dest = unlocker / f"{CUSTOM_MAP_PAK_PREFIX}_dir.vpk"
        shutil.copyfile(spec.source_path, dir_dest)
        for shard in spec.shard_paths:
            match = _SHARD_NAME_RE.fullmatch(shard.name)
            if not match:
                raise CustomMapError(f"Invalid shard filename: {shard.name}")
            shard_name = f"{CUSTOM_MAP_PAK_PREFIX}_{match.group(2)}.vpk"
            shutil.copyfile(shard, unlocker / shard_name)
    else:
        raise CustomMapError(f"Unsupported custom map format: {spec.format_kind}")

    return {
        "map_name": spec.map_name,
        "format_kind": spec.format_kind,
        "source_path": str(spec.source_path),
        "staged_files": staged_files,
        "weather_supported": spec.weather_supported,
        "weather_note": spec.weather_note,
    }


def discover_custom_maps(
    base_dir: str | os.PathLike[str] | None = None,
    *,
    allow_mod_overrides: bool = False,
) -> list[CustomMapSpec]:
    """Scan Dolly's optional custom_maps folder for valid custom map packs."""
    root = custom_maps_library_dir(base_dir)
    if not root.is_dir() or not _plain_path(root):
        return []
    found: list[CustomMapSpec] = []
    seen_names: set[str] = set()
    try:
        candidates = sorted(root.iterdir(), key=lambda p: p.name.casefold())
    except OSError:
        return []
    for entry in candidates:
        if entry.suffix.casefold() != ".vpk" or _SHARD_NAME_RE.fullmatch(entry.name):
            continue
        try:
            spec = inspect_custom_map_vpk(entry, allow_mod_overrides=allow_mod_overrides)
        except CustomMapError:
            continue
        if spec.map_name not in seen_names:
            seen_names.add(spec.map_name)
            found.append(spec)
    return found


def find_custom_map_for_name(
    map_name: str,
    base_dir: str | os.PathLike[str] | None = None,
    *,
    allow_mod_overrides: bool = False,
) -> CustomMapSpec | None:
    """Resolve a custom map VPK by map slug from the custom maps library (Replay/Stage)."""
    if not isinstance(map_name, str) or not _MAP_SLUG_RE.fullmatch(map_name):
        return None
    for spec in discover_custom_maps(base_dir, allow_mod_overrides=allow_mod_overrides):
        if spec.map_name == map_name:
            return spec
    return None


__all__ = (
    "CUSTOM_MAP_PAK_PREFIX",
    "CUSTOM_MAP_SUBDIR",
    "CustomMapError",
    "CustomMapPolicyError",
    "CustomMapSpec",
    "MAX_MAP_NAME_LEN",
    "WEATHER_MAP_NAME_MAX",
    "custom_maps_library_dir",
    "discover_custom_maps",
    "find_custom_map_for_name",
    "inspect_custom_map_vpk",
    "stage_custom_map",
    "validate_custom_map_name",
    "validate_staged_custom_map_relpath",
    "weather_note_for_map_name",
)
