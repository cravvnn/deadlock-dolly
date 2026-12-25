"""Fast, zero-dependency preflight validator and fixer for Deadlock Dolly.

Catches recurring local workflow failures before build, test, or commit:
- SOURCE_FILES.txt sorted/unique/complete accounting (--check-source-files)
- FORMAL_COVERAGE.json verification and reconciliation (--check-coverage, --fix-coverage)
- Native C/C++ pure CRLF enforcement and repair (--check-crlf, --fix-crlf)
- Editing gameinfo.gi, cfg-manifest, cfg/*, and unlocker hash checks (--check-gameinfo)
- Stale, orphan, or misplaced native binaries (--check-stale-bins)
- Concurrent Deadlock processes, mutex locks, and pending recovery journals (--check-locks)
- Release version and release-notes consistency (--check-release-version)
- Worktree and sibling tla-ts package discovery (--locate-tla-ts)
- Commit message policy validation (--check-commit-msg)
- Quote-aware Windows PowerShell 5.1 syntax validation (--check-ps51)
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
LOCK_NAME = "Local\\DeadlockDollyGameConfig"

CODE_SUFFIXES = {
    ".py", ".cpp", ".hpp", ".h", ".c", ".cc", ".cs", ".go", ".rs",
    ".mjs", ".js", ".ts", ".spec", ".cmd", ".bat", ".ps1", ".sh",
    ".fx", ".fxh", ".hlsl", ".vfx",
}

NATIVE_CPP_DIRS = ("native/include", "native/src", "native/tests")
NATIVE_CPP_SUFFIXES = {".h", ".hpp", ".c", ".cc", ".cpp", ".cxx"}

OWNED_SOURCE_EXTS = {".py", ".cpp", ".hpp", ".h", ".c", ".cc", ".tla", ".cfg"}
OWNED_SOURCE_SKIP = {
    "node_modules", "__pycache__", "build", "dist", "logs", ".git", ".venv", "bin", "obj",
}
ALLOWED_UNLISTED_TRACKED = {
    "tools/build_release.ps1",
    ".github/FUNDING.yml",
}

NATIVE_BINARY_FIELDS = {
    "DollyNative.dll": "sha256",
    "DollyGameAudio.exe": "game_audio_sha256",
    "DollyReplayIndex.exe": "replay_index_sha256",
    "DollyReplayTracks.exe": "replay_tracks_sha256",
    "DollyReplayServer.exe": "replay_server_sha256",
}

MISPLACED_BIN_SCAN_DIRS = (
    ".",
    "tools",
    "native",
    "native/replay_tracks",
    "native/replay_index",
    "native/replay_server",
)

SCISSORS_LINE = "# ------------------------ >8 ------------------------"


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _norm_sha256(path: Path) -> str:
    return hashlib.sha256(path.read_text(encoding="utf-8-sig").encode("utf-8")).hexdigest()


def _result(name: str, ok: bool, summary: str, findings: list[str] | None = None, **extra) -> dict:
    payload = {
        "name": name,
        "status": "pass" if ok else "fail",
        "ok": bool(ok),
        "summary": summary,
        "findings": findings or [],
    }
    if extra:
        payload.update(extra)
    return payload


def _parse_source_files(root: Path) -> tuple[list[str], list[str]]:
    sf_path = root / "SOURCE_FILES.txt"
    if not sf_path.is_file():
        return [], ["Missing SOURCE_FILES.txt"]
    entries = [
        line.strip()
        for line in sf_path.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.lstrip().startswith("#")
    ]
    errors: list[str] = []

    seen: set[str] = set()
    duplicates: list[str] = []
    for name in entries:
        if name in seen:
            duplicates.append(name)
        seen.add(name)
    for dup in sorted(set(duplicates)):
        errors.append(f"Duplicate entry in SOURCE_FILES.txt: {dup}")

    sorted_entries = sorted(entries)
    if entries != sorted_entries:
        for actual, expected in zip(entries, sorted_entries):
            if actual != expected:
                errors.append(
                    f"SOURCE_FILES.txt is out of ASCII sort order: saw '{actual}' where '{expected}' belongs"
                )
                break

    for name in entries:
        posix = PurePosixPath(name)
        if (
            posix.is_absolute()
            or ".." in posix.parts
            or "\\" in name
            or ":" in name
            or any(part in {"logs", "dist", "build", "__pycache__", ".git", ".venv"} for part in posix.parts)
            or posix.suffix.lower() in {".log", ".zip", ".dem", ".mp4", ".pyc"}
            or posix.name.lower() in {"client.dll", "engine2.dll", "tier0.dll"}
            or posix.name.startswith(".env")
        ):
            errors.append(f"Non-source path in SOURCE_FILES.txt: {name}")
            continue
        target = root / name
        if not target.is_file() or target.is_symlink():
            errors.append(f"Missing file listed in SOURCE_FILES.txt: {name}")
    return entries, errors


def check_source_files(root: Path) -> dict:
    entries, findings = _parse_source_files(root)
    listed = set(entries)
    for top in ("dolly", "tests", "tools", "native/src", "native/include", "native/tests"):
        directory = root / top
        if not directory.is_dir():
            continue
        for path in sorted(directory.rglob("*")):
            if not path.is_file():
                continue
            rel_parts = path.relative_to(root).parts
            if any(part in OWNED_SOURCE_SKIP for part in rel_parts):
                continue
            if path.suffix.lower() not in OWNED_SOURCE_EXTS:
                continue
            rel = path.relative_to(root).as_posix()
            if rel not in listed and rel not in ALLOWED_UNLISTED_TRACKED:
                findings.append(f"Owned source file missing from SOURCE_FILES.txt: {rel}")
    ok = not findings
    summary = f"SOURCE_FILES.txt valid ({len(entries)} sorted entries)" if ok else f"SOURCE_FILES.txt has {len(findings)} issue(s)"
    return _result("source_files", ok, summary, findings)


def _coverage_units(entries: list[str]) -> set[str]:
    return {
        rel for rel in entries
        if PurePosixPath(rel).suffix.lower() in CODE_SUFFIXES
        and not any(part in ("tests", "vendor", "third_party") for part in PurePosixPath(rel).parts)
    }


def check_coverage(root: Path) -> dict:
    cov_path = root / "docs" / "internal" / "FORMAL_COVERAGE.json"
    if not cov_path.is_file():
        return _result("formal_coverage", False, "Missing docs/internal/FORMAL_COVERAGE.json", ["docs/internal/FORMAL_COVERAGE.json not found"])
    entries, sf_errors = _parse_source_files(root)
    if sf_errors:
        return _result("formal_coverage", False, "SOURCE_FILES.txt errors prevent coverage verification", sf_errors)
    data = json.loads(cov_path.read_text(encoding="utf-8"))
    units = _coverage_units(entries)
    findings: list[str] = []

    rows = data.get("files", [])
    by_path = {row["path"]: row for row in rows}
    for rel in sorted(units - set(by_path)):
        findings.append(f"Unaccounted unit missing from FORMAL_COVERAGE.json: {rel}")
    for rel in sorted(set(by_path) - units):
        findings.append(f"Stale unit in FORMAL_COVERAGE.json not in SOURCE_FILES.txt: {rel}")

    census_paths = {row["path"] for row in data.get("export_census", [])}
    entry_set = set(entries)
    if census_paths != entry_set:
        for rel in sorted(entry_set - census_paths)[:10]:
            findings.append(f"Missing export_census entry: {rel}")
        for rel in sorted(census_paths - entry_set)[:10]:
            findings.append(f"Stale export_census entry: {rel}")

    for rel, row in sorted(by_path.items()):
        if rel not in units:
            continue
        actual = _norm_sha256(root / rel)
        if actual != row.get("sha256"):
            findings.append(f"Stale sha256 in FORMAL_COVERAGE.json (reconcile needed): {rel}")

    for model_name, model in sorted(data.get("models", {}).items()):
        owner = model.get("path")
        if owner in by_path and model.get("owner_utf8_lf_sha256") != by_path[owner].get("sha256"):
            findings.append(f"Stale model owner fingerprint for {model_name} ({owner})")

    ok = not findings
    summary = (
        f"FORMAL_COVERAGE.json reconciled ({len(rows)} units, {len(entries)} exported)"
        if ok else f"FORMAL_COVERAGE.json has {len(findings)} drift issue(s); run --fix-coverage"
    )
    return _result("formal_coverage", ok, summary, findings)


def fix_coverage(root: Path) -> dict:
    cov_path = root / "docs" / "internal" / "FORMAL_COVERAGE.json"
    entries, sf_errors = _parse_source_files(root)
    if sf_errors:
        return _result("fix_coverage", False, "Cannot reconcile while SOURCE_FILES.txt has errors", sf_errors)
    data = json.loads(cov_path.read_text(encoding="utf-8"))
    units = _coverage_units(entries)
    by_path = {row["path"]: row for row in data["files"]}
    sample_file = dict(data["files"][0]) if data["files"] else {
        "path": "", "family": "dolly", "disposition": "unit_tested",
        "reason": "Deterministic module verified by unit and integration test suites.",
        "sha256": "", "bounded_models": [],
    }
    sample_census = dict(data["export_census"][0]) if data["export_census"] else {"path": "", "kind": "doc"}

    updated = 0
    added = 0
    removed = 0
    for rel in list(by_path):
        if rel not in units:
            del by_path[rel]
            removed += 1
        else:
            digest = _norm_sha256(root / rel)
            if by_path[rel].get("sha256") != digest:
                by_path[rel]["sha256"] = digest
                updated += 1

    for rel in sorted(units - set(by_path)):
        fam = "native" if rel.startswith("native/") else ("ui" if rel.startswith("dolly/ui/") else "dolly")
        entry = dict(sample_file)
        entry.update({
            "path": rel,
            "family": fam,
            "disposition": "unit_tested",
            "reason": "Deterministic module verified by unit and integration test suites.",
            "sha256": _norm_sha256(root / rel),
            "bounded_models": [],
        })
        by_path[rel] = entry
        added += 1

    data["files"] = [by_path[key] for key in sorted(by_path)]
    if "accounted_units" in data:
        data["accounted_units"] = len(data["files"])

    for model in data.get("models", {}).values():
        owner = model.get("path")
        if owner in by_path:
            model["owner_utf8_lf_sha256"] = by_path[owner]["sha256"]

    census_by_path = {row["path"]: row for row in data.get("export_census", [])}
    new_census = []
    for rel in sorted(entries):
        if rel in census_by_path:
            row = census_by_path[rel]
        else:
            row = dict(sample_census)
            row["path"] = rel
            if "kind" in row:
                row["kind"] = (
                    "code" if rel in units
                    else ("test" if rel.startswith("tests/") or rel.startswith("native/tests/") else "doc")
                )
        new_census.append(row)
    data["export_census"] = new_census

    cov_path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    return _result(
        "fix_coverage",
        True,
        f"Reconciled FORMAL_COVERAGE.json ({len(data['files'])} files, {len(new_census)} census; +{added}/-{removed}/~{updated})",
        [],
        added=added,
        removed=removed,
        updated=updated,
    )


def _iter_native_cpp(root: Path):
    for rel_dir in NATIVE_CPP_DIRS:
        directory = root / rel_dir
        if not directory.is_dir():
            continue
        for path in sorted(directory.rglob("*")):
            if path.is_file() and path.suffix.lower() in NATIVE_CPP_SUFFIXES:
                yield path


def check_crlf(root: Path) -> dict:
    findings: list[str] = []
    scanned = 0
    for path in _iter_native_cpp(root):
        scanned += 1
        raw = path.read_bytes()
        bare_lf = raw.replace(b"\r\n", b"").count(b"\n")
        if bare_lf > 0:
            has_crlf = b"\r\n" in raw
            kind = "mixed CRLF/LF" if has_crlf else "bare LF"
            findings.append(
                f"{kind} ({bare_lf} bare LF line(s)) in native C++ file: {path.relative_to(root).as_posix()}"
            )
    ok = not findings
    summary = f"Native CRLF clean ({scanned} files scanned)" if ok else f"{len(findings)} native file(s) contain bare or mixed LF"
    return _result("native_crlf", ok, summary, findings, scanned=scanned)


def fix_crlf(root: Path) -> dict:
    fixed: list[str] = []
    for path in _iter_native_cpp(root):
        raw = path.read_bytes()
        if raw.replace(b"\r\n", b"").count(b"\n") > 0:
            normalized = raw.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            path.write_bytes(normalized)
            fixed.append(path.relative_to(root).as_posix())
    return _result("fix_crlf", True, f"Converted {len(fixed)} native file(s) to pure CRLF", fixed)


def check_gameinfo(root: Path) -> dict:
    editing = root / "assets" / "editing"
    profile_path = editing / "profile.json"
    gi_path = editing / "gameinfo.gi"
    findings: list[str] = []

    if not profile_path.is_file():
        findings.append("Missing assets/editing/profile.json")
    if not gi_path.is_file():
        findings.append("Missing assets/editing/gameinfo.gi")
    if findings:
        return _result("gameinfo", False, "Missing editing assets", findings)

    profile = json.loads(profile_path.read_text(encoding="utf-8"))
    actual_gi = _sha256_file(gi_path)
    expected_gi = profile.get("gameinfo_sha256")
    if actual_gi != expected_gi:
        findings.append(
            f"assets/editing/gameinfo.gi sha256 mismatch: expected {expected_gi}, got {actual_gi}"
        )

    manifest_path = editing / "cfg-manifest.json"
    expected_manifest = profile.get("cfg_manifest_sha256")
    if expected_manifest:
        if not manifest_path.is_file():
            findings.append("Missing assets/editing/cfg-manifest.json")
        else:
            actual_manifest = _sha256_file(manifest_path)
            if actual_manifest != expected_manifest:
                findings.append(
                    f"assets/editing/cfg-manifest.json sha256 mismatch: expected {expected_manifest}, got {actual_manifest}"
                )
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            for name, entry in sorted(manifest.get("files", {}).items()):
                cfg_file = editing / "cfg" / name
                want = entry.get("sha256") if isinstance(entry, dict) else None
                if not cfg_file.is_file():
                    findings.append(f"Missing assets/editing/cfg/{name}")
                elif want and _sha256_file(cfg_file) != want:
                    findings.append(f"assets/editing/cfg/{name} sha256 mismatch vs cfg-manifest.json")

    tp_meta = root / "third_party" / "cvar_unlocker" / "THIRD_PARTY.json"
    if tp_meta.is_file():
        tp = json.loads(tp_meta.read_text(encoding="utf-8"))
        rel_bin = tp.get("bundled_file")
        want_bin = tp.get("bundled_file_sha256")
        if rel_bin and want_bin:
            bin_path = tp_meta.parent / rel_bin
            if not bin_path.is_file():
                findings.append(f"Missing bundled unlocker binary: third_party/cvar_unlocker/{rel_bin}")
            elif _sha256_file(bin_path) != want_bin:
                findings.append(
                    f"Bundled unlocker third_party/cvar_unlocker/{rel_bin} sha256 mismatch vs THIRD_PARTY.json"
                )

    ok = not findings
    summary = "Editing gameinfo.gi, cfg-manifest, cfg assets, and unlocker hashes verified" if ok else f"Gameinfo/unlocker integrity failed ({len(findings)} issue(s))"
    return _result("gameinfo", ok, summary, findings)


def check_commit_msg(source: str) -> dict:
    path = Path(source)
    text = path.read_text(encoding="utf-8") if path.is_file() else source

    raw_lines: list[str] = []
    for line in text.splitlines():
        if line.strip() == SCISSORS_LINE:
            break
        if line.startswith("#"):
            continue
        raw_lines.append(line)

    non_empty = [line for line in raw_lines if line.strip()]
    findings: list[str] = []
    if not non_empty:
        return _result("commit_msg", False, "Empty commit message", ["Commit message subject is empty"])

    subject = non_empty[0].strip()
    is_special = subject.startswith(("Merge ", "Revert ", "fixup! ", "squash! "))
    if not is_special:
        if any(ch.isupper() for ch in subject):
            findings.append(f"Subject must be all lowercase: '{subject}'")
        if not re.match(r"^[a-z0-9_/.]+:\s+\S", subject):
            findings.append(f"Subject must start with lowercase 'topic: summary' prefix: '{subject}'")
        if len(subject) > 72:
            findings.append(f"Subject length {len(subject)} exceeds 72 columns")

    has_signoff = False
    for idx, line in enumerate(raw_lines, start=1):
        stripped = line.strip()
        if not stripped:
            continue
        if re.match(r"^Signed-off-by:\s+.+\s+<[^>]+>$", stripped):
            has_signoff = True
            continue
        if re.match(r"^co-authored-by:", stripped, re.IGNORECASE):
            findings.append(f"Line {idx} contains forbidden Co-authored-by trailer")
            continue
        if re.search(r"\b(generated\s+with|claude|antigravity|chatgpt|copilot|gemini|codex|anthropic|openai)\b", stripped, re.IGNORECASE):
            findings.append(f"Line {idx} contains forbidden AI attribution")
        if "\u2014" in line or "\u2013" in line or "--" in line or "-" in line:
            findings.append(f"Line {idx} contains banned dash character: '{stripped}'")
        if idx > 1 and len(line) > 72:
            findings.append(f"Body line {idx} length {len(line)} exceeds 72 columns")

    if not has_signoff:
        findings.append("Missing 'Signed-off-by: Name <email>' trailer (use git commit -s)")

    ok = not findings
    summary = "Commit message passes policy" if ok else f"Commit message rejected ({len(findings)} issue(s))"
    return _result("commit_msg", ok, summary, findings)


def _strip_quoted_segments(command: str) -> str:
    """Replace single/double quoted string interiors and PS here-strings with spaces."""
    # Remove PowerShell here-strings first
    cleaned = re.sub(r"@'[\s\S]*?'@", " ", command)
    cleaned = re.sub(r'@"[\s\S]*?"@', " ", cleaned)
    out: list[str] = []
    i = 0
    n = len(cleaned)
    quote: str | None = None
    while i < n:
        ch = cleaned[i]
        if quote is None:
            if ch in ("'", '"'):
                quote = ch
                out.append(ch)
            else:
                out.append(ch)
            i += 1
        elif quote == "'":
            if ch == "'":
                if i + 1 < n and cleaned[i + 1] == "'":
                    out.append("  ")
                    i += 2
                else:
                    quote = None
                    out.append("'")
                    i += 1
            else:
                out.append(" ")
                i += 1
        else:  # double quote
            if ch in ("`", "\\") and i + 1 < n:
                out.append("  ")
                i += 2
            elif ch == '"':
                quote = None
                out.append('"')
                i += 1
            else:
                out.append(" ")
                i += 1
    return "".join(out)


def check_ps51(command: str) -> dict:
    skeleton = _strip_quoted_segments(command)
    findings: list[str] = []
    if "&&" in skeleton:
        findings.append("POSIX '&&' chaining is invalid in Windows PowerShell 5.1; use ';' and check $LASTEXITCODE")
    if "||" in skeleton:
        findings.append("POSIX '||' chaining is invalid in Windows PowerShell 5.1; use ';' and check $LASTEXITCODE")
    if re.search(r"(?:^|[;\n|])\s*rm\s+-[a-z]*[rf]", skeleton):
        findings.append("POSIX 'rm -rf' fails in PowerShell 5.1; use Remove-Item -Recurse -Force")
    if re.search(r"(?:^|[;\n|])\s*head\s+-", skeleton):
        findings.append("POSIX 'head -n' is unavailable in PowerShell 5.1; use Get-Content -TotalCount or Select-Object -First")
    if re.search(r"(?:^|[;\n|])\s*tail\s+-", skeleton):
        findings.append("POSIX 'tail -n' is unavailable in PowerShell 5.1; use Get-Content -Tail or Select-Object -Last")
    if re.search(r"(?:^|[;\n|])\s*export\s+[A-Za-z_]\w*=", skeleton):
        findings.append("POSIX 'export VAR=' fails in PowerShell 5.1; use $env:VAR = '...'")
    if re.search(r"(?:^|\s)(?:2|1|&)?>>?\s*/dev/null\b", skeleton):
        findings.append("POSIX /dev/null redirection fails in PowerShell 5.1; use 2>$null or >$null")
    if re.search(r"<<\s*['\"]?[A-Za-z_]\w*['\"]?", skeleton):
        findings.append("POSIX '<<' heredoc fails in PowerShell 5.1; use @' ... '@ here-strings")
    ok = not findings
    summary = "Command compatible with Windows PowerShell 5.1" if ok else f"PowerShell 5.1 incompatibility ({len(findings)} issue(s))"
    return _result("ps51", ok, summary, findings)


def check_stale_bins(root: Path) -> dict:
    bin_dir = root / "native" / "bin" / "win64"
    meta_path = root / "native" / "build_info.json"
    findings: list[str] = []

    present_bins = (
        sorted(p for p in bin_dir.iterdir() if p.is_file() and p.suffix.lower() in {".dll", ".exe"})
        if bin_dir.is_dir() else []
    )
    if present_bins and not meta_path.is_file():
        for fp in present_bins:
            findings.append(
                f"Orphan binary native/bin/win64/{fp.name} present without native/build_info.json"
            )
    elif meta_path.is_file():
        info = json.loads(meta_path.read_text(encoding="utf-8"))
        for fp in present_bins:
            field = NATIVE_BINARY_FIELDS.get(fp.name)
            if not field:
                findings.append(f"Unexpected untracked binary in native/bin/win64/{fp.name}")
                continue
            expected = info.get(field)
            if not expected:
                findings.append(f"Orphan binary native/bin/win64/{fp.name} missing '{field}' in native/build_info.json")
            else:
                actual = _sha256_file(fp)
                if actual != expected:
                    findings.append(f"Stale binary {fp.name}: sha256 mismatch vs native/build_info.json ({field})")

    # Detect first-party binaries built/dropped into wrong directories
    first_party = set(NATIVE_BINARY_FIELDS.keys())
    for rel_dir in MISPLACED_BIN_SCAN_DIRS:
        scan_dir = root if rel_dir == "." else root / rel_dir
        if not scan_dir.is_dir():
            continue
        for fp in sorted(scan_dir.iterdir()):
            if fp.is_file() and fp.name in first_party:
                rel = fp.relative_to(root).as_posix()
                findings.append(
                    f"Misplaced binary at wrong path '{rel}'; expected native/bin/win64/{fp.name}"
                )

    ok = not findings
    summary = "Native binaries clean and synchronized with build_info.json" if ok else f"Found {len(findings)} stale/orphan/misplaced binary issue(s)"
    return _result("stale_bins", ok, summary, findings)


def _running_process_names() -> set[str]:
    if sys.platform != "win32":
        return set()
    try:
        out = subprocess.check_output(
            ["tasklist", "/FO", "CSV", "/NH"],
            text=True,
            encoding="utf-8",
            errors="replace",
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    except (OSError, subprocess.SubprocessError):
        return set()
    names = set()
    for line in out.splitlines():
        line = line.strip()
        if line.startswith('"'):
            first = line.split('"', 2)[1].casefold()
            if first:
                names.add(first)
    return names


def _mutex_is_held(lock_name: str) -> bool:
    if sys.platform != "win32":
        return False
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateMutexW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_wchar_p]
    kernel.CreateMutexW.restype = ctypes.c_void_p
    kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint]
    kernel.WaitForSingleObject.restype = ctypes.c_uint
    kernel.ReleaseMutex.argtypes = [ctypes.c_void_p]
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    handle = kernel.CreateMutexW(None, False, lock_name)
    if not handle:
        return True
    try:
        wait = kernel.WaitForSingleObject(handle, 0)
        if wait in (0, 0x80):
            kernel.ReleaseMutex(handle)
            return False
        return True
    finally:
        kernel.CloseHandle(handle)


def check_locks(root: Path, *, lock_name: str = LOCK_NAME, mock_processes: str | None = None) -> dict:
    findings: list[str] = []
    if mock_processes is not None:
        procs = {p.strip().casefold() for p in mock_processes.split(",") if p.strip()}
    else:
        procs = _running_process_names()
    for target in ("deadlock.exe", "citadel.exe"):
        if target in procs:
            findings.append(f"Deadlock game process is currently running: {target}")
    if _mutex_is_held(lock_name):
        findings.append(f"Game config mutex lock contention detected: {lock_name} is held by another process")

    logs_dir = root / "logs"
    if logs_dir.is_dir():
        for journal in sorted(logs_dir.glob("*/session.json")):
            try:
                record = json.loads(journal.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                findings.append(f"Unreadable pending recovery journal: {journal.relative_to(root).as_posix()}")
                continue
            if isinstance(record, dict) and record.get("owner") == "Deadlock Dolly":
                state = record.get("config_state", "unknown")
                if state != "restored":
                    findings.append(
                        f"Pending unrestored gameinfo recovery journal ({state}): {journal.relative_to(root).as_posix()}; run Recover_Game_Config.bat"
                    )

    ok = not findings
    summary = "No Deadlock process, mutex contention, or pending recovery journals" if ok else f"Lock/process/journal issue(s) detected ({len(findings)})"
    return _result("locks", ok, summary, findings)


def _version_key(version: str) -> tuple:
    clean = version.strip().removeprefix("v")
    main_part, _, pre = clean.partition("-")
    nums = tuple(int(part) for part in main_part.split("."))
    is_final = 1 if not pre else 0
    return (nums, is_final, pre)


def check_release_version(root: Path, *, latest_tag: str | None = None) -> dict:
    findings: list[str] = []
    init_path = root / "dolly" / "__init__.py"
    if not init_path.is_file():
        return _result("release_version", False, "Missing dolly/__init__.py", ["dolly/__init__.py not found"])
    init_text = init_path.read_text(encoding="utf-8")
    match = re.search(r'__version__\s*=\s*["\']([^"\']+)["\']', init_text)
    if not match:
        return _result("release_version", False, "Cannot parse __version__", ["No __version__ in dolly/__init__.py"])
    version = match.group(1)

    readme = root / "README.md"
    if readme.is_file():
        m_readme = re.search(r"Current source:\s*([^\s\u00b7]+)", readme.read_text(encoding="utf-8"))
        if m_readme and m_readme.group(1) != version:
            findings.append(f"README.md version mismatch: {m_readme.group(1)} != {version}")

    changelog = root / "docs" / "CHANGELOG.md"
    if changelog.is_file():
        m_cl = re.search(r"^###\s+Deadlock Dolly v([^\s]+)", changelog.read_text(encoding="utf-8"), re.M)
        if m_cl and m_cl.group(1) != version:
            findings.append(f"docs/CHANGELOG.md top version mismatch: {m_cl.group(1)} != {version}")

    rn_path = root / "docs" / f"RELEASE_NOTES_{version}.md"
    if not rn_path.is_file():
        findings.append(f"Missing release notes file: docs/RELEASE_NOTES_{version}.md")
    else:
        rn_lines = [line.strip() for line in rn_path.read_text(encoding="utf-8-sig").splitlines() if line.strip()]
        if len(rn_lines) < 2 or rn_lines[0] != f"### Deadlock Dolly v{version}" or rn_lines[1] != f"**{version}**":
            findings.append(
                f"docs/RELEASE_NOTES_{version}.md must start with '### Deadlock Dolly v{version}' and '**{version}**'"
            )

    build_info = root / "native" / "build_info.json"
    if build_info.is_file():
        info = json.loads(build_info.read_text(encoding="utf-8"))
        if info.get("version") and info.get("version") != version:
            findings.append(f"native/build_info.json version mismatch: {info.get('version')} != {version}")

    if latest_tag:
        tag_ver = latest_tag.strip().removeprefix("v")
        if _version_key(version) <= _version_key(tag_ver):
            findings.append(
                f"Version bump mismatch: dolly/__version__ ({version}) is not ahead of latest tag ({latest_tag})"
            )

    ok = not findings
    summary = f"Release version {version} is consistent" if ok else f"Release version check failed ({len(findings)} issue(s))"
    return _result("release_version", ok, summary, findings, version=version)


def _discover_git_sibling_roots(root: Path) -> list[Path]:
    candidates: list[Path] = []
    try:
        out = subprocess.check_output(
            ["git", "-C", str(root), "worktree", "list", "--porcelain"],
            text=True,
            encoding="utf-8",
            errors="replace",
            stderr=subprocess.DEVNULL,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    except (OSError, subprocess.SubprocessError):
        return candidates
    for line in out.splitlines():
        if not line.startswith("worktree "):
            continue
        wt = Path(line[len("worktree "):].strip())
        if wt.is_dir():
            candidates.append(wt)
            # Submodule gitdir entries expose core.worktree pointing to the live checkout
            if (wt / "HEAD").is_file() and (wt / "config").is_file():
                try:
                    rel_wt = subprocess.check_output(
                        ["git", "-C", str(wt), "config", "--get", "core.worktree"],
                        text=True,
                        encoding="utf-8",
                        stderr=subprocess.DEVNULL,
                        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                    ).strip()
                    if rel_wt:
                        resolved = (wt / rel_wt).resolve()
                        if resolved.is_dir():
                            candidates.append(resolved)
                except (OSError, subprocess.SubprocessError):
                    pass
    deduped: list[Path] = []
    seen: set[Path] = set()
    root_res = root.resolve()
    for cand in candidates:
        res = cand.resolve()
        if res != root_res and res not in seen:
            seen.add(res)
            deduped.append(res)
    return deduped


def locate_tla_ts(root: Path, *, sibling_root: Path | None = None, no_sibling_search: bool = False) -> dict:
    local_pkg = root / "tools" / "tla" / "node_modules" / "tla-ts" / "package.json"
    if local_pkg.is_file():
        return _result("tla_ts", True, f"Found local tla-ts at {local_pkg.parent}", [], source="local", path=str(local_pkg.parent))

    if not no_sibling_search:
        candidates: list[Path] = []
        if sibling_root is not None:
            candidates.append(sibling_root)
        candidates.extend(_discover_git_sibling_roots(root))
        for cand in candidates:
            pkg = cand / "tools" / "tla" / "node_modules" / "tla-ts" / "package.json"
            if pkg.is_file():
                return _result(
                    "tla_ts",
                    True,
                    f"Found sibling tla-ts at {pkg.parent} (local worktree missing node_modules)",
                    [],
                    source="sibling",
                    path=str(pkg.parent),
                    sibling_root=str(cand),
                )

    return _result(
        "tla_ts",
        False,
        "Missing tools/tla/node_modules/tla-ts; run: npm ci --prefix tools/tla --ignore-scripts",
        ["tools/tla/node_modules/tla-ts/package.json not found; run npm ci --prefix tools/tla --ignore-scripts"],
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT, help="Repository root to inspect")
    parser.add_argument("--check-all", action="store_true", help="Run all repository preflight checks")
    parser.add_argument("--check-coverage", action="store_true", help="Check FORMAL_COVERAGE.json")
    parser.add_argument("--fix-coverage", action="store_true", help="Reconcile FORMAL_COVERAGE.json in place")
    parser.add_argument("--check-source-files", action="store_true", help="Check SOURCE_FILES.txt accounting")
    parser.add_argument("--check-crlf", action="store_true", help="Check CRLF line endings on native C++ files")
    parser.add_argument("--fix-crlf", action="store_true", help="Convert bare-LF native C++ files to CRLF")
    parser.add_argument("--check-gameinfo", action="store_true", help="Verify assets/editing and unlocker hashes")
    parser.add_argument("--check-commit-msg", default=None, help="Path to commit message file or raw text")
    parser.add_argument("--check-ps51", default=None, help="Command string to check for PowerShell 5.1 compatibility")
    parser.add_argument("--check-stale-bins", action="store_true", help="Check native/bin/win64 against build_info.json")
    parser.add_argument("--check-locks", action="store_true", help="Check Deadlock process, mutex locks, and recovery journals")
    parser.add_argument("--lock-name", default=LOCK_NAME, help="Override Windows named mutex for --check-locks")
    parser.add_argument("--mock-processes", default=None, help="Comma-separated mock process list for testing")
    parser.add_argument("--check-release-version", action="store_true", help="Check release version consistency")
    parser.add_argument("--latest-tag", default=None, help="Require local version to be strictly ahead of tag")
    parser.add_argument("--locate-tla-ts", action="store_true", help="Locate installed tla-ts package")
    parser.add_argument("--sibling-root", type=Path, default=None, help="Optional sibling checkout root to probe")
    parser.add_argument("--no-sibling-search", action="store_true", help="Disable sibling checkout discovery")
    parser.add_argument("--json", action="store_true", help="Emit structured JSON report")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    results: list[dict] = []

    if args.fix_coverage:
        results.append(fix_coverage(root))
    if args.fix_crlf:
        results.append(fix_crlf(root))

    run_all = args.check_all or not any([
        args.check_coverage, args.fix_coverage, args.check_source_files,
        args.check_crlf, args.fix_crlf, args.check_gameinfo,
        args.check_commit_msg is not None, args.check_ps51 is not None,
        args.check_stale_bins, args.check_locks, args.check_release_version,
        args.locate_tla_ts,
    ])

    if run_all or args.check_source_files:
        results.append(check_source_files(root))
    if run_all or args.check_coverage:
        results.append(check_coverage(root))
    if run_all or args.check_crlf:
        results.append(check_crlf(root))
    if run_all or args.check_gameinfo:
        results.append(check_gameinfo(root))
    if run_all or args.check_stale_bins:
        results.append(check_stale_bins(root))
    if run_all or args.check_locks:
        results.append(check_locks(root, lock_name=args.lock_name, mock_processes=args.mock_processes))
    if run_all or args.check_release_version:
        results.append(check_release_version(root, latest_tag=args.latest_tag))
    if args.locate_tla_ts:
        results.append(locate_tla_ts(root, sibling_root=args.sibling_root, no_sibling_search=args.no_sibling_search))
    if args.check_commit_msg is not None:
        results.append(check_commit_msg(args.check_commit_msg))
    if args.check_ps51 is not None:
        results.append(check_ps51(args.check_ps51))

    overall_ok = all(item["ok"] for item in results)
    report = {"ok": overall_ok, "root": str(root), "checks": results}

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        for item in results:
            tag = "PASS" if item["ok"] else "FAIL"
            print(f"[{tag}] {item['name']}: {item['summary']}")
            for finding in item["findings"]:
                print(f"       - {finding}")
    return 0 if overall_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
