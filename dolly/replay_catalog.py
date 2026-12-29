"""Offline cross-demo SQLite event catalog and moment finder (L1-01).

Stores indexed replay metadata, player/hero rosters, and highlight moments
(``kill_streak``, ``ultimate``, ``objective``, ``teamfight``) in a schema-
versioned WAL-mode SQLite database (``replay_catalog.db``) keyed by demo
SHA-256. Never launches Deadlock or touches the network.
"""
from __future__ import annotations

from collections import Counter, defaultdict
from collections.abc import Callable, Mapping, Sequence
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
import logging
import math
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import threading
import time
from typing import Any

from . import demo_packets, replay_events
from .process_job import HELPER_POOL, MAX_TRANSIENT_HELPERS, PARSER_MEMORY_LIMIT_BYTES, run_in_job
from .replays import STREAM_STUB_PREFIX
from .runtime import resource_root
from .settings import settings_path

LOG = logging.getLogger("dolly.replay_catalog")

CATALOG_FILENAME = "replay_catalog.db"
SCHEMA_VERSION = 2
DEFAULT_TICK_RATE = 64.0
MAX_EVENTS_JSON_BYTES = 8 * 1024 * 1024
MAX_INDEXER_STDOUT_BYTES = 2 * 1024 * 1024
HASH_CHUNK_BYTES = 1024 * 1024

MOMENT_KINDS = ("kill_streak", "ultimate", "objective", "teamfight")
MOMENT_KIND_SET = frozenset(MOMENT_KINDS)

_MATCH_ID_RE = re.compile(r"(?:^|[^0-9])(\d{5,15})(?:[^0-9]|$)")
_KILL_STREAK_WINDOW_S = 15.0
_TEAMFIGHT_GAP_S = 12.0
_TEAMFIGHT_MIN_KILLS = 4


class CatalogSchemaError(ValueError):
    """Raised when an existing catalog database has an unsupported schema version."""


@dataclass(frozen=True)
class RosterEntry:

    player_id: int = 0
    player_name: str = ""
    hero: str = ""
    team: str = ""


@dataclass(frozen=True)
class MomentEvent:

    kind: str
    tick: int
    time_s: float
    hero: str = ""
    description: str = ""
    player_name: str = ""
    score: float = 1.0


@dataclass(frozen=True)
class DemoRecord:

    sha256: str
    demo_path: str
    demo_name: str
    size_bytes: int
    mtime_ns: int
    match_id: str
    map_name: str
    duration_s: float
    tick_rate: float
    total_ticks: int
    event_source: str
    indexed_utc: str
    roster: tuple[RosterEntry, ...] = ()
    moment_count: int = 0


@dataclass(frozen=True)
class MomentMatch:

    moment_id: int
    demo_sha256: str
    demo_path: str
    demo_name: str
    match_id: str
    map_name: str
    duration_s: float
    kind: str
    tick: int
    time_s: float
    hero: str
    player_name: str
    description: str
    score: float


@dataclass(frozen=True)
class IndexResult:

    demo_path: str
    sha256: str
    status: str
    event_source: str
    moment_count: int = 0
    roster_count: int = 0
    error: str = ""


@dataclass(frozen=True)
class BatchIndexSummary:

    indexed: int
    skipped: int
    failed: int
    results: tuple[IndexResult, ...]
    cancelled: bool = False


@dataclass(frozen=True)
class CatalogStats:

    schema_version: int
    demo_count: int
    moment_count: int
    roster_count: int
    kinds: dict[str, int]
    maps: dict[str, int]
    db_path: str
    journal_mode: str


@dataclass(frozen=True)
class _ParsedDemoPayload:
    match_id: str
    map_name: str
    duration_s: float
    tick_rate: float
    total_ticks: int
    roster: tuple[RosterEntry, ...]
    moments: tuple[MomentEvent, ...]
    event_source: str


def default_catalog_path() -> Path:
    return settings_path().parent / CATALOG_FILENAME


def _now_utc() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def compute_sha256(path: str | Path) -> str:
    with Path(path).open("rb") as handle:
        if hasattr(hashlib, "file_digest"):
            return hashlib.file_digest(handle, "sha256").hexdigest()
        digest = hashlib.sha256()
        while True:
            chunk = handle.read(HASH_CHUNK_BYTES)
            if not chunk:
                break
            digest.update(chunk)
        return digest.hexdigest()


def _infer_match_id(demo_path: Path) -> str:
    match = _MATCH_ID_RE.search(demo_path.stem)
    return match.group(1) if match else ""


def _safe_text(value: Any, limit: int = 256) -> str:
    if value is None:
        return ""
    text = "".join(ch for ch in str(value) if ord(ch) >= 32 and ord(ch) != 127).strip()
    return text[:limit]


def _safe_int(value: Any, default: int = 0, *, minimum: int = 0) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        return default
    return max(minimum, value)


def _safe_float(value: Any, default: float = 0.0, *, minimum: float = 0.0) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return default
    number = float(value)
    if not math.isfinite(number):
        return default
    return max(minimum, number)


def _escape_like(token: str) -> str:
    return token.replace("\\", "\\\\").replace("%", "\\%").replace("_", "\\_")


def _events_cache_candidates(demo_path: Path) -> tuple[Path, Path]:
    return (
        demo_path.with_name(demo_path.name + ".dolly-events.json"),
        demo_path.with_suffix(".dolly-events.json"),
    )


def _synthesize_moments_from_kills(
    kills: Sequence[tuple[int, int, int]],
    players: Mapping[int, str],
    tick_rate: float,
) -> tuple[MomentEvent, ...]:
    rate = tick_rate if tick_rate > 0 else DEFAULT_TICK_RATE
    moments: list[MomentEvent] = []

    by_killer: dict[int, list[int]] = defaultdict(list)
    for tick, killer, victim in kills:
        if killer != 0 and killer != victim:
            by_killer[killer].append(tick)

    streak_window = _KILL_STREAK_WINDOW_S * rate
    for killer_id, ticks in by_killer.items():
        ticks.sort()
        chain: list[int] = []
        for tick in ticks:
            if not chain or tick - chain[-1] <= streak_window:
                chain.append(tick)
            else:
                if len(chain) >= 2:
                    name = _safe_text(players.get(killer_id, f"Player {killer_id}"), 128)
                    moments.append(MomentEvent(
                        kind="kill_streak",
                        tick=chain[0],
                        time_s=round(chain[0] / rate, 3),
                        hero=name,
                        player_name=name,
                        description=f"{len(chain)}x kill streak by {name}",
                        score=float(len(chain)),
                    ))
                chain = [tick]
        if len(chain) >= 2:
            name = _safe_text(players.get(killer_id, f"Player {killer_id}"), 128)
            moments.append(MomentEvent(
                kind="kill_streak",
                tick=chain[0],
                time_s=round(chain[0] / rate, 3),
                hero=name,
                player_name=name,
                description=f"{len(chain)}x kill streak by {name}",
                score=float(len(chain)),
            ))

    gap_ticks = _TEAMFIGHT_GAP_S * rate
    sorted_kills = sorted(kills, key=lambda item: item[0])
    cluster: list[tuple[int, int, int]] = []
    for kill in sorted_kills:
        if not cluster or kill[0] - cluster[-1][0] <= gap_ticks:
            cluster.append(kill)
        else:
            _append_teamfight_if_dense(moments, cluster, players, rate)
            cluster = [kill]
    _append_teamfight_if_dense(moments, cluster, players, rate)

    moments.sort(key=lambda item: (item.tick, item.kind))
    return tuple(moments)


def _append_teamfight_if_dense(
    moments: list[MomentEvent],
    cluster: Sequence[tuple[int, int, int]],
    players: Mapping[int, str],
    rate: float,
) -> None:
    if len(cluster) < _TEAMFIGHT_MIN_KILLS:
        return
    start_tick = cluster[0][0]
    span_s = max(0.0, (cluster[-1][0] - start_tick) / rate)
    counts = Counter(k for _, k, v in cluster if k != 0 and k != v)
    top_name = ""
    if counts:
        top_id = counts.most_common(1)[0][0]
        top_name = _safe_text(players.get(top_id, ""), 128)
    moments.append(MomentEvent(
        kind="teamfight",
        tick=start_tick,
        time_s=round(start_tick / rate, 3),
        hero=top_name,
        player_name=top_name,
        description=f"Teamfight: {len(cluster)} kills in {span_s:.1f}s",
        score=float(len(cluster)),
    ))


def _parse_events_document(raw_bytes: bytes, demo_path: Path, *, source: str) -> _ParsedDemoPayload:
    """Parse either a rich ``.dolly-events.json`` document or ABI-v1 kill index."""
    if len(raw_bytes) > MAX_EVENTS_JSON_BYTES:
        raise ValueError("Replay events JSON exceeds maximum size.")
    doc = json.loads(raw_bytes.decode("utf-8-sig"))
    if not isinstance(doc, dict):
        raise ValueError("Replay events document must be a JSON object.")

    # Handle DollyReplayIndex ABI v1 format directly when no explicit moments exist.
    if doc.get("abi") == 1 and "moments" not in doc and "events" not in doc:
        kill_index = replay_events.decode_index(raw_bytes)
        tick_rate = _safe_float(doc.get("tick_rate"), DEFAULT_TICK_RATE, minimum=1.0)
        total_ticks = kill_index.total_ticks
        duration_s = round(total_ticks / tick_rate, 3)
        players_map = {pid: name for pid, name in kill_index.players}
        roster = tuple(
            RosterEntry(player_id=pid, player_name=_safe_text(name, 128), hero=_safe_text(name, 128))
            for pid, name in kill_index.players
        )
        moments = _synthesize_moments_from_kills(kill_index.kills, players_map, tick_rate)
        return _ParsedDemoPayload(
            match_id=_safe_text(doc.get("match_id"), 64) or _infer_match_id(demo_path),
            map_name=_safe_text(doc.get("map_name"), 128),
            duration_s=duration_s,
            tick_rate=tick_rate,
            total_ticks=total_ticks,
            roster=roster,
            moments=moments,
            event_source=source,
        )

    tick_rate = _safe_float(doc.get("tick_rate"), DEFAULT_TICK_RATE, minimum=1.0)
    total_ticks = _safe_int(doc.get("total_ticks"), 0)
    duration_s = _safe_float(doc.get("duration_s"), 0.0)
    if duration_s <= 0.0 and total_ticks > 0:
        duration_s = round(total_ticks / tick_rate, 3)

    match_id = _safe_text(doc.get("match_id"), 64) or _infer_match_id(demo_path)
    map_name = _safe_text(doc.get("map_name") or doc.get("map"), 128)

    raw_roster = doc.get("roster") if "roster" in doc else doc.get("players", [])
    roster_entries: list[RosterEntry] = []
    if isinstance(raw_roster, list):
        for idx, item in enumerate(raw_roster):
            if isinstance(item, dict):
                player_id = _safe_int(item.get("player_id", item.get("id")), idx)
                player_name = _safe_text(item.get("player_name", item.get("name")), 128)
                hero = _safe_text(item.get("hero"), 128)
                team = _safe_text(item.get("team"), 32)
                if player_name or hero:
                    roster_entries.append(RosterEntry(player_id, player_name, hero, team))
            elif isinstance(item, str) and item.strip():
                hero_name = _safe_text(item, 128)
                roster_entries.append(RosterEntry(idx, hero_name, hero_name, ""))

    raw_moments = doc.get("moments") if "moments" in doc else doc.get("events", [])
    parsed_moments: list[MomentEvent] = []
    if isinstance(raw_moments, list):
        for item in raw_moments:
            if not isinstance(item, dict):
                continue
            kind = _safe_text(item.get("kind") or item.get("type"), 32).lower()
            if kind not in MOMENT_KIND_SET:
                continue
            tick = _safe_int(item.get("tick"), 0)
            time_val = item.get("time_s")
            if isinstance(time_val, (int, float)) and not isinstance(time_val, bool) and math.isfinite(time_val):
                time_s = max(0.0, float(time_val))
            else:
                time_s = round(tick / tick_rate, 3)
            hero = _safe_text(item.get("hero"), 128)
            player_name = _safe_text(item.get("player_name", item.get("player")), 128)
            description = _safe_text(item.get("description"), 512)
            score = _safe_float(item.get("score"), 1.0, minimum=0.0)
            parsed_moments.append(MomentEvent(
                kind=kind,
                tick=tick,
                time_s=time_s,
                hero=hero,
                description=description,
                player_name=player_name,
                score=score,
            ))

    if not parsed_moments and isinstance(doc.get("kills"), list):
        players_map = {entry.player_id: (entry.hero or entry.player_name) for entry in roster_entries}
        raw_kills: list[tuple[int, int, int]] = []
        for kill in doc["kills"]:
            if isinstance(kill, dict):
                t = _safe_int(kill.get("tick"), -1, minimum=-1)
                k = _safe_int(kill.get("killer"), -1, minimum=-1)
                v = _safe_int(kill.get("victim"), -1, minimum=-1)
                if t >= 0 and k >= 0 and v >= 0:
                    raw_kills.append((t, k, v))
        if raw_kills:
            parsed_moments.extend(_synthesize_moments_from_kills(raw_kills, players_map, tick_rate))

    return _ParsedDemoPayload(
        match_id=match_id,
        map_name=map_name,
        duration_s=duration_s,
        tick_rate=tick_rate,
        total_ticks=total_ticks,
        roster=tuple(roster_entries),
        moments=tuple(parsed_moments),
        event_source=source,
    )


def _resolve_indexer_path(indexer_path: Path | None) -> Path | None:
    helper = indexer_path
    if helper is None:
        try:
            helper = resource_root() / "native" / "bin" / "win64" / "DollyReplayIndex.exe"
        except (OSError, ValueError):
            return None
    try:
        if not helper.is_file():
            return None
    except OSError:
        return None
    return helper


_HELPER_SHA_LOCK = threading.Lock()
_HELPER_SHA_CACHE: dict[tuple[str, int, int, int, int, int], str] = {}
_HELPER_SHA_MIN_CACHE_BYTES = 65536
_HELPER_SHA_MAX_ENTRIES = 64


def cached_file_sha256(path: str | Path) -> str:
    """Return a file's SHA-256 hex digest, caching large binaries by stat identity.

    Small files (< 64 KiB) are hashed directly so fast in-place overwrites within
    one Windows NTFS mtime tick never observe a stale digest.
    """
    resolved = Path(path).resolve()
    info = resolved.stat()
    if info.st_size < _HELPER_SHA_MIN_CACHE_BYTES:
        return compute_sha256(resolved)
    key = (str(resolved).casefold(), info.st_dev, info.st_ino,
           info.st_size, info.st_mtime_ns, info.st_ctime_ns)
    with _HELPER_SHA_LOCK:
        cached = _HELPER_SHA_CACHE.get(key)
        if cached is not None:
            return cached
    digest = compute_sha256(resolved)
    with _HELPER_SHA_LOCK:
        if len(_HELPER_SHA_CACHE) >= _HELPER_SHA_MAX_ENTRIES:
            _HELPER_SHA_CACHE.clear()
        _HELPER_SHA_CACHE[key] = digest
    return digest


def _helper_sha256(helper: Path | None) -> str:
    if helper is None:
        return ""
    try:
        return cached_file_sha256(helper)
    except OSError:
        return ""


def _run_native_indexer(
    demo_path: Path,
    indexer_path: Path | None,
    *,
    cancel_event: threading.Event | None = None,
    failure_out: list[str] | None = None,
) -> _ParsedDemoPayload | None:
    helper = _resolve_indexer_path(indexer_path)
    if helper is None:
        return None

    flags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
    try:
        proc = run_in_job(
            [str(helper), str(demo_path)],
            capture_output=True,
            timeout=60,
            creationflags=flags,
            memory_limit_bytes=PARSER_MEMORY_LIMIT_BYTES,
            cancel_event=cancel_event,
            helper_kind="dotnet",
            pool=HELPER_POOL,
        )
        returncode, stdout = proc.returncode, proc.stdout
    except InterruptedError:
        return None
    except subprocess.TimeoutExpired:
        if failure_out is not None:
            failure_out.append("timeout")
        LOG.debug("DollyReplayIndex timed out on %s; falling back to metadata-only", demo_path)
        return None
    except (OSError, subprocess.SubprocessError) as exc:
        if failure_out is not None:
            failure_out.append(exc.__class__.__name__)
        LOG.debug("DollyReplayIndex failed on %s; falling back to metadata-only: %s", demo_path, exc)
        return None

    if getattr(proc, "memory_limit_exceeded", False):
        if failure_out is not None:
            failure_out.append("memory_limit")
        LOG.warning("DollyReplayIndex exceeded 2 GiB memory limit on %s", demo_path)
        return None
    if returncode != 0 or not stdout or len(stdout) > MAX_INDEXER_STDOUT_BYTES:
        if failure_out is not None:
            failure_out.append(f"exit_{returncode}" if returncode != 0 else "invalid_output")
        return None
    try:
        return _parse_events_document(stdout, demo_path, source="indexer")
    except (ValueError, TypeError, KeyError, UnicodeDecodeError) as exc:
        if failure_out is not None:
            failure_out.append("parse_error")
        LOG.debug("DollyReplayIndex output invalid for %s; falling back to metadata-only: %s", demo_path, exc)
        return None


def _extract_demo_payload(
    demo_path: Path,
    *,
    use_indexer: bool = True,
    indexer_path: Path | None = None,
    cancel_event: threading.Event | None = None,
    indexer_failures: list[str] | None = None,
) -> _ParsedDemoPayload:
    for candidate in _events_cache_candidates(demo_path):
        try:
            if candidate.is_file():
                return _parse_events_document(candidate.read_bytes(), demo_path, source="cache")
        except (OSError, ValueError, TypeError, KeyError, UnicodeDecodeError) as exc:
            LOG.warning("Cached replay events %s could not be parsed: %s", candidate, exc)

    if use_indexer:
        indexed = _run_native_indexer(
            demo_path, indexer_path, cancel_event=cancel_event, failure_out=indexer_failures
        )
        if indexed is not None:
            return indexed

    total_ticks = 0
    tick_rate = DEFAULT_TICK_RATE
    duration_s = 0.0
    file_info = demo_packets.read_demo_file_info(demo_path, fallback=False)
    if file_info is not None:
        total_ticks = file_info.total_ticks
        if file_info.tick_rate:
            tick_rate = file_info.tick_rate
        if file_info.playback_time:
            duration_s = round(file_info.playback_time, 3)
        elif total_ticks > 0:
            duration_s = round(total_ticks / tick_rate, 3)

    return _ParsedDemoPayload(
        match_id=_infer_match_id(demo_path),
        map_name="",
        duration_s=duration_s,
        tick_rate=tick_rate,
        total_ticks=total_ticks,
        roster=(),
        moments=(),
        event_source="metadata",
    )


class ReplayCatalog:

    def __init__(self, db_path: str | Path | None = None) -> None:
        self._lock = threading.RLock()
        if db_path is None:
            resolved: str | Path = default_catalog_path()
        elif str(db_path) == ":memory:":
            resolved = ":memory:"
        else:
            resolved = Path(db_path).expanduser().resolve()
            resolved.parent.mkdir(parents=True, exist_ok=True)
        self.db_path: str = str(resolved)
        self._conn = sqlite3.connect(self.db_path, timeout=5.0, check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        self._journal_mode = "unknown"
        self._init_schema()

    def __enter__(self) -> ReplayCatalog:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def close(self) -> None:
        with self._lock:
            if self._conn is not None:
                self._conn.close()
                self._conn = None  # type: ignore[assignment]

    def _require_conn(self) -> sqlite3.Connection:
        if self._conn is None:
            raise RuntimeError("ReplayCatalog connection is closed.")
        return self._conn

    def _init_schema(self) -> None:
        with self._lock:
            conn = self._require_conn()
            row = conn.execute("PRAGMA journal_mode=WAL;").fetchone()
            self._journal_mode = str(row[0]).lower() if row else "unknown"
            conn.execute("PRAGMA synchronous=NORMAL;")
            conn.execute("PRAGMA foreign_keys=ON;")
            conn.execute("PRAGMA busy_timeout=5000;")

            user_ver = int(conn.execute("PRAGMA user_version;").fetchone()[0])
            if user_ver > SCHEMA_VERSION:
                conn.close()
                self._conn = None  # type: ignore[assignment]
                raise CatalogSchemaError(
                    f"Catalog schema version {user_ver} is newer than supported version {SCHEMA_VERSION}."
                )

            with conn:
                conn.executescript(
                    """
                    CREATE TABLE IF NOT EXISTS schema_meta (
                        key TEXT PRIMARY KEY,
                        value TEXT NOT NULL
                    );

                    CREATE TABLE IF NOT EXISTS demos (
                        sha256 TEXT PRIMARY KEY,
                        demo_path TEXT NOT NULL,
                        demo_name TEXT NOT NULL,
                        size_bytes INTEGER NOT NULL,
                        mtime_ns INTEGER NOT NULL,
                        match_id TEXT NOT NULL DEFAULT '',
                        map_name TEXT NOT NULL DEFAULT '',
                        duration_s REAL NOT NULL DEFAULT 0.0,
                        tick_rate REAL NOT NULL DEFAULT 64.0,
                        total_ticks INTEGER NOT NULL DEFAULT 0,
                        event_source TEXT NOT NULL DEFAULT 'metadata',
                        indexed_utc TEXT NOT NULL
                    );

                    CREATE TABLE IF NOT EXISTS roster (
                        id INTEGER PRIMARY KEY AUTOINCREMENT,
                        demo_sha256 TEXT NOT NULL REFERENCES demos(sha256) ON DELETE CASCADE,
                        player_id INTEGER NOT NULL DEFAULT 0,
                        player_name TEXT NOT NULL DEFAULT '',
                        hero TEXT NOT NULL DEFAULT '',
                        team TEXT NOT NULL DEFAULT ''
                    );

                    CREATE TABLE IF NOT EXISTS moments (
                        id INTEGER PRIMARY KEY AUTOINCREMENT,
                        demo_sha256 TEXT NOT NULL REFERENCES demos(sha256) ON DELETE CASCADE,
                        kind TEXT NOT NULL,
                        tick INTEGER NOT NULL,
                        time_s REAL NOT NULL,
                        hero TEXT NOT NULL DEFAULT '',
                        player_name TEXT NOT NULL DEFAULT '',
                        description TEXT NOT NULL DEFAULT '',
                        score REAL NOT NULL DEFAULT 1.0
                    );

                    CREATE TABLE IF NOT EXISTS failed_demos (
                        demo_path TEXT NOT NULL,
                        file_size INTEGER NOT NULL,
                        mtime_ns INTEGER NOT NULL,
                        helper_kind TEXT NOT NULL,
                        helper_sha256 TEXT NOT NULL,
                        reason TEXT NOT NULL DEFAULT '',
                        failed_utc TEXT NOT NULL,
                        PRIMARY KEY (demo_path, file_size, mtime_ns, helper_kind, helper_sha256)
                    );

                    CREATE INDEX IF NOT EXISTS idx_demos_map_name ON demos(map_name COLLATE NOCASE);
                    CREATE INDEX IF NOT EXISTS idx_demos_match_id ON demos(match_id);
                    CREATE INDEX IF NOT EXISTS idx_demos_path ON demos(demo_path);
                    CREATE INDEX IF NOT EXISTS idx_roster_demo ON roster(demo_sha256);
                    CREATE INDEX IF NOT EXISTS idx_roster_hero ON roster(hero COLLATE NOCASE);
                    CREATE INDEX IF NOT EXISTS idx_moments_demo ON moments(demo_sha256);
                    CREATE INDEX IF NOT EXISTS idx_moments_kind ON moments(kind COLLATE NOCASE);
                    CREATE INDEX IF NOT EXISTS idx_moments_hero ON moments(hero COLLATE NOCASE);
                    CREATE INDEX IF NOT EXISTS idx_moments_tick ON moments(tick);
                    """
                )
                meta_row = conn.execute(
                    "SELECT value FROM schema_meta WHERE key = 'schema_version'"
                ).fetchone()
                if meta_row is not None and int(meta_row["value"]) > SCHEMA_VERSION:
                    raise CatalogSchemaError(
                        f"Catalog schema version {meta_row['value']} is newer than supported version {SCHEMA_VERSION}."
                    )
                conn.execute(
                    "INSERT OR REPLACE INTO schema_meta (key, value) VALUES ('schema_version', ?)",
                    (str(SCHEMA_VERSION),),
                )
                conn.execute(f"PRAGMA user_version = {SCHEMA_VERSION};")

    def is_failed_demo(
        self,
        demo_path: str | Path,
        file_size: int,
        mtime_ns: int,
        *,
        helper_kind: str = "replay_index",
        helper_sha256: str = "",
    ) -> bool:
        with self._lock:
            conn = self._require_conn()
            row = conn.execute(
                """
                SELECT 1 FROM failed_demos
                WHERE demo_path = ? AND file_size = ? AND mtime_ns = ?
                  AND helper_kind = ? AND helper_sha256 = ?
                """,
                (str(demo_path), int(file_size), int(mtime_ns), str(helper_kind), str(helper_sha256)),
            ).fetchone()
            return row is not None

    def record_failed_demo(
        self,
        demo_path: str | Path,
        file_size: int,
        mtime_ns: int,
        *,
        helper_kind: str = "replay_index",
        helper_sha256: str = "",
        reason: str = "",
    ) -> None:
        with self._lock:
            conn = self._require_conn()
            with conn:
                conn.execute(
                    """
                    INSERT OR REPLACE INTO failed_demos (
                        demo_path, file_size, mtime_ns, helper_kind, helper_sha256, reason, failed_utc
                    ) VALUES (?, ?, ?, ?, ?, ?, ?)
                    """,
                    (str(demo_path), int(file_size), int(mtime_ns), str(helper_kind),
                     str(helper_sha256), str(reason)[:256], _now_utc()),
                )

    def clear_failed_demos(self, demo_path: str | Path | None = None) -> int:
        with self._lock:
            conn = self._require_conn()
            with conn:
                if demo_path is None:
                    cur = conn.execute("DELETE FROM failed_demos")
                else:
                    cur = conn.execute("DELETE FROM failed_demos WHERE demo_path = ?", (str(demo_path),))
                return int(cur.rowcount or 0)

    def index_demo(
        self,
        demo_path: str | Path,
        *,
        force: bool = False,
        use_indexer: bool = True,
        indexer_path: str | Path | None = None,
        cancel_event: threading.Event | None = None,
    ) -> IndexResult:
        resolved = Path(demo_path).expanduser().resolve()
        if not resolved.is_file():
            raise FileNotFoundError(f"Demo file not found: {resolved}")

        info = resolved.stat()
        size_bytes = int(info.st_size)
        mtime_ns = int(info.st_mtime_ns)

        if not force:
            with self._lock:
                conn = self._require_conn()
                fast_row = conn.execute(
                    "SELECT sha256, event_source FROM demos "
                    "WHERE demo_path = ? AND size_bytes = ? AND mtime_ns = ?",
                    (str(resolved), size_bytes, mtime_ns),
                ).fetchone()
                if fast_row is not None:
                    cached_sha = str(fast_row["sha256"])
                    moment_count = int(conn.execute(
                        "SELECT COUNT(*) FROM moments WHERE demo_sha256 = ?", (cached_sha,)
                    ).fetchone()[0])
                    roster_count = int(conn.execute(
                        "SELECT COUNT(*) FROM roster WHERE demo_sha256 = ?", (cached_sha,)
                    ).fetchone()[0])
                    return IndexResult(
                        demo_path=str(resolved),
                        sha256=cached_sha,
                        status="skipped",
                        event_source=str(fast_row["event_source"]),
                        moment_count=moment_count,
                        roster_count=roster_count,
                    )

        if cancel_event is not None and cancel_event.is_set():
            return IndexResult(
                demo_path=str(resolved),
                sha256="",
                status="skipped",
                event_source="none",
                error="cancelled",
            )

        sha256 = cached_file_sha256(resolved)

        with self._lock:
            conn = self._require_conn()
            existing = conn.execute(
                "SELECT demo_path, event_source FROM demos WHERE sha256 = ?",
                (sha256,),
            ).fetchone()
            if existing is not None and not force:
                if existing["demo_path"] != str(resolved) and not Path(existing["demo_path"]).exists():
                    with conn:
                        conn.execute(
                            "UPDATE demos SET demo_path = ?, demo_name = ?, mtime_ns = ? WHERE sha256 = ?",
                            (str(resolved), resolved.name, int(info.st_mtime_ns), sha256),
                        )
                moment_count = int(conn.execute(
                    "SELECT COUNT(*) FROM moments WHERE demo_sha256 = ?", (sha256,)
                ).fetchone()[0])
                roster_count = int(conn.execute(
                    "SELECT COUNT(*) FROM roster WHERE demo_sha256 = ?", (sha256,)
                ).fetchone()[0])
                return IndexResult(
                    demo_path=str(resolved),
                    sha256=sha256,
                    status="skipped",
                    event_source=str(existing["event_source"]),
                    moment_count=moment_count,
                    roster_count=roster_count,
                )

        # Parse cached events, native indexer output, or metadata fallback outside the DB lock.
        helper = Path(indexer_path).expanduser().resolve() if indexer_path is not None else None
        resolved_helper = _resolve_indexer_path(helper) if use_indexer else None
        helper_hash = _helper_sha256(resolved_helper) if resolved_helper is not None else ""
        effective_use_indexer = bool(use_indexer)
        if effective_use_indexer and not force and resolved_helper is not None:
            if self.is_failed_demo(
                resolved,
                int(info.st_size),
                int(info.st_mtime_ns),
                helper_kind="replay_index",
                helper_sha256=helper_hash,
            ):
                effective_use_indexer = False
        indexer_failures: list[str] = []
        payload = _extract_demo_payload(
            resolved,
            use_indexer=effective_use_indexer,
            indexer_path=helper,
            cancel_event=cancel_event,
            indexer_failures=indexer_failures,
        )
        if cancel_event is not None and cancel_event.is_set():
            return IndexResult(
                demo_path=str(resolved),
                sha256=sha256,
                status="skipped",
                event_source="none",
                error="cancelled",
            )
        if resolved_helper is not None:
            if indexer_failures:
                self.record_failed_demo(
                    resolved,
                    int(info.st_size),
                    int(info.st_mtime_ns),
                    helper_kind="replay_index",
                    helper_sha256=helper_hash,
                    reason=indexer_failures[0],
                )
            elif payload.event_source == "indexer":
                self.clear_failed_demos(resolved)
        indexed_utc = _now_utc()

        with self._lock:
            conn = self._require_conn()
            with conn:
                conn.execute(
                    """
                    INSERT INTO demos (
                        sha256, demo_path, demo_name, size_bytes, mtime_ns,
                        match_id, map_name, duration_s, tick_rate, total_ticks,
                        event_source, indexed_utc
                    ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                    ON CONFLICT(sha256) DO UPDATE SET
                        demo_path = excluded.demo_path,
                        demo_name = excluded.demo_name,
                        size_bytes = excluded.size_bytes,
                        mtime_ns = excluded.mtime_ns,
                        match_id = excluded.match_id,
                        map_name = excluded.map_name,
                        duration_s = excluded.duration_s,
                        tick_rate = excluded.tick_rate,
                        total_ticks = excluded.total_ticks,
                        event_source = excluded.event_source,
                        indexed_utc = excluded.indexed_utc
                    """,
                    (
                        sha256,
                        str(resolved),
                        resolved.name,
                        int(info.st_size),
                        int(info.st_mtime_ns),
                        payload.match_id,
                        payload.map_name,
                        float(payload.duration_s),
                        float(payload.tick_rate),
                        int(payload.total_ticks),
                        payload.event_source,
                        indexed_utc,
                    ),
                )
                conn.execute("DELETE FROM roster WHERE demo_sha256 = ?", (sha256,))
                conn.execute("DELETE FROM moments WHERE demo_sha256 = ?", (sha256,))
                if payload.roster:
                    conn.executemany(
                        """
                        INSERT INTO roster (demo_sha256, player_id, player_name, hero, team)
                        VALUES (?, ?, ?, ?, ?)
                        """,
                        [
                            (sha256, r.player_id, r.player_name, r.hero, r.team)
                            for r in payload.roster
                        ],
                    )
                if payload.moments:
                    conn.executemany(
                        """
                        INSERT INTO moments (
                            demo_sha256, kind, tick, time_s, hero, player_name, description, score
                        ) VALUES (?, ?, ?, ?, ?, ?, ?, ?)
                        """,
                        [
                            (sha256, m.kind, m.tick, m.time_s, m.hero, m.player_name, m.description, m.score)
                            for m in payload.moments
                        ],
                    )

        return IndexResult(
            demo_path=str(resolved),
            sha256=sha256,
            status="indexed",
            event_source=payload.event_source,
            moment_count=len(payload.moments),
            roster_count=len(payload.roster),
        )

    def index_folder(
        self,
        folder: str | Path,
        *,
        recursive: bool = False,
        force: bool = False,
        use_indexer: bool = True,
        indexer_path: str | Path | None = None,
        progress_callback: Callable[[int, int, IndexResult], None] | None = None,
        cancel_event: threading.Event | None = None,
        max_workers: int | None = None,
    ) -> BatchIndexSummary:
        root = Path(folder).expanduser().resolve()
        if not root.is_dir():
            raise FileNotFoundError(f"Replay folder not found: {root}")

        candidates = sorted(
            (
                p for p in (root.rglob("*.dem") if recursive else root.glob("*.dem"))
                if p.is_file() and not p.name.casefold().startswith(STREAM_STUB_PREFIX)
            ),
            key=lambda p: str(p).casefold(),
        )

        results: list[IndexResult] = []
        indexed = 0
        skipped = 0
        failed = 0
        cancelled = False
        total = len(candidates)

        def _index_one(demo_file: Path) -> IndexResult:
            if cancel_event is not None and cancel_event.is_set():
                return IndexResult(
                    demo_path=str(demo_file),
                    sha256="",
                    status="skipped",
                    event_source="none",
                    error="cancelled",
                )
            try:
                return self.index_demo(
                    demo_file,
                    force=force,
                    use_indexer=use_indexer,
                    indexer_path=indexer_path,
                    cancel_event=cancel_event,
                )
            except Exception as exc:
                return IndexResult(
                    demo_path=str(demo_file),
                    sha256="",
                    status="failed",
                    event_source="none",
                    error=str(exc) or exc.__class__.__name__,
                )

        if max_workers is None:
            workers = max(1, min(MAX_TRANSIENT_HELPERS, (os.cpu_count() or 4) // 2))
        else:
            workers = max(1, int(max_workers))

        if workers <= 1 or total <= 1:
            for done, demo_file in enumerate(candidates, start=1):
                if cancel_event is not None and cancel_event.is_set():
                    cancelled = True
                    break
                res = _index_one(demo_file)
                if cancel_event is not None and cancel_event.is_set() and res.error == "cancelled":
                    cancelled = True
                    break
                results.append(res)
                if res.status == "indexed":
                    indexed += 1
                elif res.status == "skipped":
                    skipped += 1
                else:
                    failed += 1
                if progress_callback is not None:
                    progress_callback(done, total, res)
        else:
            done = 0
            with ThreadPoolExecutor(max_workers=min(workers, total), thread_name_prefix="dolly-idx") as pool:
                futures = [pool.submit(_index_one, demo_file) for demo_file in candidates]
                for fut in as_completed(futures):
                    res = fut.result()
                    if res.error == "cancelled":
                        cancelled = True
                        continue
                    done += 1
                    results.append(res)
                    if res.status == "indexed":
                        indexed += 1
                    elif res.status == "skipped":
                        skipped += 1
                    else:
                        failed += 1
                    if progress_callback is not None:
                        progress_callback(done, total, res)
                    if cancel_event is not None and cancel_event.is_set():
                        cancelled = True
                        for pending in futures:
                            pending.cancel()
            results.sort(key=lambda r: r.demo_path.casefold())

        return BatchIndexSummary(
            indexed=indexed,
            skipped=skipped,
            failed=failed,
            results=tuple(results),
            cancelled=cancelled,
        )

    def search_moments(
        self,
        query: str = "",
        *,
        hero: str | None = None,
        kind: str | None = None,
        map_name: str | None = None,
        match_id: str | None = None,
        demo_sha256: str | None = None,
        limit: int = 50,
    ) -> list[MomentMatch]:
        bounded_limit = max(1, min(1000, int(limit)))
        clauses: list[str] = []
        params: list[Any] = []

        if hero and hero.strip():
            clauses.append("(m.hero = ? COLLATE NOCASE OR m.player_name = ? COLLATE NOCASE)")
            clean_hero = hero.strip()
            params.extend((clean_hero, clean_hero))
        if kind and kind.strip():
            clauses.append("m.kind = ? COLLATE NOCASE")
            params.append(kind.strip())
        if map_name and map_name.strip():
            clauses.append("d.map_name = ? COLLATE NOCASE")
            params.append(map_name.strip())
        if match_id and match_id.strip():
            clauses.append("d.match_id = ?")
            params.append(match_id.strip())
        if demo_sha256 and demo_sha256.strip():
            clauses.append("m.demo_sha256 = ?")
            params.append(demo_sha256.strip().lower())

        for token in str(query or "").strip().split():
            pattern = f"%{_escape_like(token.lower())}%"
            clauses.append(
                "("
                "LOWER(m.description) LIKE ? ESCAPE '\\' OR "
                "LOWER(m.hero) LIKE ? ESCAPE '\\' OR "
                "LOWER(m.player_name) LIKE ? ESCAPE '\\' OR "
                "LOWER(m.kind) LIKE ? ESCAPE '\\' OR "
                "LOWER(d.demo_name) LIKE ? ESCAPE '\\' OR "
                "LOWER(d.map_name) LIKE ? ESCAPE '\\' OR "
                "LOWER(d.match_id) LIKE ? ESCAPE '\\'"
                ")"
            )
            params.extend((pattern,) * 7)

        where_sql = (" WHERE " + " AND ".join(clauses)) if clauses else ""
        sql = (
            "SELECT "
            "  m.id AS moment_id, m.demo_sha256, d.demo_path, d.demo_name, "
            "  d.match_id, d.map_name, d.duration_s, "
            "  m.kind, m.tick, m.time_s, m.hero, m.player_name, m.description, m.score "
            "FROM moments m "
            "JOIN demos d ON d.sha256 = m.demo_sha256"
            + where_sql
            + " ORDER BY m.score DESC, d.indexed_utc DESC, m.tick ASC "
            "LIMIT ?"
        )
        params.append(bounded_limit)

        with self._lock:
            rows = self._require_conn().execute(sql, params).fetchall()

        return [
            MomentMatch(
                moment_id=int(row["moment_id"]),
                demo_sha256=str(row["demo_sha256"]),
                demo_path=str(row["demo_path"]),
                demo_name=str(row["demo_name"]),
                match_id=str(row["match_id"]),
                map_name=str(row["map_name"]),
                duration_s=float(row["duration_s"]),
                kind=str(row["kind"]),
                tick=int(row["tick"]),
                time_s=float(row["time_s"]),
                hero=str(row["hero"]),
                player_name=str(row["player_name"]),
                description=str(row["description"]),
                score=float(row["score"]),
            )
            for row in rows
        ]

    def get_demo(self, sha256: str) -> DemoRecord | None:
        key = str(sha256).strip().lower()
        with self._lock:
            conn = self._require_conn()
            row = conn.execute("SELECT * FROM demos WHERE sha256 = ?", (key,)).fetchone()
            if row is None:
                return None
            roster_rows = conn.execute(
                "SELECT player_id, player_name, hero, team FROM roster WHERE demo_sha256 = ? ORDER BY id ASC",
                (key,),
            ).fetchall()
            moment_count = int(conn.execute(
                "SELECT COUNT(*) FROM moments WHERE demo_sha256 = ?", (key,)
            ).fetchone()[0])
        return DemoRecord(
            sha256=str(row["sha256"]),
            demo_path=str(row["demo_path"]),
            demo_name=str(row["demo_name"]),
            size_bytes=int(row["size_bytes"]),
            mtime_ns=int(row["mtime_ns"]),
            match_id=str(row["match_id"]),
            map_name=str(row["map_name"]),
            duration_s=float(row["duration_s"]),
            tick_rate=float(row["tick_rate"]),
            total_ticks=int(row["total_ticks"]),
            event_source=str(row["event_source"]),
            indexed_utc=str(row["indexed_utc"]),
            roster=tuple(
                RosterEntry(
                    player_id=int(r["player_id"]),
                    player_name=str(r["player_name"]),
                    hero=str(r["hero"]),
                    team=str(r["team"]),
                )
                for r in roster_rows
            ),
            moment_count=moment_count,
        )

    def list_demos(
        self,
        *,
        map_name: str | None = None,
        hero: str | None = None,
        limit: int = 100,
    ) -> list[DemoRecord]:
        bounded_limit = max(1, min(1000, int(limit)))
        clauses: list[str] = []
        params: list[Any] = []
        if map_name and map_name.strip():
            clauses.append("LOWER(d.map_name) = LOWER(?)")
            params.append(map_name.strip())
        if hero and hero.strip():
            clauses.append(
                "EXISTS (SELECT 1 FROM roster r WHERE r.demo_sha256 = d.sha256 "
                "AND (LOWER(r.hero) = LOWER(?) OR LOWER(r.player_name) = LOWER(?)))"
            )
            clean_hero = hero.strip()
            params.extend((clean_hero, clean_hero))
        where_sql = (" WHERE " + " AND ".join(clauses)) if clauses else ""
        sql = (
            "SELECT d.* FROM demos d"
            + where_sql
            + " ORDER BY d.indexed_utc DESC, d.demo_name ASC LIMIT ?"
        )
        params.append(bounded_limit)
        with self._lock:
            conn = self._require_conn()
            demo_rows = conn.execute(sql, params).fetchall()
            if not demo_rows:
                return []
            shas = [str(row["sha256"]) for row in demo_rows]
            rosters_by_sha: dict[str, list[RosterEntry]] = defaultdict(list)
            moment_counts: dict[str, int] = {}
            chunk_size = 500
            for start in range(0, len(shas), chunk_size):
                chunk = shas[start:start + chunk_size]
                placeholders = ",".join("?" for _ in chunk)
                for r in conn.execute(
                    f"SELECT demo_sha256, player_id, player_name, hero, team "
                    f"FROM roster WHERE demo_sha256 IN ({placeholders}) ORDER BY id ASC",
                    chunk,
                ).fetchall():
                    rosters_by_sha[str(r["demo_sha256"])].append(
                        RosterEntry(
                            player_id=int(r["player_id"]),
                            player_name=str(r["player_name"]),
                            hero=str(r["hero"]),
                            team=str(r["team"]),
                        )
                    )
                for m in conn.execute(
                    f"SELECT demo_sha256, COUNT(*) AS cnt "
                    f"FROM moments WHERE demo_sha256 IN ({placeholders}) GROUP BY demo_sha256",
                    chunk,
                ).fetchall():
                    moment_counts[str(m["demo_sha256"])] = int(m["cnt"])
        return [
            DemoRecord(
                sha256=str(row["sha256"]),
                demo_path=str(row["demo_path"]),
                demo_name=str(row["demo_name"]),
                size_bytes=int(row["size_bytes"]),
                mtime_ns=int(row["mtime_ns"]),
                match_id=str(row["match_id"]),
                map_name=str(row["map_name"]),
                duration_s=float(row["duration_s"]),
                tick_rate=float(row["tick_rate"]),
                total_ticks=int(row["total_ticks"]),
                event_source=str(row["event_source"]),
                indexed_utc=str(row["indexed_utc"]),
                roster=tuple(rosters_by_sha.get(str(row["sha256"]), ())),
                moment_count=moment_counts.get(str(row["sha256"]), 0),
            )
            for row in demo_rows
        ]

    def remove_demo(self, sha256: str) -> bool:
        key = str(sha256).strip().lower()
        with self._lock:
            conn = self._require_conn()
            with conn:
                cursor = conn.execute("DELETE FROM demos WHERE sha256 = ?", (key,))
                return cursor.rowcount > 0

    def stats(self) -> CatalogStats:
        with self._lock:
            conn = self._require_conn()
            demo_count = int(conn.execute("SELECT COUNT(*) FROM demos").fetchone()[0])
            moment_count = int(conn.execute("SELECT COUNT(*) FROM moments").fetchone()[0])
            roster_count = int(conn.execute("SELECT COUNT(*) FROM roster").fetchone()[0])
            kind_rows = conn.execute(
                "SELECT kind, COUNT(*) AS cnt FROM moments GROUP BY kind ORDER BY kind ASC"
            ).fetchall()
            map_rows = conn.execute(
                "SELECT map_name, COUNT(*) AS cnt FROM demos WHERE map_name != '' GROUP BY map_name ORDER BY map_name ASC"
            ).fetchall()
            ver_row = conn.execute(
                "SELECT value FROM schema_meta WHERE key = 'schema_version'"
            ).fetchone()
            schema_version = int(ver_row["value"]) if ver_row is not None else SCHEMA_VERSION
        return CatalogStats(
            schema_version=schema_version,
            demo_count=demo_count,
            moment_count=moment_count,
            roster_count=roster_count,
            kinds={str(r["kind"]): int(r["cnt"]) for r in kind_rows},
            maps={str(r["map_name"]): int(r["cnt"]) for r in map_rows},
            db_path=self.db_path,
            journal_mode=self._journal_mode,
        )


__all__ = (
    "BatchIndexSummary",
    "CATALOG_FILENAME",
    "CatalogSchemaError",
    "CatalogStats",
    "DEFAULT_TICK_RATE",
    "DemoRecord",
    "IndexResult",
    "MOMENT_KINDS",
    "MOMENT_KIND_SET",
    "MomentEvent",
    "MomentMatch",
    "ReplayCatalog",
    "RosterEntry",
    "SCHEMA_VERSION",
    "compute_sha256",
    "default_catalog_path",
)
