"""Stage a finished GitHub Actions Windows build into the local ``dist`` folder.

Downloads the ``Deadlock-Dolly-Windows-x64`` artifact from a successful
``windows.yml`` run of an exact pushed commit, checks ``SHA256SUMS.txt`` and the
version inside both ZIPs, then writes ``<dist-root>/<version>-<YYYYMMDD>/`` with
the Windows ZIP, the Source ZIP, ``SHA256SUMS.txt`` and ``Release_Description.md``
(``docs/RELEASE_NOTES_<version>.md`` at that commit).

Read-only toward GitHub: it never tags, releases, uploads or publishes anything.
An existing destination is refused unless ``--replace`` is given; the old folder
is then moved aside to ``<name>.superseded-<time>``, never deleted.

    python tools/stage_ci_release.py --commit <sha> [--run <id>] [--dist-root <dir>]
"""
from __future__ import annotations

import argparse
from datetime import datetime
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from release_files import sha256  # noqa: E402

ARTIFACT = "Deadlock-Dolly-Windows-x64"
WORKFLOW = "windows.yml"


def _run(args: list[str]) -> str:
    result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True,
                            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if result.returncode != 0:
        raise RuntimeError((result.stderr or result.stdout or f"{args[0]} failed").strip())
    return result.stdout


def release_names(version: str) -> tuple[str, str]:
    return f"Deadlock_Dolly_{version}_Windows_x64.zip", f"Deadlock_Dolly_{version}_Source.zip"


def verify_artifact(folder: Path, version: str) -> list[Path]:
    """Check a downloaded artifact folder; return the files to stage."""
    windows, source = (folder / name for name in release_names(version))
    sums = folder / "SHA256SUMS.txt"
    for path in (windows, source, sums):
        if not path.is_file():
            raise ValueError(f"The CI artifact is missing {path.name}")
    listed = {}
    for line in sums.read_text(encoding="utf-8").splitlines():
        if line.strip():
            digest, name = line.split(None, 1)
            listed[name.strip().lstrip("*")] = digest.lower()
    for path in (windows, source):
        if listed.get(path.name) != sha256(path):
            raise ValueError(f"SHA256SUMS.txt does not match {path.name}")
    with zipfile.ZipFile(windows) as archive:
        broken = archive.testzip()
        if broken:
            raise ValueError(f"Corrupt entry in the Windows ZIP: {broken}")
        native = json.loads(archive.read("DeadlockDolly/_internal/native/build_info.json"))
        if native.get("version") != version:
            raise ValueError(f"The Windows ZIP was built as {native.get('version')}, not {version}")
    with zipfile.ZipFile(source) as archive:
        if f'"{version}"' not in archive.read("dolly/__init__.py").decode("utf-8"):
            raise ValueError(f"The Source ZIP is not version {version}")
    return [windows, source, sums]


def find_run(commit: str) -> str:
    runs = json.loads(_run(["gh", "run", "list", "--workflow", WORKFLOW, "--limit", "30",
                            "--json", "databaseId,headSha,status,conclusion"]))
    done = [r for r in runs if r["headSha"] == commit and r["status"] == "completed"
            and r["conclusion"] == "success"]
    if not done:
        raise RuntimeError(f"No successful {WORKFLOW} run for {commit[:12]} yet")
    return str(done[0]["databaseId"])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--commit", required=True, help="exact pushed commit the CI run built")
    parser.add_argument("--run", help=f"{WORKFLOW} run id (default: newest successful run for --commit)")
    parser.add_argument("--dist-root", type=Path, default=ROOT / "dist", help="folder that holds dist builds")
    parser.add_argument("--date", default=datetime.now().strftime("%Y%m%d"), help="folder date suffix")
    parser.add_argument("--replace", action="store_true", help="move an existing destination aside first")
    args = parser.parse_args(argv)

    commit = _run(["git", "rev-parse", args.commit]).strip()
    run_id = args.run or find_run(commit)
    info = json.loads(_run(["gh", "run", "view", run_id, "--json", "headSha,conclusion,url"]))
    if info["headSha"] != commit or info["conclusion"] != "success":
        raise SystemExit(f"Run {run_id} is {info['conclusion']} for {info['headSha'][:12]}, "
                         f"not a successful build of {commit[:12]}")
    init = _run(["git", "show", f"{commit}:dolly/__init__.py"])
    version = re.search(r'__version__ = "([^"]+)"', init).group(1)
    notes = _run(["git", "show", f"{commit}:docs/RELEASE_NOTES_{version}.md"])
    dest = args.dist_root / f"{version}-{args.date}"
    if dest.exists() and not args.replace:
        raise SystemExit(f"{dest} already exists; pass --replace to move it aside")

    with tempfile.TemporaryDirectory(prefix="dolly-ci-") as temp:
        download = Path(temp)
        _run(["gh", "run", "download", run_id, "-n", ARTIFACT, "-D", str(download)])
        try:
            files = verify_artifact(download, version)
        except ValueError as error:
            raise SystemExit(str(error))
        if dest.exists():
            aside = dest.with_name(f"{dest.name}.superseded-{datetime.now():%H%M%S}")
            dest.rename(aside)
            print("Moved the previous folder aside:", aside)
        dest.mkdir(parents=True)
        for path in files:
            shutil.copy2(path, dest / path.name)
        (dest / "Release_Description.md").write_text(notes, encoding="utf-8", newline="\n")

    print(f"Staged CI run {run_id} ({info['url']}) for {commit[:12]} -> {dest}")
    for path in sorted(dest.iterdir()):
        print(f"  {sha256(path)}  {path.name}  ({path.stat().st_size} bytes)")
    print("Nothing was tagged, uploaded or published.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
