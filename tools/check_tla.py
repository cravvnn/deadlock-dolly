"""Run source-side models and mutants. Node is a development dependency only."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
REQUIRED = {'BridgeClose.cfg','MediaAdmission.cfg','AttachObservation.cfg','StillCleanup.cfg','ScratchCompletion.cfg','ScrollCommand.cfg',"SceneOpacity.cfg", "PlayersRestoreRetry.cfg", "PlayersRecovery.cfg", "CleanupResult-guarded.cfg", "BackupPublish.cfg", "BackupPublish-link.cfg", "AtomicMode.cfg", "AtomicMode-noFaults.cfg", "AtomicCopy.cfg", "UpdateRollback.cfg", "WorkspaceCleanup.cfg", "LauncherHandoff.cfg", "FollowSelection.cfg", "CleanupMarker.cfg", "FollowLens.cfg", "PlaybackIdentity.cfg", "StageLightMount.cfg", "RenderQueue.cfg", "TiledStillTransaction.cfg", "OpticalAccumulation.cfg", "CustomMapMount.cfg", "GizmoDragOverride.cfg", "IkSpaceSwitchDag.cfg"}
SKIP_DIRS = {"node_modules", "vendor", "dist", "build", "testdata"}
MODEL_DIRS = ("dolly", "native", "tools")


def default_tla_jobs(cpu_count: int | None = None) -> int:
    """Return a bounded default TLA+ worker count leaving host cores free."""
    cores = os.cpu_count() if cpu_count is None else cpu_count
    return min(max((cores or 2) // 2, 1), 6)


def resolve_tla_jobs(cli_jobs: int | None = None, env: dict[str, str] | None = None) -> int:
    """Resolve TLA+ worker count from CLI, DOLLY_TLA_JOBS, DOLLY_TEST_JOBS, or safe default."""
    environ = os.environ if env is None else env
    if cli_jobs is not None:
        jobs = cli_jobs
    elif environ.get("DOLLY_TLA_JOBS", "").strip():
        jobs = int(environ["DOLLY_TLA_JOBS"].strip())
    elif environ.get("DOLLY_TEST_JOBS", "").strip():
        jobs = int(environ["DOLLY_TEST_JOBS"].strip())
    else:
        jobs = default_tla_jobs()
    if not 1 <= jobs <= 32:
        raise ValueError("DOLLY_TLA_JOBS must be between 1 and 32")
    return jobs


def _default_targets(root: Path) -> list[Path]:
    """Return the canonical full-suite target list checked by default."""
    return [
        root / "dolly",
        *(root / "tools" / name for name in (
            "AssetEnvironment.cfg", "AssetFailure.cfg", "WindowCreate.cfg",
            "VoiceWindowReuse.cfg", "ReleasePublishOrder.cfg",
        )),
        *(root / "tools" / "tla" / name for name in (
            "AnimLayerStack.cfg", "CollabLayerMerge.cfg", "CurveSculptUndo.cfg",
            "MapPieceEdit.cfg", "UnifiedEditUndo.cfg", "VnmClipRepack.cfg",
        )),
        root / "native" / "include" / "WriterAdmission.cfg",
        root / "native" / "src" / "VideoCompleteness.cfg",
        root / "native" / "src" / "DrawProof.cfg",
        root / "native" / "src" / "CaptureFailure.cfg",
        root / "native" / "src" / "MediaDetach.cfg",
        root / "native" / "src" / "NativeSnapshotClose.cfg",
        root / "native" / "src" / "CameraOnlyCapture.cfg",
        root / "native" / "src" / "BridgeCommandAdmission.cfg",
        root / "native" / "src" / "PlayerCaptureRingCadence.cfg",
        root / "native" / "src" / "ViewportSubrectContract.cfg",
        root / "native" / "src" / "HdrTapLifecycle.cfg",
        root / "native" / "src" / "ViewportPickTransaction.cfg",
        root / "native" / "src" / "CryptomatteIdMap.cfg",
        root / "native" / "src" / "OpticalAccumulation.cfg",
    ]


def _model_dirs(directory: Path):
    if not directory.is_dir():
        return
    yield directory
    for child in sorted(directory.iterdir()):
        if child.is_dir() and not child.name.startswith(".") and child.name not in SKIP_DIRS:
            yield from _model_dirs(child)


def discovered_spec_configs(root=ROOT) -> dict[str, list[str]]:
    """Map every runnable spec (.tla posix relpath) to its sorted .cfg posix relpaths."""
    root = Path(root)
    spec_to_cfgs: dict[str, list[str]] = {}
    for top in MODEL_DIRS:
        for directory in _model_dirs(root / top):
            stems = sorted((p.stem for p in directory.glob("*.tla")), key=len, reverse=True)
            for config in sorted(directory.glob("*.cfg")):
                stem = next((s for s in stems if config.stem == s or config.stem.startswith(s + "-")), None)
                if stem is not None:
                    spec_rel = (directory / f"{stem}.tla").relative_to(root).as_posix()
                    cfg_rel = config.relative_to(root).as_posix()
                    spec_to_cfgs.setdefault(spec_rel, []).append(cfg_rel)
    return spec_to_cfgs


def discovered_models(root=ROOT):
    root = Path(root)
    configs, mutants = set(), {}
    for top in MODEL_DIRS:
        for directory in _model_dirs(root / top):
            stems = sorted((p.stem for p in directory.glob("*.tla")), key=len, reverse=True)
            for config in directory.glob("*.cfg"):
                if any(config.stem == s or config.stem.startswith(s + "-") for s in stems):
                    configs.add(config.relative_to(root).as_posix())
            for file in directory.glob("*.mutants.json"):
                spec = file.with_name(file.name.removesuffix(".mutants.json") + ".tla")
                mutants[spec.relative_to(root).as_posix()] = len(json.loads(file.read_text(encoding="utf-8")))
    return configs, mutants


def unchecked(rows, root=ROOT):
    configs, mutants = discovered_models(root)
    checked = {Path(row["name"]).as_posix() for row in rows if row.get("kind") == "model"}
    ran = {}
    for row in rows:
        if row.get("kind") == "mutant":
            spec = Path(row["name"].split(' mutant "', 1)[0]).as_posix()
            ran[spec] = ran.get(spec, 0) + 1
    missing = sorted(configs - checked)
    missing += sorted(f"{spec} ({count} mutants, {ran.get(spec, 0)} ran)"
                      for spec, count in mutants.items() if ran.get(spec, 0) != count)
    return missing


def _shard_targets(root: Path, targets: list[Path]) -> list[Path]:
    """Expand directory targets into per-spec .tla paths so check.mjs runs each
    spec's configs together and executes its mutants exactly once."""
    expanded: list[Path] = []
    seen: set[Path] = set()
    for target in targets:
        if target.is_dir():
            for directory in _model_dirs(target):
                stems = sorted((p.stem for p in directory.glob("*.tla")), key=len, reverse=True)
                matched_specs: set[Path] = set()
                for cfg in sorted(directory.glob("*.cfg")):
                    stem = next((s for s in stems if cfg.stem == s or cfg.stem.startswith(s + "-")), None)
                    if stem is not None:
                        matched_specs.add(directory / f"{stem}.tla")
                for spec in sorted(matched_specs):
                    if spec not in seen:
                        seen.add(spec)
                        expanded.append(spec)
        elif target.is_file() and target not in seen:
            seen.add(target)
            expanded.append(target)
    return expanded


_HEAVY_SPEC_WEIGHT_BONUS: dict[str, int] = {
    "CollabRoom.tla": 1_000_000,
    "DollyRoot.tla": 400_000,
    "MemoryWatch.tla": 120_000,
    "HelperWorkspace.tla": 120_000,
}


def _spec_weight(unit: Path) -> int:
    """Estimate check cost of a .tla or .cfg target using spec size, mutants, and known hotspots."""
    spec = unit if unit.suffix == ".tla" else unit.with_suffix(".tla")
    size = spec.stat().st_size if spec.is_file() else (unit.stat().st_size if unit.is_file() else 0)
    mutants_file = spec.with_name(spec.stem + ".mutants.json")
    mutant_bonus = 0
    if mutants_file.is_file():
        try:
            mutant_bonus = len(json.loads(mutants_file.read_text(encoding="utf-8"))) * 2048
        except (OSError, ValueError):
            mutant_bonus = 0
    hotspot_bonus = _HEAVY_SPEC_WEIGHT_BONUS.get(spec.name, 0)
    return size + mutant_bonus + hotspot_bonus + 1


def _pack_shards(units: list[Path], worker_count: int) -> list[list[str]]:
    """Distribute TLA+ units across worker shards using greedy LPT load balancing."""
    if not units:
        return []
    count = min(worker_count, len(units))
    shards: list[list[str]] = [[] for _ in range(count)]
    loads = [0] * count
    weighted = sorted(((u, _spec_weight(u)) for u in units), key=lambda pair: (-pair[1], str(pair[0])))
    for unit, weight in weighted:
        lightest = min(range(count), key=lambda idx: (loads[idx], idx))
        shards[lightest].append(str(unit))
        loads[lightest] += weight
    return [shard for shard in shards if shard]


def _plan_shards(units: list[Path], worker_jobs: int) -> list[tuple[int, list[str]]]:
    """Plan (internal_workers, shard_args) pairs staying strictly within worker_jobs total threads."""
    if not units:
        return []
    if worker_jobs == 1:
        return [(1, [str(u) for u in units])]
    # Dedicate internal tla-ts worker threads to CollabRoom.tla (the dominant ~188k-state spec)
    # when the thread budget allows, keeping total threads <= worker_jobs and reducing Node RAM.
    heavy = [u for u in units if u.name == "CollabRoom.tla"]
    rest = [u for u in units if u.name != "CollabRoom.tla"]
    if heavy and worker_jobs >= 4:
        if not rest:
            return [(min(4, worker_jobs), [str(heavy[0])])]
        heavy_workers = min(4, max(2, worker_jobs - 2))
        rest_workers = max(1, worker_jobs - heavy_workers)
        plan: list[tuple[int, list[str]]] = [(heavy_workers, [str(heavy[0])])]
        for shard in _pack_shards(rest, rest_workers):
            plan.append((1, shard))
        return plan
    return [(1, shard) for shard in _pack_shards(units, worker_jobs)]


def _collapse_targets(root: Path, selected_specs: set[str], selected_cfgs: set[str], spec_cfgs: dict[str, list[str]]) -> list[Path]:
    """Collapse selected configs into .tla specs when all configs of a spec are included."""
    targets: list[Path] = []
    covered_specs = set(selected_specs)
    cfgs_by_spec: dict[str, set[str]] = {}
    cfg_to_spec = {cfg: spec for spec, cfgs in spec_cfgs.items() for cfg in cfgs}
    for cfg in selected_cfgs:
        spec = cfg_to_spec.get(cfg)
        if spec is None or spec in covered_specs:
            continue
        cfgs_by_spec.setdefault(spec, set()).add(cfg)

    for spec, cfgs in cfgs_by_spec.items():
        if cfgs >= set(spec_cfgs.get(spec, ())):
            covered_specs.add(spec)

    for spec in sorted(covered_specs):
        path = root / spec
        if path.is_file():
            targets.append(path)
    for spec in sorted(cfgs_by_spec):
        if spec in covered_specs:
            continue
        for cfg in sorted(cfgs_by_spec[spec]):
            path = root / cfg
            if path.is_file():
                targets.append(path)
    return targets


def filter_targets(root: Path, pattern: str) -> list[Path]:
    """Select TLA+ specs or configs matching a case-insensitive substring filter."""
    root = Path(root)
    needle = pattern.strip().lower()
    if not needle:
        raise ValueError("--filter pattern must be non-empty")
    spec_cfgs = discovered_spec_configs(root)
    selected_specs: set[str] = set()
    selected_cfgs: set[str] = set()
    for spec, cfgs in spec_cfgs.items():
        if needle in spec.lower():
            selected_specs.add(spec)
        else:
            for cfg in cfgs:
                if needle in cfg.lower():
                    selected_cfgs.add(cfg)
    targets = _collapse_targets(root, selected_specs, selected_cfgs, spec_cfgs)
    if not targets:
        raise ValueError(f"No TLA+ models matched filter: {pattern!r}")
    return targets


def _git_changed_files(root: Path, base: str | None = None) -> list[str]:
    """Collect modified, staged, and untracked POSIX paths relative to root."""
    changed: set[str] = set()
    status = subprocess.run(
        ["git", "status", "--porcelain=v1", "-uall"],
        cwd=root, capture_output=True, text=True, encoding="utf-8", errors="replace", check=True,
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
    if base:
        diff = subprocess.run(
            ["git", "diff", "--name-only", base],
            cwd=root, capture_output=True, text=True, encoding="utf-8", errors="replace", check=True,
        )
        for line in diff.stdout.splitlines():
            item = line.strip().replace("\\", "/")
            if item:
                changed.add(item)
    return sorted(changed)


def affected_targets(root: Path, changed_files: list[str]) -> list[Path]:
    """Map changed repository files via FORMAL_COVERAGE.json and TLA+ dependencies to targets."""
    root = Path(root)
    normalized = [f.replace("\\", "/").lstrip("./") for f in changed_files if f.strip()]
    if not normalized:
        return []

    spec_cfgs = discovered_spec_configs(root)
    # Changes to the TLA+ runner itself require checking the full suite.
    if any(f in {"tools/check_tla.py", "tools/tla/check.mjs"} for f in normalized):
        return _shard_targets(root, _default_targets(root))

    cov_path = root / "docs" / "internal" / "FORMAL_COVERAGE.json"
    models: dict[str, dict] = {}
    if cov_path.is_file():
        models = json.loads(cov_path.read_text(encoding="utf-8")).get("models", {})

    owner_to_specs: dict[str, list[str]] = {}
    instance_to_specs: dict[str, list[str]] = {}
    for spec_rel, meta in models.items():
        owner = meta.get("path")
        if owner:
            owner_to_specs.setdefault(owner, []).append(spec_rel)
        for inst in meta.get("instances", ()):
            instance_to_specs.setdefault(inst, []).append(spec_rel)

    selected_specs: set[str] = set()
    selected_cfgs: set[str] = set()
    cfg_to_spec = {cfg: spec for spec, cfgs in spec_cfgs.items() for cfg in cfgs}

    for rel in normalized:
        # Owner source file mapped in FORMAL_COVERAGE.json.
        for spec_rel in owner_to_specs.get(rel, ()):
            if spec_rel in spec_cfgs:
                selected_specs.add(spec_rel)
            else:
                for cfg in models.get(spec_rel, {}).get("configs", ()):
                    selected_cfgs.add(cfg)

        # Direct .cfg, .mutants.json, or .tla edit.
        if rel.endswith(".cfg") and rel in cfg_to_spec:
            selected_cfgs.add(rel)
        elif rel.endswith(".mutants.json"):
            spec_rel = rel.removesuffix(".mutants.json") + ".tla"
            if spec_rel in spec_cfgs:
                selected_specs.add(spec_rel)
        elif rel.endswith(".tla"):
            if rel in spec_cfgs:
                selected_specs.add(rel)
            else:
                # Helper/API module: select every spec referencing its module name.
                mod_name = Path(rel).stem
                for spec_rel in instance_to_specs.get(mod_name, ()):
                    if spec_rel in spec_cfgs:
                        selected_specs.add(spec_rel)
                pattern = re.compile(r"\b(?:EXTENDS|INSTANCE)\b[^\n]*\b" + re.escape(mod_name) + r"\b")
                for spec_rel in spec_cfgs:
                    spec_path = root / spec_rel
                    if spec_path.is_file() and pattern.search(spec_path.read_text(encoding="utf-8", errors="replace")):
                        selected_specs.add(spec_rel)

    return _collapse_targets(root, selected_specs, selected_cfgs, spec_cfgs)


def check(
    root=ROOT,
    *,
    targets: list[Path] | None = None,
    jobs: int | None = None,
    scoped: bool = False,
):
    root = Path(root)
    node = shutil.which("node")
    if node is None:
        raise RuntimeError("TLA checks need Node 20 or newer. See docs/BUILDING.md.")
    tools = root / "tools" / "tla"
    if not (tools / "node_modules" / "tla-ts" / "package.json").is_file():
        raise RuntimeError("Install model dependencies: npm ci --prefix tools/tla --ignore-scripts")

    effective_targets = _default_targets(root) if targets is None else list(targets)
    if scoped and not effective_targets:
        return []

    worker_jobs = resolve_tla_jobs(jobs)
    if worker_jobs == 1:
        shard_plan = [(1, [str(t) for t in effective_targets])]
    else:
        unit_targets = _shard_targets(root, effective_targets)
        shard_plan = _plan_shards(unit_targets, worker_jobs)

    def _run_shard(entry: tuple[int, list[str]]) -> subprocess.CompletedProcess:
        internal_workers, shard_args = entry
        cmd = [node, str(tools / "check.mjs"), "-json"]
        if internal_workers > 1:
            cmd += ["-workers", str(internal_workers)]
        cmd += shard_args
        return subprocess.run(cmd, cwd=root, text=True, capture_output=True)

    if len(shard_plan) == 1:
        results = [_run_shard(shard_plan[0])]
    else:
        with ThreadPoolExecutor(max_workers=len(shard_plan)) as pool:
            results = list(pool.map(_run_shard, shard_plan))

    rows = []
    errors = []
    for result in results:
        rows.extend(json.loads(line) for line in result.stdout.splitlines() if line.strip())
        if result.returncode:
            errors.append(result.stdout + result.stderr)

    if scoped:
        if errors or not rows:
            raise RuntimeError("Scoped TLA model/mutant checks failed.\n" + "".join(errors))
        return rows

    checked = {Path(row["name"]).name for row in rows if row.get("kind") == "model"}
    if errors or not REQUIRED.issubset(checked):
        raise RuntimeError("TLA model/mutant checks failed or required configs were not checked.\n"
                           + "".join(errors))
    missing = unchecked(rows, root)
    if missing:
        raise RuntimeError("TLA models or mutants on disk were not checked: " + ", ".join(missing))
    return rows


REQUIRED.update({'PngStage-collision.cfg', 'PresetPublish-link.cfg', 'CleanupWorker.cfg', 'PresetPublish.cfg', 'PngStage.cfg', 'PresetPublish-collision.cfg', 'PngStage-noFaults.cfg'})
REQUIRED.update({'PublishReplay-link.cfg', 'ScratchStatus.cfg', 'PublishReplay.cfg', 'ScratchStatus-collision.cfg', 'HelperWorkspace.cfg', 'ScratchStatus-concurrent.cfg', 'ScratchStatus-noFaults.cfg', 'ScratchStatus-concurrent-noFaults.cfg', 'HelperWorkspace-noFaults.cfg'})
REQUIRED.update({"SaveResult.cfg", "ManifestScan.cfg"})
REQUIRED.update({"MemoryWatch.cfg", "RestoreHandles.cfg"})
REQUIRED.update({"SocketSetup.cfg", "Admission.cfg", "ExportCleanup.cfg", "ExportCleanup-link.cfg"})
REQUIRED.add("CameraOnlyCapture.cfg")
REQUIRED.add("CollabRoom.cfg")
REQUIRED.update({"DollyRoot.cfg", "DollyRoot-success.cfg"})
REQUIRED.add("GameExitClose.cfg")
REQUIRED.add("ConsoleReconnect.cfg")
REQUIRED.update({"CameraSessionModes.cfg", "CameraSessionModes-success.cfg"})
REQUIRED.add("GameinfoTransaction.cfg")
REQUIRED.update({"UpdateRollback-fileToDir.cfg", "UpdateRollback-dirToFile.cfg", "CloseFlow.cfg", "GameinfoCleaners.cfg", "LaunchRecovery.cfg", "DialogRule.cfg", "GameinfoTransaction-api.cfg"})
REQUIRED.update({"ReplayToStageTransition.cfg", "FilmHotSwitch.cfg", "MultiLayerMatteRecovery.cfg", "PlayerCaptureRingCadence.cfg"})


REQUIRED.update({'LayerAdmission.cfg', 'ScratchCreate.cfg', 'UpdateStart.cfg', 'HistoryShare.cfg', 'ReaderStart.cfg', 'ReshadeResult.cfg'})


REQUIRED.update({"HotkeyStart.cfg", "MovieEnvironment.cfg", "FadeSurface.cfg", "CrashZipBudget.cfg", "ViewportSubrectContract.cfg", "ViewportPickTransaction.cfg", "CryptomatteIdMap.cfg"})

REQUIRED.update({"AssetEnvironment.cfg", "AssetFailure.cfg", "WindowCreate.cfg"})
REQUIRED.update({"ArchiveCreate.cfg", "SaveCleanup.cfg", "SavedSnapshot.cfg",
                 "TimingSwitch.cfg", "GameFileCache.cfg", "WriterAdmission.cfg"})

REQUIRED.update({"ReaderTerminal.cfg", "MediaFinalize.cfg", "VideoCompleteness.cfg"})


REQUIRED.update({"DrawProof.cfg", "CaptureFailure.cfg", "PlayerFailure.cfg"})
REQUIRED.update({"ConsoleStart.cfg", "PlaybackStart.cfg", "ConfigMode.cfg"})


REQUIRED.update({"CameraOwnership.cfg", "EncoderUnwind.cfg", "MediaDetach.cfg"})


REQUIRED.update({"MovieCancel.cfg", "LayerQueueAdmission.cfg"})


REQUIRED.update({"AudioWorkRetirement.cfg", "VoiceWindowReuse.cfg"})


REQUIRED.update({"VideoStopOwnership.cfg", "RecorderReadUncertainty.cfg", "WorkspaceEligibility.cfg"})


REQUIRED.update({"DefinitionsFirstRead.cfg", "ProjectOpenSnapshot.cfg"})
REQUIRED.add("PopupSelection.cfg")
REQUIRED.add("CameraSessionJoin-success.cfg")
REQUIRED.update({'ReleaseJoin.cfg', 'NativeSnapshotClose.cfg', 'CameraSessionJoin.cfg', 'CaptureRestoreJoin.cfg', 'PreparedShot.cfg', 'HeartbeatUnmap.cfg', 'StatusSnapshot.cfg'})
REQUIRED.add("HudOwnership.cfg")
REQUIRED.add("EditorEventQueue.cfg")
REQUIRED.add("BonePickerTransaction.cfg")
REQUIRED.add("ReleasePublishOrder.cfg")
REQUIRED.add("BridgeCommandAdmission.cfg")
REQUIRED.update({
    "AnimLayerStack.cfg", "CollabLayerMerge.cfg", "CurveSculptUndo.cfg",
    "MapPieceEdit.cfg", "UnifiedEditUndo.cfg", "VnmClipRepack.cfg",
})


def main(argv: list[str] | None = None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit upstream results, including mutant traces")
    parser.add_argument("-j", "--jobs", type=int, default=None, help="Bounded worker count (1..32; default scales with CPU cores up to 6)")
    scope = parser.add_mutually_exclusive_group()
    scope.add_argument("--filter", default=None, help="Run only TLA+ specs or configs matching this substring")
    scope.add_argument("--changed", action="store_true", help="Run only TLA+ models mapped to git-modified files via FORMAL_COVERAGE.json")
    parser.add_argument("--base", default=None, help="Optional git ref to include in --changed diff")
    args = parser.parse_args(argv)
    try:
        if args.filter is not None:
            targets = filter_targets(ROOT, args.filter)
            rows = check(ROOT, targets=targets, jobs=args.jobs, scoped=True)
        elif args.changed:
            changed = _git_changed_files(ROOT, base=args.base)
            targets = affected_targets(ROOT, changed)
            if not targets:
                if not args.json:
                    print("No changed files affect any TLA+ model (0 checked).")
                return 0
            rows = check(ROOT, targets=targets, jobs=args.jobs, scoped=True)
        else:
            rows = check(ROOT, jobs=args.jobs)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        print(error, file=sys.stderr)
        return 1
    for row in rows:
        if args.json:
            print(json.dumps(row))
        elif row["kind"] == "model":
            print(f"PASS {row['name']}: {row['states']} states")
        else:
            print(f"KILLED {row['name']}: {row['rule']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
