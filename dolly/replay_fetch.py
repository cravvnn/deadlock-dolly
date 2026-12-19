"""Match-ID replay fetcher: local lookup, pluggable salt resolution, and atomic extraction.

Fetch flow
----------
1. Check local Deadlock replay folders first (:func:`find_local_replay` via
   :mod:`dolly.replays`) for an existing ``<match_id>.dem`` or ``<match_id>_*.dem``.
2. Resolve the match's cluster and ``replay_salt`` through a pluggable
   :class:`SaltResolver` chain:
   a. Direct Steam GC helper (:class:`SteamGCHelperSaltResolver`) when an optional
      local GC bridge binary is configured (never storing or prompting for Steam
      passwords).
   b. Read-only community API fallback (:class:`DeadlockAPISaltResolver`) against
      ``https://api.deadlock-api.com/v1/matches/<match_id>/salts`` over Dolly's
      bundled TLS context (:mod:`dolly.tls`).
3. Stream-download the ``.dem.bz2`` archive, verify its SHA-256 digest when
   provided, decompress it to a temporary file, mark it read-only, and publish
   it atomically via :func:`dolly.file_ops.publish_new`. Partial downloads and
   temp files are always removed on error, corruption, or cancellation.

Verify-First Steam GC protocol notes (inspected from ``repos/go-deadlock``)
---------------------------------------------------------------------------
- Request message: ``CMsgClientToGCGetMatchMetaData``
  (``EGCCitadelClientMessages_k_EMsgClientToGCGetMatchMetaData``):
  - ``match_id`` (``uint64``, tag 1)
  - ``metadata_salt`` (``uint32``, tag 3, optional; required for some recent matches)
  - ``target_account_id`` (``uint32``, tag 4, optional)
- Response message: ``CMsgClientToGCGetMatchMetaDataResponse``
  (``EGCCitadelClientMessages_k_EMsgClientToGCGetMatchMetaDataResponse``):
  - ``result`` (``EResult``, tag 1):
    ``0=InternalError``, ``1=Success``, ``2=InvalidPermission``,
    ``3=TemporarilyDisabled``, ``4=TooBusy``, ``5=RateLimited``,
    ``6=InvalidMatch``, ``7=MatchInFlight``, ``8=Timeout``
  - ``replay_salt`` (``uint32``, tag 2)
  - ``metadata_salt`` (``uint32``, tag 3)
  - ``replay_valid_through`` (``uint32``, tag 4, Unix timestamp)
  - ``replay_group_id`` (``uint32``, tag 5, Valve CDN cluster ID)
  - ``replay_processing_through`` (``uint32``, tag 6, Unix timestamp)
- Replay CDN URL format (Deadlock AppID ``1422450``):
  ``http://replay{cluster_id}.valve.net/1422450/{match_id}_{replay_salt}.dem.bz2``
  Valve's replay CDN serves plain HTTP (HTTPS handshakes fail on
  ``replay*.valve.net``) and retains the ``.dem.bz2`` extension even when newer
  replays are compressed with zstd (magic ``28 b5 2f fd``) instead of bzip2
  (magic ``42 5a 68`` / ``BZh``).
- Security boundary: ``go-deadlock`` runs over ``go-steam`` and requires an
  authenticated Steam session. Dolly never stores or prompts for Steam
  passwords; :class:`SteamGCHelperSaltResolver` instead invokes an optional local
  Steamworks/GC helper binary (configured via ``DOLLY_GC_HELPER`` or explicit
  ``helper_path``) wrapped in :class:`dolly.process_job.ProcessJob` so
  cancellation terminates the helper cleanly.
"""
from __future__ import annotations

import bz2
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
import logging
import os
from pathlib import Path
import stat
import subprocess
import tempfile
import time
from typing import Protocol, runtime_checkable
import urllib.error
import urllib.parse
import urllib.request

from . import __version__
from .file_ops import publish_new
from .process_job import ProcessJob
from .replays import discover_replays, find_replay_folder
from .tls import build_https_opener

LOG = logging.getLogger("dolly")

DEADLOCK_APP_ID = 1422450
DEADLOCK_API_SALTS_URL = "https://api.deadlock-api.com/v1/matches/{match_id}/salts"
GC_HELPER_ENV = "DOLLY_GC_HELPER"
USER_AGENT = f"DeadlockDolly/{__version__}"

DEFAULT_TIMEOUT_SECONDS = 30.0
DEFAULT_GC_TIMEOUT_SECONDS = 15.0
DOWNLOAD_CHUNK_BYTES = 65536
MAX_MATCH_ID = (1 << 63) - 1

BZ2_MAGIC = b"BZh"
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"

# CMsgClientToGCGetMatchMetaDataResponse_EResult values from repos/go-deadlock.
GC_RESULT_INTERNAL_ERROR = 0
GC_RESULT_SUCCESS = 1
GC_RESULT_INVALID_PERMISSION = 2
GC_RESULT_TEMPORARILY_DISABLED = 3
GC_RESULT_TOO_BUSY = 4
GC_RESULT_RATE_LIMITED = 5
GC_RESULT_INVALID_MATCH = 6
GC_RESULT_MATCH_IN_FLIGHT = 7
GC_RESULT_TIMEOUT = 8

_GC_RESULT_BY_NAME = {
    "k_eresult_internalerror": GC_RESULT_INTERNAL_ERROR,
    "internal_error": GC_RESULT_INTERNAL_ERROR,
    "k_eresult_success": GC_RESULT_SUCCESS,
    "success": GC_RESULT_SUCCESS,
    "ok": GC_RESULT_SUCCESS,
    "k_eresult_invalidpermission": GC_RESULT_INVALID_PERMISSION,
    "invalid_permission": GC_RESULT_INVALID_PERMISSION,
    "k_eresult_temporarilydisabled": GC_RESULT_TEMPORARILY_DISABLED,
    "temporarily_disabled": GC_RESULT_TEMPORARILY_DISABLED,
    "k_eresult_toobusy": GC_RESULT_TOO_BUSY,
    "too_busy": GC_RESULT_TOO_BUSY,
    "k_eresult_ratelimited": GC_RESULT_RATE_LIMITED,
    "rate_limited": GC_RESULT_RATE_LIMITED,
    "k_eresult_invalidmatch": GC_RESULT_INVALID_MATCH,
    "invalid_match": GC_RESULT_INVALID_MATCH,
    "k_eresult_matchinflight": GC_RESULT_MATCH_IN_FLIGHT,
    "match_in_flight": GC_RESULT_MATCH_IN_FLIGHT,
    "k_eresult_timeout": GC_RESULT_TIMEOUT,
    "timeout": GC_RESULT_TIMEOUT,
}

CancelCheck = Callable[[], bool]
ProgressCallback = Callable[[int, int | None], None]


class ReplayFetchError(RuntimeError):
    """Base error for Match-ID replay lookup, resolution, download, or extraction."""


class InvalidMatchIdError(ReplayFetchError, ValueError):
    """The supplied match ID is not a valid positive integer."""


class ReplayExpiredError(ReplayFetchError):
    """Valve's CDN no longer hosts this match replay (HTTP 404 or GC expiry)."""

    def __init__(
        self,
        match_id: int,
        message: str | None = None,
        *,
        status_code: int | None = None,
        url: str | None = None,
        valid_through: int | None = None,
        guidance: str | None = None,
    ):
        self.match_id = int(match_id)
        self.status_code = status_code
        self.url = url
        self.valid_through = valid_through
        self.guidance = guidance or (
            "Valve only keeps Deadlock replay files on its CDN for a limited window. "
            "If you previously downloaded this match in Deadlock, check your local "
            "citadel/replays folder or browse for the .dem file directly."
        )
        detail = message or f"Replay for match {self.match_id} has expired on Valve's servers."
        if valid_through:
            when = datetime.fromtimestamp(valid_through, tz=timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
            detail = f"{detail} (Valid through {when}.)"
        super().__init__(f"{detail} {self.guidance}".strip())


class ReplayUnavailableError(ReplayFetchError):
    """The replay cannot be downloaded right now (missing replay_salt, in-flight, or rate-limited)."""


class CorruptReplayError(ReplayFetchError):
    """The downloaded archive failed SHA-256 verification or decompression."""


class ReplayFetchCancelledError(ReplayFetchError):
    """The replay fetch was cancelled by the caller."""


@dataclass(frozen=True)
class MatchSaltResult:
    """Resolved match salt and download metadata from a :class:`SaltResolver`."""

    match_id: int
    cluster_id: int | None = None
    replay_salt: int | None = None
    metadata_salt: int | None = None
    demo_url: str | None = None
    source: str = ""
    replay_valid_through: int | None = None
    replay_processing_through: int | None = None
    expected_sha256: str | None = None

    @property
    def has_replay_download(self) -> bool:
        """True when a direct ``demo_url`` or valid ``(cluster_id, replay_salt)`` is present."""
        if self.demo_url and self.demo_url.strip():
            return True
        return (
            isinstance(self.cluster_id, int)
            and self.cluster_id > 0
            and isinstance(self.replay_salt, int)
            and self.replay_salt > 0
        )

    @property
    def resolved_demo_url(self) -> str | None:
        """Return ``demo_url`` or construct Valve's replay CDN URL from cluster and replay_salt."""
        if self.demo_url and self.demo_url.strip():
            return self.demo_url.strip()
        if (
            isinstance(self.cluster_id, int)
            and self.cluster_id > 0
            and isinstance(self.replay_salt, int)
            and self.replay_salt > 0
        ):
            return build_valve_replay_url(self.cluster_id, self.match_id, self.replay_salt)
        return None


@dataclass(frozen=True)
class ReplayFetchResult:
    """Completed local or downloaded replay ready for Dolly's replay launcher."""

    match_id: int
    path: Path
    source: str
    from_cache: bool
    demo_url: str | None = None
    archive_sha256: str | None = None
    demo_sha256: str | None = None
    archive_bytes: int = 0
    demo_bytes: int = 0
    compression: str | None = None


@runtime_checkable
class SaltResolver(Protocol):
    """Pluggable backend that resolves a Deadlock match ID to its replay salt or URL."""

    name: str

    def resolve(
        self,
        match_id: int,
        *,
        cancel_check: CancelCheck | None = None,
    ) -> MatchSaltResult | None:
        """Return :class:`MatchSaltResult`, or ``None`` to fall through to the next resolver."""
        ...


def parse_match_id(raw: int | str) -> int:
    """Validate and normalize a Deadlock match ID."""
    if isinstance(raw, bool):
        raise InvalidMatchIdError("Match ID must be a positive integer.")
    if isinstance(raw, int):
        if 1 <= raw <= MAX_MATCH_ID:
            return raw
        raise InvalidMatchIdError(f"Match ID must be between 1 and {MAX_MATCH_ID}.")
    if not isinstance(raw, str):
        raise InvalidMatchIdError("Match ID must be a positive integer or numeric string.")
    text = raw.strip()
    if text.startswith("#"):
        text = text[1:].strip()
    if text.casefold().startswith("match_"):
        text = text[6:].strip()
    if not text or not text.isascii() or not text.isdigit():
        raise InvalidMatchIdError(f"Invalid match ID {raw!r}: enter digits only (for example 51541762).")
    value = int(text)
    if not 1 <= value <= MAX_MATCH_ID:
        raise InvalidMatchIdError(f"Match ID {value} is out of range.")
    return value


def build_valve_replay_url(cluster_id: int, match_id: int, replay_salt: int) -> str:
    """Construct Valve's Deadlock replay CDN URL for ``.dem.bz2`` downloads."""
    if not isinstance(cluster_id, int) or cluster_id <= 0:
        raise ValueError("cluster_id must be a positive integer.")
    if not isinstance(match_id, int) or match_id <= 0:
        raise ValueError("match_id must be a positive integer.")
    if not isinstance(replay_salt, int) or replay_salt <= 0:
        raise ValueError("replay_salt must be a positive integer.")
    return f"http://replay{cluster_id}.valve.net/{DEADLOCK_APP_ID}/{match_id}_{replay_salt}.dem.bz2"


def default_replay_cache_dir() -> Path:
    """Return Dolly's local cache directory for fetched replays."""
    local_app_data = os.environ.get("LOCALAPPDATA")
    if local_app_data:
        return Path(local_app_data) / "DeadlockDolly" / "Replays"
    return Path.home() / ".cache" / "DeadlockDolly" / "Replays"


def _check_cancelled(cancel_check: CancelCheck | None) -> None:
    if cancel_check is not None and cancel_check():
        raise ReplayFetchCancelledError("Replay fetch cancelled.")


def _parse_optional_positive_int(value: object) -> int | None:
    if value is None or isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value if value > 0 else None
    if isinstance(value, str):
        stripped = value.strip()
        if stripped.isascii() and stripped.isdigit():
            parsed = int(stripped)
            return parsed if parsed > 0 else None
    return None


def _parse_gc_result(value: object) -> int | None:
    if value is None or isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        key = value.strip().casefold()
        if key in _GC_RESULT_BY_NAME:
            return _GC_RESULT_BY_NAME[key]
        if key.isascii() and key.isdigit():
            return int(key)
    return None


def _validate_download_url(url: str) -> str:
    cleaned = url.strip()
    parsed = urllib.parse.urlparse(cleaned)
    if parsed.scheme.casefold() not in {"http", "https"} or not parsed.netloc:
        raise ReplayFetchError(f"Refusing unsupported replay download URL: {url!r}")
    return cleaned


def _matches_local_demo(filename: str, match_id: int) -> bool:
    stem = Path(filename).stem.casefold()
    needle = str(match_id)
    return stem == needle or stem.startswith(f"{needle}_")


def find_local_replay(
    match_id: int | str,
    search_dirs: Sequence[str | os.PathLike[str]] = (),
    *,
    game_path: str | os.PathLike[str] | None = None,
    include_cache: bool = True,
) -> Path | None:
    """Check local Deadlock replay folders for an existing ``<match_id>*.dem``.

    Uses :func:`dolly.replays.discover_replays` and never opens or mutates
    existing ``.dem`` files. Prefers an exact ``<match_id>.dem`` match within a
    folder, then the newest ``<match_id>_*.dem``.
    """
    mid = parse_match_id(match_id)
    candidates: list[Path] = []
    seen_dirs: set[str] = set()

    ordered_dirs: list[str | os.PathLike[str]] = list(search_dirs)
    if game_path:
        ordered_dirs.append(find_replay_folder(game_path))
    if include_cache:
        ordered_dirs.append(default_replay_cache_dir())

    for raw_dir in ordered_dirs:
        if not raw_dir:
            continue
        directory = Path(raw_dir).expanduser()
        key = os.path.normcase(os.path.abspath(str(directory)))
        if key in seen_dirs:
            continue
        seen_dirs.add(key)
        if not directory.is_dir():
            continue
        try:
            entries = discover_replays(directory)
        except OSError:
            LOG.debug("Skipping unreadable replay folder %s", directory, exc_info=True)
            continue
        exact = [entry for entry in entries if Path(entry.name).stem.casefold() == str(mid)]
        if exact:
            return exact[0].path
        prefixed = [entry for entry in entries if _matches_local_demo(entry.name, mid)]
        if prefixed:
            candidates.extend(entry.path for entry in prefixed)
    return candidates[0] if candidates else None


class SteamGCHelperSaltResolver:
    """Direct Steam GC resolver backed by an optional local GC helper executable.

    Invokes ``<helper> --match-id <id> --json`` without ever handling, storing,
    or prompting for Steam passwords. The helper is expected to reuse the user's
    local Steamworks session or an independent ``go-deadlock`` GC client and emit
    a single JSON object mirroring ``CMsgClientToGCGetMatchMetaDataResponse``:

    .. code-block:: json

        {
            "result": 1,
            "replay_group_id": 400,
            "replay_salt": 1410656679,
            "metadata_salt": 987654321,
            "replay_valid_through": 1800000000
        }

    When no helper is configured or present on disk, :meth:`resolve` returns
    ``None`` so the resolver chain falls through to :class:`DeadlockAPISaltResolver`.
    """

    name = "steam_gc"

    def __init__(
        self,
        helper_path: str | os.PathLike[str] | None = None,
        *,
        timeout: float = DEFAULT_GC_TIMEOUT_SECONDS,
        now_fn: Callable[[], float] | None = None,
    ):
        self._explicit_helper_path = Path(helper_path).expanduser() if helper_path else None
        self.timeout = float(timeout)
        self._now = now_fn or time.time

    def resolve_helper_path(self) -> Path | None:
        if self._explicit_helper_path is not None:
            return self._explicit_helper_path if self._explicit_helper_path.is_file() else None
        env_value = os.environ.get(GC_HELPER_ENV, "").strip()
        if not env_value:
            return None
        candidate = Path(env_value).expanduser()
        return candidate if candidate.is_file() else None

    def resolve(
        self,
        match_id: int,
        *,
        cancel_check: CancelCheck | None = None,
    ) -> MatchSaltResult | None:
        mid = parse_match_id(match_id)
        _check_cancelled(cancel_check)
        helper = self.resolve_helper_path()
        if helper is None:
            return None

        command = [str(helper), "--match-id", str(mid), "--json"]
        creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
        process = subprocess.Popen(
            command,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            creationflags=creationflags,
        )
        deadline = time.monotonic() + max(0.5, self.timeout)
        with ProcessJob(process, required=False) as job:
            while process.poll() is None:
                if cancel_check is not None and cancel_check():
                    job.terminate(1)
                    try:
                        process.kill()
                    except OSError:
                        pass
                    try:
                        process.communicate(timeout=1.0)
                    except Exception:
                        pass
                    raise ReplayFetchCancelledError("Replay fetch cancelled during Steam GC lookup.")
                if time.monotonic() >= deadline:
                    job.terminate(1)
                    try:
                        process.kill()
                    except OSError:
                        pass
                    try:
                        process.communicate(timeout=1.0)
                    except Exception:
                        pass
                    LOG.warning("Steam GC helper timed out for match %d; falling back.", mid)
                    return None
                time.sleep(0.05)
            stdout, stderr = process.communicate()

        if process.returncode != 0:
            LOG.warning(
                "Steam GC helper exited with status %d for match %d: %s",
                process.returncode,
                mid,
                (stderr or stdout).strip()[:200],
            )
            return None

        try:
            payload = json.loads(stdout)
        except json.JSONDecodeError:
            LOG.warning("Steam GC helper returned non-JSON output for match %d; falling back.", mid)
            return None
        if not isinstance(payload, dict):
            return None

        return self._parse_payload(mid, payload)

    def _parse_payload(self, match_id: int, payload: dict[str, object]) -> MatchSaltResult | None:
        result_code = _parse_gc_result(payload.get("result"))
        valid_through = _parse_optional_positive_int(payload.get("replay_valid_through"))
        processing_through = _parse_optional_positive_int(payload.get("replay_processing_through"))

        if result_code == GC_RESULT_INVALID_MATCH:
            raise ReplayExpiredError(
                match_id,
                f"Steam GC reported match {match_id} as invalid or expired.",
                valid_through=valid_through,
            )
        if result_code == GC_RESULT_MATCH_IN_FLIGHT:
            raise ReplayUnavailableError(
                f"Match {match_id} is still in progress on Valve's servers. "
                "Wait until the match finishes and try again."
            )
        if result_code in {GC_RESULT_RATE_LIMITED, GC_RESULT_TOO_BUSY, GC_RESULT_TEMPORARILY_DISABLED}:
            LOG.warning("Steam GC returned transient status %s for match %d; falling back.", result_code, match_id)
            return None
        if result_code is not None and result_code != GC_RESULT_SUCCESS:
            LOG.warning("Steam GC returned status %s for match %d; falling back.", result_code, match_id)
            return None

        if valid_through is not None and valid_through < int(self._now()):
            raise ReplayExpiredError(
                match_id,
                f"Steam GC reports that match {match_id}'s replay retention window has elapsed.",
                valid_through=valid_through,
            )

        cluster_id = _parse_optional_positive_int(
            payload.get("replay_group_id") if payload.get("replay_group_id") is not None else payload.get("cluster_id")
        )
        replay_salt = _parse_optional_positive_int(payload.get("replay_salt"))
        metadata_salt = _parse_optional_positive_int(payload.get("metadata_salt"))
        demo_url = payload.get("demo_url") if isinstance(payload.get("demo_url"), str) else None
        expected_sha256 = payload.get("sha256") if isinstance(payload.get("sha256"), str) else None

        salt_result = MatchSaltResult(
            match_id=match_id,
            cluster_id=cluster_id,
            replay_salt=replay_salt,
            metadata_salt=metadata_salt,
            demo_url=demo_url.strip() if demo_url and demo_url.strip() else None,
            source=self.name,
            replay_valid_through=valid_through,
            replay_processing_through=processing_through,
            expected_sha256=expected_sha256.strip() if expected_sha256 and expected_sha256.strip() else None,
        )
        if not salt_result.has_replay_download:
            if processing_through is not None and processing_through > int(self._now()):
                raise ReplayUnavailableError(
                    f"Match {match_id} replay is still processing on Valve's servers. Try again shortly."
                )
            return None
        return salt_result


class DeadlockAPISaltResolver:
    """Read-only salt resolver backed by ``api.deadlock-api.com/v1/matches/<id>/salts``.

    Uses :func:`dolly.tls.build_https_opener` (strict TLS via
    :func:`dolly.tls.default_ssl_context`) and sends an explicit ``User-Agent``
    header because the API rejects Python's default ``urllib`` user agent with
    HTTP 403. Explicitly distinguishes ``replay_salt`` / ``demo_url`` from
    ``metadata_salt``.
    """

    name = "deadlock_api"

    def __init__(
        self,
        *,
        endpoint_template: str = DEADLOCK_API_SALTS_URL,
        timeout: float = DEFAULT_TIMEOUT_SECONDS,
        opener: urllib.request.OpenerDirector | None = None,
        user_agent: str = USER_AGENT,
    ):
        self.endpoint_template = endpoint_template
        self.timeout = float(timeout)
        self._opener = opener
        self.user_agent = user_agent

    def _get_opener(self) -> urllib.request.OpenerDirector:
        if self._opener is not None:
            return self._opener
        return build_https_opener()

    def resolve(
        self,
        match_id: int,
        *,
        cancel_check: CancelCheck | None = None,
    ) -> MatchSaltResult | None:
        mid = parse_match_id(match_id)
        _check_cancelled(cancel_check)
        url = self.endpoint_template.format(match_id=mid)
        request = urllib.request.Request(
            url,
            headers={
                "User-Agent": self.user_agent,
                "Accept": "application/json",
            },
            method="GET",
        )
        opener = self._get_opener()
        try:
            with opener.open(request, timeout=self.timeout) as response:
                status = getattr(response, "status", response.getcode())
                if status != 200:
                    raise ReplayUnavailableError(
                        f"Salt lookup for match {mid} returned unexpected HTTP {status}."
                    )
                raw_body = response.read()
        except urllib.error.HTTPError as exc:
            code = exc.code
            exc.close()
            if code == 404:
                raise ReplayExpiredError(
                    mid,
                    f"No replay salt was found for match {mid} (HTTP 404).",
                    status_code=404,
                    url=url,
                ) from exc
            if code == 429:
                raise ReplayUnavailableError(
                    f"Deadlock API rate-limited salt resolution for match {mid} (HTTP 429). "
                    "The community API limits fallback lookups (3/hr per IP); try again later "
                    "or use a local Steam GC helper."
                ) from exc
            raise ReplayUnavailableError(
                f"Deadlock API salt lookup failed for match {mid} (HTTP {code})."
            ) from exc
        except urllib.error.URLError as exc:
            raise ReplayUnavailableError(
                f"Could not reach Deadlock API to resolve match {mid}: {exc.reason}"
            ) from exc

        _check_cancelled(cancel_check)
        try:
            payload = json.loads(raw_body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise ReplayUnavailableError(
                f"Deadlock API returned invalid JSON for match {mid}."
            ) from exc
        if not isinstance(payload, dict):
            raise ReplayUnavailableError(f"Deadlock API returned an unexpected payload for match {mid}.")

        cluster_id = _parse_optional_positive_int(payload.get("cluster_id"))
        replay_salt = _parse_optional_positive_int(payload.get("replay_salt"))
        metadata_salt = _parse_optional_positive_int(payload.get("metadata_salt"))
        demo_url_raw = payload.get("demo_url")
        demo_url = demo_url_raw.strip() if isinstance(demo_url_raw, str) and demo_url_raw.strip() else None
        expected_sha256_raw = payload.get("sha256")
        expected_sha256 = (
            expected_sha256_raw.strip()
            if isinstance(expected_sha256_raw, str) and expected_sha256_raw.strip()
            else None
        )

        result = MatchSaltResult(
            match_id=mid,
            cluster_id=cluster_id,
            replay_salt=replay_salt,
            metadata_salt=metadata_salt,
            demo_url=demo_url,
            source=self.name,
            expected_sha256=expected_sha256,
        )
        if not result.has_replay_download:
            if metadata_salt is not None:
                raise ReplayUnavailableError(
                    f"Match {mid} only has a metadata_salt ({metadata_salt}) and no replay_salt "
                    "or demo_url, so the .dem replay file cannot be downloaded from Valve's CDN."
                )
            raise ReplayUnavailableError(
                f"Match {mid} response did not include a replay_salt/cluster_id or demo_url."
            )
        return result


def default_salt_resolvers(
    *,
    gc_helper_path: str | os.PathLike[str] | None = None,
    opener: urllib.request.OpenerDirector | None = None,
    timeout: float = DEFAULT_TIMEOUT_SECONDS,
) -> tuple[SaltResolver, ...]:
    """Return the default salt resolver chain: local Steam GC helper first, API fallback second."""
    return (
        SteamGCHelperSaltResolver(helper_path=gc_helper_path, timeout=min(timeout, DEFAULT_GC_TIMEOUT_SECONDS)),
        DeadlockAPISaltResolver(timeout=timeout, opener=opener),
    )


def resolve_match_salts(
    match_id: int | str,
    resolvers: Sequence[SaltResolver] | None = None,
    *,
    cancel_check: CancelCheck | None = None,
) -> MatchSaltResult:
    """Resolve replay download salts by trying each resolver in priority order."""
    mid = parse_match_id(match_id)
    _check_cancelled(cancel_check)
    chain = tuple(resolvers) if resolvers is not None else default_salt_resolvers()
    if not chain:
        raise ReplayUnavailableError(f"No salt resolvers are configured to resolve match {mid}.")

    last_error: ReplayFetchError | None = None
    for resolver in chain:
        _check_cancelled(cancel_check)
        try:
            result = resolver.resolve(mid, cancel_check=cancel_check)
        except (ReplayExpiredError, ReplayFetchCancelledError):
            raise
        except ReplayFetchError as exc:
            last_error = exc
            LOG.debug("Salt resolver %s could not resolve match %d: %s", getattr(resolver, "name", resolver), mid, exc)
            continue
        if result is not None and result.has_replay_download:
            return result

    if last_error is not None:
        raise last_error
    raise ReplayUnavailableError(f"Could not resolve replay download salt for match {mid}.")


def _remove_temp_quietly(path: Path | None) -> None:
    if path is None:
        return
    try:
        if path.exists():
            os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
            path.unlink()
    except OSError:
        LOG.debug("Failed to remove temporary file %s", path, exc_info=True)


def _decompress_archive(
    archive_path: Path,
    dest_temp_path: Path,
    *,
    cancel_check: CancelCheck | None = None,
) -> tuple[str, str, int]:
    """Decompress a downloaded ``.dem.bz2`` (bzip2 or zstd) archive into ``dest_temp_path``.

    Returns ``(compression_name, demo_sha256, demo_bytes)``.
    """
    with archive_path.open("rb") as src:
        magic = src.read(4)
        src.seek(0)
        if magic.startswith(BZ2_MAGIC):
            return _decompress_bz2_stream(src, dest_temp_path, cancel_check=cancel_check)
        if magic == ZSTD_MAGIC:
            return _decompress_zstd_stream(
                src, dest_temp_path, cancel_check=cancel_check, archive_path=archive_path
            )
        raise CorruptReplayError(
            "Downloaded replay archive is corrupt or not a recognized bzip2/zstd stream."
        )


def _decompress_bz2_stream(
    src,
    dest_temp_path: Path,
    *,
    cancel_check: CancelCheck | None = None,
) -> tuple[str, str, int]:
    decompressor = bz2.BZ2Decompressor()
    demo_hasher = hashlib.sha256()
    total_out = 0
    try:
        with dest_temp_path.open("wb") as dst:
            while True:
                _check_cancelled(cancel_check)
                chunk = src.read(DOWNLOAD_CHUNK_BYTES)
                if not chunk:
                    break
                if decompressor.eof:
                    # Ignore trailing bytes only if empty; otherwise stream is malformed.
                    if chunk.strip(b"\x00"):
                        raise CorruptReplayError("Downloaded bzip2 replay contains unexpected trailing data.")
                    break
                out = decompressor.decompress(chunk)
                if out:
                    dst.write(out)
                    demo_hasher.update(out)
                    total_out += len(out)
            if not decompressor.eof:
                raise CorruptReplayError("Downloaded bzip2 replay archive is truncated or corrupt.")
            if total_out <= 0:
                raise CorruptReplayError("Decompressed replay file is empty.")
            dst.flush()
            os.fsync(dst.fileno())
    except OSError as exc:
        raise CorruptReplayError(f"Failed to decompress bzip2 replay archive: {exc}") from exc
    return "bz2", demo_hasher.hexdigest(), total_out


def _decompress_zstd_via_replay_server(
    archive_path: Path,
    dest_temp_path: Path,
    *,
    cancel_check: CancelCheck | None = None,
) -> tuple[str, str, int]:
    from .replay_stream import helper_path

    server_exe = helper_path()
    if not server_exe.is_file():
        raise CorruptReplayError(
            "Downloaded replay uses zstd compression, and DollyReplayServer.exe is missing."
        )

    creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
    proc = subprocess.Popen(
        [str(server_exe), "zstd-decompress", str(archive_path)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        creationflags=creationflags,
    )
    demo_hasher = hashlib.sha256()
    total_out = 0
    with ProcessJob(proc, required=False) as job:
        try:
            assert proc.stdout is not None and proc.stderr is not None
            with dest_temp_path.open("wb") as dst:
                while True:
                    _check_cancelled(cancel_check)
                    chunk = proc.stdout.read(DOWNLOAD_CHUNK_BYTES)
                    if not chunk:
                        break
                    dst.write(chunk)
                    demo_hasher.update(chunk)
                    total_out += len(chunk)
                err_bytes = proc.stderr.read()
                rc = proc.wait()
                if rc != 0:
                    detail = err_bytes.decode("utf-8", errors="replace").strip() or f"exit {rc}"
                    raise CorruptReplayError(f"Failed to decompress zstd replay archive: {detail}")
                if total_out <= 0:
                    raise CorruptReplayError("Downloaded zstd replay archive is truncated or empty.")
                dst.flush()
                os.fsync(dst.fileno())
        except BaseException:
            if proc.poll() is None:
                job.terminate(1)
                try:
                    proc.wait(timeout=5)
                except Exception:
                    pass
            raise
        finally:
            if proc.stdout is not None:
                proc.stdout.close()
            if proc.stderr is not None:
                proc.stderr.close()
    return "zstd", demo_hasher.hexdigest(), total_out


def _decompress_zstd_stream(
    src,
    dest_temp_path: Path,
    *,
    cancel_check: CancelCheck | None = None,
    archive_path: Path | None = None,
) -> tuple[str, str, int]:
    stdlib_zstd = None
    try:
        from compression import zstd as stdlib_zstd  # type: ignore[import-not-found]
    except ImportError:
        stdlib_zstd = None

    if stdlib_zstd is not None:
        decompressor = stdlib_zstd.ZstdDecompressor()
        demo_hasher = hashlib.sha256()
        total_out = 0
        try:
            with dest_temp_path.open("wb") as dst:
                while True:
                    _check_cancelled(cancel_check)
                    chunk = src.read(DOWNLOAD_CHUNK_BYTES)
                    if not chunk:
                        break
                    out = decompressor.decompress(chunk)
                    if out:
                        dst.write(out)
                        demo_hasher.update(out)
                        total_out += len(out)
                if not decompressor.eof or total_out <= 0:
                    raise CorruptReplayError("Downloaded zstd replay archive is truncated or empty.")
                dst.flush()
                os.fsync(dst.fileno())
        except Exception as exc:
            if isinstance(exc, ReplayFetchError):
                raise
            raise CorruptReplayError(f"Failed to decompress zstd replay archive: {exc}") from exc
        return "zstd", demo_hasher.hexdigest(), total_out

    resolved_path = archive_path
    if resolved_path is None:
        src_name = getattr(src, "name", None)
        if isinstance(src_name, (str, os.PathLike)):
            candidate = Path(src_name)
            if candidate.is_file():
                resolved_path = candidate
    if resolved_path is not None:
        try:
            return _decompress_zstd_via_replay_server(
                resolved_path, dest_temp_path, cancel_check=cancel_check
            )
        except Exception as exc:
            if isinstance(exc, ReplayFetchError):
                raise
            raise CorruptReplayError(f"Failed to decompress zstd replay archive: {exc}") from exc

    raise CorruptReplayError(
        "Downloaded replay uses zstd compression, and no local zstd decompressor is available."
    )


def download_and_extract_replay(
    match_id: int | str,
    demo_url: str,
    destination_dir: str | os.PathLike[str],
    *,
    expected_sha256: str | None = None,
    source: str = "network",
    opener: urllib.request.OpenerDirector | None = None,
    timeout: float = DEFAULT_TIMEOUT_SECONDS,
    user_agent: str = USER_AGENT,
    cancel_check: CancelCheck | None = None,
    progress_callback: ProgressCallback | None = None,
) -> ReplayFetchResult:
    """Download a ``.dem.bz2`` archive, verify SHA-256, decompress, and publish read-only.

    Never mutates an existing ``.dem`` file in place. All temporary files are
    created in ``destination_dir`` and removed in a ``finally`` block on error,
    corruption, or cancellation.
    """
    mid = parse_match_id(match_id)
    _check_cancelled(cancel_check)
    url = _validate_download_url(demo_url)
    target_dir = Path(destination_dir).expanduser()
    target_dir.mkdir(parents=True, exist_ok=True)
    final_path = (target_dir / f"{mid}.dem").resolve()

    # Never overwrite or mutate an already-present .dem file.
    if final_path.is_file():
        return ReplayFetchResult(
            match_id=mid,
            path=final_path,
            source="local",
            from_cache=True,
            demo_url=url,
            demo_bytes=final_path.stat().st_size,
        )

    http_opener = opener if opener is not None else build_https_opener()
    request = urllib.request.Request(
        url,
        headers={"User-Agent": user_agent},
        method="GET",
    )

    archive_temp: Path | None = None
    demo_temp: Path | None = None
    try:
        fd_arch, arch_name = tempfile.mkstemp(
            prefix=f".dolly-fetch-{mid}-",
            suffix=".dem.bz2.tmp",
            dir=target_dir,
        )
        os.close(fd_arch)
        archive_temp = Path(arch_name)

        fd_dem, dem_name = tempfile.mkstemp(
            prefix=f".dolly-dem-{mid}-",
            suffix=".dem.tmp",
            dir=target_dir,
        )
        os.close(fd_dem)
        demo_temp = Path(dem_name)

        archive_hasher = hashlib.sha256()
        archive_bytes = 0
        try:
            with http_opener.open(request, timeout=timeout) as response:
                status = getattr(response, "status", response.getcode())
                if status != 200:
                    if status == 404:
                        raise ReplayExpiredError(
                            mid,
                            f"Valve's replay CDN returned HTTP 404 for match {mid}.",
                            status_code=404,
                            url=url,
                        )
                    raise ReplayUnavailableError(
                        f"Replay download for match {mid} returned unexpected HTTP {status}."
                    )
                content_length_raw = response.headers.get("Content-Length") if response.headers else None
                total_bytes = int(content_length_raw) if content_length_raw and content_length_raw.isdigit() else None
                with archive_temp.open("wb") as out_file:
                    while True:
                        _check_cancelled(cancel_check)
                        chunk = response.read(DOWNLOAD_CHUNK_BYTES)
                        if not chunk:
                            break
                        out_file.write(chunk)
                        archive_hasher.update(chunk)
                        archive_bytes += len(chunk)
                        if progress_callback is not None:
                            progress_callback(archive_bytes, total_bytes)
                    out_file.flush()
                    os.fsync(out_file.fileno())
        except urllib.error.HTTPError as exc:
            code = exc.code
            exc.close()
            if code == 404:
                raise ReplayExpiredError(
                    mid,
                    f"Valve's replay CDN returned HTTP 404 for match {mid}.",
                    status_code=404,
                    url=url,
                ) from exc
            if code in {502, 503, 504}:
                raise ReplayUnavailableError(
                    f"Valve's replay CDN returned transient HTTP {code} for match {mid}. "
                    "Try again in a moment, or check if the replay has expired."
                ) from exc
            raise ReplayUnavailableError(
                f"Replay download failed for match {mid} (HTTP {code})."
            ) from exc
        except urllib.error.URLError as exc:
            raise ReplayUnavailableError(
                f"Could not download replay for match {mid}: {exc.reason}"
            ) from exc

        _check_cancelled(cancel_check)
        if archive_bytes <= 0:
            raise CorruptReplayError(f"Downloaded replay archive for match {mid} was empty.")

        archive_sha256 = archive_hasher.hexdigest()
        if expected_sha256:
            expected_norm = expected_sha256.strip().lower()
            if archive_sha256.lower() != expected_norm:
                raise CorruptReplayError(
                    f"SHA-256 mismatch for match {mid}: expected {expected_norm}, got {archive_sha256}."
                )

        compression_name, demo_sha256, demo_bytes = _decompress_archive(
            archive_temp,
            demo_temp,
            cancel_check=cancel_check,
        )
        _check_cancelled(cancel_check)

        # Mark read-only before publishing so Dolly never mutates .dem files in place.
        readonly_mode = stat.S_IREAD if os.name == "nt" else 0o444
        os.chmod(demo_temp, readonly_mode)
        try:
            publish_new(demo_temp, final_path)
        except FileExistsError:
            # Another concurrent fetch published the same match ID; keep it untouched.
            return ReplayFetchResult(
                match_id=mid,
                path=final_path,
                source="local",
                from_cache=True,
                demo_url=url,
                demo_bytes=final_path.stat().st_size,
            )

        return ReplayFetchResult(
            match_id=mid,
            path=final_path,
            source=source,
            from_cache=False,
            demo_url=url,
            archive_sha256=archive_sha256,
            demo_sha256=demo_sha256,
            archive_bytes=archive_bytes,
            demo_bytes=demo_bytes,
            compression=compression_name,
        )
    finally:
        _remove_temp_quietly(archive_temp)
        _remove_temp_quietly(demo_temp)


def fetch_match_replay(
    match_id: int | str,
    *,
    search_dirs: Sequence[str | os.PathLike[str]] = (),
    game_path: str | os.PathLike[str] | None = None,
    destination_dir: str | os.PathLike[str] | None = None,
    resolvers: Sequence[SaltResolver] | None = None,
    gc_helper_path: str | os.PathLike[str] | None = None,
    opener: urllib.request.OpenerDirector | None = None,
    timeout: float = DEFAULT_TIMEOUT_SECONDS,
    expected_sha256: str | None = None,
    cancel_check: CancelCheck | None = None,
    progress_callback: ProgressCallback | None = None,
) -> ReplayFetchResult:
    """Resolve and fetch a Deadlock replay by Match ID, checking local folders first."""
    mid = parse_match_id(match_id)
    _check_cancelled(cancel_check)

    # Step 1: check local Deadlock replay folders and cache first.
    local_dirs: list[str | os.PathLike[str]] = list(search_dirs)
    if destination_dir:
        local_dirs.append(destination_dir)
    local_hit = find_local_replay(
        mid,
        search_dirs=local_dirs,
        game_path=game_path,
        include_cache=True,
    )
    if local_hit is not None:
        return ReplayFetchResult(
            match_id=mid,
            path=local_hit,
            source="local",
            from_cache=True,
            demo_bytes=local_hit.stat().st_size,
        )

    # Step 2: resolve cluster and replay_salt via pluggable resolver chain.
    active_resolvers = (
        resolvers
        if resolvers is not None
        else default_salt_resolvers(gc_helper_path=gc_helper_path, opener=opener, timeout=timeout)
    )
    salt = resolve_match_salts(mid, resolvers=active_resolvers, cancel_check=cancel_check)
    demo_url = salt.resolved_demo_url
    if not demo_url:
        raise ReplayUnavailableError(f"Resolved salt for match {mid} did not yield a replay URL.")

    # Step 3: choose destination directory and download + verify + decompress atomically.
    target_dir = Path(destination_dir).expanduser() if destination_dir else None
    if target_dir is None:
        if search_dirs:
            candidate = Path(search_dirs[0]).expanduser()
            if candidate.is_dir():
                target_dir = candidate
        if target_dir is None and game_path:
            candidate = find_replay_folder(game_path)
            if candidate.is_dir():
                target_dir = candidate
        if target_dir is None:
            target_dir = default_replay_cache_dir()

    return download_and_extract_replay(
        mid,
        demo_url,
        target_dir,
        expected_sha256=expected_sha256 or salt.expected_sha256,
        source=salt.source or "network",
        opener=opener,
        timeout=timeout,
        cancel_check=cancel_check,
        progress_callback=progress_callback,
    )
