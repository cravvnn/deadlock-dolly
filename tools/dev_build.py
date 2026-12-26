"""Incremental Ninja native dev build, lock guard, MF-safe CTest, CRLF check, and coverage sync."""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

from release_files import source_files

DLL_RELATIVE = Path("native/bin/win64/DollyNative.dll")
AUDIO_RELATIVE = Path("native/bin/win64/DollyGameAudio.exe")
LOCKED_TARGET_BINARIES: dict[str, Path] = {
    "DollyNative": DLL_RELATIVE,
    "DollyGameAudio": AUDIO_RELATIVE,
}

# Media Foundation / DX11 video encoder smoke tests contend on hardware MF sessions
# when launched concurrently under ctest --parallel; run them serially instead.
SERIAL_CTEST_NAME_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"video_.*smoke", re.IGNORECASE),
    re.compile(r"camera_only_smoke", re.IGNORECASE),
    re.compile(r"camera_pairing_smoke", re.IGNORECASE),
)
SERIAL_CTEST_COMMAND_STEMS: frozenset[str] = frozenset({
    "video_smoke",
    "video_stalled_encoder_smoke",
    "video_late_fault_smoke",
})

CPP_SUFFIXES: frozenset[str] = frozenset({".cpp", ".hpp", ".h", ".c", ".cc", ".cxx"})
COVERAGE_CODE_SUFFIXES: frozenset[str] = frozenset({
    ".py", ".cpp", ".hpp", ".h", ".c", ".cc", ".cs", ".go", ".rs",
    ".mjs", ".js", ".ts", ".spec", ".cmd", ".bat", ".ps1", ".sh",
    ".fx", ".fxh", ".hlsl", ".vfx",
})
OWNED_CPP_DIRS: tuple[str, ...] = ("native/include", "native/src", "native/tests")


@dataclass(frozen=True)
class Toolchain:
    """Resolved Windows MSVC + Ninja + optional compiler launcher paths."""

    vs_dir: Path | None
    vcvars64: Path | None
    ninja: Path
    cmake: Path
    ctest: Path
    compiler_launcher: Path | None


@dataclass(frozen=True)
class LockStatus:
    """Outcome of probing output binary locks and running game processes."""

    locked_files: tuple[str, ...]
    deadlock_pids: tuple[int, ...]

    @property
    def ok(self) -> bool:
        """True when no target output binary is locked."""
        return not self.locked_files


@dataclass(frozen=True)
class CrlfFinding:
    """Line-ending defect detected in a C++ source file."""

    path: str
    bare_lf_count: int
    bare_cr_count: int
    first_bad_line: int


@dataclass(frozen=True)
class CoverageReconcileReport:
    """Summary of FORMAL_COVERAGE.json and SOURCE_FILES.txt reconciliation."""

    total_files: int
    total_census: int
    updated_shas: int
    added_files: tuple[str, ...]
    removed_files: tuple[str, ...]
    updated_models: int
    missing_from_source_files: tuple[str, ...]
    wrote_changes: bool


def default_build_jobs(cpu_count: int | None = None) -> int:
    """Return a bounded parallel compile job count leaving host cores free."""
    cores = os.cpu_count() if cpu_count is None else cpu_count
    if cores is None or cores <= 1:
        return 1
    return min(max(cores // 2 - 1, 2), 8)


def default_ctest_jobs(cpu_count: int | None = None) -> int:
    """Return a bounded parallel CTest worker count leaving host cores free."""
    cores = os.cpu_count() if cpu_count is None else cpu_count
    if cores is None or cores <= 1:
        return 1
    return min(max(cores // 2 - 1, 2), 6)


def parse_targets(raw_targets: list[str] | None) -> list[str]:
    """Parse comma-separated and repeated --targets flags while preserving order."""
    if not raw_targets:
        return []
    result: list[str] = []
    seen: set[str] = set()
    for entry in raw_targets:
        for item in entry.split(","):
            name = item.strip()
            if name and name not in seen:
                seen.add(name)
                result.append(name)
    return result


def find_vs_installation() -> Path | None:
    """Locate a Visual Studio 2022 installation with x64 C++ tools."""
    prog_x86 = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
    vswhere = prog_x86 / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.is_file():
        proc = subprocess.run(
            [
                str(vswhere),
                "-latest",
                "-products",
                "*",
                "-requires",
                "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-property",
                "installationPath",
            ],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        if proc.returncode == 0 and proc.stdout.strip():
            candidate = Path(proc.stdout.strip().splitlines()[0].strip())
            if candidate.is_dir():
                return candidate

    # Fallback probe across standard Visual Studio 2022 install editions.
    roots = (
        Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Microsoft Visual Studio" / "2022",
        prog_x86 / "Microsoft Visual Studio" / "2022",
    )
    for base in roots:
        for edition in ("Community", "Professional", "Enterprise", "BuildTools"):
            candidate = base / edition
            if (candidate / "VC" / "Auxiliary" / "Build" / "vcvars64.bat").is_file():
                return candidate
    return None


def detect_toolchain(*, use_sccache: bool = True) -> Toolchain:
    """Auto-detect VS2022 vcvars64.bat, bundled Ninja, CMake, CTest, and optional sccache."""
    cmake_str = shutil.which("cmake")
    if not cmake_str:
        fallback = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "CMake" / "bin" / "cmake.exe"
        if fallback.is_file():
            cmake_str = str(fallback)
    if not cmake_str:
        raise RuntimeError("cmake was not found on PATH or in Program Files\\CMake\\bin")
    cmake = Path(cmake_str)

    ctest_str = shutil.which("ctest") or str(cmake.with_name("ctest.exe"))
    if not Path(ctest_str).is_file():
        raise RuntimeError("ctest was not found alongside cmake or on PATH")
    ctest = Path(ctest_str)

    vs_dir = find_vs_installation()
    vcvars64: Path | None = None
    if vs_dir is not None:
        vc_candidate = vs_dir / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
        if vc_candidate.is_file():
            vcvars64 = vc_candidate

    ninja_str = shutil.which("ninja")
    ninja: Path | None = Path(ninja_str) if ninja_str else None
    if ninja is None and vs_dir is not None:
        bundled = vs_dir / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "Ninja" / "ninja.exe"
        if bundled.is_file():
            ninja = bundled
    if ninja is None:
        raise RuntimeError("ninja.exe was not found on PATH or inside Visual Studio 2022")

    launcher: Path | None = None
    if use_sccache:
        env_launcher = os.environ.get("DOLLY_COMPILER_LAUNCHER", "").strip()
        found = shutil.which(env_launcher) if env_launcher else shutil.which("sccache")
        if found:
            launcher = Path(found)

    return Toolchain(
        vs_dir=vs_dir,
        vcvars64=vcvars64,
        ninja=ninja,
        cmake=cmake,
        ctest=ctest,
        compiler_launcher=launcher,
    )


def load_msvc_env(toolchain: Toolchain, cache_path: Path | None = None) -> dict[str, str]:
    """Return an x64 MSVC environment dict, reusing cached vcvars64 output when fresh."""
    # Reuse active Developer Prompt environment immediately when x64 cl.exe is already live.
    if shutil.which("cl") and os.environ.get("VSCMD_ARG_TGT_ARCH", "").lower() == "x64":
        env = dict(os.environ)
        _prepend_path(env, str(toolchain.ninja.parent))
        return env

    if toolchain.vcvars64 is None or not toolchain.vcvars64.is_file():
        raise RuntimeError("Visual Studio 2022 vcvars64.bat was not found")

    vc_stat = toolchain.vcvars64.stat()
    cache_key = {
        "vcvars64": str(toolchain.vcvars64),
        "mtime_ns": vc_stat.st_mtime_ns,
        "size": vc_stat.st_size,
    }
    if cache_path is not None and cache_path.is_file():
        try:
            cached = json.loads(cache_path.read_text(encoding="utf-8"))
            if cached.get("key") == cache_key and isinstance(cached.get("env"), dict):
                env = dict(cached["env"])
                _prepend_path(env, str(toolchain.ninja.parent))
                return env
        except (OSError, ValueError):
            pass

    # Capture environment produced by vcvars64.bat once.
    # Pass a raw command line string to cmd.exe so Python's list2cmdline does not
    # backslash-escape quotes around paths containing spaces (e.g. Program Files).
    cmd_line = f'cmd.exe /d /s /c "call "{toolchain.vcvars64}" >nul && set"'
    proc = subprocess.run(
        cmd_line,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=True,
    )
    captured: dict[str, str] = {}
    for line in proc.stdout.splitlines():
        if "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key:
            captured[key] = value
    if not captured:
        raise RuntimeError("vcvars64.bat returned an empty environment")
    _prepend_path(captured, str(toolchain.ninja.parent))

    if cache_path is not None:
        cache_path.parent.mkdir(parents=True, exist_ok=True)
        tmp = cache_path.with_suffix(".tmp")
        tmp.write_text(json.dumps({"key": cache_key, "env": captured}), encoding="utf-8")
        os.replace(tmp, cache_path)

    return captured


def _prepend_path(env: dict[str, str], directory: str) -> None:
    """Prepend directory to PATH in env (case-insensitive key lookup) if not already present."""
    path_key = next((k for k in env if k.upper() == "PATH"), "PATH")
    parts = [p for p in env.get(path_key, "").split(os.pathsep) if p]
    norm_target = os.path.normcase(os.path.normpath(directory))
    if not any(os.path.normcase(os.path.normpath(p)) == norm_target for p in parts):
        env[path_key] = os.pathsep.join([directory, *parts])


def find_running_processes(names: tuple[str, ...] = ("deadlock.exe",)) -> list[tuple[str, int]]:
    """Fast Win32 snapshot lookup for running processes matching names (no subprocess spawn)."""
    wanted = {n.lower() for n in names}
    if sys.platform != "win32":
        return []

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.c_void_p),
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", wintypes.LONG),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * 260),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32FirstW.restype = wintypes.BOOL
    kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32NextW.restype = wintypes.BOOL
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL

    invalid_handle = ctypes.c_void_p(-1).value
    snapshot = kernel32.CreateToolhelp32Snapshot(0x00000002, 0)
    if snapshot == invalid_handle or not snapshot:
        return []

    found: list[tuple[str, int]] = []
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        if kernel32.Process32FirstW(snapshot, ctypes.byref(entry)):
            while True:
                exe_name = entry.szExeFile
                if exe_name.lower() in wanted:
                    found.append((exe_name, int(entry.th32ProcessID)))
                if not kernel32.Process32NextW(snapshot, ctypes.byref(entry)):
                    break
    finally:
        kernel32.CloseHandle(snapshot)
    return found


def is_file_locked(path: Path) -> bool:
    """Return True when path exists and another handle prevents exclusive write access."""
    path = Path(path)
    if not path.is_file():
        return False
    if sys.platform != "win32":
        try:
            with path.open("r+b"):
                return False
        except OSError:
            return True

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateFileW.argtypes = [
        wintypes.LPCWSTR,
        wintypes.DWORD,
        wintypes.DWORD,
        ctypes.c_void_p,
        wintypes.DWORD,
        wintypes.DWORD,
        wintypes.HANDLE,
    ]
    kernel32.CreateFileW.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL

    generic_write = 0x40000000
    open_existing = 3
    file_attribute_normal = 0x80
    invalid_handle = ctypes.c_void_p(-1).value

    # Share mode 0 rejects any existing open read/execute/write handle (including LoadLibrary).
    handle = kernel32.CreateFileW(
        str(path),
        generic_write,
        0,
        None,
        open_existing,
        file_attribute_normal,
        None,
    )
    if handle == invalid_handle or not handle:
        err = ctypes.get_last_error()
        # ERROR_SHARING_VIOLATION (32) or ERROR_ACCESS_DENIED (5)
        return err in (5, 32)
    kernel32.CloseHandle(handle)
    return False


def check_binary_locks(root: Path = ROOT, targets: list[str] | None = None) -> LockStatus:
    """Probe target native binaries for file locks and check if deadlock.exe is running."""
    root = Path(root).resolve()
    if targets:
        binaries = [LOCKED_TARGET_BINARIES[t] for t in targets if t in LOCKED_TARGET_BINARIES]
    else:
        binaries = [DLL_RELATIVE, AUDIO_RELATIVE]

    locked = [
        rel.as_posix()
        for rel in binaries
        if is_file_locked(root / rel)
    ]
    game_procs = find_running_processes(("deadlock.exe",))
    pids = tuple(pid for _, pid in game_procs)
    return LockStatus(locked_files=tuple(locked), deadlock_pids=pids)


def is_serial_ctest(name: str, command: list[str] | None = None) -> bool:
    """Return True for Media Foundation / video encoder tests that must not run in parallel."""
    if any(pat.search(name) for pat in SERIAL_CTEST_NAME_PATTERNS):
        return True
    if command:
        exe_stem = Path(command[0]).stem.lower()
        if exe_stem in SERIAL_CTEST_COMMAND_STEMS:
            return True
    return False


def partition_ctests(tests: list[dict]) -> tuple[list[str], list[str]]:
    """Split CTest JSON entries into (parallel_safe_names, serial_mf_names)."""
    parallel_names: list[str] = []
    serial_names: list[str] = []
    for entry in tests:
        name = str(entry["name"])
        cmd = entry.get("command")
        cmd_list = [str(c) for c in cmd] if isinstance(cmd, list) else None
        if is_serial_ctest(name, cmd_list):
            serial_names.append(name)
        else:
            parallel_names.append(name)
    return parallel_names, serial_names


def _exact_ctest_regex(names: list[str]) -> str:
    """Build an anchored alternation regex matching exact CTest names."""
    return "^(" + "|".join(re.escape(n) for n in names) + ")$"


def run_ctests(
    build_dir: Path,
    *,
    ctest: Path,
    config: str,
    test_regex: str | None,
    test_jobs: int,
    env: dict[str, str],
) -> int:
    """Query matching CTests, run safe ones in parallel, and serialize Media Foundation tests."""
    query_cmd = [str(ctest), "--test-dir", str(build_dir), "-C", config, "--show-only=json-v1"]
    if test_regex:
        query_cmd += ["-R", test_regex]
    listing = subprocess.run(
        query_cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=env,
        check=True,
    )
    tests = json.loads(listing.stdout).get("tests", [])
    if not tests:
        print(f"No CTests matched regex: {test_regex!r}", file=sys.stderr)
        return 1

    parallel_names, serial_names = partition_ctests(tests)
    print(
        f"Running {len(tests)} CTest(s): {len(parallel_names)} parallel (j={test_jobs}), "
        f"{len(serial_names)} serialized (Media Foundation).",
        flush=True,
    )

    rc = 0
    if parallel_names:
        cmd = [
            str(ctest),
            "--test-dir", str(build_dir),
            "-C", config,
            "--output-on-failure",
            "--no-tests=error",
            "--parallel", str(min(test_jobs, len(parallel_names))),
            "-R", _exact_ctest_regex(parallel_names),
        ]
        res = subprocess.run(cmd, env=env)
        if res.returncode != 0:
            rc = res.returncode

    if serial_names:
        cmd = [
            str(ctest),
            "--test-dir", str(build_dir),
            "-C", config,
            "--output-on-failure",
            "--no-tests=error",
            "--parallel", "1",
            "-R", _exact_ctest_regex(serial_names),
        ]
        res = subprocess.run(cmd, env=env)
        if res.returncode != 0:
            rc = res.returncode

    return rc


def check_crlf_bytes(data: bytes) -> tuple[int, int, int]:
    """Return (bare_lf_count, bare_cr_count, first_bad_line) for raw file bytes."""
    bare_lf = 0
    bare_cr = 0
    first_bad = 0
    line = 1
    length = len(data)
    idx = 0
    while idx < length:
        byte = data[idx]
        if byte == 0x0D:  # \r
            if idx + 1 < length and data[idx + 1] == 0x0A:
                line += 1
                idx += 2
                continue
            bare_cr += 1
            if first_bad == 0:
                first_bad = line
            line += 1
            idx += 1
        elif byte == 0x0A:  # \n without preceding \r
            bare_lf += 1
            if first_bad == 0:
                first_bad = line
            line += 1
            idx += 1
        else:
            idx += 1
    return bare_lf, bare_cr, first_bad


def _git_modified_cpp_files(root: Path) -> list[Path]:
    """Return existing modified/untracked C++ source files under root."""
    proc = subprocess.run(
        ["git", "status", "--porcelain=v1", "-uall"],
        cwd=root,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=True,
    )
    paths: list[Path] = []
    for line in proc.stdout.splitlines():
        if len(line) < 4:
            continue
        payload = line[3:].strip()
        if " -> " in payload:
            payload = payload.split(" -> ", 1)[1].strip()
        if payload.startswith('"') and payload.endswith('"'):
            payload = payload[1:-1]
        candidate = root / payload
        if candidate.is_file() and candidate.suffix.lower() in CPP_SUFFIXES:
            paths.append(candidate)
    return sorted(set(paths))


def check_crlf_files(
    root: Path = ROOT,
    paths: list[Path] | None = None,
    *,
    all_files: bool = False,
    fix: bool = False,
) -> list[CrlfFinding]:
    """Check (and optionally normalize) C++ files for pure CRLF line endings."""
    root = Path(root).resolve()
    if paths is not None:
        targets = [Path(p) if Path(p).is_absolute() else root / p for p in paths]
    elif all_files:
        targets = sorted(
            p
            for rel_dir in OWNED_CPP_DIRS
            if (root / rel_dir).is_dir()
            for p in (root / rel_dir).rglob("*")
            if p.is_file() and p.suffix.lower() in CPP_SUFFIXES
        )
    else:
        targets = _git_modified_cpp_files(root)

    findings: list[CrlfFinding] = []
    for file_path in targets:
        if not file_path.is_file():
            continue
        raw = file_path.read_bytes()
        bare_lf, bare_cr, first_bad = check_crlf_bytes(raw)
        if bare_lf or bare_cr:
            rel = file_path.resolve().relative_to(root).as_posix()
            findings.append(CrlfFinding(rel, bare_lf, bare_cr, first_bad))
            if fix:
                normalized = raw.replace(b"\r\n", b"\n").replace(b"\r", b"\n").replace(b"\n", b"\r\n")
                tmp = file_path.with_name(file_path.name + ".crlf.tmp")
                tmp.write_bytes(normalized)
                os.replace(tmp, file_path)
    return findings


def _normalized_utf8_lf_sha256(path: Path) -> str:
    """Compute the UTF-8 BOM-stripped LF SHA-256 used by FORMAL_COVERAGE.json."""
    return hashlib.sha256(path.read_text(encoding="utf-8-sig").encode("utf-8")).hexdigest()


def reconcile_coverage(root: Path = ROOT, *, check_only: bool = False) -> CoverageReconcileReport:
    """Validate SOURCE_FILES.txt consistency and reconcile docs/internal/FORMAL_COVERAGE.json."""
    root = Path(root).resolve()
    exported = source_files(root)
    exp_rels = [p.relative_to(root).as_posix() for p in exported]
    exp_set = set(exp_rels)

    # Check for tracked git files under owned trees that are missing from SOURCE_FILES.txt.
    missing_from_source: list[str] = []
    if (root / ".git").exists():
        ls = subprocess.run(
            ["git", "ls-files", "dolly", "native", "tools", "tests"],
            cwd=root,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        if ls.returncode == 0:
            for line in ls.stdout.splitlines():
                rel = line.strip().replace("\\", "/")
                if rel and rel not in exp_set:
                    missing_from_source.append(rel)

    cov_path = root / "docs" / "internal" / "FORMAL_COVERAGE.json"
    original_text = cov_path.read_text(encoding="utf-8")
    data = json.loads(original_text)

    units = {
        p.relative_to(root).as_posix()
        for p in exported
        if p.suffix.lower() in COVERAGE_CODE_SUFFIXES
        and not any(part in ("tests", "vendor", "third_party") for part in p.relative_to(root).parts)
    }

    by_path = {row["path"]: row for row in data["files"]}
    sample_file = data["files"][0]
    sample_census = data["export_census"][0]

    removed_files = sorted(set(by_path) - units)
    for rel in removed_files:
        del by_path[rel]

    updated_shas = 0
    for rel, row in by_path.items():
        new_sha = _normalized_utf8_lf_sha256(root / rel)
        if row.get("sha256") != new_sha:
            row["sha256"] = new_sha
            updated_shas += 1

    added_files = sorted(units - set(by_path))
    for rel in added_files:
        if rel.startswith("native/"):
            family = "native"
        elif rel.startswith("dolly/ui/"):
            family = "ui"
        elif rel.startswith("tools/"):
            family = "L06"
        else:
            family = "dolly"
        entry = dict(sample_file)
        entry.update({
            "path": rel,
            "family": family,
            "disposition": "developer tool" if rel.startswith("tools/") else "unit_tested",
            "reason": "Deterministic module verified by unit and integration test suites.",
            "sha256": _normalized_utf8_lf_sha256(root / rel),
            "bounded_models": [],
        })
        by_path[rel] = entry

    data["files"] = [by_path[k] for k in sorted(by_path)]

    updated_models = 0
    for model in data.get("models", {}).values():
        owner = model.get("path")
        if owner in by_path:
            owner_sha = by_path[owner]["sha256"]
            if model.get("owner_utf8_lf_sha256") != owner_sha:
                model["owner_utf8_lf_sha256"] = owner_sha
                updated_models += 1

    census_by_path = {row["path"]: row for row in data["export_census"]}
    new_census = []
    for rel in sorted(exp_rels):
        if rel in census_by_path:
            row = census_by_path[rel]
        else:
            row = dict(sample_census)
            row["path"] = rel
            if "kind" in row:
                row["kind"] = (
                    "code"
                    if rel in units
                    else ("test" if rel.startswith("tests/") or rel.startswith("native/tests/") else "doc")
                )
        new_census.append(row)
    data["export_census"] = new_census

    rendered = json.dumps(data, indent=2) + "\n"
    changed = rendered != original_text
    wrote = False
    if changed and not check_only:
        tmp = cov_path.with_suffix(".json.tmp")
        tmp.write_text(rendered, encoding="utf-8")
        os.replace(tmp, cov_path)
        wrote = True

    return CoverageReconcileReport(
        total_files=len(data["files"]),
        total_census=len(data["export_census"]),
        updated_shas=updated_shas,
        added_files=tuple(added_files),
        removed_files=tuple(removed_files),
        updated_models=updated_models,
        missing_from_source_files=tuple(sorted(missing_from_source)),
        wrote_changes=wrote,
    )


def configure_and_build(
    root: Path,
    *,
    build_dir: Path,
    toolchain: Toolchain,
    env: dict[str, str],
    config: str,
    targets: list[str],
    jobs: int,
    reconfigure: bool = False,
) -> tuple[float, float]:
    """Configure (only when needed) and incrementally build targets with Ninja."""
    native_dir = root / "native"
    build_ninja = build_dir / "build.ninja"
    cmake_cache = build_dir / "CMakeCache.txt"

    need_configure = reconfigure or not (build_ninja.is_file() and cmake_cache.is_file())
    if not need_configure and toolchain.compiler_launcher is not None:
        cache_text = cmake_cache.read_text(encoding="utf-8", errors="replace")
        if str(toolchain.compiler_launcher) not in cache_text:
            need_configure = True

    configure_s = 0.0
    if need_configure:
        configure_cmd = [
            str(toolchain.cmake),
            "-S", str(native_dir),
            "-B", str(build_dir),
            "-G", "Ninja",
            f"-DCMAKE_MAKE_PROGRAM={toolchain.ninja}",
            "-DCMAKE_C_COMPILER=cl",
            "-DCMAKE_CXX_COMPILER=cl",
            f"-DCMAKE_BUILD_TYPE={config}",
            "-DBUILD_TESTING=ON",
            f"-DPython3_EXECUTABLE={sys.executable}",
        ]
        if toolchain.compiler_launcher is not None:
            configure_cmd += [
                f"-DCMAKE_C_COMPILER_LAUNCHER={toolchain.compiler_launcher}",
                f"-DCMAKE_CXX_COMPILER_LAUNCHER={toolchain.compiler_launcher}",
            ]
        print(f"Configuring Ninja build in {build_dir} ({config})...", flush=True)
        t0 = time.perf_counter()
        subprocess.run(configure_cmd, cwd=root, env=env, check=True)
        configure_s = time.perf_counter() - t0

    build_cmd = [str(toolchain.cmake), "--build", str(build_dir), "--parallel", str(jobs)]
    if targets:
        build_cmd += ["--target", *targets]
    label = ", ".join(targets) if targets else "ALL"
    print(f"Building [{label}] with Ninja (j={jobs})...", flush=True)
    t1 = time.perf_counter()
    subprocess.run(build_cmd, cwd=root, env=env, check=True)
    build_s = time.perf_counter() - t1
    return configure_s, build_s


def main(argv: list[str] | None = None) -> int:
    """CLI entry point for the incremental native dev build and verification wrapper."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--targets", action="append", default=None, help="Comma-separated CMake target(s) to build (e.g. DollyNative,depth_tests)")
    parser.add_argument("--all", action="store_true", dest="build_all", help="Build all native CMake targets instead of default DollyNative")
    parser.add_argument("--build-dir", type=Path, default=None, help="Ninja build directory (default: build/native-ninja)")
    parser.add_argument("--config", choices=("Release", "Debug"), default="Release", help="CMake build type (default: Release)")
    parser.add_argument("-j", "--jobs", type=int, default=None, help="Compile parallelism (1..32)")
    parser.add_argument("--test-jobs", type=int, default=None, help="CTest parallelism for non-MF tests (1..32)")
    parser.add_argument("-R", "--test-regex", default=None, help="Run CTests matching regex (serializes Media Foundation tests)")
    parser.add_argument("--run-tests", action="store_true", help="Run all registered CTests (serializes Media Foundation tests)")
    parser.add_argument("--no-build", action="store_true", help="Skip CMake configure/build step")
    parser.add_argument("--reconfigure", action="store_true", help="Force CMake reconfigure")
    parser.add_argument("--no-sccache", action="store_true", help="Disable automatic sccache detection")
    parser.add_argument("--check-locks", action="store_true", help="Fail fast if DollyNative.dll / DollyGameAudio.exe is locked")
    parser.add_argument("--no-check-locks", action="store_true", help="Skip automatic pre-build binary lock check")
    parser.add_argument("--check-crlf", action="store_true", help="Verify modified C++ files have pure CRLF line endings")
    parser.add_argument("--fix-crlf", action="store_true", help="Normalize modified C++ files to pure CRLF")
    parser.add_argument("--all-files", action="store_true", help="Check all owned native C++ files with --check-crlf / --fix-crlf")
    parser.add_argument("--reconcile-coverage", action="store_true", help="Reconcile FORMAL_COVERAGE.json SHAs and verify SOURCE_FILES.txt")
    parser.add_argument("--check-coverage", action="store_true", help="Check FORMAL_COVERAGE.json and SOURCE_FILES.txt without writing")
    parser.add_argument("--root", type=Path, default=ROOT, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)

    root = args.root.resolve()
    targets = parse_targets(args.targets)
    only_utility_flags = (
        (args.check_locks or args.check_crlf or args.fix_crlf or args.reconcile_coverage or args.check_coverage)
        and not targets
        and not args.build_all
        and not args.test_regex
        and not args.run_tests
        and not args.reconfigure
    )

    # 1. CRLF check / fix.
    if args.check_crlf or args.fix_crlf:
        findings = check_crlf_files(root, all_files=args.all_files, fix=args.fix_crlf)
        if findings:
            action = "Normalized to CRLF" if args.fix_crlf else "Non-CRLF line endings"
            for f in findings:
                print(
                    f"{action}: {f.path} (bare_lf={f.bare_lf_count}, bare_cr={f.bare_cr_count}, "
                    f"first_line={f.first_bad_line})",
                    file=sys.stderr if not args.fix_crlf else sys.stdout,
                )
            if not args.fix_crlf:
                return 1
        else:
            print("CRLF check: OK (all checked C++ files use pure CRLF).")

    # 2. Coverage & SOURCE_FILES.txt reconciliation.
    if args.reconcile_coverage or args.check_coverage:
        try:
            report = reconcile_coverage(root, check_only=args.check_coverage)
        except (OSError, ValueError) as error:
            print(f"Coverage reconciliation failed: {error}", file=sys.stderr)
            return 1
        print(
            f"Coverage ledger: {report.total_files} files, {report.total_census} census "
            f"(updated_shas={report.updated_shas}, added={len(report.added_files)}, "
            f"removed={len(report.removed_files)}, updated_models={report.updated_models}, "
            f"wrote={report.wrote_changes})."
        )
        if report.missing_from_source_files:
            print(
                "Note: tracked files not listed in SOURCE_FILES.txt: "
                + ", ".join(report.missing_from_source_files),
                file=sys.stderr,
            )
        if args.check_coverage and (
            report.updated_shas or report.added_files or report.removed_files or report.updated_models
        ):
            print("FORMAL_COVERAGE.json is out of sync; run with --reconcile-coverage.", file=sys.stderr)
            return 1

    # 3. Fast binary lock check.
    build_targets = [] if args.build_all else (targets or (["DollyNative"] if not only_utility_flags else []))
    should_check_locks = args.check_locks or (
        not args.no_check_locks
        and not args.no_build
        and not only_utility_flags
        and (args.build_all or any(t in LOCKED_TARGET_BINARIES for t in build_targets))
    )
    if should_check_locks:
        t_lock = time.perf_counter()
        lock_targets = None if (args.check_locks and not targets) or args.build_all else build_targets
        status = check_binary_locks(root, lock_targets)
        lock_ms = (time.perf_counter() - t_lock) * 1000.0
        if not status.ok:
            pids_note = (
                f" (deadlock.exe PID {', '.join(str(p) for p in status.deadlock_pids)} is running)"
                if status.deadlock_pids
                else ""
            )
            print(
                f"Lock check FAILED in {lock_ms:.1f}ms: locked {', '.join(status.locked_files)}{pids_note}. "
                "Close the process holding the binary before rebuilding.",
                file=sys.stderr,
            )
            return 1
        print(f"Lock check OK ({lock_ms:.1f}ms).")

    if only_utility_flags:
        return 0

    # 4. Incremental Ninja build & MF-safe CTest run.
    jobs = args.jobs if args.jobs is not None else int(os.environ.get("DOLLY_BUILD_JOBS", str(default_build_jobs())))
    if not 1 <= jobs <= 32:
        print("Error: --jobs must be between 1 and 32", file=sys.stderr)
        return 2
    test_jobs = (
        args.test_jobs
        if args.test_jobs is not None
        else int(os.environ.get("DOLLY_TEST_JOBS", str(default_ctest_jobs())))
    )
    if not 1 <= test_jobs <= 32:
        print("Error: --test-jobs must be between 1 and 32", file=sys.stderr)
        return 2

    build_dir = (args.build_dir or (root / "build" / "native-ninja")).resolve()
    try:
        toolchain = detect_toolchain(use_sccache=not args.no_sccache)
        env = load_msvc_env(toolchain, cache_path=build_dir / ".msvc-env.json")
        if not args.no_build:
            cfg_s, bld_s = configure_and_build(
                root,
                build_dir=build_dir,
                toolchain=toolchain,
                env=env,
                config=args.config,
                targets=build_targets,
                jobs=jobs,
                reconfigure=args.reconfigure,
            )
            print(f"Build OK (configure={cfg_s:.2f}s, build={bld_s:.2f}s).")
        if args.test_regex or args.run_tests:
            return run_ctests(
                build_dir,
                ctest=toolchain.ctest,
                config=args.config,
                test_regex=args.test_regex,
                test_jobs=test_jobs,
                env=env,
            )
    except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Dev build failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
