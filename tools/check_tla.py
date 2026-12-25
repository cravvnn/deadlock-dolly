"""Run source-side models and mutants. Node is a development dependency only."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
REQUIRED = {'BridgeClose.cfg','MediaAdmission.cfg','AttachObservation.cfg','StillCleanup.cfg','ScratchCompletion.cfg','ScrollCommand.cfg',"SceneOpacity.cfg", "PlayersRestoreRetry.cfg", "PlayersRecovery.cfg", "CleanupResult-guarded.cfg", "BackupPublish.cfg", "BackupPublish-link.cfg", "AtomicMode.cfg", "AtomicMode-noFaults.cfg", "AtomicCopy.cfg", "UpdateRollback.cfg", "WorkspaceCleanup.cfg", "LauncherHandoff.cfg", "FollowSelection.cfg", "CleanupMarker.cfg", "FollowLens.cfg", "PlaybackIdentity.cfg", "StageLightMount.cfg", "RenderQueue.cfg", "TiledStillTransaction.cfg", "OpticalAccumulation.cfg", "CustomMapMount.cfg", "GizmoDragOverride.cfg", "IkSpaceSwitchDag.cfg"}
SKIP_DIRS = {"node_modules", "vendor", "dist", "build", "testdata"}
MODEL_DIRS = ("dolly", "native", "tools")


def _model_dirs(directory: Path):
    yield directory
    for child in sorted(directory.iterdir()):
        if child.is_dir() and not child.name.startswith(".") and child.name not in SKIP_DIRS:
            yield from _model_dirs(child)


def discovered_models(root=ROOT):
    configs, mutants = set(), {}
    for top in MODEL_DIRS:
        for directory in _model_dirs(Path(root) / top):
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


def check(root=ROOT):
    node = shutil.which("node")
    if node is None:
        raise RuntimeError("TLA checks need Node 20 or newer. See docs/BUILDING.md.")
    tools = root / "tools" / "tla"
    if not (tools / "node_modules" / "tla-ts" / "package.json").is_file():
        raise RuntimeError("Install model dependencies: npm ci --prefix tools/tla --ignore-scripts")
    targets = [
        root / "dolly",
        *(root / "tools" / name for name in ("AssetEnvironment.cfg", "AssetFailure.cfg", "WindowCreate.cfg", "VoiceWindowReuse.cfg", "ReleasePublishOrder.cfg")),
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
    jobs = int(os.environ.get("DOLLY_TLA_JOBS", os.environ.get("DOLLY_TEST_JOBS", "1")))
    if not 1 <= jobs <= 32:
        raise ValueError("DOLLY_TLA_JOBS must be between 1 and 32")

    if jobs == 1:
        shards = [[str(t) for t in targets]]
    else:
        unit_targets = _shard_targets(root, targets)
        worker_count = min(jobs, len(unit_targets)) or 1
        shards = [[] for _ in range(worker_count)]
        for index, unit in enumerate(unit_targets):
            shards[index % worker_count].append(str(unit))
        shards = [s for s in shards if s]

    def _run_shard(shard_args: list[str]) -> subprocess.CompletedProcess:
        return subprocess.run(
            [node, str(tools / "check.mjs"), "-json", *shard_args],
            cwd=root, text=True, capture_output=True,
        )

    if len(shards) == 1:
        results = [_run_shard(shards[0])]
    else:
        with ThreadPoolExecutor(max_workers=len(shards)) as pool:
            results = list(pool.map(_run_shard, shards))

    rows = []
    errors = []
    for result in results:
        rows.extend(json.loads(line) for line in result.stdout.splitlines() if line.strip())
        if result.returncode:
            errors.append(result.stdout + result.stderr)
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
REQUIRED.update({"ReplayToStageTransition.cfg", "MultiLayerMatteRecovery.cfg", "PlayerCaptureRingCadence.cfg"})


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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit upstream results, including mutant traces")
    args = parser.parse_args()
    try:
        rows = check()
    except (OSError, ValueError, RuntimeError) as error:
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
