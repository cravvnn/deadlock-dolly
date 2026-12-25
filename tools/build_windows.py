"""Build, inspect and smoke-test a portable Windows application. No publication."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime, timezone
from collections import deque
import argparse
import ast
import importlib.metadata
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from urllib.parse import urljoin, urlsplit

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from dolly import __version__
from dolly.launcher import UNLOCKER_SHA256
from release_files import release_set, sha256, source_files
from check_release_notes import validate_publish_body
from build_native import build_native, copy_native_runtime, ensure_replay_helpers, reject_game_binaries, verify_native_dll, verify_prebuilt_native
from fetch_ffmpeg import download as download_ffmpeg, stage as stage_ffmpeg

# First-party binaries compiled from this repository's source for code signing.
# Third-party binaries (FFmpeg, cvar_unlocker) are intentionally excluded.
SIGNABLE_FILES = (
    "Dolly.exe",
    "_internal/DollyApp.exe",
    "_internal/native/bin/win64/DollyNative.dll",
    "_internal/native/bin/win64/DollyGameAudio.exe",
    "_internal/native/bin/win64/DollyReplayIndex.exe",
    "_internal/native/bin/win64/DollyReplayTracks.exe",
    "_internal/native/bin/win64/DollyReplayServer.exe",
)

NATIVE_HASH_FIELDS = {
    "_internal/native/bin/win64/DollyNative.dll": "sha256",
    "_internal/native/bin/win64/DollyGameAudio.exe": "game_audio_sha256",
    "_internal/native/bin/win64/DollyReplayIndex.exe": "replay_index_sha256",
    "_internal/native/bin/win64/DollyReplayTracks.exe": "replay_tracks_sha256",
    "_internal/native/bin/win64/DollyReplayServer.exe": "replay_server_sha256",
}


def has_authenticode_signature(path: Path) -> bool:
    import pefile
    image = pefile.PE(str(path), fast_load=True)
    try:
        index = pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_SECURITY"]
        if index >= len(image.OPTIONAL_HEADER.DATA_DIRECTORY):
            return False
        entry = image.OPTIONAL_HEADER.DATA_DIRECTORY[index]
        return bool(entry.VirtualAddress and entry.Size)
    finally:
        image.close()


def stage_signable_files(bundle: Path, stage_dir: Path, meta: dict) -> Path:
    sign_input = stage_dir / "sign-input"
    if sign_input.exists():
        shutil.rmtree(sign_input)
    sign_input.mkdir(parents=True, exist_ok=True)
    staged_hashes = {}
    for rel in SIGNABLE_FILES:
        source = bundle / rel
        if not source.is_file():
            raise RuntimeError(f"Expected first-party binary missing before signing: {rel}")
        destination = sign_input / rel
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, destination)
        staged_hashes[rel] = sha256(destination)
    payload = dict(meta, signable_files=list(SIGNABLE_FILES), unsigned_sha256=staged_hashes)
    meta_path = stage_dir / "stage-meta.json"
    meta_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    return meta_path


def apply_signed_files(bundle: Path, signed_dir: Path, meta: dict, *, require_signed: bool = False) -> dict:
    signed_hashes = {}
    for rel in meta.get("signable_files", SIGNABLE_FILES):
        signed = signed_dir / rel
        if not signed.is_file() or signed.is_symlink():
            raise RuntimeError(f"Signed binary missing: {rel}")
        if require_signed and not has_authenticode_signature(signed):
            raise RuntimeError(f"Signed binary does not carry an Authenticode signature: {rel}")
        target = bundle / rel
        if not target.is_file():
            raise RuntimeError(f"Bundle target missing for signed binary: {rel}")
        shutil.copy2(signed, target)
        signed_hashes[rel] = sha256(target)

    native_meta_path = bundle / "_internal" / "native" / "build_info.json"
    if native_meta_path.is_file():
        native_meta = json.loads(native_meta_path.read_text(encoding="utf-8"))
        for rel, field in NATIVE_HASH_FIELDS.items():
            if rel in signed_hashes and (field in native_meta or field == "sha256"):
                native_meta[field] = signed_hashes[rel]
        if require_signed:
            native_meta["code_signed"] = True
        native_meta_path.write_text(json.dumps(native_meta, indent=2) + "\n", encoding="utf-8")
    return signed_hashes


def write_version(path: Path) -> None:
    version = tuple(int(v) for v in __version__.split("-", 1)[0].split(".")) + (0,)
    if len(version) != 4:
        raise ValueError("Expected major.minor.patch version")
    path.write_text(f'''VSVersionInfo(
  ffi=FixedFileInfo(filevers={version!r}, prodvers={version!r}, mask=0x3f,
      flags=0x2, OS=0x40004, fileType=0x1, subtype=0x0, date=(0, 0)),
  kids=[StringFileInfo([StringTable('040904B0', [
      StringStruct('FileDescription', 'Deadlock Dolly'),
      StringStruct('FileVersion', {__version__!r}),
      StringStruct('InternalName', 'Dolly'),
      StringStruct('OriginalFilename', 'Dolly.exe'),
      StringStruct('ProductName', 'Deadlock Dolly'),
      StringStruct('ProductVersion', {__version__!r}),
      StringStruct('LegalCopyright', 'Copyright 2026 Deadlock Dolly contributors')
  ])]), VarFileInfo([VarStruct('Translation', [1033, 1200])])]
)\n''', encoding="utf-8")


def check_executable(executable: Path, icon: Path) -> dict:
    import pefile
    image = pefile.PE(str(executable), fast_load=True)
    try:
        if image.FILE_HEADER.Machine != 0x8664 or image.OPTIONAL_HEADER.Subsystem != 2:
            raise ValueError("Dolly.exe must be a windowed x64 PE executable")
        image.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"]])
        embedded = set()
        group_found = False
        for kind in image.DIRECTORY_ENTRY_RESOURCE.entries:
            group_found |= kind.id == 14
            if kind.id == 3:
                for item in kind.directory.entries:
                    for language in item.directory.entries:
                        data = language.data.struct
                        embedded.add(image.get_data(data.OffsetToData, data.Size))
        raw = icon.read_bytes()
        reserved, kind, count = struct.unpack_from("<HHH", raw)
        if (reserved, kind) != (0, 1) or not count:
            raise ValueError("Invalid source ICO")
        for index in range(count):
            size, offset = struct.unpack_from("<II", raw, 6 + index * 16 + 8)
            if raw[offset:offset + size] not in embedded:
                raise ValueError(f"EXE is missing supplied icon frame {index + 1}")
        if not group_found:
            raise ValueError("EXE has no Windows icon group")
        return {"machine": "x64", "subsystem": "Windows GUI", "verified_icon_frames": count}
    finally:
        image.close()


def copy_runtime_licenses(destination: Path) -> None:
    destination.mkdir(parents=True, exist_ok=True)
    python_license = Path(sys.base_prefix) / "LICENSE.txt"
    if not python_license.is_file():
        raise RuntimeError("Python LICENSE.txt is missing; use the standard Windows Python 3.12 installation")
    shutil.copy2(python_license, destination / "Python-LICENSE.txt")
    distribution = importlib.metadata.distribution("pyinstaller")
    candidates = [file for file in (distribution.files or []) if file.name == "COPYING.txt"]
    if not candidates:
        raise RuntimeError("PyInstaller's COPYING.txt was not found in its installed distribution")
    shutil.copy2(distribution.locate_file(candidates[0]), destination / "PyInstaller-COPYING.txt")
    certifi_dist = importlib.metadata.distribution("certifi")
    certifi_licenses = [file for file in (certifi_dist.files or []) if file.name.lower().startswith("license")]
    if not certifi_licenses:
        raise RuntimeError("certifi's LICENSE was not found in its installed distribution")
    shutil.copy2(certifi_dist.locate_file(certifi_licenses[0]), destination / "certifi-LICENSE.txt")


def stage_user_guides(root: Path, bundle: Path) -> None:
    for source, name in (
        ("docs/VIDEO_AND_RESHADE.md", "Video_and_ReShade.md"),
        ("docs/LAYER_EXPORT.md", "LAYER_EXPORT.md"),
        ("docs/UPDATING.md", "Updating.md"),
        ("docs/SUPPORTED_CAMERA_CVARS.md", "Supported_Camera_Cvars.md"),
    ):
        base = "https://github.com/cravvnn/deadlock-dolly/blob/main/" + source

        def link(match: re.Match) -> str:
            target = match[2]
            if target.startswith("#") or urlsplit(target).scheme or target.startswith("//"):
                return match[0]
            return match[1] + urljoin(base, target) + (match[3] or "") + ")"

        text = (root / source).read_text(encoding="utf-8")
        text = re.sub(r"""(\]\()([^\s()]+)([ \t]+(?:"[^"]*"|'[^']*'))?\)""",
                      link, text)
        (bundle / name).write_text(text, encoding="utf-8")
    shutil.copy2(root / "docs/SUPPORTED_CAMERA_CVARS.json",
                 bundle / "Supported_Camera_Cvars.json")


def _test_modules(tests_dir: Path) -> list[str]:
    modules = []
    for path in sorted(tests_dir.rglob("test_*.py")):
        if "__pycache__" in path.parts:
            continue
        rel = path.relative_to(tests_dir.parent).with_suffix("")
        modules.append(".".join(rel.parts))
    return modules


def _splittable_tk_classes(path: Path) -> tuple[bool, list[str]]:
    """Return (uses_tkinter, test_class_names) if a module can be safely split by class."""
    text = path.read_text(encoding="utf-8-sig", errors="ignore")
    uses_tk = "tkinter" in text
    if not uses_tk:
        return False, []
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return uses_tk, []
    for node in tree.body:
        if isinstance(node, ast.FunctionDef) and node.name in ("load_tests", "setUpModule", "tearDownModule"):
            return uses_tk, []
    class_tests: dict[str, int] = {}
    class_bases: dict[str, list[str]] = {}
    for node in tree.body:
        if isinstance(node, ast.ClassDef):
            count = sum(1 for item in node.body if isinstance(item, ast.FunctionDef) and item.name.startswith("test_"))
            class_tests[node.name] = count
            class_bases[node.name] = [
                base.id for base in node.bases if isinstance(base, ast.Name)
            ]
    # Only split when no local base class defines test_* methods (avoids skipping inherited tests).
    for name, bases in class_bases.items():
        if any(class_tests.get(base, 0) > 0 for base in bases):
            return uses_tk, []
    test_classes = [name for name, count in class_tests.items() if count > 0]
    if 2 <= len(test_classes) <= 8:
        return uses_tk, test_classes
    return uses_tk, []


def _test_targets(root: Path, *, split_classes: bool = False,
                  shard_index: int = 1, shard_total: int = 1,
                  min_split_bytes: int = 25_000) -> list[str]:
    """Return ordered unittest targets (Tk UI tests first, then size descending)."""
    if shard_total < 1 or not 1 <= shard_index <= shard_total:
        raise ValueError("Shard must be in the form I/N with 1 <= I <= N")
    tests_dir = root / "tests"
    weighted: list[tuple[bool, int, str]] = []
    for module in _test_modules(tests_dir):
        path = root / (module.replace(".", "/") + ".py")
        size = path.stat().st_size
        uses_tk, classes = _splittable_tk_classes(path)
        if split_classes and classes and size >= min_split_bytes:
            per_class_size = max(1, size // len(classes))
            for cls in classes:
                weighted.append((uses_tk, per_class_size, f"{module}.{cls}"))
        else:
            weighted.append((uses_tk, size, module))
    weighted.sort(key=lambda item: (item[0], item[1], item[2]), reverse=True)
    ordered = [item[2] for item in weighted]
    if shard_total > 1:
        return ordered[shard_index - 1 :: shard_total]
    return ordered


def parse_shard(spec: str) -> tuple[int, int]:
    parts = spec.split("/", 1)
    if len(parts) != 2 or not parts[0].isdigit() or not parts[1].isdigit():
        raise ValueError(f"Invalid shard specification {spec!r}; expected I/N (e.g. 1/2)")
    index, total = int(parts[0]), int(parts[1])
    if total < 1 or not 1 <= index <= total:
        raise ValueError(f"Invalid shard specification {spec!r}; require 1 <= I <= N")
    return index, total


def run_regression_tests(root: Path, log_path: Path, *,
                         shard_index: int = 1, shard_total: int = 1) -> None:
    log_path.parent.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    environment["PYTHONIOENCODING"] = "utf-8"
    jobs = int(os.environ.get("DOLLY_TEST_JOBS", "1"))
    if not 1 <= jobs <= 32:
        raise ValueError("DOLLY_TEST_JOBS must be between 1 and 32")
    if jobs == 1 and shard_total == 1:
        try:
            with log_path.open("w", encoding="utf-8") as log:
                subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests", "-q"],
                               cwd=root, stdout=log, stderr=subprocess.STDOUT, check=True,
                               env=environment)
        except subprocess.CalledProcessError:
            with log_path.open(encoding="utf-8", errors="replace") as log:
                tail = "".join(deque(log, maxlen=150))
            print("Source regression tests failed. Last 150 log lines:\n" + tail,
                  file=sys.stderr, flush=True)
            print(f"Complete test log: {log_path}\n"
                  "On GitHub Actions, download the Windows-build-diagnostics artifact for tests.log.",
                  file=sys.stderr, flush=True)
            raise
        return

    tests_dir = root / "tests"
    existing_pypath = environment.get("PYTHONPATH", "")
    path_parts = [str(root), str(tests_dir)]
    if existing_pypath:
        path_parts.append(existing_pypath)
    environment["PYTHONPATH"] = os.pathsep.join(path_parts)

    targets = _test_targets(root, split_classes=shard_total > 1,
                            shard_index=shard_index, shard_total=shard_total)

    def _run_target(target: str) -> tuple[str, int, str]:
        proc = subprocess.run(
            [sys.executable, "-m", "unittest", target, "-q"],
            cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace", env=environment,
        )
        return target, proc.returncode, proc.stdout

    failures: list[tuple[str, int, str]] = []
    results: list[tuple[str, int, str]] = []
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        futures = [pool.submit(_run_target, target) for target in targets]
        for fut in as_completed(futures):
            res = fut.result()
            results.append(res)
            if res[1] != 0:
                failures.append(res)

    results.sort(key=lambda r: r[0])
    with log_path.open("w", encoding="utf-8") as log:
        for target, rc, out in results:
            log.write(f"=== {target} (exit {rc}) ===\n")
            log.write(out)
            if out and not out.endswith("\n"):
                log.write("\n")

    if failures:
        failures.sort(key=lambda r: r[0])
        for target, rc, out in failures:
            tail = "".join(deque(out.splitlines(keepends=True), maxlen=150))
            print(f"Source regression test target {target} failed (exit {rc}). Last 150 lines:\n{tail}",
                  file=sys.stderr, flush=True)
        print(f"Complete test log: {log_path}\n"
              "On GitHub Actions, download the Windows-build-diagnostics artifact for tests.log.",
              file=sys.stderr, flush=True)
        raise subprocess.CalledProcessError(failures[0][1], [sys.executable, "-m", "unittest", failures[0][0], "-q"])


def distribution_dir(output_dir: Path | None, version: str) -> Path:
    if output_dir is None:
        return ROOT / "dist"
    destination = Path(output_dir)
    for name in (f"Deadlock_Dolly_{version}_Windows_x64.zip",
                 f"Deadlock_Dolly_{version}_Source.zip", "SHA256SUMS.txt"):
        if (destination / name).exists():
            raise FileExistsError(f"Release output already exists: {destination / name}")
    return destination


def run_bundle_smoke(bundle: Path, checks: Path) -> None:
    (checks / "updater-smoke.json").unlink(missing_ok=True)
    subprocess.run([str(bundle / "Dolly.exe"), "--updater-self-test", str(checks / "updater-smoke.json")],
                   check=True, timeout=60)
    if not json.loads((checks / "updater-smoke.json").read_text()).get("passed"):
        raise RuntimeError("Embedded updater smoke test failed")
    print("Checking the actual EXE, icon and editor launch...", flush=True)
    with tempfile.TemporaryDirectory(prefix="Dolly portable smoke ") as temporary:
        temporary = Path(temporary)
        relocated = temporary / "App folder with spaces"
        shutil.copytree(bundle, relocated)
        report_path = checks / "windows-smoke.json"
        if report_path.exists():
            report_path.unlink()
        # Use the real Tk application with its root withdrawn. The visible
        # self-test is for manual diagnostics; build gates must not flash
        # windows or popups over whatever the maintainer is doing.
        result = subprocess.run([str(relocated / "Dolly.exe"), "--self-test-hidden", str(report_path)],
                                cwd=temporary, timeout=60)
        if result.returncode != 0 or not report_path.is_file():
            logs = relocated / "logs"
            if logs.exists():
                shutil.copytree(logs, checks / "failed-startup", dirs_exist_ok=True)
            raise RuntimeError("The packaged editor did not pass startup; inspect build/checks")
        smoke = json.loads(report_path.read_text())
        if not smoke.get("passed") or not smoke.get("frozen") or smoke.get("game_launched"):
            raise RuntimeError("Invalid packaged GUI smoke-test report")


def finalize_bundle(bundle: Path, dist: Path, checks: Path, *,
                    pyinstaller_version: str, pe_report: dict,
                    native_abi: int, native_sha256: str, native_report: dict,
                    code_signed: bool) -> int:
    reject_game_binaries(bundle)
    dll = bundle / "_internal" / "third_party" / "cvar_unlocker" / "bin" / "win64" / "server.dll"
    if sha256(dll) != UNLOCKER_SHA256:
        raise RuntimeError("The official unlocker changed during packaging")
    run_bundle_smoke(bundle, checks)
    info = {"version": __version__, "built_utc": datetime.now(timezone.utc).isoformat(),
            "python": platform.python_version(), "pyinstaller": pyinstaller_version,
            "executable": pe_report, "bundle_gui_smoke_passed": True,
            "game_runtime_verified": False, "code_signed": code_signed,
            "unlocker_sha256": UNLOCKER_SHA256,
            "native_bridge": {"abi": native_abi, "sha256": native_sha256,
                              "pe": native_report, "game_runtime_verified": False}}
    (bundle / "BUILD_INFO.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    from dolly.updater import write_manifest
    write_manifest(bundle, __version__)
    windows_zip, sources = release_set(bundle, ROOT, dist, __version__)
    print(f"Ready: {windows_zip}\nSource: {sources}\nNothing was uploaded or published.")
    return 0


def finalize_signed_release(signed_dir: Path, bundle: Path, stage_meta_path: Path,
                            output_dir: Path | None = None, *, require_signed: bool = False) -> int:
    notes = ROOT / "docs" / f"RELEASE_NOTES_{__version__}.md"
    validate_publish_body(notes.read_text(encoding="utf-8-sig"), __version__)
    dist = distribution_dir(output_dir, __version__)
    source_files(ROOT)
    meta = json.loads(stage_meta_path.read_text(encoding="utf-8"))
    if meta.get("version") != __version__:
        raise RuntimeError(f"Staged version {meta.get('version')} does not match {__version__}")
    signed_hashes = apply_signed_files(bundle, signed_dir, meta, require_signed=require_signed)
    pe_report = check_executable(bundle / "Dolly.exe", ROOT / "assets" / "dolly.ico")
    native_report = verify_native_dll(bundle / "_internal" / "native" / "bin" / "win64" / "DollyNative.dll")
    checks = ROOT / "build" / "checks"
    checks.mkdir(parents=True, exist_ok=True)
    return finalize_bundle(
        bundle, dist, checks,
        pyinstaller_version=str(meta["pyinstaller"]),
        pe_report=pe_report,
        native_abi=int(meta["native_abi"]),
        native_sha256=signed_hashes["_internal/native/bin/win64/DollyNative.dll"],
        native_report=native_report,
        code_signed=bool(require_signed),
    )


def main(output_dir: Path | None = None, *, stage_unsigned: Path | None = None,
         skip_tla: bool = False, skip_tests: bool = False, skip_native: bool = False,
         skip_pre_sign_smoke: bool = False) -> int:
    if sys.platform != "win32" or struct.calcsize("P") != 8 or platform.machine().lower() not in {"amd64", "x86_64"}:
        raise RuntimeError("Build Dolly.exe on Windows x64 or use the included GitHub Actions workflow")
    if sys.version_info[:2] != (3, 12):
        raise RuntimeError("Use 64-bit Python 3.12 with Tcl/Tk for this release build")
    if skip_pre_sign_smoke and stage_unsigned is None:
        raise ValueError("--skip-pre-sign-smoke is only valid with --stage-unsigned (post-sign smoke still runs)")
    import PyInstaller
    import tkinter
    required = re.search(r"^pyinstaller==([^\s]+)", (ROOT / "requirements-build.txt").read_text(), re.M)[1]
    if PyInstaller.__version__ != required:
        raise RuntimeError("Install the pinned requirements-build.txt in the build environment")
    notes = ROOT / "docs" / f"RELEASE_NOTES_{__version__}.md"
    validate_publish_body(notes.read_text(encoding="utf-8-sig"), __version__)
    dist = distribution_dir(output_dir, __version__)
    source_files(ROOT)
    build = ROOT / "build"
    checks = build / "checks"
    checks.mkdir(parents=True, exist_ok=True)
    if not skip_tla:
        print("Checking source models and mutants...", flush=True)
        with (checks / "tla.jsonl").open("w", encoding="utf-8") as log:
            subprocess.run([sys.executable, str(ROOT / "tools" / "check_tla.py"), "--json"],
                           cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True)
    if skip_native:
        print("Verifying staged native runtime and replay helpers...", flush=True)
        native_info = verify_prebuilt_native(ROOT)
    else:
        ensure_replay_helpers(ROOT)
        native_info = build_native(ROOT)
    for field in ("replay_index_sha256", "replay_tracks_sha256", "replay_server_sha256"):
        if not native_info.get(field):
            raise RuntimeError(f"Missing required first-party replay helper hash: {field}")
    if not skip_tests:
        print("Checking source regressions...", flush=True)
        run_regression_tests(ROOT, checks / "tests.log")
    write_version(build / "windows-version.txt")
    print("Building the windowed executable and bundled runtime...", flush=True)
    subprocess.run([sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean",
                    "--distpath", str(build / "frozen"), "--workpath", str(build / "pyinstaller"),
                    str(ROOT / "packaging" / "dolly.spec")], cwd=ROOT, check=True)
    bundle = build / "frozen" / "DeadlockDolly"
    if bundle.exists():
        if not bundle.resolve().is_relative_to(ROOT.resolve()) or bundle.is_symlink() or bundle.is_junction():
            raise RuntimeError("Unexpected bundle cleanup path")
        shutil.rmtree(bundle)
    shutil.copytree(build / "frozen/DollyAppRuntime", bundle / "_internal")
    print("Building Dolly.exe with embedded startup/update recovery...", flush=True)
    subprocess.run([sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean", "--onefile", "--windowed", "--noupx",
                    "--name", "Dolly", "--paths", str(ROOT), "--distpath", str(build / "bootstrap"),
                    "--workpath", str(build / "bootstrap-work"), "--specpath", str(build / "bootstrap-spec"),
                    "--icon", str(ROOT / "assets/dolly.ico"), "--version-file", str(build / "windows-version.txt"),
                    "--add-data", str(ROOT / "assets/dolly.ico") + ";assets",
                    str(ROOT / "packaging/bootstrap_entrypoint.py")], cwd=ROOT, check=True)
    shutil.copy2(build / "bootstrap/Dolly.exe", bundle / "Dolly.exe")
    third_party = bundle / "_internal" / "third_party"
    shutil.copytree(ROOT / "third_party", third_party, dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("ffmpeg", "libdeflate", "openexr_core"))
    print("Staging bundled FFmpeg (LGPL)...", flush=True)
    ffmpeg_archive = download_ffmpeg(ROOT / "build" / "ffmpeg-cache")
    stage_ffmpeg(ffmpeg_archive, third_party / "ffmpeg")
    dll = third_party / "cvar_unlocker" / "bin" / "win64" / "server.dll"
    if sha256(dll) != UNLOCKER_SHA256:
        raise RuntimeError("The official unlocker changed during packaging")
    copy_runtime_licenses(third_party / "notices")
    native_report = copy_native_runtime(ROOT, bundle / "_internal" / "native")
    shutil.copy2(ROOT / "native" / "vendor" / "minhook" / "LICENSE.txt",
                 third_party / "notices" / "MinHook-LICENSE.txt")
    shutil.copy2(ROOT / "native" / "vendor" / "imgui" / "LICENSE.txt",
                 third_party / "notices" / "Dear-ImGui-LICENSE.txt")
    shutil.copy2(ROOT / "native" / "vendor" / "reshade" / "LICENSE.md",
                 third_party / "notices" / "ReShade-API-LICENSE.md")
    stage_user_guides(ROOT, bundle)
    release_notes = ROOT / "docs" / f"RELEASE_NOTES_{__version__}.md"
    if release_notes.is_file():
        shutil.copy2(release_notes, bundle / "Release_Notes.md")
    shutil.copy2(ROOT / "LICENSE.txt", bundle / "LICENSE.txt")
    shutil.copy2(ROOT / "CREDITS.md", bundle / "_internal" / "CREDITS.md")
    shutil.copy2(ROOT / "packaging" / "Portable_Start_Here.txt", bundle / "Start_Here.txt")
    shutil.copytree(ROOT / "examples", bundle / "examples", dirs_exist_ok=True)
    reject_game_binaries(bundle)
    executable = bundle / "Dolly.exe"
    pe_report = check_executable(executable, ROOT / "assets" / "dolly.ico")
    if stage_unsigned is not None:
        if not skip_pre_sign_smoke:
            run_bundle_smoke(bundle, checks)
        meta_path = stage_signable_files(bundle, stage_unsigned, {
            "version": __version__,
            "pyinstaller": PyInstaller.__version__,
            "native_abi": native_info["abi"],
            "bundle_dir": str(bundle),
        })
        print(f"Staged unsigned first-party binaries for signing: {stage_unsigned / 'sign-input'}\nMetadata: {meta_path}")
        return 0
    return finalize_bundle(
        bundle, dist, checks,
        pyinstaller_version=PyInstaller.__version__,
        pe_report=pe_report,
        native_abi=native_info["abi"],
        native_sha256=native_info["sha256"],
        native_report=native_report,
        code_signed=False,
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, help="Save release files in a separate directory")
    parser.add_argument("--stage-unsigned", type=Path,
                        help="Stage unsigned first-party binaries for CI signing instead of packing ZIPs")
    parser.add_argument("--finalize-signed", type=Path,
                        help="Overlay signed binaries from this directory into the staged bundle and pack ZIPs")
    parser.add_argument("--bundle-dir", type=Path, default=ROOT / "build" / "frozen" / "DeadlockDolly",
                        help="Staged bundle directory used with --finalize-signed")
    parser.add_argument("--stage-meta", type=Path,
                        help="Path to stage-meta.json produced by --stage-unsigned")
    parser.add_argument("--require-signed", action="store_true",
                        help="Require every overlaid binary to carry an Authenticode signature")
    parser.add_argument("--run-tests", action="store_true",
                        help="Run only the parallel Python regression test suite and exit")
    parser.add_argument("--shard", default="1/1",
                        help="Test shard I/N used with --run-tests (e.g. 1/2)")
    parser.add_argument("--test-log", type=Path, default=ROOT / "build" / "checks" / "tests.log",
                        help="Log file path used with --run-tests")
    parser.add_argument("--skip-tla", action="store_true",
                        help="Skip TLA+ model checks when verified by an upstream CI job")
    parser.add_argument("--skip-tests", action="store_true",
                        help="Skip Python regression tests when verified by an upstream CI job")
    parser.add_argument("--skip-native", action="store_true",
                        help="Use prebuilt native runtime and replay helpers verified from CI artifacts")
    parser.add_argument("--skip-pre-sign-smoke", action="store_true",
                        help="Skip duplicate unsigned GUI smoke before signing (authoritative post-sign smoke still runs)")
    arguments = parser.parse_args()
    if arguments.stage_unsigned and arguments.finalize_signed:
        parser.error("Use either --stage-unsigned or --finalize-signed, not both")
    if arguments.skip_pre_sign_smoke and not arguments.stage_unsigned:
        parser.error("--skip-pre-sign-smoke requires --stage-unsigned")
    try:
        # On headless CI runners, --run-tests does not need a private desktop
        # (whose BELOW_NORMAL priority and CreateDesktopW session add ~30% overhead).
        if not (arguments.run_tests and os.environ.get("CI") == "true"):
            from build_desktop import isolate_build
            status = isolate_build()
            if status is not None:
                raise SystemExit(status)
        if arguments.run_tests:
            shard_index, shard_total = parse_shard(arguments.shard)
            run_regression_tests(ROOT, arguments.test_log,
                                 shard_index=shard_index, shard_total=shard_total)
            print(f"Python regression tests passed (shard {shard_index}/{shard_total}).")
            raise SystemExit(0)
        if arguments.finalize_signed is not None:
            meta_path = arguments.stage_meta or (arguments.finalize_signed.parent / "stage-meta.json")
            raise SystemExit(finalize_signed_release(
                arguments.finalize_signed, arguments.bundle_dir, meta_path,
                arguments.output_dir, require_signed=arguments.require_signed,
            ))
        raise SystemExit(main(
            arguments.output_dir,
            stage_unsigned=arguments.stage_unsigned,
            skip_tla=arguments.skip_tla,
            skip_tests=arguments.skip_tests,
            skip_native=arguments.skip_native,
            skip_pre_sign_smoke=arguments.skip_pre_sign_smoke,
        ))
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        print(f"Build failed: {error}", file=sys.stderr)
        raise SystemExit(1)
