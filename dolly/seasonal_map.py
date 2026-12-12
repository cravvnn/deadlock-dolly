"""Temporary seasonal-snow bypass & pre-winter map cache (Deadlock build 6905).

Everything related to turning off Valve's seasonal winter snow and optionally
mounting pre-winter build 6899 maps lives in this module so it can be removed
cleanly once Valve retires the winter map.

No Valve game assets are bundled or redistributed by Dolly:
- Immediate 0-MB mode sends ``r_citadel_snow 0`` and
  ``citadel_snow_footstep_material_enable 0`` (restored on exit) and builds a
  session-only ~7 KB ``pak04_dir.vpk`` that remaps the winter skybox materials
  to the stock dusk/sunset skybox materials already inside the user's own
  ``pak01_dir.vpk``.
- Optional full pre-winter map mode uses pinned official SteamRE
  ``DepotDownloader`` (``-qr`` Steam Mobile App QR auth + ``-filelist``) to
  download only ``dl_midtown.vpk`` and ``dl_hideout.vpk`` (~1.5 GB total
  instead of Steam Console's 38.2 GB full depot) into Dolly's per-user cache,
  mounted session-only inside ``citadel_dolly_<id>/cvar_unlocker/maps/`` so the
  user's live Deadlock install is never modified.
"""
from __future__ import annotations

import binascii
import hashlib
import logging
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import threading
import urllib.request
import zipfile

from .tls import default_ssl_context

from .file_ops import _atomic_write, _plain_path
from . import panorama_assets

LOG = logging.getLogger(__name__)

# ConVars applied when Classic map (no snow) is active, and their stock defaults.
SNOW_DISABLE_CVARS: dict[str, int] = {
    "r_citadel_snow": 0,
    "citadel_snow_footstep_material_enable": 0,
}
SNOW_DEFAULT_CVARS: dict[str, int] = {
    "r_citadel_snow": -1,
    "citadel_snow_footstep_material_enable": 1,
}

# Winter skybox -> stock dusk/sunset skybox (read locally from user's pak01_dir.vpk).
SKYBOX_OVERRIDES: dict[str, str] = {
    "materials/skybox/dl_midtown_winter_01.vmat_c": "materials/skybox/dl_midtown_dusk_02.vmat_c",
    "materials/skybox/sky_dl_hideout_storm_01.vmat_c": "materials/skybox/sky_dl_hideout_sunset_clouds_01.vmat_c",
    "materials/skybox/sky_dl_hideout_sunset_clouds_01_winter.vmat_c": "materials/skybox/sky_dl_hideout_sunset_clouds_01.vmat_c",
}
SKYBOX_VPK_NAME = "pak04_dir.vpk"

# Pre-winter Deadlock build 6899 (Dec 6 2026) Steam depot manifest.
PRE_WINTER_BUILD = "6899"
PRE_WINTER_APP_ID = "1422450"
PRE_WINTER_DEPOT_ID = "1422456"
PRE_WINTER_MANIFEST_ID = "8818466619659317815"
PRE_WINTER_MAPS: tuple[str, ...] = ("dl_midtown.vpk", "dl_hideout.vpk")
PRE_WINTER_FILELIST: tuple[str, ...] = tuple(f"game/citadel/maps/{name}" for name in PRE_WINTER_MAPS)

# Pinned official SteamRE/DepotDownloader 3.4.0 Windows x64 self-contained release.
DEPOT_DOWNLOADER_VERSION = "3.4.0"
DEPOT_DOWNLOADER_URL = (
    "https://github.com/SteamRE/DepotDownloader/releases/download/"
    "DepotDownloader_3.4.0/DepotDownloader-windows-x64.zip"
)
DEPOT_DOWNLOADER_ZIP_SHA256 = "41c9e9f0df54b3ad02e67a11726756e5c73283bd7c2e1b04acfa5ae4c2ed3767"
DEPOT_DOWNLOADER_EXE_SHA256 = "6281279efce8f1e20db9532a58e42382f81afb9e3827a8b965ffcb43fbe4531f"

_VPK_SIGNATURE = 0x55AA1234
_VPK_VERSION = 2
_VPK_INLINE_ARCHIVE = 0x7FFF
_VPK_ENTRY_TERMINATOR = 0xFFFF
_PROGRESS_RE = re.compile(r"^\s*(\d+(?:\.\d+)?)%\s+(.+?)\s*$")
_QR_PROMPT = "use the steam mobile app to sign in with this qr code"


def cache_root(base_dir: str | os.PathLike[str] | None = None) -> Path:
    """Per-user cache directory for seasonal map assets and helper tools."""
    if base_dir is not None:
        return Path(base_dir)
    local = os.environ.get("LOCALAPPDATA")
    if local:
        return Path(local) / "DeadlockDolly" / "seasonal_maps"
    return Path.home() / ".deadlock_dolly" / "seasonal_maps"


def _same_volume_cache_root(game_path: str | os.PathLike[str] | None) -> Path | None:
    """Return a writable cache root on the same drive as Deadlock for instant hardlinks.

    When Deadlock lives on the same drive as ``LOCALAPPDATA``, returns ``None``
    so the default per-user cache is used directly. When Deadlock lives on a
    secondary Steam library drive (e.g. ``B:\\SteamLibrary\\steamapps\\common\\Deadlock``),
    uses ``<SteamLibrary>\\DeadlockDollyCache\\seasonal_maps`` outside Deadlock's
    own folder so 1.5 GB map mounting is an instant 0-ms hardlink instead of a copy.
    """
    if not game_path:
        return None
    try:
        target = Path(game_path).expanduser().resolve()
    except OSError:
        return None
    default = cache_root()
    if target.drive and default.drive and target.drive.casefold() == default.drive.casefold():
        return None
    for ancestor in (target, *target.parents):
        if ancestor.name.casefold() == "steamapps" and ancestor.parent != ancestor:
            return ancestor.parent / "DeadlockDollyCache" / "seasonal_maps"
    if target.drive:
        return Path(target.drive + os.sep) / "DeadlockDollyCache" / "seasonal_maps"
    return None


def maps_cache_dir(base_dir: str | os.PathLike[str] | None = None,
                   *,
                   game_path: str | os.PathLike[str] | None = None) -> Path:
    if base_dir is not None:
        return Path(base_dir) / PRE_WINTER_BUILD
    same_vol = _same_volume_cache_root(game_path)
    if same_vol is not None:
        return same_vol / PRE_WINTER_BUILD
    return cache_root() / PRE_WINTER_BUILD


def _candidate_cache_dirs(base_dir: str | os.PathLike[str] | None = None,
                          *,
                          game_path: str | os.PathLike[str] | None = None) -> list[Path]:
    if base_dir is not None:
        return [Path(base_dir) / PRE_WINTER_BUILD]
    dirs: list[Path] = []
    same_vol = _same_volume_cache_root(game_path)
    if same_vol is not None:
        dirs.append(same_vol / PRE_WINTER_BUILD)
    default_dir = cache_root() / PRE_WINTER_BUILD
    if default_dir not in dirs:
        dirs.append(default_dir)
    return dirs


def depot_downloader_path(base_dir: str | os.PathLike[str] | None = None) -> Path:
    return cache_root(base_dir) / "tools" / f"depotdownloader-{DEPOT_DOWNLOADER_VERSION}" / "DepotDownloader.exe"


def is_valid_vpk(path: str | os.PathLike[str]) -> bool:
    """True when ``path`` is a plain, non-empty VPK v1/v2 file with a valid header."""
    target = Path(path)
    try:
        if not _plain_path(target) or not target.is_file():
            return False
        size = target.stat().st_size
        if size < 28:
            return False
        with target.open("rb") as stream:
            header = stream.read(12)
        if len(header) != 12:
            return False
        sig, version, tree_size = struct.unpack("<III", header)
        return sig == _VPK_SIGNATURE and version in (1, 2) and 1 <= tree_size < size
    except OSError:
        return False


def cached_maps(base_dir: str | os.PathLike[str] | None = None,
                *,
                game_path: str | os.PathLike[str] | None = None) -> dict[str, Path]:
    """Return ``{filename: path}`` for valid cached pre-winter map VPKs."""
    found: dict[str, Path] = {}
    for folder in _candidate_cache_dirs(base_dir, game_path=game_path):
        for name in PRE_WINTER_MAPS:
            if name in found:
                continue
            candidate = folder / name
            if is_valid_vpk(candidate):
                found[name] = candidate
    return found


def cache_status(base_dir: str | os.PathLike[str] | None = None,
                 *,
                 game_path: str | os.PathLike[str] | None = None) -> dict:
    """Summarize whether the pre-winter map cache is complete."""
    found = cached_maps(base_dir, game_path=game_path)
    missing = [name for name in PRE_WINTER_MAPS if name not in found]
    total_bytes = sum(path.stat().st_size for path in found.values())
    active_dir = next((p.parent for p in found.values()), maps_cache_dir(base_dir, game_path=game_path))
    return {
        "build": PRE_WINTER_BUILD,
        "ready": not missing,
        "maps": sorted(found),
        "missing": missing,
        "total_bytes": total_bytes,
        "dir": active_dir,
    }


def clear_cache(base_dir: str | os.PathLike[str] | None = None,
                *,
                game_path: str | os.PathLike[str] | None = None) -> int:
    """Delete cached pre-winter map VPK files. Returns number of files removed."""
    removed = 0
    for folder in _candidate_cache_dirs(base_dir, game_path=game_path):
        for name in PRE_WINTER_MAPS:
            target = folder / name
            try:
                if target.exists() and _plain_path(target):
                    target.unlink()
                    removed += 1
            except OSError:
                LOG.warning("Could not remove cached map %s", target, exc_info=True)
    return removed


def _pack_inline_vpk(entries: dict[str, bytes]) -> bytes:
    """Build an inline VPK v2 archive from ``{virtual_posix_path: bytes}``."""
    grouped: dict[tuple[str, str], list[tuple[str, bytes]]] = {}
    for virtual_path, payload in entries.items():
        posix = virtual_path.replace("\\", "/").lstrip("/")
        directory, _, filename = posix.rpartition("/")
        directory = directory or " "
        name, dot, extension = filename.rpartition(".")
        if not dot or not name or not extension:
            raise ValueError(f"Invalid VPK entry name: {virtual_path!r}")
        grouped.setdefault((extension, directory), []).append((name, payload))

    tree = bytearray()
    data = bytearray()
    for extension in sorted({key[0] for key in grouped}):
        tree += extension.encode("utf-8") + b"\0"
        for (ext, directory), members in sorted(grouped.items()):
            if ext != extension:
                continue
            tree += directory.encode("utf-8") + b"\0"
            for name, payload in sorted(members):
                tree += name.encode("utf-8") + b"\0"
                tree += struct.pack(
                    "<IHHIIH",
                    binascii.crc32(payload) & 0xFFFFFFFF,
                    0,
                    _VPK_INLINE_ARCHIVE,
                    len(data),
                    len(payload),
                    _VPK_ENTRY_TERMINATOR,
                )
                data += payload
            tree += b"\0"
        tree += b"\0"
    tree += b"\0"
    header = struct.pack(
        "<IIIIIII",
        _VPK_SIGNATURE,
        _VPK_VERSION,
        len(tree),
        len(data),
        0,
        0,
        0,
    )
    return header + bytes(tree) + bytes(data)


def build_skybox_override_vpk(stock_vpk_path: str | os.PathLike[str],
                              destination: str | os.PathLike[str]) -> list[str]:
    """Pack stock dusk/sunset skyboxes under the winter skybox paths at ``destination``.

    Reads only from the user's installed stock ``pak01_dir.vpk``; returns the
    list of overridden virtual paths written (empty if none were available).
    """
    stock_index = Path(stock_vpk_path)
    sources = sorted(set(SKYBOX_OVERRIDES.values()))
    available = panorama_assets.list_vpk_entries(stock_index, prefixes=("materials/skybox/",), suffixes=(".vmat_c",))
    present_sources = [src for src in sources if src in available]
    if not present_sources:
        return []
    payloads = panorama_assets.read_vpk_entries(stock_index, present_sources)
    entries = {
        winter_path: payloads[dusk_path]
        for winter_path, dusk_path in SKYBOX_OVERRIDES.items()
        if dusk_path in payloads
    }
    if not entries:
        return []
    _atomic_write(Path(destination), _pack_inline_vpk(entries))
    return sorted(entries)


def _link_or_copy(source: Path, destination: Path) -> str:
    """Hardlink ``source`` to ``destination`` when on the same volume, else copy."""
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.exists():
        destination.unlink()
    try:
        os.link(source, destination)
        return "hardlink"
    except OSError:
        shutil.copyfile(source, destination)
        return "copy"


def stage_session_override(overlay_unlocker_dir: str | os.PathLike[str],
                           citadel_dir: str | os.PathLike[str],
                           *,
                           base_dir: str | os.PathLike[str] | None = None) -> dict:
    """Stage session-only classic map assets into ``citadel_dolly_<id>/cvar_unlocker``.

    Never modifies the user's live Deadlock install. Returns provenance info
    describing what was staged (dusk skybox VPK and any cached pre-winter maps).
    """
    unlocker = Path(overlay_unlocker_dir)
    citadel = Path(citadel_dir)
    info: dict = {"enabled": True, "skybox_overrides": [], "maps": {}, "mode": "snow_and_skybox"}

    stock_vpk = citadel / "pak01_dir.vpk"
    if stock_vpk.is_file():
        try:
            info["skybox_overrides"] = build_skybox_override_vpk(stock_vpk, unlocker / SKYBOX_VPK_NAME)
        except Exception as exc:
            LOG.warning("Could not build session dusk skybox override: %s", exc)

    found = cached_maps(base_dir, game_path=citadel)
    if found:
        maps_dir = unlocker / "maps"
        maps_dir.mkdir(parents=True, exist_ok=True)
        for name, src in sorted(found.items()):
            method = _link_or_copy(src, maps_dir / name)
            info["maps"][name] = method
        if all(name in info["maps"] for name in PRE_WINTER_MAPS):
            info["mode"] = "full_pre_winter_maps"
        else:
            info["mode"] = "partial_pre_winter_maps"
    return info


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1024 * 1024):
            digest.update(chunk)
    return digest.hexdigest()


def ensure_depot_downloader(*,
                            base_dir: str | os.PathLike[str] | None = None,
                            on_status=None,
                            cancel_event: threading.Event | None = None) -> Path:
    """Ensure the pinned SteamRE DepotDownloader binary is cached and verified."""
    exe = depot_downloader_path(base_dir)
    if exe.is_file() and _plain_path(exe):
        if _sha256_file(exe) == DEPOT_DOWNLOADER_EXE_SHA256:
            return exe
        exe.unlink(missing_ok=True)

    if cancel_event is not None and cancel_event.is_set():
        raise InterruptedError("Cancelled.")

    if callable(on_status):
        on_status("Downloading DepotDownloader helper (~33 MB)...")

    exe.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=str(exe.parent), prefix=".dd-fetch-") as tmp:
        zip_path = Path(tmp) / "DepotDownloader-windows-x64.zip"
        request = urllib.request.Request(
            DEPOT_DOWNLOADER_URL,
            headers={"User-Agent": "DeadlockDolly"},
        )
        with urllib.request.urlopen(request, timeout=60, context=default_ssl_context()) as response, zip_path.open("wb") as out:
            hasher = hashlib.sha256()
            while True:
                if cancel_event is not None and cancel_event.is_set():
                    raise InterruptedError("Cancelled.")
                chunk = response.read(256 * 1024)
                if not chunk:
                    break
                out.write(chunk)
                hasher.update(chunk)
        if hasher.hexdigest() != DEPOT_DOWNLOADER_ZIP_SHA256:
            raise RuntimeError("DepotDownloader archive SHA-256 verification failed.")
        with zipfile.ZipFile(zip_path) as archive:
            payload = archive.read("DepotDownloader.exe")
        if hashlib.sha256(payload).hexdigest() != DEPOT_DOWNLOADER_EXE_SHA256:
            raise RuntimeError("DepotDownloader executable SHA-256 verification failed.")
        _atomic_write(exe, payload)
    return exe


def parse_qr_lines(raw_lines: list[bytes]) -> list[list[bool]] | None:
    """Convert DepotDownloader ``-qr`` stdout rows into a square boolean QR matrix.

    DepotDownloader renders each QR module as 2 horizontal characters: either
    two spaces (light) or two solid block bytes (CP437 ``0xDB`` or UTF-8
    ``\\u2588``). Leading/trailing blank quiet-zone rows are trimmed and a
    uniform quiet border is left to the renderer.
    """
    decoded: list[str] = []
    for raw in raw_lines:
        clean = raw.rstrip(b"\r\n")
        if not clean:
            continue
        # Decode UTF-8 when valid (e.g. \xe2\x96\x88), else CP437 (\xdb).
        try:
            text = clean.decode("utf-8")
        except UnicodeDecodeError:
            text = clean.decode("cp437", errors="replace")
        # Every QR row uses only spaces and block chars (\u2588 / \u2580 / \u2584).
        if not text or any(ch not in (" ", "\u2588", "\u2580", "\u2584") for ch in text):
            return None
        decoded.append(text)
    if len(decoded) < 21:
        return None
    width = len(decoded[0])
    if width < 42 or width % 2 != 0 or any(len(line) != width for line in decoded):
        return None

    # Convert each 2-char cell to dark (True) or light (False).
    # Note: DepotDownloader prints inverted blocks on dark terminals (block=white
    # quiet zone or block=dark module). Detect polarity from the outer quiet zone!
    grid: list[list[bool]] = [
        [line[col:col + 2] != "  " for col in range(0, width, 2)]
        for line in decoded
    ]
    # In a valid QR code, the border (quiet zone) is ALWAYS light (False).
    if grid[0][0]:
        grid = [[not cell for cell in row] for row in grid]
    # Trim all-light outer quiet-zone rows/cols so we get the exact NxN QR core.
    rows_with_ink = [r for r, row in enumerate(grid) if any(row)]
    if not rows_with_ink:
        return None
    r0, r1 = rows_with_ink[0], rows_with_ink[-1]
    cols_with_ink = [c for c in range(len(grid[0])) if any(grid[r][c] for r in range(r0, r1 + 1))]
    if not cols_with_ink:
        return None
    c0, c1 = cols_with_ink[0], cols_with_ink[-1]
    trimmed = [row[c0:c1 + 1] for row in grid[r0:r1 + 1]]
    size = len(trimmed)
    if size < 21 or any(len(row) != size for row in trimmed):
        return None
    return trimmed


def _is_qr_row_bytes(raw: bytes) -> bool:
    clean = raw.rstrip(b"\r\n")
    if len(clean) < 42:
        return False
    try:
        text = clean.decode("utf-8")
    except UnicodeDecodeError:
        text = clean.decode("cp437", errors="replace")
    return len(text) >= 42 and all(ch in (" ", "\u2588", "\u2580", "\u2584") for ch in text)


def download_pre_winter_maps(*,
                             base_dir: str | os.PathLike[str] | None = None,
                             game_path: str | os.PathLike[str] | None = None,
                             on_status=None,
                             on_qr=None,
                             on_progress=None,
                             cancel_event: threading.Event | None = None) -> dict:
    """Download build 6899 Midtown + Hideout maps into Dolly's cache via Steam QR.

    Callbacks (all optional, invoked from the worker thread):
    - ``on_status(message: str)``
    - ``on_qr(matrix: list[list[bool]])`` — square QR matrix ready to display
    - ``on_progress(fraction: float, detail: str)`` — ``0.0 .. 1.0``
    """
    exe = ensure_depot_downloader(base_dir=base_dir, on_status=on_status, cancel_event=cancel_event)
    dest_dir = maps_cache_dir(base_dir, game_path=game_path)
    dest_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(dir=str(dest_dir.parent), prefix=".maps-stage-") as stage_str:
        stage_dir = Path(stage_str)
        filelist = stage_dir / "filelist.txt"
        filelist.write_text("\n".join(PRE_WINTER_FILELIST) + "\n", encoding="utf-8")

        command = [
            str(exe),
            "-app", PRE_WINTER_APP_ID,
            "-depot", PRE_WINTER_DEPOT_ID,
            "-manifest", PRE_WINTER_MANIFEST_ID,
            "-filelist", str(filelist),
            "-dir", str(stage_dir / "out"),
            "-qr",
        ]
        if callable(on_status):
            on_status("Connecting to Steam for QR sign-in...")

        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        proc = subprocess.Popen(
            command,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            creationflags=flags,
        )

        # Watch cancel_event in a tiny helper thread so blocking readline unblocks immediately.
        stop_watch = threading.Event()
        if cancel_event is not None:
            def _cancel_watcher():
                while not stop_watch.is_set():
                    if cancel_event.wait(0.15):
                        try:
                            proc.terminate()
                        except OSError:
                            pass
                        return
            threading.Thread(target=_cancel_watcher, daemon=True, name="dolly-dd-cancel").start()

        qr_buffer: list[bytes] = []
        collecting_qr = False
        qr_emitted = False
        last_error_line = ""
        completed_files: set[str] = set()

        def _flush_qr():
            nonlocal qr_buffer, collecting_qr, qr_emitted
            if not qr_buffer:
                return
            matrix = parse_qr_lines(qr_buffer)
            qr_buffer = []
            collecting_qr = False
            if matrix is not None and callable(on_qr):
                qr_emitted = True
                on_qr(matrix)
                if callable(on_status):
                    on_status("Scan this QR code with the Steam Mobile App to authorize the download.")

        try:
            assert proc.stdout is not None
            for raw_line in iter(proc.stdout.readline, b""):
                if cancel_event is not None and cancel_event.is_set():
                    break
                if collecting_qr:
                    if _is_qr_row_bytes(raw_line):
                        qr_buffer.append(raw_line)
                        # DepotDownloader emits a square N-row QR block (2*N chars wide).
                        try:
                            sample = qr_buffer[0].rstrip(b"\r\n").decode("utf-8")
                        except UnicodeDecodeError:
                            sample = qr_buffer[0].rstrip(b"\r\n").decode("cp437", errors="replace")
                        expected_rows = len(sample) // 2
                        if expected_rows >= 21 and len(qr_buffer) >= expected_rows:
                            _flush_qr()
                        continue
                    _flush_qr()

                try:
                    line = raw_line.decode("utf-8")
                except UnicodeDecodeError:
                    line = raw_line.decode("cp437", errors="replace")
                stripped = line.strip()
                if not stripped:
                    continue
                lower = stripped.lower()

                if _QR_PROMPT in lower:
                    qr_buffer = []
                    collecting_qr = True
                    continue

                if "logged on" in lower or "got depot key" in lower or "downloading depot" in lower:
                    if callable(on_status):
                        on_status("Signed in. Downloading pre-winter Midtown & Hideout maps (~1.5 GB)...")
                    if callable(on_progress):
                        on_progress(0.01, "Preparing download...")
                    continue

                match = _PROGRESS_RE.match(stripped)
                if match:
                    pct = max(0.0, min(100.0, float(match.group(1))))
                    rel = match.group(2).replace("\\", "/")
                    name = rel.rsplit("/", 1)[-1]
                    if pct >= 99.9:
                        completed_files.add(name)
                    # DepotDownloader prints cumulative depot progress (0..100%).
                    if callable(on_progress):
                        on_progress(pct / 100.0, f"Downloading {name} ({pct:.1f}%)")
                    if callable(on_status):
                        on_status(f"Downloading {name} ({pct:.1f}%)...")
                    continue

                if any(word in lower for word in ("error", "failed", "denied", "expired", "timeout", "unable")):
                    last_error_line = stripped
            _flush_qr()
        finally:
            stop_watch.set()
            if proc.poll() is None:
                try:
                    proc.terminate()
                    proc.wait(timeout=3)
                except Exception:
                    try:
                        proc.kill()
                    except OSError:
                        pass

        if cancel_event is not None and cancel_event.is_set():
            raise InterruptedError("Download cancelled.")

        if proc.returncode != 0:
            detail = last_error_line or f"DepotDownloader exited with code {proc.returncode}."
            raise RuntimeError(f"Could not download pre-winter maps: {detail}")

        # Verify both expected VPKs arrived and have valid VPK headers.
        out_maps = stage_dir / "out" / "game" / "citadel" / "maps"
        staged: dict[str, Path] = {}
        for name in PRE_WINTER_MAPS:
            candidate = out_maps / name
            if not is_valid_vpk(candidate):
                raise RuntimeError(
                    f"Download finished without a valid {name}. "
                    "Make sure your Steam account owns Deadlock and try again."
                )
            staged[name] = candidate

        if callable(on_status):
            on_status("Moving verified pre-winter maps into Dolly's cache...")
        for name, src in staged.items():
            target = dest_dir / name
            temp_target = dest_dir / f".{name}.tmp"
            if temp_target.exists():
                temp_target.unlink()
            shutil.move(str(src), str(temp_target))
            os.replace(temp_target, target)

    if callable(on_progress):
        on_progress(1.0, "Pre-winter maps ready.")
    return cache_status(base_dir, game_path=game_path)
