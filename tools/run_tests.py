"""Size-balanced parallel Python test runner with automatic env setup and changed-file scoping."""
from __future__ import annotations

import argparse
import ast
import contextlib
from dataclasses import dataclass
import fnmatch
import io
import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]

# Modules known to dominate wall time (Tk layout loops, Blender export, CMake parity).
# Weighting them up front ensures online LPT starts them at t=0.
_HEAVY_MODULE_WEIGHT_BONUS: dict[str, int] = {
    "tests.test_stage_ui": 1_200_000,
    "tests.test_export_page_layout": 700_000,
    "tests.test_blender_export": 680_000,
    "tests.test_core_install": 400_000,
    "tests.test_stage_mode": 380_000,
    "tests.test_scene_sandbox_ui": 340_000,
    "tests.test_collab_ws": 300_000,
    "tests.test_controls_scene_builder": 240_000,
    "tests.test_shot_edit_fixes": 240_000,
    "tests.test_replay_fetch": 210_000,
    "tests.test_recovery_updater_boundaries": 200_000,
    "tests.test_debug_view": 180_000,
    "tests.test_collab_session": 180_000,
    "tests.test_core_workflows": 180_000,
    "tests.test_light_softness": 160_000,
    "tests.test_ragdoll_settle": 160_000,
    "tests.test_face_capture": 140_000,
    "tests.test_export_hardening": 130_000,
    "tests.test_build_tooling": 120_000,
}

# Mega-modules with low per-test RAM and no class/module fixtures that dominate the
# critical path if left whole. Expanded into per-method targets when jobs > 1.
_SHARDABLE_HEAVY_MODULES: frozenset[str] = frozenset({
    "tests.test_stage_ui",
    "tests.test_export_page_layout",
    "tests.test_scene_sandbox_ui",
})

# Multi-GB RAM modules (e.g. full Deadlock VPK/Blender map fixtures). Running at most one
# at a time and recycling the worker immediately afterward caps peak RAM to ~3-4 GB instead
# of 9+ GB while staying inside the parallel critical path.
_RAM_HEAVY_MODULES: frozenset[str] = frozenset({
    "tests.test_blender_export",
    "tests.test_stage_mode",
})

_CONTRACT_MODULES: tuple[str, ...] = ("tests.test_camera_session_contracts",)


@dataclass(frozen=True)
class ModuleResult:
    """Captured execution result for one test module or target."""

    module: str
    ran: int
    failures: int
    errors: int
    skipped: int
    ok: bool
    elapsed_s: float
    output: str


def default_test_jobs(cpu_count: int | None = None) -> int:
    """Return a bounded default worker count leaving host cores free."""
    cores = os.cpu_count() if cpu_count is None else cpu_count
    if cores is None or cores <= 1:
        return 1
    return min(max(cores // 2 - 1, 2), 8)


def resolve_jobs(cli_jobs: int | None = None, env: dict[str, str] | None = None) -> int:
    """Resolve worker count from CLI, DOLLY_TEST_JOBS, or safe host default."""
    environ = os.environ if env is None else env
    if cli_jobs is not None:
        jobs = cli_jobs
    elif "DOLLY_TEST_JOBS" in environ and environ["DOLLY_TEST_JOBS"].strip():
        jobs = int(environ["DOLLY_TEST_JOBS"].strip())
    else:
        jobs = default_test_jobs()
    if not 1 <= jobs <= 32:
        raise ValueError("test jobs must be between 1 and 32")
    return jobs


def build_test_env(root: Path = ROOT, base_env: dict[str, str] | None = None) -> dict[str, str]:
    """Build subprocess environment with PYTHONPATH=.;tests and UTF-8 I/O."""
    root = Path(root).resolve()
    tests_dir = root / "tests"
    env = dict(os.environ if base_env is None else base_env)

    # Prepend repo root and tests/ while preserving any existing entries without duplicates.
    existing = [p for p in env.get("PYTHONPATH", "").split(os.pathsep) if p]
    desired = [str(root), str(tests_dir)]
    merged: list[str] = []
    seen: set[str] = set()
    for entry in desired + existing:
        norm = os.path.normcase(os.path.normpath(entry))
        if norm not in seen:
            seen.add(norm)
            merged.append(entry)
    env["PYTHONPATH"] = os.pathsep.join(merged)
    env["PYTHONIOENCODING"] = "utf-8"
    return env


def discover_test_modules(root: Path = ROOT) -> list[str]:
    """Return dotted module names for all tests/test_*.py files."""
    root = Path(root).resolve()
    tests_dir = root / "tests"
    if not tests_dir.is_dir():
        return []
    modules: list[str] = []
    for path in sorted(tests_dir.rglob("test_*.py")):
        if "__pycache__" in path.parts:
            continue
        rel = path.relative_to(root).with_suffix("")
        modules.append(".".join(rel.parts))
    return modules


def module_path(root: Path, module: str) -> Path:
    """Map a dotted test module name to its source path under root."""
    parts = module.split(".")
    # Support dotted test targets such as tests.test_foo.Case.test_bar by walking up.
    for length in range(len(parts), 0, -1):
        candidate = Path(root) / Path(*parts[:length]).with_suffix(".py")
        if candidate.is_file():
            return candidate
    return Path(root) / Path(*parts).with_suffix(".py")


def expand_shardable_targets(root: Path, targets: list[str], jobs: int) -> list[str]:
    """Split fixture-free mega-modules into per-method targets when running in parallel."""
    if jobs <= 1:
        return list(targets)
    expanded: list[str] = []
    for target in targets:
        if target not in _SHARDABLE_HEAVY_MODULES:
            expanded.append(target)
            continue
        source_path = module_path(root, target)
        if not source_path.is_file():
            expanded.append(target)
            continue
        try:
            tree = ast.parse(source_path.read_text(encoding="utf-8-sig"), filename=str(source_path))
        except (OSError, SyntaxError):
            expanded.append(target)
            continue
        # Only shard when there are no module-level or class-level shared fixtures.
        top_funcs = {n.name for n in tree.body if isinstance(n, ast.FunctionDef)}
        if top_funcs & {"setUpModule", "tearDownModule"}:
            expanded.append(target)
            continue
        methods: list[str] = []
        has_class_fixture = False
        for node in tree.body:
            if not isinstance(node, ast.ClassDef):
                continue
            cls_funcs = [n.name for n in node.body if isinstance(n, ast.FunctionDef)]
            if set(cls_funcs) & {"setUpClass", "tearDownClass"}:
                has_class_fixture = True
                break
            for fn in cls_funcs:
                if fn.startswith("test_"):
                    methods.append(f"{target}.{node.name}.{fn}")
        if has_class_fixture or len(methods) <= 1:
            expanded.append(target)
        else:
            expanded.extend(methods)
    return expanded


def estimate_module_weight(root: Path, module: str) -> int:
    """Estimate scheduling weight using file size plus known heavy-test bonuses."""
    parts = module.split(".")
    path = module_path(root, module)
    size = path.stat().st_size if path.is_file() else 0
    base_module = ".".join(parts[:2]) if module.startswith("tests.") else module
    bonus = _HEAVY_MODULE_WEIGHT_BONUS.get(base_module, 0)
    # Per-method shards represent a slice of the parent module's weight (still heavy enough to launch early).
    if len(parts) > 2 and base_module in _SHARDABLE_HEAVY_MODULES:
        return max(bonus // 4, size)
    return size + bonus


def schedule_modules_lpt(root: Path, modules: list[str]) -> list[str]:
    """Sort modules heaviest-first (Longest Processing Time) for minimal tail latency."""
    return sorted(modules, key=lambda m: (-estimate_module_weight(root, m), m))


def pack_lpt_bins(weighted_items: list[tuple[str, int]], num_bins: int) -> list[list[str]]:
    """Assign weighted items to num_bins using greedy LPT bin packing."""
    if num_bins < 1:
        raise ValueError("num_bins must be >= 1")
    if not weighted_items:
        return []
    bin_count = min(num_bins, len(weighted_items))
    bins: list[list[str]] = [[] for _ in range(bin_count)]
    loads = [0] * bin_count
    for name, weight in sorted(weighted_items, key=lambda pair: (-pair[1], pair[0])):
        lightest = min(range(bin_count), key=lambda idx: (loads[idx], idx))
        bins[lightest].append(name)
        loads[lightest] += max(weight, 1)
    return [bucket for bucket in bins if bucket]


def normalize_module_target(root: Path, raw: str) -> str:
    """Normalize a file path, bare stem, or dotted test target to a unittest name."""
    text = raw.strip().replace("\\", "/")
    if text.endswith(".py"):
        candidate = Path(text)
        if candidate.is_absolute():
            rel = candidate.resolve().relative_to(Path(root).resolve())
        else:
            rel = Path(text)
        return ".".join(rel.with_suffix("").parts)
    if "/" in text:
        return ".".join(Path(text).parts)
    if text.startswith("test_") and (Path(root) / "tests" / f"{text}.py").is_file():
        return f"tests.{text}"
    return text


def _git_changed_files(root: Path, base: str | None = None) -> list[str]:
    """Collect modified, staged, and untracked POSIX paths relative to root."""
    changed: set[str] = set()

    # Read working-tree and staged modifications plus untracked files.
    status = subprocess.run(
        ["git", "status", "--porcelain=v1", "-uall"],
        cwd=root,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=True,
    )
    for line in status.stdout.splitlines():
        if len(line) < 4:
            continue
        payload = line[3:].strip()
        if " -> " in payload:
            payload = payload.split(" -> ", 1)[1].strip()
        if payload.startswith('"') and payload.endswith('"'):
            payload = payload[1:-1]
        if payload:
            changed.add(payload.replace("\\", "/"))

    # Include committed branch differences when a base ref is requested.
    if base:
        diff = subprocess.run(
            ["git", "diff", "--name-only", base],
            cwd=root,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=True,
        )
        for line in diff.stdout.splitlines():
            item = line.strip().replace("\\", "/")
            if item:
                changed.add(item)

    return sorted(changed)


def _extract_imports(source_path: Path) -> set[str]:
    """Parse Python AST imports from a test file, returning module and symbol tokens."""
    try:
        tree = ast.parse(source_path.read_text(encoding="utf-8-sig"), filename=str(source_path))
    except (OSError, SyntaxError):
        return set()
    tokens: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                name = alias.name
                tokens.add(name)
                parts = name.split(".")
                for index in range(1, len(parts) + 1):
                    tokens.add(".".join(parts[:index]))
                tokens.add(parts[-1])
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            if mod:
                tokens.add(mod)
                parts = mod.split(".")
                for index in range(1, len(parts) + 1):
                    tokens.add(".".join(parts[:index]))
                tokens.add(parts[-1])
            for alias in node.names:
                if alias.name == "*":
                    continue
                tokens.add(alias.name)
                if mod:
                    tokens.add(f"{mod}.{alias.name}")
    return tokens


def select_changed_tests(
    root: Path,
    changed_files: list[str],
    all_modules: list[str] | None = None,
    *,
    include_contracts: bool = True,
) -> list[str]:
    """Select test modules importing or matching changed files plus contract checks."""
    root = Path(root).resolve()
    modules = discover_test_modules(root) if all_modules is None else list(all_modules)
    available = set(modules)
    normalized_changes = [f.replace("\\", "/").lstrip("./") for f in changed_files if f.strip()]
    if not normalized_changes:
        return []

    # Build an AST import index once for all discovered test modules.
    imports_by_module = {mod: _extract_imports(module_path(root, mod)) for mod in modules}
    selected: set[str] = set()
    needs_contracts = False

    for rel in normalized_changes:
        path = Path(rel)
        parts = path.parts
        if not parts:
            continue

        # Direct test file edit.
        if rel.startswith("tests/") and rel.endswith(".py"):
            dotted = ".".join(path.with_suffix("").parts)
            if dotted in available:
                selected.add(dotted)
            else:
                # Shared helper under tests/ (e.g. core_helpers.py, native_helpers.py).
                helper_stem = path.stem
                for mod, toks in imports_by_module.items():
                    if helper_stem in toks or f"tests.{helper_stem}" in toks:
                        selected.add(mod)
            continue

        # Product Python module edit under dolly/.
        if rel.startswith("dolly/") and rel.endswith(".py"):
            needs_contracts = True
            dotted = ".".join(path.with_suffix("").parts)
            stem = path.stem
            for mod, toks in imports_by_module.items():
                if dotted in toks or (stem != "__init__" and (stem in toks or f"_{stem}" in mod)):
                    selected.add(mod)
            continue

        # Tooling script edit under tools/.
        if rel.startswith("tools/") and rel.endswith(".py"):
            needs_contracts = True
            stem = path.stem
            for mod, toks in imports_by_module.items():
                if stem in toks or f"tools.{stem}" in toks:
                    selected.add(mod)
            if "tests.test_build_tooling" in available and stem in {
                "build_native", "build_windows", "release_files", "check_tla", "format_cpp",
            }:
                selected.add("tests.test_build_tooling")
            continue

        # Native C++ or build file edit under native/.
        if rel.startswith("native/"):
            needs_contracts = True
            if "tests.test_core_native" in available:
                selected.add("tests.test_core_native")
            if path.name == "CMakeLists.txt" and "tests.test_build_tooling" in available:
                selected.add("tests.test_build_tooling")
            stem = path.stem.removeprefix("dolly_").removesuffix("_win").removesuffix("_dx11")
            if len(stem) >= 3:
                for mod in modules:
                    if stem in mod:
                        selected.add(mod)
            continue

        # Source export or coverage ledger edits.
        if rel in {"SOURCE_FILES.txt", "docs/internal/FORMAL_COVERAGE.json"}:
            needs_contracts = True
            if "tests.test_build_tooling" in available:
                selected.add("tests.test_build_tooling")

    if include_contracts and needs_contracts:
        for contract in _CONTRACT_MODULES:
            if contract in available:
                selected.add(contract)

    return schedule_modules_lpt(root, sorted(selected))


def _normalize_patterns(patterns: list[str] | None) -> list[str] | None:
    """Convert unittest -k strings into fnmatch patterns matching stdlib behavior."""
    if not patterns:
        return None
    normalized: list[str] = []
    for pattern in patterns:
        if any(ch in pattern for ch in "*?["):
            normalized.append(pattern)
        else:
            normalized.append(f"*{pattern}*")
    return normalized


def _run_one_target_in_process(
    target: str,
    patterns: list[str] | None,
    verbosity: int,
) -> ModuleResult:
    """Execute one unittest module/target in-process and capture structured output."""
    start = time.perf_counter()
    buf = io.StringIO()
    loader = unittest.TestLoader()
    if patterns:
        loader.testNamePatterns = patterns

    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
        try:
            suite = loader.loadTestsFromName(target)
        except Exception:
            import traceback
            traceback.print_exc(file=buf)
            return ModuleResult(
                module=target,
                ran=0,
                failures=0,
                errors=1,
                skipped=0,
                ok=False,
                elapsed_s=time.perf_counter() - start,
                output=buf.getvalue(),
            )
        runner = unittest.TextTestRunner(stream=buf, verbosity=verbosity)
        result = runner.run(suite)

    elapsed = time.perf_counter() - start
    return ModuleResult(
        module=target,
        ran=result.testsRun,
        failures=len(result.failures),
        errors=len(result.errors),
        skipped=len(result.skipped),
        ok=result.wasSuccessful(),
        elapsed_s=elapsed,
        output=buf.getvalue(),
    )


def _gdi_handle_count() -> int:
    """Return current process Win32 GDI handle count (0 on non-Windows)."""
    if sys.platform != "win32":
        return 0
    try:
        import ctypes
        kernel32 = ctypes.WinDLL("kernel32")
        user32 = ctypes.WinDLL("user32")
        kernel32.GetCurrentProcess.restype = ctypes.c_void_p
        user32.GetGuiResources.argtypes = [ctypes.c_void_p, ctypes.c_uint]
        user32.GetGuiResources.restype = ctypes.c_uint
        return int(user32.GetGuiResources(kernel32.GetCurrentProcess(), 0))
    except OSError:
        return 0


def _worker_loop(root: Path, verbosity: int) -> int:
    """Persistent worker loop reading JSON tasks from stdin and writing JSON results to IPC fd."""
    # Duplicate stdout onto a non-inheritable fd so grandchild subprocesses cannot corrupt IPC.
    ipc_fd = os.dup(1)
    os.set_inheritable(ipc_fd, False)
    ipc_out = os.fdopen(ipc_fd, "w", encoding="utf-8", buffering=1)
    devnull_fd = os.open(os.devnull, os.O_WRONLY)
    os.dup2(devnull_fd, 1)
    os.dup2(devnull_fd, 2)
    os.close(devnull_fd)

    os.chdir(root)
    try:
        for raw in sys.stdin:
            line = raw.strip()
            if not line:
                continue
            task = json.loads(line)
            res = _run_one_target_in_process(
                task["module"],
                task.get("patterns"),
                verbosity,
            )
            # Recycle this worker once Win32 GDI handles grow high or after a multi-GB
            # RAM-heavy module so the OS immediately reclaims both GDI handles and heap.
            base_mod = _base_module_name(task["module"])
            recycle = _gdi_handle_count() >= 1200 or base_mod in _RAM_HEAVY_MODULES
            payload = {
                "module": res.module,
                "ran": res.ran,
                "failures": res.failures,
                "errors": res.errors,
                "skipped": res.skipped,
                "ok": res.ok,
                "elapsed_s": round(res.elapsed_s, 6),
                "output": res.output,
                "recycle": recycle,
            }
            ipc_out.write(json.dumps(payload) + "\n")
            ipc_out.flush()
            if recycle:
                break
    finally:
        ipc_out.close()
    return 0


def run_targets(
    root: Path,
    targets: list[str],
    *,
    jobs: int,
    patterns: list[str] | None = None,
    verbosity: int = 1,
    isolate: bool = False,
) -> list[ModuleResult]:
    """Run targets across a bounded pool of worker processes in LPT order."""
    root = Path(root).resolve()
    if not targets:
        return []
    expanded = expand_shardable_targets(root, targets, jobs)
    scheduled = schedule_modules_lpt(root, expanded)
    norm_patterns = _normalize_patterns(patterns)
    env = build_test_env(root)
    worker_count = min(jobs, len(scheduled))

    if isolate:
        return _run_isolated(root, scheduled, worker_count, norm_patterns, verbosity, env)

    ram_q: queue.Queue[str] = queue.Queue()
    normal_q: queue.Queue[str] = queue.Queue()
    for mod in scheduled:
        if _base_module_name(mod) in _RAM_HEAVY_MODULES:
            ram_q.put(mod)
        else:
            normal_q.put(mod)

    results: list[ModuleResult] = []
    results_lock = threading.Lock()
    ram_heavy_lock = threading.Lock()
    script_path = str(Path(__file__).resolve())

    def _spawn_worker() -> subprocess.Popen[str]:
        return subprocess.Popen(
            [sys.executable, script_path, "--_worker", "--root", str(root), "--_verbosity", str(verbosity)],
            cwd=root,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
        )

    def _execute_one(proc: subprocess.Popen[str] | None, mod: str) -> tuple[subprocess.Popen[str] | None, ModuleResult]:
        if proc is None or proc.poll() is not None:
            proc = _spawn_worker()
        assert proc.stdin is not None and proc.stdout is not None
        start = time.perf_counter()
        try:
            proc.stdin.write(json.dumps({"module": mod, "patterns": norm_patterns}) + "\n")
            proc.stdin.flush()
            reply = proc.stdout.readline()
        except OSError as exc:
            reply = ""
            stderr_tail = str(exc)
        else:
            stderr_tail = ""
        if not reply:
            rc = proc.wait()
            if not stderr_tail and proc.stderr is not None:
                stderr_tail = proc.stderr.read()
            res = ModuleResult(
                module=mod,
                ran=0,
                failures=0,
                errors=1,
                skipped=0,
                ok=False,
                elapsed_s=time.perf_counter() - start,
                output=f"Worker exited unexpectedly (code {rc}) while running {mod}\n{stderr_tail}",
            )
            return None, res

        data = json.loads(reply)
        res = ModuleResult(
            module=data["module"],
            ran=data["ran"],
            failures=data["failures"],
            errors=data["errors"],
            skipped=data["skipped"],
            ok=data["ok"],
            elapsed_s=data["elapsed_s"],
            output=data["output"],
        )
        if data.get("recycle"):
            try:
                if proc.stdin is not None:
                    proc.stdin.close()
                proc.wait(timeout=10)
            except (OSError, subprocess.TimeoutExpired):
                proc.kill()
                proc.wait()
            proc = None
        return proc, res

    def _worker_thread() -> None:
        proc: subprocess.Popen[str] | None = None
        try:
            while True:
                # Claim a multi-GB RAM module immediately whenever the slot is free;
                # otherwise keep busy on normal modules without blocking.
                if ram_heavy_lock.acquire(blocking=False):
                    try:
                        mod = ram_q.get_nowait()
                    except queue.Empty:
                        ram_heavy_lock.release()
                    else:
                        try:
                            proc, res = _execute_one(proc, mod)
                        finally:
                            ram_heavy_lock.release()
                        with results_lock:
                            results.append(res)
                        continue

                try:
                    mod = normal_q.get_nowait()
                except queue.Empty:
                    if ram_q.empty():
                        return
                    with ram_heavy_lock:
                        try:
                            mod = ram_q.get_nowait()
                        except queue.Empty:
                            return
                        proc, res = _execute_one(proc, mod)
                    with results_lock:
                        results.append(res)
                    continue

                proc, res = _execute_one(proc, mod)
                with results_lock:
                    results.append(res)
        finally:
            if proc is not None:
                try:
                    if proc.stdin is not None:
                        proc.stdin.close()
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
                    proc.wait()

    threads = [threading.Thread(target=_worker_thread, daemon=True) for _ in range(worker_count)]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()

    return results


def _run_isolated(
    root: Path,
    scheduled: list[str],
    worker_count: int,
    patterns: list[str] | None,
    verbosity: int,
    env: dict[str, str],
) -> list[ModuleResult]:
    """Fallback mode running one fresh python -m unittest subprocess per module."""
    from concurrent.futures import ThreadPoolExecutor

    def _run_one(mod: str) -> ModuleResult:
        cmd = [sys.executable, "-m", "unittest", mod]
        if verbosity >= 2:
            cmd.append("-v")
        elif verbosity == 0:
            cmd.append("-q")
        for pat in patterns or []:
            cmd += ["-k", pat]
        start = time.perf_counter()
        proc = subprocess.run(
            cmd,
            cwd=root,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
        )
        elapsed = time.perf_counter() - start
        ran = 0
        for line in reversed(proc.stdout.splitlines()):
            if line.startswith("Ran ") and " test" in line:
                parts = line.split()
                if len(parts) >= 2 and parts[1].isdigit():
                    ran = int(parts[1])
                break
        ok = proc.returncode == 0
        return ModuleResult(
            module=mod,
            ran=ran,
            failures=0 if ok else 1,
            errors=0,
            skipped=0,
            ok=ok,
            elapsed_s=elapsed,
            output=proc.stdout,
        )

    with ThreadPoolExecutor(max_workers=worker_count) as pool:
        return list(pool.map(_run_one, scheduled))


def _base_module_name(target: str) -> str:
    """Collapse a dotted test method target back to its module name for summary reporting."""
    parts = target.split(".")
    if len(parts) >= 2 and parts[0] == "tests":
        return ".".join(parts[:2])
    return target


def format_summary(
    results: list[ModuleResult],
    wall_s: float,
    jobs: int,
    *,
    slowest: int = 8,
) -> str:
    """Format a concise summary with slowest-module breakdown."""
    total_ran = sum(r.ran for r in results)
    total_failures = sum(r.failures for r in results)
    total_errors = sum(r.errors for r in results)
    total_skipped = sum(r.skipped for r in results)
    failed_modules = [r for r in results if not r.ok]

    # Aggregate sharded targets back to their owning module for clear module-level reporting.
    by_mod: dict[str, list[ModuleResult]] = {}
    for item in results:
        by_mod.setdefault(_base_module_name(item.module), []).append(item)

    lines: list[str] = []
    if slowest > 0 and by_mod:
        lines.append("Slowest test modules (sum of worker time):")
        ranked = sorted(
            (
                (
                    sum(x.elapsed_s for x in items),
                    mod,
                    sum(x.ran for x in items),
                    all(x.ok for x in items),
                    len(items),
                )
                for mod, items in by_mod.items()
            ),
            key=lambda row: (-row[0], row[1]),
        )
        for elapsed, mod, ran, ok, shards in ranked[:slowest]:
            status = "OK" if ok else "FAIL"
            shard_note = f", {shards} shards" if shards > 1 else ""
            lines.append(f"  {elapsed:6.2f}s  {mod} ({ran} tests{shard_note}, {status})")

    verdict = "OK" if not failed_modules else "FAILED"
    lines.append(
        f"Ran {total_ran} tests across {len(by_mod)} module(s) in {wall_s:.2f}s "
        f"(workers={min(jobs, len(results)) or 1}, failed={total_failures}, "
        f"errors={total_errors}, skipped={total_skipped}) [{verdict}]"
    )
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    """CLI entry point for the parallel Python test runner."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("modules", nargs="*", help="Specific test modules, paths, or dotted test names")
    parser.add_argument("-j", "--jobs", type=int, default=None, help="Bounded parallel worker count (1..32)")
    parser.add_argument("-k", action="append", dest="patterns", default=None, help="Only run test methods matching substring/glob")
    parser.add_argument("--changed", action="store_true", help="Run only tests affected by git-modified files plus contract checks")
    parser.add_argument("--base", default=None, help="Optional git ref for --changed diff base")
    parser.add_argument("--no-contracts", action="store_true", help="Skip automatic contract test inclusion under --changed")
    parser.add_argument("--slowest", type=int, default=8, help="Number of slowest modules to show in summary (default: 8)")
    parser.add_argument("--list", action="store_true", dest="list_only", help="Print selected modules in scheduled order and exit")
    parser.add_argument("--isolate", action="store_true", help="Spawn a separate Python subprocess per module")
    parser.add_argument("-v", "--verbose", action="store_true", help="Verbose per-test output")
    parser.add_argument("--root", type=Path, default=ROOT, help=argparse.SUPPRESS)
    parser.add_argument("--_worker", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--_verbosity", type=int, default=1, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)

    root = args.root.resolve()
    if args._worker:
        return _worker_loop(root, args._verbosity)

    try:
        jobs = resolve_jobs(args.jobs)
    except ValueError as error:
        print(f"Error: {error}", file=sys.stderr)
        return 2

    if args.modules and args.changed:
        parser.error("Use either explicit module arguments or --changed, not both")

    if args.modules:
        targets = [normalize_module_target(root, item) for item in args.modules]
    elif args.changed:
        changed = _git_changed_files(root, base=args.base)
        targets = select_changed_tests(root, changed, include_contracts=not args.no_contracts)
        if not targets:
            print("No changed files matched any test module (0 tests run).")
            return 0
    else:
        targets = discover_test_modules(root)

    scheduled = schedule_modules_lpt(root, targets)
    if args.list_only:
        for mod in scheduled:
            print(mod)
        return 0

    wall_start = time.perf_counter()
    verbosity = 2 if args.verbose else 1
    results = run_targets(
        root,
        scheduled,
        jobs=jobs,
        patterns=args.patterns,
        verbosity=verbosity,
        isolate=args.isolate,
    )
    wall_s = time.perf_counter() - wall_start

    failed = sorted((r for r in results if not r.ok), key=lambda r: r.module)
    if args.verbose:
        for item in sorted(results, key=lambda r: r.module):
            print(f"=== {item.module} ({item.elapsed_s:.2f}s) ===")
            if item.output:
                print(item.output, end="" if item.output.endswith("\n") else "\n")
    elif failed:
        for item in failed:
            print(f"=== FAIL: {item.module} ({item.elapsed_s:.2f}s) ===", file=sys.stderr)
            if item.output:
                print(item.output, end="" if item.output.endswith("\n") else "\n", file=sys.stderr)

    print(format_summary(results, wall_s, jobs, slowest=args.slowest))
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
