"""Crash-safe Render Queue engine and atomic WAL journal (Drop 3: C4-3).

Pure module (zero Tk or native DLL imports) owning:
- ``queue.json`` v1/v2 reconciliation via canonical ``spec_sha256`` per item
- Atomic WAL state journal (``<queue>.state.json``) written via
  ``write_temp -> flush -> fsync -> replace_retrying`` on every transition
- Corrupt journal quarantine (atomic move to ``.state.corrupt-<utc>.json``,
  pruned to at most 4 copies; never deletes output media)
- ``runner_pid`` liveness check before cleaning ``.partial.<ext>``, ``*.part``,
  or ``*.dolly_tmp`` leftovers on crash recovery
- Explicit no-auto-resume after crash (transitions to ``paused_after_crash``)
- DAG dependency ordering (``depends_on``), Pause/Resume/Skip/Retry/CancelAll,
  and ``DLYQUE01`` snapshot projection for the Kara in-game Export Queue drawer.
"""
from __future__ import annotations

from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass, field, replace
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import secrets
import sys
import threading
import time
import uuid
from typing import Any

from . import file_ops, render_history, render_queue_wire as qwire
from .settings import _unique_object

STATE_FORMAT = "dolly-render-queue-state"
STATE_VERSION = 1
MAX_STATE_BYTES = 256 * 1024
MAX_CORRUPT_COPIES = 4
MAX_RETRIES_LIMIT = 5
HEARTBEAT_SECONDS = 1.0

QUEUE_STATUSES = (
    "idle",
    "running",
    "pausing",
    "paused",
    "paused_after_crash",
    "cancelled",
    "completed",
    "faulted",
)

ITEM_STATUSES = (
    "pending",
    "preparing",
    "running",
    "paused_crash",
    "completed",
    "failed",
    "skipped",
    "cancelled",
)


def _utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _utc_stamp() -> str:
    return datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")


def is_pid_alive(pid: int | None) -> bool:
    """Return True iff *pid* refers to a live OS process (fail-safe on Windows)."""
    if not isinstance(pid, int) or isinstance(pid, bool) or pid <= 0:
        return False
    if pid == os.getpid():
        return True
    if os.name == "nt":
        import ctypes

        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        STILL_ACTIVE = 259
        kernel32 = ctypes.windll.kernel32
        handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
        if not handle:
            err = ctypes.GetLastError()
            # ERROR_ACCESS_DENIED (5) means a live elevated/system process holds that PID.
            return err == 5
        try:
            code = ctypes.c_ulong(0)
            if not kernel32.GetExitCodeProcess(handle, ctypes.byref(code)):
                return True
            return code.value == STILL_ACTIVE
        finally:
            kernel32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False


def _atomic_write_json(path: Path, payload: Mapping[str, Any]) -> None:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(payload, indent=2, ensure_ascii=False).encode("utf-8")
    if len(raw) > MAX_STATE_BYTES:
        raise ValueError(f"Render queue WAL exceeds {MAX_STATE_BYTES} bytes.")
    tmp = target.with_name(f".{target.name}.{secrets.token_hex(8)}.tmp")
    try:
        with tmp.open("wb") as handle:
            handle.write(raw)
            handle.flush()
            os.fsync(handle.fileno())
        file_ops.replace_retrying(tmp, target)
    finally:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass


def compute_item_spec_sha256(item: Mapping[str, Any]) -> str:
    canonical = {
        "item_id": str(item.get("item_id", "")),
        "kind": str(item.get("kind", "shot")),
        "shot": str(item.get("shot", "")),
        "film_path": str(item.get("film_path", "")),
        "output": str(item.get("output", "")),
        "demo": str(item.get("demo", "")),
        "codec": str(item.get("codec", "auto")),
        "fps": int(item.get("fps", 60)),
        "shutter_samples": int(item.get("shutter_samples", 1)),
        "shutter_angle": int(item.get("shutter_angle", 180)),
        "resolution": str(item.get("resolution", "")),
        "passes": list(item.get("passes", ("color",))),
        "depends_on": list(item.get("depends_on", ())),
        "trim_in_s": item.get("trim_in_s"),
        "trim_out_s": item.get("trim_out_s"),
        "overrides": item.get("overrides") or {},
        "enabled": bool(item.get("enabled", True)),
    }
    if item.get("game_audio"):
        canonical["game_audio"] = True
    if item.get("reconstructed_audio"):
        canonical["reconstructed_audio"] = True
    blob = json.dumps(canonical, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(blob).hexdigest()


def state_path_for_queue(queue_path: str | Path) -> Path:
    qp = Path(queue_path)
    return qp.with_name(qp.name + ".state.json")


def default_desktop_queue_dir() -> Path:
    local = os.environ.get("LOCALAPPDATA")
    if local:
        return Path(local) / "DeadlockDolly" / "render_queue"
    return Path.home() / ".deadlock_dolly" / "render_queue"


def _prune_corrupt_copies(state_path: Path, max_copies: int = MAX_CORRUPT_COPIES) -> None:
    prefix = state_path.name.removesuffix(".state.json") + ".state.corrupt-"
    parent = state_path.parent
    if not parent.is_dir():
        return
    copies = sorted(
        (p for p in parent.iterdir() if p.is_file() and p.name.startswith(prefix) and p.name.endswith(".json")),
        key=lambda p: p.stat().st_mtime,
        reverse=True,
    )
    for stale in copies[max_copies:]:
        try:
            stale.unlink(missing_ok=True)
        except OSError:
            pass


def quarantine_corrupt_state(state_path: Path) -> Path | None:
    """Atomically quarantine a corrupt WAL state file (at most 4 copies kept)."""
    if not state_path.exists() or not state_path.is_file():
        return None
    stem = state_path.name.removesuffix(".state.json")
    dest = state_path.with_name(f"{stem}.state.corrupt-{_utc_stamp()}-{secrets.token_hex(3)}.json")
    try:
        file_ops.replace_retrying(state_path, dest)
    except OSError:
        return None
    _prune_corrupt_copies(state_path, MAX_CORRUPT_COPIES)
    return dest


def cleanup_item_partials(output_path: str | Path, output_dir: str | Path | None = None) -> list[str]:
    """Remove unfinalized partial artifacts for an interrupted item, never final outputs."""
    removed: list[str] = []
    out_p = Path(output_path) if output_path else None
    candidates: list[Path] = []
    if out_p is not None:
        # VideoExport partial naming: <stem>.partial<suffix>
        candidates.append(out_p.with_name(out_p.stem + ".partial" + out_p.suffix))
        candidates.append(out_p.with_name(out_p.name + ".part"))
        candidates.append(out_p.with_name(out_p.name + ".dolly_tmp"))
    scan_dirs: list[Path] = []
    if output_dir:
        d = Path(output_dir)
        if d.is_dir():
            scan_dirs.append(d)
    if out_p is not None:
        take_dir = out_p.with_suffix("")
        if take_dir.is_dir() and take_dir not in scan_dirs:
            scan_dirs.append(take_dir)
    for c in candidates:
        if c.is_file() and not c.is_symlink():
            try:
                c.unlink()
                removed.append(str(c))
            except OSError:
                pass
    for d in scan_dirs:
        try:
            for entry in d.rglob("*"):
                if not entry.is_file() or entry.is_symlink():
                    continue
                name = entry.name.casefold()
                if name.endswith(".part") or name.endswith(".dolly_tmp") or ".partial." in name:
                    try:
                        entry.unlink()
                        removed.append(str(entry))
                    except OSError:
                        pass
        except OSError:
            pass
    return removed


@dataclass
class QueueCheckpoint:
    phase: str = ""
    frame: int = 0
    fraction: float = 0.0
    completed_passes: list[str] = field(default_factory=list)
    output_dir: str = ""

    def to_dict(self) -> dict[str, Any]:
        return {
            "phase": self.phase,
            "frame": int(self.frame),
            "fraction": max(0.0, min(1.0, float(self.fraction))),
            "completed_passes": list(self.completed_passes),
            "output_dir": self.output_dir,
        }

    @classmethod
    def from_dict(cls, raw: Mapping[str, Any] | None) -> "QueueCheckpoint":
        if not isinstance(raw, Mapping):
            return cls()
        passes = raw.get("completed_passes")
        clean_passes = [str(p) for p in passes] if isinstance(passes, list) else []
        return cls(
            phase=str(raw.get("phase", "")),
            frame=int(raw.get("frame", 0) or 0),
            fraction=max(0.0, min(1.0, float(raw.get("fraction", 0.0) or 0.0))),
            completed_passes=clean_passes,
            output_dir=str(raw.get("output_dir", "")),
        )


@dataclass
class QueueItemState:
    item_id: str
    status: str = "pending"
    spec_sha256: str = ""
    attempt: int = 0
    max_retries: int = 1
    started_utc: str = ""
    finished_utc: str = ""
    error_code: str = ""
    error: str = ""
    output_final: str = ""
    checkpoint: QueueCheckpoint = field(default_factory=QueueCheckpoint)

    def to_dict(self) -> dict[str, Any]:
        return {
            "status": self.status,
            "spec_sha256": self.spec_sha256,
            "attempt": int(self.attempt),
            "max_retries": int(self.max_retries),
            "started_utc": self.started_utc,
            "finished_utc": self.finished_utc,
            "error_code": self.error_code,
            "error": self.error,
            "output_final": self.output_final,
            "checkpoint": self.checkpoint.to_dict(),
        }

    @classmethod
    def from_dict(cls, item_id: str, raw: Mapping[str, Any]) -> "QueueItemState":
        status = str(raw.get("status", "pending"))
        if status not in ITEM_STATUSES:
            raise ValueError(f"Unknown item status: {status!r}")
        return cls(
            item_id=item_id,
            status=status,
            spec_sha256=str(raw.get("spec_sha256", "")),
            attempt=max(0, int(raw.get("attempt", 0))),
            max_retries=max(0, min(MAX_RETRIES_LIMIT, int(raw.get("max_retries", 1)))),
            started_utc=str(raw.get("started_utc", "")),
            finished_utc=str(raw.get("finished_utc", "")),
            error_code=str(raw.get("error_code", "")),
            error=str(raw.get("error", "")),
            output_final=str(raw.get("output_final", "")),
            checkpoint=QueueCheckpoint.from_dict(raw.get("checkpoint")),
        )


@dataclass
class QueueItemSpec:
    item_id: str
    shot_path: Path | None
    output_path: Path
    shot_name: str
    kind: str = "shot"  # "shot" | "film_shot" | "film_stitch" | "still"
    mode: str = "replay"  # "replay" | "stage"
    film_path: Path | None = None
    demo_path: Path | None = None
    codec: str = "auto"
    fps: int = 60
    shutter_samples: int = 1
    shutter_angle: int = 180
    resolution: str = ""
    passes: tuple[str, ...] = ("color",)
    depends_on: tuple[str, ...] = ()
    priority_group: str = ""
    max_retries: int = 1
    trim_in_s: float | None = None
    trim_out_s: float | None = None
    overrides: dict[str, Any] = field(default_factory=dict)
    enabled: bool = True
    game_audio: bool = False
    reconstructed_audio: bool = False

    def spec_sha256(self) -> str:
        payload: dict[str, Any] = {
            "item_id": self.item_id,
            "kind": self.kind,
            "shot": str(self.shot_path) if self.shot_path else "",
            "film_path": str(self.film_path) if self.film_path else "",
            "output": str(self.output_path),
            "demo": str(self.demo_path) if self.demo_path else "",
            "codec": self.codec,
            "fps": self.fps,
            "shutter_samples": self.shutter_samples,
            "shutter_angle": self.shutter_angle,
            "resolution": self.resolution,
            "passes": list(self.passes),
            "depends_on": list(self.depends_on),
            "trim_in_s": self.trim_in_s,
            "trim_out_s": self.trim_out_s,
            "overrides": self.overrides,
            "enabled": self.enabled,
        }
        if self.game_audio:
            payload["game_audio"] = True
        if self.reconstructed_audio:
            payload["reconstructed_audio"] = True
        return compute_item_spec_sha256(payload)

    def short_summary(self) -> str:
        parts = [f"{self.fps}fps", self.codec]
        extra = [p for p in self.passes if p != "color"]
        if extra:
            parts.append("+" + ",".join(extra[:2]))
        return " ".join(parts)[:51]


class ActiveRunnerConflictError(RuntimeError):
    """Raised when another live Dolly process currently owns the queue WAL."""


def validate_dag(specs: Sequence[QueueItemSpec]) -> None:
    """Validate depends_on references and reject dependency cycles."""
    by_id = {s.item_id: s for s in specs}
    for s in specs:
        for dep in s.depends_on:
            if dep == s.item_id:
                raise ValueError(f"Queue item '{s.item_id}' cannot depend on itself.")
            if dep not in by_id:
                raise ValueError(f"Queue item '{s.item_id}' depends on unknown item '{dep}'.")
    visiting: set[str] = set()
    visited: set[str] = set()

    def dfs(node: str) -> None:
        if node in visited:
            return
        if node in visiting:
            raise ValueError(f"Cyclic queue dependency involving '{node}'.")
        visiting.add(node)
        for dep in by_id[node].depends_on:
            dfs(dep)
        visiting.remove(node)
        visited.add(node)

    for s in specs:
        dfs(s.item_id)


class RenderQueueEngine:
    """Crash-safe stateful render queue with atomic WAL persistence."""

    def __init__(
        self,
        specs: Sequence[QueueItemSpec],
        *,
        state_path: Path | None = None,
        queue_sha256: str = "",
        pid_alive_fn: Callable[[int | None], bool] = is_pid_alive,
    ) -> None:
        validate_dag(specs)
        self._lock = threading.RLock()
        self._pid_alive = pid_alive_fn
        self.state_path: Path | None = Path(state_path) if state_path is not None else None
        self.queue_sha256 = queue_sha256
        self.specs: dict[str, QueueItemSpec] = {s.item_id: s for s in specs}
        self.order: list[str] = [s.item_id for s in specs]
        self.items: dict[str, QueueItemState] = {
            s.item_id: QueueItemState(
                item_id=s.item_id,
                status="skipped" if not s.enabled else "pending",
                spec_sha256=s.spec_sha256(),
                max_retries=s.max_retries,
            )
            for s in specs
        }
        self.status: str = "idle"
        self.runner_pid: int = 0
        self.run_id: str = uuid.uuid4().hex[:12]
        self.updated_utc: str = _utc_now()
        self.wal_generation: int = 0
        self.quarantined_state: Path | None = None
        self.cleaned_partials: list[str] = []
        self._last_heartbeat: float = 0.0

        if self.state_path is not None and self.state_path.exists():
            self._load_and_recover()

    def _load_and_recover(self) -> None:
        assert self.state_path is not None
        try:
            raw_bytes = self.state_path.read_bytes()
            if len(raw_bytes) > MAX_STATE_BYTES:
                raise ValueError("WAL state file exceeds max size")
            payload = json.loads(raw_bytes.decode("utf-8-sig"), object_pairs_hook=_unique_object)
            if not isinstance(payload, dict) or payload.get("format") != STATE_FORMAT:
                raise ValueError("Invalid WAL format")
            if payload.get("version") != STATE_VERSION:
                raise ValueError("Unsupported WAL version")
            st = str(payload.get("status", "idle"))
            if st not in QUEUE_STATUSES:
                raise ValueError(f"Unknown WAL status {st!r}")
            raw_items = payload.get("items")
            if not isinstance(raw_items, dict):
                raise ValueError("WAL items must be an object")
            loaded_items = {
                str(k): QueueItemState.from_dict(str(k), v)
                for k, v in raw_items.items()
                if isinstance(v, Mapping)
            }
            old_pid = int(payload.get("runner_pid", 0) or 0)
            old_order = [str(x) for x in payload.get("order", []) if isinstance(x, str)]
            old_gen = max(0, int(payload.get("wal_generation", 0) or 0))
        except (OSError, ValueError, TypeError, RecursionError):
            self.quarantined_state = quarantine_corrupt_state(self.state_path)
            self.status = "idle"
            self.persist()
            return

        had_inflight = st in ("running", "pausing") or any(
            it.status in ("preparing", "running") for it in loaded_items.values()
        )
        if had_inflight and old_pid and old_pid != os.getpid() and self._pid_alive(old_pid):
            raise ActiveRunnerConflictError(
                f"Another Dolly render queue runner (PID {old_pid}) is still active; "
                "partial files were left untouched."
            )

        # Reconcile persisted items against current specs via spec_sha256.
        reconciled_order: list[str] = [iid for iid in old_order if iid in self.specs]
        for iid in self.order:
            if iid not in reconciled_order:
                reconciled_order.append(iid)
        self.order = reconciled_order
        self.wal_generation = old_gen

        crashed_any = False
        for iid, spec in self.specs.items():
            sha = spec.spec_sha256()
            prev = loaded_items.get(iid)
            if prev is None or prev.spec_sha256 != sha:
                self.items[iid] = QueueItemState(
                    item_id=iid,
                    status="skipped" if not spec.enabled else "pending",
                    spec_sha256=sha,
                    max_retries=spec.max_retries,
                )
                continue
            if prev.status in ("preparing", "running"):
                # Old runner_pid confirmed dead -> safe to clean partial files while
                # preserving completed_passes recorded in checkpoint.
                self.cleaned_partials.extend(
                    cleanup_item_partials(spec.output_path, prev.checkpoint.output_dir or None)
                )
                prev.status = "paused_crash"
                prev.error_code = "interrupted_by_crash"
                prev.error = "Interrupted by crash; partials cleaned. Resume or retry when ready."
                prev.finished_utc = _utc_now()
                crashed_any = True
            prev.max_retries = spec.max_retries
            self.items[iid] = prev

        if crashed_any or st in ("running", "pausing", "paused_after_crash"):
            self.status = "paused_after_crash" if (crashed_any or st == "paused_after_crash") else "paused"
            self.runner_pid = 0
            self.persist()
        else:
            self.status = st if st in ("idle", "paused", "completed", "cancelled", "faulted") else "idle"
            self.runner_pid = 0

    def to_state_dict(self) -> dict[str, Any]:
        return {
            "format": STATE_FORMAT,
            "version": STATE_VERSION,
            "queue_sha256": self.queue_sha256,
            "runner_pid": int(self.runner_pid),
            "run_id": self.run_id,
            "updated_utc": self.updated_utc,
            "wal_generation": int(self.wal_generation),
            "status": self.status,
            "order": list(self.order),
            "items": {iid: self.items[iid].to_dict() for iid in self.order if iid in self.items},
        }

    def persist(self) -> None:
        with self._lock:
            self.wal_generation += 1
            self.updated_utc = _utc_now()
            self._last_heartbeat = time.monotonic()
            if self.state_path is not None:
                _atomic_write_json(self.state_path, self.to_state_dict())

    def add_item(self, spec: QueueItemSpec) -> None:
        self.append_specs((spec,))

    def append_specs(self, specs: Sequence[QueueItemSpec]) -> list[str]:
        """Atomically validate and append a batch of specs (e.g. a compiled film DAG) in one WAL write."""
        batch = list(specs)
        if not batch:
            return []
        with self._lock:
            seen_batch: set[str] = set()
            for spec in batch:
                if spec.item_id in self.specs or spec.item_id in seen_batch:
                    raise ValueError(f"Duplicate queue item id: {spec.item_id}")
                seen_batch.add(spec.item_id)
            candidate = [self.specs[i] for i in self.order] + batch
            validate_dag(candidate)
            added_ids: list[str] = []
            for spec in batch:
                self.specs[spec.item_id] = spec
                self.order.append(spec.item_id)
                self.items[spec.item_id] = QueueItemState(
                    item_id=spec.item_id,
                    status="skipped" if not spec.enabled else "pending",
                    spec_sha256=spec.spec_sha256(),
                    max_retries=spec.max_retries,
                )
                added_ids.append(spec.item_id)
            if self.status == "completed":
                self.status = "idle"
            self.persist()
            return added_ids

    @classmethod
    def from_film(
        cls,
        film: Any,
        *,
        output_path: str | Path,
        film_path: str | Path | None = None,
        clips_dir: str | Path | None = None,
        passes: Sequence[str] = ("color",),
        export_otio: bool = True,
        export_edl: bool = True,
        state_path: Path | None = None,
        base_dir: str | Path | None = None,
        staged_custom_map: Any = None,
        pid_alive_fn: Callable[[int | None], bool] = is_pid_alive,
    ) -> "RenderQueueEngine":
        """Compile a `.dlyfilm` into its shot + stitch DAG and return a WAL-backed queue engine."""
        from . import film_export

        specs = film_export.compile_film_to_queue_specs(
            film,
            output_path=output_path,
            film_path=film_path,
            clips_dir=clips_dir,
            passes=passes,
            export_otio=export_otio,
            export_edl=export_edl,
            base_dir=base_dir,
            staged_custom_map=staged_custom_map,
        )
        return cls(specs, state_path=state_path, pid_alive_fn=pid_alive_fn)

    def enqueue_film(
        self,
        film: Any,
        *,
        output_path: str | Path,
        film_path: str | Path | None = None,
        clips_dir: str | Path | None = None,
        passes: Sequence[str] = ("color",),
        export_otio: bool = True,
        export_edl: bool = True,
        base_dir: str | Path | None = None,
        staged_custom_map: Any = None,
    ) -> list[str]:
        """Compile a `.dlyfilm` and append all shot + stitch items atomically in one WAL write."""
        from . import film_export

        specs = film_export.compile_film_to_queue_specs(
            film,
            output_path=output_path,
            film_path=film_path,
            clips_dir=clips_dir,
            passes=passes,
            export_otio=export_otio,
            export_edl=export_edl,
            base_dir=base_dir,
            staged_custom_map=staged_custom_map,
        )
        return self.append_specs(specs)

    def remove_item(self, item_id: str) -> bool:
        with self._lock:
            st = self.items.get(item_id)
            if st is None:
                return False
            if st.status in ("preparing", "running"):
                raise ValueError("Cannot remove an active running item; skip or cancel first.")
            for other_id, spec in self.specs.items():
                if other_id != item_id and item_id in spec.depends_on:
                    raise ValueError(f"Cannot remove '{item_id}' while '{other_id}' depends on it.")
            self.specs.pop(item_id, None)
            self.items.pop(item_id, None)
            self.order = [i for i in self.order if i != item_id]
            self.persist()
            return True

    def reorder(self, new_order: Sequence[str]) -> None:
        order_list = list(new_order)
        if set(order_list) != set(self.order) or len(order_list) != len(self.order):
            raise ValueError("Reorder must contain the exact set of queue item IDs.")
        pos = {iid: idx for idx, iid in enumerate(order_list)}
        for iid in order_list:
            for dep in self.specs[iid].depends_on:
                if pos[dep] >= pos[iid]:
                    raise ValueError(f"Cannot place '{iid}' before its dependency '{dep}'.")
        self.order = order_list
        self.persist()

    def move_item(self, item_id: str, delta: int) -> bool:
        if item_id not in self.order:
            return False
        idx = self.order.index(item_id)
        target = idx + delta
        if not (0 <= target < len(self.order)):
            return False
        proposed = list(self.order)
        proposed[idx], proposed[target] = proposed[target], proposed[idx]
        try:
            self.reorder(proposed)
        except ValueError:
            return False
        return True

    def is_blocked_by_dep(self, item_id: str) -> tuple[bool, str]:
        spec = self.specs[item_id]
        for dep in spec.depends_on:
            dep_st = self.items[dep].status
            if dep_st in ("failed", "skipped", "cancelled"):
                return True, f"blocked: dependency '{dep}' {dep_st}"
            if dep_st != "completed":
                return True, f"waiting on '{dep}'"
        return False, ""

    def active_item_id(self) -> str | None:
        for iid in self.order:
            if self.items[iid].status in ("preparing", "running"):
                return iid
        return None

    def next_runnable_item_id(self) -> str | None:
        if self.active_item_id() is not None:
            return None
        for iid in self.order:
            st = self.items[iid]
            if st.status != "pending":
                continue
            blocked, _reason = self.is_blocked_by_dep(iid)
            if not blocked:
                return iid
        return None

    def mark_preparing(self, item_id: str) -> QueueItemState:
        if self.active_item_id() is not None:
            raise RuntimeError("Another render queue item is already active.")
        st = self.items[item_id]
        if st.status != "pending":
            raise RuntimeError(f"Item '{item_id}' is not pending (state={st.status}).")
        blocked, reason = self.is_blocked_by_dep(item_id)
        if blocked:
            raise RuntimeError(f"Item '{item_id}' cannot start: {reason}")
        if st.attempt >= st.max_retries + 1:
            raise RuntimeError(f"Item '{item_id}' exceeded max retries ({st.max_retries}).")
        st.status = "preparing"
        st.attempt += 1
        st.started_utc = _utc_now()
        st.finished_utc = ""
        st.error_code = ""
        st.error = ""
        self.status = "running"
        self.runner_pid = os.getpid()
        self.persist()
        return st

    def mark_running(self, item_id: str, *, output_dir: str = "", phase: str = "color") -> None:
        st = self.items[item_id]
        st.status = "running"
        if output_dir:
            st.checkpoint.output_dir = output_dir
        st.checkpoint.phase = phase
        self.runner_pid = os.getpid()
        self.persist()

    def update_progress(
        self,
        item_id: str,
        *,
        phase: str = "",
        frame: int | None = None,
        fraction: float | None = None,
        completed_pass: str | None = None,
        force_persist: bool = False,
    ) -> None:
        st = self.items[item_id]
        if phase:
            st.checkpoint.phase = phase
        if frame is not None:
            st.checkpoint.frame = int(frame)
        if fraction is not None:
            st.checkpoint.fraction = max(0.0, min(1.0, float(fraction)))
        if completed_pass and completed_pass not in st.checkpoint.completed_passes:
            st.checkpoint.completed_passes.append(completed_pass)
            force_persist = True
        if force_persist or (time.monotonic() - self._last_heartbeat >= HEARTBEAT_SECONDS):
            self.persist()

    def mark_completed(self, item_id: str, *, output_final: str = "") -> None:
        with self._lock:
            st = self.items[item_id]
            if st.status in ("skipped", "cancelled"):
                return
            st.status = "completed"
            st.finished_utc = _utc_now()
            st.output_final = output_final or str(self.specs[item_id].output_path)
            st.checkpoint.fraction = 1.0
            st.checkpoint.phase = "done"
            self._finalize_idle_or_paused()
            self.persist()

    def mark_failed(self, item_id: str, error: str, *, error_code: str = "render_failed") -> None:
        with self._lock:
            st = self.items[item_id]
            spec = self.specs[item_id]
            cleanup_item_partials(spec.output_path, st.checkpoint.output_dir or None)
            st.status = "failed"
            st.finished_utc = _utc_now()
            st.error_code = error_code
            st.error = str(error)[:240]
            self._finalize_idle_or_paused()
            self.persist()

    def _finalize_idle_or_paused(self) -> None:
        if self.status == "pausing":
            self.status = "paused"
            self.runner_pid = 0
            return
        if self.next_runnable_item_id() is None and self.active_item_id() is None:
            failed = any(self.items[i].status == "failed" for i in self.order)
            self.status = "faulted" if failed else "completed"
            self.runner_pid = 0

    def request_pause(self) -> None:
        with self._lock:
            if self.status == "running":
                if self.active_item_id() is None:
                    self.status = "paused"
                    self.runner_pid = 0
                else:
                    self.status = "pausing"
                self.persist()

    def resume(self) -> None:
        with self._lock:
            if self.active_item_id() is not None:
                return
            # Promote paused_crash items back to pending only on explicit user resume.
            for iid in self.order:
                st = self.items[iid]
                if st.status == "paused_crash":
                    st.status = "pending"
                    st.error_code = ""
                    st.error = ""
            if self.status in ("paused", "paused_after_crash", "cancelled", "faulted", "idle"):
                self.status = "idle"
                self.runner_pid = 0
                self.persist()

    def skip_item(self, item_id: str) -> bool:
        with self._lock:
            st = self.items.get(item_id)
            if st is None or st.status in ("completed", "skipped"):
                return False
            spec = self.specs[item_id]
            if st.status in ("preparing", "running"):
                cleanup_item_partials(spec.output_path, st.checkpoint.output_dir or None)
            st.status = "skipped"
            st.finished_utc = _utc_now()
            st.error_code = "skipped_by_user"
            st.error = "Skipped by user."
            self._finalize_idle_or_paused()
            self.persist()
            return True

    def retry_item(self, item_id: str) -> bool:
        with self._lock:
            st = self.items.get(item_id)
            if st is None or st.status not in ("failed", "paused_crash", "skipped", "cancelled"):
                return False
            # Enforce RenderQueue.tla::AttemptsBounded strictly: never silently
            # decrement attempt past max_retries + 1.
            if st.status == "failed" and st.attempt >= st.max_retries + 1:
                return False
            st.status = "pending"
            st.error_code = ""
            st.error = ""
            st.finished_utc = ""
            if self.status in ("completed", "faulted", "cancelled", "paused_after_crash"):
                self.status = "idle"
            self.persist()
            return True

    def retry_all_failed(self) -> int:
        count = 0
        for iid in self.order:
            if self.items[iid].status in ("failed", "paused_crash"):
                if self.retry_item(iid):
                    count += 1
        return count

    def cancel_all(self) -> None:
        for iid in self.order:
            st = self.items[iid]
            if st.status in ("preparing", "running"):
                cleanup_item_partials(self.specs[iid].output_path, st.checkpoint.output_dir or None)
                st.status = "cancelled"
                st.finished_utc = _utc_now()
            elif st.status == "pending":
                st.status = "cancelled"
                st.finished_utc = _utc_now()
        self.status = "cancelled"
        self.runner_pid = 0
        self.persist()

    def item_id_for_hash(self, item_hash: int) -> str | None:
        target = int(item_hash) & 0xFFFFFFFF
        for iid in self.order:
            if qwire.item_hash32(iid) == target:
                return iid
        return None

    def to_wire_snapshot(self, *, eta_seconds: float = -1.0) -> qwire.QueueWireSnapshot:
        total = len(self.order)
        completed = sum(1 for i in self.order if self.items[i].status == "completed")
        failed = sum(1 for i in self.order if self.items[i].status == "failed")
        skipped = sum(1 for i in self.order if self.items[i].status in ("skipped", "cancelled"))
        active_id = self.active_item_id()
        active_idx = self.order.index(active_id) if active_id is not None else -1
        active_progress = self.items[active_id].checkpoint.fraction if active_id is not None else (
            completed / total if total else 0.0
        )
        active_label = self.specs[active_id].shot_name if active_id is not None else ""

        window_start = 0
        if active_idx >= qwire.MAX_VISIBLE_ROWS:
            window_start = max(0, active_idx - 2)
        window_ids = self.order[window_start : window_start + qwire.MAX_VISIBLE_ROWS]

        rows: list[qwire.QueueRowSnapshot] = []
        for iid in window_ids:
            spec = self.specs[iid]
            st = self.items[iid]
            blocked, dep_msg = self.is_blocked_by_dep(iid)
            summary = st.error if st.status in ("failed", "paused_crash") and st.error else (
                dep_msg if blocked and st.status == "pending" else spec.short_summary()
            )
            rows.append(
                qwire.QueueRowSnapshot(
                    item_id=iid,
                    item_hash=qwire.item_hash32(iid),
                    state=st.status,
                    kind=spec.kind,
                    mode=spec.mode,
                    attempt=st.attempt,
                    progress=st.checkpoint.fraction,
                    active=(iid == active_id),
                    can_retry=st.status in ("failed", "paused_crash", "skipped", "cancelled"),
                    can_skip=st.status in ("pending", "preparing", "running"),
                    blocked_by_dep=blocked,
                    label=spec.shot_name or iid,
                    summary=summary[:51],
                )
            )

        has_runnable = self.next_runnable_item_id() is not None
        has_retryable = any(self.items[i].status in ("failed", "paused_crash") for i in self.order)
        flags = 0
        if self.status in ("idle", "completed", "faulted", "cancelled") and has_runnable:
            flags |= qwire.FLAG_CAN_START
        if self.status == "running":
            flags |= qwire.FLAG_CAN_PAUSE
        if self.status in ("paused", "paused_after_crash"):
            flags |= qwire.FLAG_CAN_RESUME
        if active_id is not None or has_runnable:
            flags |= qwire.FLAG_CAN_SKIP
        if has_retryable:
            flags |= qwire.FLAG_CAN_RETRY
        if self.status in ("running", "pausing", "paused", "paused_after_crash") or active_id is not None:
            flags |= qwire.FLAG_CAN_CANCEL
        if self.status == "paused_after_crash":
            flags |= qwire.FLAG_HAS_WAL_RECOVERY

        wire_state = self.status
        if wire_state == "faulted":
            wire_state = "fault"
        elif wire_state == "cancelled":
            wire_state = "idle"

        status_line = f"{completed}/{total} done"
        if failed:
            status_line += f" · {failed} failed"
        if self.status == "paused_after_crash":
            status_line = "Crash recovery: Resume or Retry"
        elif self.status == "pausing":
            status_line = "Pausing after active shot..."

        return qwire.QueueWireSnapshot(
            queue_state=wire_state,
            flags=flags,
            total_count=total,
            completed_count=completed,
            failed_count=failed,
            skipped_count=skipped,
            active_index=active_idx if active_idx >= 0 else 0xFFFFFFFF,
            window_start=window_start,
            active_progress=active_progress,
            eta_seconds=eta_seconds,
            wal_generation=self.wal_generation,
            active_label=active_label,
            status_line=status_line,
            rows=tuple(rows),
        )


__all__ = (
    "ActiveRunnerConflictError",
    "ITEM_STATUSES",
    "MAX_CORRUPT_COPIES",
    "MAX_RETRIES_LIMIT",
    "QUEUE_STATUSES",
    "QueueCheckpoint",
    "QueueItemSpec",
    "QueueItemState",
    "RenderQueueEngine",
    "STATE_FORMAT",
    "STATE_VERSION",
    "cleanup_item_partials",
    "compute_item_spec_sha256",
    "default_desktop_queue_dir",
    "is_pid_alive",
    "quarantine_corrupt_state",
    "state_path_for_queue",
    "validate_dag",
)
