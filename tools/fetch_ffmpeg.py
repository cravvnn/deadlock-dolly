"""Stage the pinned LGPL FFmpeg runtime used by Dolly's external encoder.

The release build downloads this archive once, verifies its SHA-256 and copies
``ffmpeg.exe`` plus the shared ``av*`` DLLs and license notices into the
application's private ``third_party/ffmpeg`` folder. The binary is never
committed to source control and is not part of the source archive.

The pinned build is an LGPL (no GPL components) shared build. It provides the
hardware encoders Dolly exposes (NVENC, Quick Sync, AMF), the Media Foundation
wrapper and the lossless FFV1 muxer, but not libx264/libx265, whose GPL license
would change the distribution terms.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import sys
import tempfile
import urllib.request
import zipfile

from release_files import sha256

URL = ("https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/"
       "autobuild-2026-11-28-13-45/"
       "ffmpeg-n8.1.3-1004-g8524289d26-win64-lgpl-shared-8.1.zip")
SHA256 = "2e38ba854a985c50a7aa75ddff5a7390fb5eadb541854a5e70636eccfdbfdcd3"
ARCHIVE_NAME = "ffmpeg-n8.1.3-1004-g8524289d26-win64-lgpl-shared-8.1.zip"


def download(cache: Path) -> Path:
    """Return the verified archive, downloading it to ``cache`` if needed."""
    cache = Path(cache)
    cache.mkdir(parents=True, exist_ok=True)
    archive = cache / ARCHIVE_NAME
    try:
        if archive.is_file() and sha256(archive) == SHA256:
            return archive
    except OSError:
        pass
    print(f"Downloading FFmpeg: {ARCHIVE_NAME}", flush=True)
    with tempfile.NamedTemporaryFile(dir=cache, suffix=".part", delete=False) as handle:
        temporary = Path(handle.name)
    try:
        request = urllib.request.Request(URL, headers={"User-Agent": "DeadlockDolly-build"})
        with urllib.request.urlopen(request, timeout=300) as response, temporary.open("wb") as output:
            shutil.copyfileobj(response, output, length=1024 * 1024)
        if sha256(temporary) != SHA256:
            raise RuntimeError("The downloaded FFmpeg archive failed its SHA-256 check.")
        temporary.replace(archive)
    finally:
        temporary.unlink(missing_ok=True)
    return archive


def _extract(package: zipfile.ZipFile, name: str, target: Path) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    with package.open(name) as source, target.open("wb") as output:
        shutil.copyfileobj(source, output, length=1024 * 1024)


def stage(archive: Path, destination: Path) -> Path:
    """Extract ffmpeg.exe, its DLLs and notices into ``destination``."""
    destination = Path(destination)
    binary_dir = destination / "bin"
    notice_dir = destination / "notices"
    for folder in (binary_dir, notice_dir):
        if folder.exists():
            shutil.rmtree(folder)
        folder.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive) as package:
        for name in package.namelist():
            normalized = name.replace("\\", "/")
            if normalized.endswith("/"):
                continue
            lower = normalized.lower()
            if "bin/" in normalized:
                tail = normalized.rsplit("bin/", 1)[1]
                if "/" not in tail and tail.lower().endswith((".exe", ".dll")):
                    if tail.lower() == "ffmpeg.exe" or tail.lower().endswith(".dll"):
                        _extract(package, name, binary_dir / tail)
            elif any(word in lower for word in ("license", "copying", "notice")):
                _extract(package, name, notice_dir / Path(normalized).name)
    if not (binary_dir / "ffmpeg.exe").is_file():
        raise RuntimeError("The FFmpeg archive did not contain ffmpeg.exe.")
    return destination


def main(argv=None) -> int:
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description="Stage the pinned LGPL FFmpeg build")
    parser.add_argument("--destination", required=True)
    parser.add_argument("--cache", default=str(root / "build" / "ffmpeg-cache"))
    args = parser.parse_args(argv)
    archive = download(Path(args.cache))
    stage(archive, Path(args.destination))
    print("FFmpeg staged in " + str(Path(args.destination)))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError) as error:
        print(f"FFmpeg staging failed: {error}", file=sys.stderr)
        raise SystemExit(1)
