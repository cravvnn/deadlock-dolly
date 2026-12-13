"""Headless batch render CLI (``--no-ui`` / ``dolly-render``) (L1-04).

Validates ``.dolly.json`` shot files and ``queue.json`` manifests, supports
``--validate-only`` and ``--dry-run`` modes, executes queue items through a
pluggable runner callback (defaulting to a safe 100% offline validator that
never launches Deadlock), emits structured JSON-lines progress to stdout, and
exits with stable documented status codes:

- ``0`` (``EXIT_OK``): all enabled items succeeded (or validation/dry-run passed)
- ``2`` (``EXIT_USAGE_ERROR``): invalid CLI flags or missing target arguments
- ``3`` (``EXIT_VALIDATION_ERROR``): missing or malformed shot/queue/settings
- ``4`` (``EXIT_RUNTIME_ERROR``): one or more queue items failed during render
- ``130`` (``EXIT_INTERRUPTED``): interrupted by SIGINT / KeyboardInterrupt
"""
from __future__ import annotations

import argparse
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass, field
import json
from pathlib import Path
import sys
import time
from typing import Any, TextIO

from . import render_history
from .path import Project
from .settings import _unique_object
from .video_export import safe_stem

EXIT_OK = 0
EXIT_USAGE_ERROR = 2
EXIT_VALIDATION_ERROR = 3
EXIT_RUNTIME_ERROR = 4
EXIT_INTERRUPTED = 130

EXIT_CODES: dict[str, int] = {
    "ok": EXIT_OK,
    "usage_error": EXIT_USAGE_ERROR,
    "validation_error": EXIT_VALIDATION_ERROR,
    "runtime_error": EXIT_RUNTIME_ERROR,
    "interrupted": EXIT_INTERRUPTED,
}

QUEUE_FORMAT = "dolly-render-queue"
QUEUE_VERSION = 1
MAX_QUEUE_BYTES = 2 * 1024 * 1024
MAX_QUEUE_ITEMS = 500
SUBCOMMAND = "dolly-render"

_QUEUE_TOP_KEYS = frozenset(("format", "version", "defaults", "items"))
_QUEUE_DEFAULT_KEYS = frozenset((
    "codec",
    "fps",
    "shutter_samples",
    "shutter_angle",
    "resolution",
    "passes",
    "output_dir",
))
_QUEUE_ITEM_KEYS = frozenset((
    "id",
    "shot",
    "shot_path",
    "output",
    "output_path",
    "demo",
    "demo_path",
    "codec",
    "fps",
    "shutter_samples",
    "shutter_angle",
    "resolution",
    "passes",
    "enabled",
))


class CliUsageError(ValueError):
    """Raised when CLI arguments are invalid or incomplete (exit code 2)."""


class ValidationError(ValueError):
    """Raised when a shot, queue manifest, or item setting fails validation (exit code 3)."""

    def __init__(
        self,
        message: str,
        *,
        path: str = "",
        item_id: str = "",
        code: str = "validation_error",
    ) -> None:
        super().__init__(message)
        self.path = path
        self.item_id = item_id
        self.code = code


@dataclass(frozen=True)
class QueueItem:
    """One validated render queue item ready for dry-run or execution."""

    item_id: str
    shot_path: Path
    output_path: Path
    shot_name: str
    demo_path: Path | None = None
    codec: str = "auto"
    fps: int = 60
    shutter_samples: int = 1
    shutter_angle: int = 180
    resolution: str = ""
    passes: tuple[str, ...] = ("color",)
    enabled: bool = True

    def to_summary_dict(self) -> dict[str, Any]:
        """Serialize queue item metadata for JSON-lines progress events."""
        return {
            "item_id": self.item_id,
            "shot": str(self.shot_path),
            "shot_name": self.shot_name,
            "output": str(self.output_path),
            "demo": str(self.demo_path) if self.demo_path is not None else None,
            "codec": self.codec,
            "fps": self.fps,
            "shutter_samples": self.shutter_samples,
            "shutter_angle": self.shutter_angle,
            "resolution": self.resolution,
            "passes": list(self.passes),
            "enabled": self.enabled,
        }


@dataclass(frozen=True)
class RenderQueue:
    """A validated batch of render items loaded from a manifest or CLI flags."""

    source: str
    items: tuple[QueueItem, ...]

    @property
    def enabled_count(self) -> int:
        return sum(1 for item in self.items if item.enabled)


@dataclass(frozen=True)
class ItemResult:
    """Outcome of running one queue item."""

    item_id: str
    ok: bool
    output_path: str
    status: str  # "completed" | "validated" | "dry_run" | "skipped" | "failed"
    message: str = ""
    duration_s: float = 0.0
    details: dict[str, Any] = field(default_factory=dict)


ProgressEmitter = Callable[[dict[str, Any]], None]
RunnerCallback = Callable[[QueueItem, ProgressEmitter], ItemResult | None]


class _StrictArgumentParser(argparse.ArgumentParser):
    """ArgumentParser that raises ``CliUsageError`` instead of exiting directly."""

    def error(self, message: str) -> None:
        raise CliUsageError(message)


def is_headless_argv(argv: Sequence[str]) -> bool:
    """Return True when CLI arguments invoke headless render mode."""
    if not argv:
        return False
    return argv[0] == SUBCOMMAND or "--no-ui" in argv


def _has_control(text: str) -> bool:
    return any(ord(ch) < 32 or ord(ch) == 127 for ch in text)


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def validate_output_path(raw: Any, *, base_dir: Path | None = None, item_id: str = "") -> Path:
    """Validate an output path string without creating files or directories."""
    if not isinstance(raw, str) or not raw.strip() or _has_control(raw):
        raise ValidationError(
            "Output path must be a non-empty path without control characters.",
            path=str(raw or ""),
            item_id=item_id,
            code="invalid_output_path",
        )
    candidate = Path(raw.strip()).expanduser()
    if not candidate.is_absolute() and base_dir is not None:
        candidate = (base_dir / candidate).resolve()
    else:
        candidate = candidate.resolve()
    if candidate.exists() and candidate.is_dir():
        raise ValidationError(
            f"Output path points to an existing directory: {candidate}",
            path=str(candidate),
            item_id=item_id,
            code="output_is_directory",
        )
    if not candidate.name:
        raise ValidationError(
            "Output path must include a filename.",
            path=str(candidate),
            item_id=item_id,
            code="invalid_output_path",
        )
    return candidate


def validate_shot_file(path: str | Path, *, item_id: str = "") -> tuple[Path, Project]:
    """Load and validate a ``.dolly.json`` shot file using ``dolly.path.Project``."""
    raw = str(path)
    if not raw.strip() or _has_control(raw):
        raise ValidationError(
            "Shot path must be a non-empty path without control characters.",
            path=raw,
            item_id=item_id,
            code="invalid_shot_path",
        )
    resolved = Path(raw).expanduser().resolve()
    if not resolved.exists():
        raise ValidationError(
            f"Shot file not found: {resolved}",
            path=str(resolved),
            item_id=item_id,
            code="shot_not_found",
        )
    if not resolved.is_file():
        raise ValidationError(
            f"Shot path is not a file: {resolved}",
            path=str(resolved),
            item_id=item_id,
            code="shot_not_file",
        )
    try:
        project = Project.load(resolved)
    except (OSError, ValueError, TypeError) as exc:
        raise ValidationError(
            f"Invalid shot file {resolved.name}: {exc}",
            path=str(resolved),
            item_id=item_id,
            code="invalid_shot",
        ) from exc
    return resolved, project


def _validate_render_fields(
    *,
    codec: Any,
    passes: Any,
    fps: Any,
    shutter_samples: Any,
    shutter_angle: Any,
    resolution: Any,
    output_path: Path,
    shot_name: str,
    item_id: str,
) -> render_history.RenderTakeEntry:
    """Reuse ``render_history`` bounds checks to validate queue render settings."""
    try:
        return render_history.sanitize_entry({
            "codec": codec,
            "passes": passes,
            "fps": fps,
            "shutter_samples": shutter_samples,
            "shutter_angle": shutter_angle,
            "resolution": resolution,
            "output_path": str(output_path),
            "shot_name": shot_name,
        })
    except ValueError as exc:
        raise ValidationError(
            f"Invalid render settings: {exc}",
            path=str(output_path),
            item_id=item_id,
            code="invalid_render_settings",
        ) from exc


def _resolve_alias(mapping: Mapping[str, Any], primary: str, alias: str, *, item_id: str) -> Any:
    """Return one of two field aliases, rejecting simultaneous presence."""
    has_primary = primary in mapping
    has_alias = alias in mapping
    if has_primary and has_alias:
        raise ValidationError(
            f"Queue item specifies both '{primary}' and '{alias}'; choose one.",
            item_id=item_id,
            code="duplicate_alias",
        )
    return mapping.get(primary) if has_primary else mapping.get(alias)


def load_queue_manifest(path: str | Path) -> RenderQueue:
    """Load and strictly validate a ``queue.json`` manifest and every referenced shot."""
    raw_path = str(path)
    if not raw_path.strip() or _has_control(raw_path):
        raise ValidationError("Queue path is invalid.", path=raw_path, code="invalid_queue_path")
    manifest_path = Path(raw_path).expanduser().resolve()
    if not manifest_path.exists():
        raise ValidationError(
            f"Queue manifest not found: {manifest_path}",
            path=str(manifest_path),
            code="queue_not_found",
        )
    if not manifest_path.is_file():
        raise ValidationError(
            f"Queue manifest is not a file: {manifest_path}",
            path=str(manifest_path),
            code="queue_not_file",
        )

    # Read bounded UTF-8 JSON with duplicate-key rejection.
    try:
        data_bytes = manifest_path.read_bytes()
    except OSError as exc:
        raise ValidationError(
            f"Could not read queue manifest: {exc}",
            path=str(manifest_path),
            code="queue_read_error",
        ) from exc
    if len(data_bytes) > MAX_QUEUE_BYTES:
        raise ValidationError(
            f"Queue manifest exceeds {MAX_QUEUE_BYTES} bytes.",
            path=str(manifest_path),
            code="queue_too_large",
        )
    try:
        payload = json.loads(data_bytes.decode("utf-8-sig"), object_pairs_hook=_unique_object)
    except (UnicodeDecodeError, ValueError, RecursionError) as exc:
        raise ValidationError(
            f"Queue manifest is not valid JSON: {exc}",
            path=str(manifest_path),
            code="invalid_queue_json",
        ) from exc

    # Validate top-level manifest envelope and defaults.
    if not isinstance(payload, dict):
        raise ValidationError("Queue manifest must be a JSON object.", path=str(manifest_path), code="invalid_queue")
    unknown_top = set(payload) - _QUEUE_TOP_KEYS
    if unknown_top:
        raise ValidationError(
            "Unknown queue manifest field(s): " + ", ".join(sorted(map(str, unknown_top))),
            path=str(manifest_path),
            code="unknown_queue_field",
        )
    if "format" in payload and payload["format"] != QUEUE_FORMAT:
        raise ValidationError(
            f"Unsupported queue manifest format: {payload['format']!r}",
            path=str(manifest_path),
            code="unsupported_queue_format",
        )
    if "version" in payload and (not _is_int(payload["version"]) or payload["version"] != QUEUE_VERSION):
        raise ValidationError(
            f"Unsupported queue manifest version: {payload['version']!r}",
            path=str(manifest_path),
            code="unsupported_queue_version",
        )

    defaults: dict[str, Any] = {}
    if "defaults" in payload:
        raw_defaults = payload["defaults"]
        if not isinstance(raw_defaults, dict):
            raise ValidationError("Queue defaults must be a JSON object.", path=str(manifest_path), code="invalid_defaults")
        unknown_defaults = set(raw_defaults) - _QUEUE_DEFAULT_KEYS
        if unknown_defaults:
            raise ValidationError(
                "Unknown queue defaults field(s): " + ", ".join(sorted(map(str, unknown_defaults))),
                path=str(manifest_path),
                code="unknown_defaults_field",
            )
        defaults = dict(raw_defaults)

    raw_items = payload.get("items")
    if not isinstance(raw_items, list) or not raw_items:
        raise ValidationError(
            "Queue manifest must include a non-empty 'items' list.",
            path=str(manifest_path),
            code="empty_queue",
        )
    if len(raw_items) > MAX_QUEUE_ITEMS:
        raise ValidationError(
            f"Queue manifest exceeds maximum of {MAX_QUEUE_ITEMS} items.",
            path=str(manifest_path),
            code="queue_too_many_items",
        )

    # Validate each queue item and every referenced shot file.
    base_dir = manifest_path.parent
    seen_ids: set[str] = set()
    parsed_items: list[QueueItem] = []

    for index, raw_item in enumerate(raw_items, start=1):
        default_id = f"item-{index:03d}"
        if not isinstance(raw_item, dict):
            raise ValidationError(
                f"Queue item #{index} must be a JSON object.",
                path=str(manifest_path),
                item_id=default_id,
                code="invalid_item",
            )
        unknown_item = set(raw_item) - _QUEUE_ITEM_KEYS
        if unknown_item:
            raise ValidationError(
                "Unknown queue item field(s): " + ", ".join(sorted(map(str, unknown_item))),
                path=str(manifest_path),
                item_id=default_id,
                code="unknown_item_field",
            )
        raw_id = raw_item.get("id", default_id)
        if not isinstance(raw_id, str) or not raw_id.strip() or _has_control(raw_id):
            raise ValidationError(
                f"Queue item #{index} has an invalid id.",
                path=str(manifest_path),
                item_id=default_id,
                code="invalid_item_id",
            )
        item_id = raw_id.strip()
        if item_id in seen_ids:
            raise ValidationError(
                f"Duplicate queue item id: {item_id}",
                path=str(manifest_path),
                item_id=item_id,
                code="duplicate_item_id",
            )
        seen_ids.add(item_id)

        enabled = raw_item.get("enabled", True)
        if type(enabled) is not bool:
            raise ValidationError(
                f"Queue item '{item_id}' field 'enabled' must be a boolean.",
                path=str(manifest_path),
                item_id=item_id,
                code="invalid_enabled",
            )

        raw_shot = _resolve_alias(raw_item, "shot", "shot_path", item_id=item_id)
        if not isinstance(raw_shot, str) or not raw_shot.strip():
            raise ValidationError(
                f"Queue item '{item_id}' is missing a 'shot' path.",
                path=str(manifest_path),
                item_id=item_id,
                code="missing_shot",
            )
        shot_candidate = Path(raw_shot.strip()).expanduser()
        if not shot_candidate.is_absolute():
            shot_candidate = base_dir / shot_candidate
        shot_path, project = validate_shot_file(shot_candidate, item_id=item_id)

        raw_output = _resolve_alias(raw_item, "output", "output_path", item_id=item_id)
        if raw_output in (None, ""):
            default_out_dir = defaults.get("output_dir")
            if isinstance(default_out_dir, str) and default_out_dir.strip():
                out_dir = Path(default_out_dir.strip()).expanduser()
                if not out_dir.is_absolute():
                    out_dir = base_dir / out_dir
                raw_output = str(out_dir / f"{safe_stem(project.name or shot_path.stem)}.mp4")
            else:
                raise ValidationError(
                    f"Queue item '{item_id}' is missing an 'output' path.",
                    path=str(manifest_path),
                    item_id=item_id,
                    code="missing_output",
                )
        output_path = validate_output_path(raw_output, base_dir=base_dir, item_id=item_id)

        raw_demo = _resolve_alias(raw_item, "demo", "demo_path", item_id=item_id)
        demo_path: Path | None = None
        if raw_demo not in (None, ""):
            if not isinstance(raw_demo, str) or _has_control(raw_demo):
                raise ValidationError(
                    f"Queue item '{item_id}' has an invalid demo path.",
                    path=str(manifest_path),
                    item_id=item_id,
                    code="invalid_demo_path",
                )
            demo_candidate = Path(raw_demo.strip()).expanduser()
            demo_path = (base_dir / demo_candidate).resolve() if not demo_candidate.is_absolute() else demo_candidate.resolve()

        validated = _validate_render_fields(
            codec=raw_item.get("codec", defaults.get("codec", "auto")),
            passes=raw_item.get("passes", defaults.get("passes", ["color"])),
            fps=raw_item.get("fps", defaults.get("fps", 60)),
            shutter_samples=raw_item.get("shutter_samples", defaults.get("shutter_samples", 1)),
            shutter_angle=raw_item.get("shutter_angle", defaults.get("shutter_angle", 180)),
            resolution=raw_item.get("resolution", defaults.get("resolution", "")),
            output_path=output_path,
            shot_name=project.name or shot_path.stem,
            item_id=item_id,
        )

        parsed_items.append(QueueItem(
            item_id=item_id,
            shot_path=shot_path,
            output_path=output_path,
            shot_name=validated.shot_name,
            demo_path=demo_path,
            codec=validated.codec,
            fps=validated.fps,
            shutter_samples=validated.shutter_samples,
            shutter_angle=validated.shutter_angle,
            resolution=validated.resolution,
            passes=validated.passes,
            enabled=enabled,
        ))

    return RenderQueue(source=str(manifest_path), items=tuple(parsed_items))


def _looks_like_queue_path(path: Path) -> bool:
    """Detect whether a positional JSON file is a queue manifest or a shot file."""
    if path.name.casefold().endswith("queue.json"):
        return True
    try:
        raw = json.loads(path.read_bytes()[:MAX_QUEUE_BYTES].decode("utf-8-sig"))
    except (OSError, UnicodeDecodeError, ValueError):
        return False
    return isinstance(raw, dict) and (raw.get("format") == QUEUE_FORMAT or "items" in raw)


def offline_default_runner(item: QueueItem, emit: ProgressEmitter) -> ItemResult:
    """Safe offline default runner: re-validates shot and output without launching Deadlock."""
    started = time.monotonic()
    validate_shot_file(item.shot_path, item_id=item.item_id)
    validate_output_path(str(item.output_path), item_id=item.item_id)
    emit({
        "event": "item_progress",
        "item_id": item.item_id,
        "progress": 1.0,
        "mode": "offline",
        "message": "Offline shot and output validation passed (game not launched).",
    })
    return ItemResult(
        item_id=item.item_id,
        ok=True,
        output_path=str(item.output_path),
        status="validated",
        message="Offline validation passed (no game launched).",
        duration_s=round(time.monotonic() - started, 6),
    )


def _emit_jsonl(stream: TextIO, payload: dict[str, Any]) -> None:
    """Write one structured JSON-lines event object to stream."""
    event_obj = dict(payload)
    event_obj.setdefault("timestamp_utc", render_history.now_utc())
    stream.write(json.dumps(event_obj, ensure_ascii=False) + "\n")
    stream.flush()


def build_parser() -> argparse.ArgumentParser:
    """Construct the CLI parser for ``dolly-render`` / ``--no-ui``."""
    parser = _StrictArgumentParser(
        prog="dolly-render",
        description=(
            "Headless Deadlock Dolly render validator and queue runner. "
            "Emits structured JSON-lines progress to stdout. "
            "Exit codes: 0=OK, 2=usage error, 3=validation error, "
            "4=runtime error, 130=interrupted."
        ),
    )
    parser.add_argument("--no-ui", action="store_true", help="Run headlessly without starting the GUI.")
    parser.add_argument("-q", "--queue", dest="queue", help="Path to a queue.json render manifest.")
    parser.add_argument(
        "-s", "--shot", dest="shots", action="append", default=[],
        help="Path to a .dolly.json shot file (may be passed multiple times).",
    )
    parser.add_argument(
        "-o", "--output", dest="output", default="",
        help="Output file path (single shot) or directory (multiple shots).",
    )
    parser.add_argument("--codec", default="auto", help="Default video codec for --shot runs.")
    parser.add_argument("--fps", type=int, default=60, help="Default FPS for --shot runs.")
    parser.add_argument("--shutter-samples", type=int, default=1, help="Sub-frame shutter samples (1, 4, 8, 16, 32).")
    parser.add_argument("--shutter-angle", type=int, default=180, help="Shutter angle in degrees (90, 180, 360).")
    parser.add_argument("--resolution", default="", help="Optional WIDTHxHEIGHT resolution tag.")
    parser.add_argument("--passes", default="color", help="Comma-separated render passes (e.g. color,depth).")
    parser.add_argument("--validate-only", action="store_true", help="Validate inputs and exit without running.")
    parser.add_argument("--dry-run", action="store_true", help="Validate and print planned JSONL events without rendering.")
    parser.add_argument("--stop-on-error", action="store_true", help="Abort remaining items after the first item failure.")
    parser.add_argument("targets", nargs="*", help="Optional positional queue.json or .dolly.json paths.")
    return parser


def _normalize_argv(argv: Sequence[str]) -> list[str]:
    """Strip leading ``dolly-render`` subcommand tokens for uniform parsing."""
    tokens = list(argv)
    if tokens and tokens[0] == SUBCOMMAND:
        tokens = tokens[1:]
    elif len(tokens) >= 2 and tokens[0] == "--no-ui" and tokens[1] == SUBCOMMAND:
        tokens = ["--no-ui", *tokens[2:]]
    return tokens


def _build_queue_from_namespace(args: argparse.Namespace) -> RenderQueue:
    """Resolve CLI arguments into a validated ``RenderQueue``."""
    queue_paths: list[Path] = []
    shot_paths: list[Path] = []

    if args.queue:
        queue_paths.append(Path(args.queue))
    for shot in args.shots:
        shot_paths.append(Path(shot))
    for target in args.targets:
        candidate = Path(target)
        if candidate.exists() and candidate.is_file() and _looks_like_queue_path(candidate):
            queue_paths.append(candidate)
        elif candidate.name.casefold().endswith("queue.json"):
            queue_paths.append(candidate)
        else:
            shot_paths.append(candidate)

    if not queue_paths and not shot_paths:
        raise CliUsageError("Provide --queue <queue.json>, --shot <shot.dolly.json>, or a positional target.")
    if len(queue_paths) > 1:
        raise CliUsageError("Specify at most one queue.json manifest per invocation.")
    if queue_paths and shot_paths:
        raise CliUsageError("Cannot combine a queue manifest with standalone --shot targets.")

    if queue_paths:
        return load_queue_manifest(queue_paths[0])

    # Build queue items from standalone shot paths.
    passes = [part.strip() for part in str(args.passes).split(",") if part.strip()]
    items: list[QueueItem] = []
    for index, raw_shot in enumerate(shot_paths, start=1):
        item_id = f"shot-{index:03d}"
        shot_path, project = validate_shot_file(raw_shot, item_id=item_id)
        stem = safe_stem(project.name or shot_path.stem)
        if args.output:
            if len(shot_paths) == 1:
                output_candidate = Path(args.output)
            else:
                output_candidate = Path(args.output) / f"{stem}.mp4"
        else:
            output_candidate = shot_path.parent / f"{stem}.mp4"
        output_path = validate_output_path(str(output_candidate), item_id=item_id)
        validated = _validate_render_fields(
            codec=args.codec,
            passes=passes,
            fps=args.fps,
            shutter_samples=args.shutter_samples,
            shutter_angle=args.shutter_angle,
            resolution=args.resolution,
            output_path=output_path,
            shot_name=project.name or shot_path.stem,
            item_id=item_id,
        )
        items.append(QueueItem(
            item_id=item_id,
            shot_path=shot_path,
            output_path=output_path,
            shot_name=validated.shot_name,
            codec=validated.codec,
            fps=validated.fps,
            shutter_samples=validated.shutter_samples,
            shutter_angle=validated.shutter_angle,
            resolution=validated.resolution,
            passes=validated.passes,
            enabled=True,
        ))
    return RenderQueue(source="cli", items=tuple(items))


def execute_queue(
    queue: RenderQueue,
    *,
    mode: str = "execute",
    runner: RunnerCallback | None = None,
    stop_on_error: bool = False,
    stream: TextIO | None = None,
) -> tuple[int, list[ItemResult]]:
    """Run a validated ``RenderQueue`` in validate/dry_run/execute mode and emit JSONL."""
    out = sys.stdout if stream is None else stream
    active_runner = offline_default_runner if runner is None else runner
    results: list[ItemResult] = []
    completed = 0
    skipped = 0
    failed = 0
    total = len(queue.items)

    _emit_jsonl(out, {
        "event": "run_started",
        "mode": mode,
        "source": queue.source,
        "total_items": total,
        "enabled_items": queue.enabled_count,
    })
    _emit_jsonl(out, {
        "event": "validation_ok",
        "item_count": total,
        "enabled_count": queue.enabled_count,
        "items": [item.to_summary_dict() for item in queue.items],
    })

    if mode == "validate":
        _emit_jsonl(out, {
            "event": "run_finished",
            "exit_code": EXIT_OK,
            "ok": True,
            "mode": mode,
            "completed": 0,
            "skipped": 0,
            "failed": 0,
        })
        return EXIT_OK, results

    try:
        for index, item in enumerate(queue.items, start=1):
            if not item.enabled:
                skipped += 1
                result = ItemResult(
                    item_id=item.item_id,
                    ok=True,
                    output_path=str(item.output_path),
                    status="skipped",
                    message="Item is disabled.",
                )
                results.append(result)
                _emit_jsonl(out, {
                    "event": "item_skipped",
                    "index": index,
                    "total": total,
                    "item_id": item.item_id,
                    "reason": "disabled",
                })
                continue

            _emit_jsonl(out, {
                "event": "item_started",
                "index": index,
                "total": total,
                "item_id": item.item_id,
                "shot": str(item.shot_path),
                "output": str(item.output_path),
                "codec": item.codec,
                "fps": item.fps,
                "passes": list(item.passes),
            })

            if mode == "dry_run":
                completed += 1
                result = ItemResult(
                    item_id=item.item_id,
                    ok=True,
                    output_path=str(item.output_path),
                    status="dry_run",
                    message="Dry-run: item validated and planned.",
                )
                results.append(result)
                _emit_jsonl(out, {
                    "event": "item_completed",
                    "index": index,
                    "total": total,
                    "item_id": item.item_id,
                    "status": "dry_run",
                    "output": str(item.output_path),
                    "duration_s": 0.0,
                    "message": result.message,
                })
                continue

            # Execute via pluggable runner callback while forwarding structured progress.
            item_start = time.monotonic()

            def emit_item_event(payload: dict[str, Any], *, _index: int = index, _item: QueueItem = item) -> None:
                enriched = dict(payload)
                enriched.setdefault("event", "item_progress")
                enriched.setdefault("index", _index)
                enriched.setdefault("total", total)
                enriched.setdefault("item_id", _item.item_id)
                _emit_jsonl(out, enriched)

            try:
                raw_result = active_runner(item, emit_item_event)
            except KeyboardInterrupt:
                raise
            except Exception as exc:
                failed += 1
                duration = round(time.monotonic() - item_start, 6)
                result = ItemResult(
                    item_id=item.item_id,
                    ok=False,
                    output_path=str(item.output_path),
                    status="failed",
                    message=str(exc) or exc.__class__.__name__,
                    duration_s=duration,
                )
                results.append(result)
                _emit_jsonl(out, {
                    "event": "item_failed",
                    "index": index,
                    "total": total,
                    "item_id": item.item_id,
                    "error": result.message,
                    "duration_s": duration,
                })
                if stop_on_error:
                    break
                continue

            duration = round(time.monotonic() - item_start, 6)
            if raw_result is None:
                result = ItemResult(
                    item_id=item.item_id,
                    ok=True,
                    output_path=str(item.output_path),
                    status="completed",
                    duration_s=duration,
                )
            elif isinstance(raw_result, ItemResult):
                result = raw_result
            else:
                raise TypeError("Runner callback must return an ItemResult or None.")

            results.append(result)
            if result.ok:
                completed += 1
                _emit_jsonl(out, {
                    "event": "item_completed",
                    "index": index,
                    "total": total,
                    "item_id": item.item_id,
                    "status": result.status,
                    "output": result.output_path,
                    "duration_s": result.duration_s or duration,
                    "message": result.message,
                })
            else:
                failed += 1
                _emit_jsonl(out, {
                    "event": "item_failed",
                    "index": index,
                    "total": total,
                    "item_id": item.item_id,
                    "error": result.message or "Render failed.",
                    "duration_s": result.duration_s or duration,
                })
                if stop_on_error:
                    break
    except KeyboardInterrupt:
        _emit_jsonl(out, {"event": "interrupted", "message": "Render interrupted by user."})
        _emit_jsonl(out, {
            "event": "run_finished",
            "exit_code": EXIT_INTERRUPTED,
            "ok": False,
            "mode": mode,
            "completed": completed,
            "skipped": skipped,
            "failed": failed,
        })
        return EXIT_INTERRUPTED, results

    exit_code = EXIT_OK if failed == 0 else EXIT_RUNTIME_ERROR
    _emit_jsonl(out, {
        "event": "run_finished",
        "exit_code": exit_code,
        "ok": failed == 0,
        "mode": mode,
        "completed": completed,
        "skipped": skipped,
        "failed": failed,
    })
    return exit_code, results


def run_cli(
    argv: Sequence[str] | None = None,
    *,
    runner: RunnerCallback | None = None,
    stream: TextIO | None = None,
) -> int:
    """Parse CLI arguments, validate shots/queues, execute, and return a stable exit code."""
    out = sys.stdout if stream is None else stream
    tokens = _normalize_argv(sys.argv[1:] if argv is None else argv)
    parser = build_parser()

    try:
        args = parser.parse_args(tokens)
        if args.validate_only and args.dry_run:
            raise CliUsageError("Choose either --validate-only or --dry-run, not both.")
        queue = _build_queue_from_namespace(args)
    except SystemExit as exc:
        code = exc.code if isinstance(exc.code, int) else EXIT_USAGE_ERROR
        return EXIT_OK if code == 0 else EXIT_USAGE_ERROR
    except CliUsageError as exc:
        _emit_jsonl(out, {"event": "cli_error", "message": str(exc)})
        _emit_jsonl(out, {
            "event": "run_finished",
            "exit_code": EXIT_USAGE_ERROR,
            "ok": False,
            "mode": "usage",
            "completed": 0,
            "skipped": 0,
            "failed": 0,
        })
        return EXIT_USAGE_ERROR
    except ValidationError as exc:
        _emit_jsonl(out, {
            "event": "validation_error",
            "code": exc.code,
            "message": str(exc),
            "path": exc.path,
            "item_id": exc.item_id,
        })
        _emit_jsonl(out, {
            "event": "run_finished",
            "exit_code": EXIT_VALIDATION_ERROR,
            "ok": False,
            "mode": "validate",
            "completed": 0,
            "skipped": 0,
            "failed": 0,
        })
        return EXIT_VALIDATION_ERROR
    except KeyboardInterrupt:
        _emit_jsonl(out, {"event": "interrupted", "message": "Render interrupted by user."})
        _emit_jsonl(out, {
            "event": "run_finished",
            "exit_code": EXIT_INTERRUPTED,
            "ok": False,
            "mode": "validate",
            "completed": 0,
            "skipped": 0,
            "failed": 0,
        })
        return EXIT_INTERRUPTED

    mode = "validate" if args.validate_only else "dry_run" if args.dry_run else "execute"
    exit_code, _results = execute_queue(
        queue,
        mode=mode,
        runner=runner,
        stop_on_error=bool(args.stop_on_error),
        stream=out,
    )
    return exit_code


def main(argv: Sequence[str] | None = None) -> int:
    """Console entry point for ``python -m dolly.cli_render``."""
    return run_cli(argv)


__all__ = (
    "CliUsageError",
    "EXIT_CODES",
    "EXIT_INTERRUPTED",
    "EXIT_OK",
    "EXIT_RUNTIME_ERROR",
    "EXIT_USAGE_ERROR",
    "EXIT_VALIDATION_ERROR",
    "ItemResult",
    "ProgressEmitter",
    "QUEUE_FORMAT",
    "QUEUE_VERSION",
    "QueueItem",
    "RenderQueue",
    "RunnerCallback",
    "SUBCOMMAND",
    "ValidationError",
    "build_parser",
    "execute_queue",
    "is_headless_argv",
    "load_queue_manifest",
    "main",
    "offline_default_runner",
    "run_cli",
    "validate_output_path",
    "validate_shot_file",
)


if __name__ == "__main__":
    raise SystemExit(main())
