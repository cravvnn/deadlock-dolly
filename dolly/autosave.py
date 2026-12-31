"""Rolling atomic auto-save for unsaved Replay and Stage projects.

Writes a crash-recovery snapshot under ``%LOCALAPPDATA%\\DeadlockDolly\\autosave``
so an unexpected game crash, power loss, or accidental close never wipes out
unsaved environment, camera, or Stage scene work.
"""
from __future__ import annotations

from datetime import datetime, timezone
import json
import os
from pathlib import Path
from typing import Any

from .file_ops import _atomic_write
from .path import Project

AUTOSAVE_FILENAME = "last_session.dolly.json"
AUTOSAVE_META_FILENAME = "last_session.meta.json"
META_VERSION = 1


def autosave_dir(root: str | Path | None = None) -> Path:
    if root is not None:
        return Path(root).expanduser()
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "DeadlockDolly" / "autosave"


def autosave_paths(root: str | Path | None = None) -> tuple[Path, Path]:
    folder = autosave_dir(root)
    return folder / AUTOSAVE_FILENAME, folder / AUTOSAVE_META_FILENAME


def write_autosave(
    project: Project,
    *,
    file_path: str | Path | None = None,
    session_mode: str = "",
    stage_map: str = "",
    root: str | Path | None = None,
) -> Path:
    """Atomically write the rolling autosave project and metadata."""
    proj_path, meta_path = autosave_paths(root)
    proj_path.parent.mkdir(parents=True, exist_ok=True)
    project.save(proj_path)
    meta = {
        "version": META_VERSION,
        "saved_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "project_name": str(getattr(project, "name", "") or "Untitled shot"),
        "session_mode": str(session_mode or getattr(project, "session_mode", "") or ""),
        "stage_map": str(stage_map or getattr(project, "stage_map", "") or ""),
        "file_path": str(file_path) if file_path else "",
    }
    encoded = (json.dumps(meta, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    _atomic_write(meta_path, encoded)
    return proj_path


def read_autosave_meta(root: str | Path | None = None) -> dict[str, Any] | None:
    """Return metadata if a valid autosave snapshot exists, else ``None``."""
    proj_path, meta_path = autosave_paths(root)
    if not proj_path.is_file():
        return None
    meta: dict[str, Any] = {
        "version": META_VERSION,
        "saved_utc": "",
        "project_name": "Recovered session",
        "session_mode": "",
        "stage_map": "",
        "file_path": "",
        "autosave_path": str(proj_path),
    }
    if meta_path.is_file():
        try:
            raw = json.loads(meta_path.read_text(encoding="utf-8"))
            if isinstance(raw, dict):
                for key in ("saved_utc", "project_name", "session_mode", "stage_map", "file_path"):
                    if isinstance(raw.get(key), str):
                        meta[key] = raw[key]
        except (OSError, ValueError):
            pass
    return meta


def load_autosave(root: str | Path | None = None) -> tuple[Project, dict[str, Any]]:
    """Load and validate the rolling autosave project and its metadata."""
    proj_path, _ = autosave_paths(root)
    if not proj_path.is_file():
        raise FileNotFoundError("No autosave session is available to recover.")
    project = Project.load(proj_path)
    meta = read_autosave_meta(root) or {"autosave_path": str(proj_path)}
    return project, meta


def clear_autosave(root: str | Path | None = None) -> None:
    """Remove any existing autosave files (after a clean manual save or discard)."""
    proj_path, meta_path = autosave_paths(root)
    for path in (proj_path, meta_path):
        try:
            path.unlink(missing_ok=True)
        except OSError:
            pass
