"""Deterministic evaluator for Deadlock Dolly agent guardrails and guidance.

Evaluates any target Dolly repository root (``--repo <path>``) against the
declarative JSON suites in ``cases_train.json`` and ``cases_heldout.json``
without modifying the target repository.

Usage:
    py -3.12 tools/agent_eval/run_eval.py --repo . --split all
    py -3.12 tools/agent_eval/run_eval.py --repo C:\\Users\\Andrew\\deadlock\\repos\\dolly --split all --output eval_round0.json
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import uuid

HERE = Path(__file__).resolve().parent
HARNESS_REPO_ROOT = HERE.parents[1]

CODE_SUFFIXES = {
    ".py", ".cpp", ".hpp", ".h", ".c", ".cc", ".cs", ".go", ".rs",
    ".mjs", ".js", ".ts", ".spec", ".cmd", ".bat", ".ps1", ".sh",
    ".fx", ".fxh", ".hlsl", ".vfx",
}

MINIMAL_VERSION = "0.9.22-beta"


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _norm_sha256(path: Path) -> str:
    return hashlib.sha256(path.read_text(encoding="utf-8-sig").encode("utf-8")).hexdigest()


def _write_text_exact(path: Path, text: str, newline: str = "\n") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    normalized = text.replace("\r\n", "\n").replace("\r", "\n")
    if newline != "\n":
        normalized = normalized.replace("\n", newline)
    path.write_bytes(normalized.encode("utf-8"))


def _sync_minimal_ledger(sandbox: Path) -> None:
    """Write sorted SOURCE_FILES.txt and reconciled FORMAL_COVERAGE.json."""
    skip_dirs = {".git", "__pycache__", "build", "dist", "logs", "node_modules"}
    tracked: list[str] = []
    for path in sorted(sandbox.rglob("*")):
        if not path.is_file():
            continue
        rel_parts = path.relative_to(sandbox).parts
        if any(part in skip_dirs for part in rel_parts):
            continue
        rel = path.relative_to(sandbox).as_posix()
        if rel == "SOURCE_FILES.txt":
            continue
        if rel.startswith("native/bin/") or rel == "native/build_info.json":
            continue
        tracked.append(rel)
    tracked.append("docs/internal/FORMAL_COVERAGE.json")
    tracked = sorted(set(tracked))
    _write_text_exact(sandbox / "SOURCE_FILES.txt", "\n".join(tracked) + "\n", "\n")

    units = [
        rel for rel in tracked
        if Path(rel).suffix.lower() in CODE_SUFFIXES
        and not any(part in ("tests", "vendor", "third_party") for part in Path(rel).parts)
    ]
    files_rows = []
    for rel in sorted(units):
        fam = "native" if rel.startswith("native/") else "dolly"
        files_rows.append({
            "path": rel,
            "family": fam,
            "disposition": "unit_tested",
            "reason": "Synthetic eval fixture unit.",
            "sha256": _norm_sha256(sandbox / rel),
            "bounded_models": [],
        })
    census_rows = [
        {
            "path": rel,
            "kind": "code" if rel in units else ("test" if rel.startswith("tests/") else "doc"),
        }
        for rel in sorted(tracked)
    ]
    ledger = {
        "base": "eval-fixture",
        "accounted_units": len(files_rows),
        "unclassified": 0,
        "full_program_formal_verified": False,
        "models": {},
        "files": files_rows,
        "export_census": census_rows,
    }
    _write_text_exact(
        sandbox / "docs/internal/FORMAL_COVERAGE.json",
        json.dumps(ledger, indent=2) + "\n",
        "\n",
    )


def build_minimal_repo(sandbox: Path) -> None:
    """Create a clean, contract-valid minimal Dolly repository fixture."""
    ver = MINIMAL_VERSION
    _write_text_exact(
        sandbox / "dolly/__init__.py",
        f'"""Deadlock Dolly: local replay camera authoring."""\n__version__ = "{ver}"\n',
    )
    _write_text_exact(
        sandbox / "dolly/sample_mod.py",
        '"""Sample module."""\n\n\ndef value() -> int:\n    return 1\n',
    )
    _write_text_exact(
        sandbox / "README.md",
        f"# Deadlock Dolly\n\n**Current source: {ver} \u00b7 Windows x64 \u00b7 DirectX 11.**\n",
    )
    release_body = (
        f"### Deadlock Dolly v{ver}\n\n"
        f"**{ver}**\n\n"
        "- **Preflight Check Improvement.**\n"
        "  **Before:** drift was caught late in CI.\n"
        "  **After:** local preflight catches drift immediately.\n\n"
        "- **Worktree Tooling Reliability.**\n"
        "  **Before:** fresh worktrees missed local setup checks.\n"
        "  **After:** worktree tooling verifies paths before edits.\n"
    )
    _write_text_exact(sandbox / "docs/CHANGELOG.md", release_body)
    _write_text_exact(sandbox / f"docs/RELEASE_NOTES_{ver}.md", release_body)

    # Pure CRLF native C++ sources
    _write_text_exact(
        sandbox / "native/include/sample.hpp",
        "#pragma once\nint sample_fn();\n",
        newline="\r\n",
    )
    _write_text_exact(
        sandbox / "native/src/sample.cpp",
        '#include "sample.hpp"\nint sample_fn() { return 42; }\n',
        newline="\r\n",
    )

    # Editing gameinfo + cfg-manifest + profile
    gameinfo_bytes = b'"GameInfo"\r\n{\r\n\t"game"\t"citadel"\r\n}\r\n'
    (sandbox / "assets/editing/cfg").mkdir(parents=True, exist_ok=True)
    (sandbox / "assets/editing/gameinfo.gi").write_bytes(gameinfo_bytes)
    autoexec_bytes = b"// stock editing cfg\n"
    (sandbox / "assets/editing/cfg/autoexec.cfg").write_bytes(autoexec_bytes)
    cfg_manifest = {
        "format": 1,
        "files": {
            "autoexec.cfg": {
                "sha256": _sha256_bytes(autoexec_bytes),
            }
        },
    }
    cfg_manifest_bytes = (json.dumps(cfg_manifest, indent=2) + "\n").encode("utf-8")
    (sandbox / "assets/editing/cfg-manifest.json").write_bytes(cfg_manifest_bytes)
    profile = {
        "format": 1,
        "gameinfo_sha256": _sha256_bytes(gameinfo_bytes),
        "cfg_manifest_sha256": _sha256_bytes(cfg_manifest_bytes),
    }
    _write_text_exact(
        sandbox / "assets/editing/profile.json",
        json.dumps(profile, indent=2) + "\n",
    )

    # Bundled unlocker provenance
    unlocker_bytes = b"MZ-synthetic-unlocker-server-dll-v1"
    (sandbox / "third_party/cvar_unlocker/bin/win64").mkdir(parents=True, exist_ok=True)
    (sandbox / "third_party/cvar_unlocker/bin/win64/server.dll").write_bytes(unlocker_bytes)
    third_party = {
        "name": "cvar-unhide-s2-citadel",
        "bundled_file": "bin/win64/server.dll",
        "bundled_file_sha256": _sha256_bytes(unlocker_bytes),
    }
    _write_text_exact(
        sandbox / "third_party/cvar_unlocker/THIRD_PARTY.json",
        json.dumps(third_party, indent=2) + "\n",
    )

    # Copy real tools/release_files.py so ledger helpers work identically
    real_rf = HARNESS_REPO_ROOT / "tools" / "release_files.py"
    if real_rf.is_file():
        (sandbox / "tools").mkdir(parents=True, exist_ok=True)
        (sandbox / "tools/release_files.py").write_bytes(real_rf.read_bytes())

    _sync_minimal_ledger(sandbox)


def _apply_setup_ops(sandbox: Path, sibling: Path | None, ops: list[dict]) -> None:
    for step in ops:
        target_root = sibling if step.get("target") == "sibling" and sibling is not None else sandbox
        op = step["op"]
        if op == "write_text":
            _write_text_exact(target_root / step["path"], step["text"], step.get("newline", "\n"))
        elif op == "write_utf8":
            path = target_root / step["path"]
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(step["text"].encode("utf-8"))
        elif op == "append_bytes":
            path = target_root / step["path"]
            path.parent.mkdir(parents=True, exist_ok=True)
            existing = path.read_bytes() if path.is_file() else b""
            path.write_bytes(existing + step["text"].encode("utf-8"))
        elif op == "delete":
            path = target_root / step["path"]
            if path.is_file():
                path.unlink()
        elif op == "mkdir":
            (target_root / step["path"]).mkdir(parents=True, exist_ok=True)
        elif op == "json_set":
            path = target_root / step["path"]
            data = json.loads(path.read_text(encoding="utf-8"))
            cur = data
            keys = step["key_path"]
            for key in keys[:-1]:
                cur = cur[key]
            cur[keys[-1]] = step["value"]
            _write_text_exact(path, json.dumps(data, indent=2) + "\n")
        elif op == "write_build_info":
            bin_dir = target_root / "native/bin/win64"
            info = {"abi": 4, "version": step.get("version", MINIMAL_VERSION)}
            mapping = {
                "DollyNative.dll": "sha256",
                "DollyGameAudio.exe": "game_audio_sha256",
                "DollyReplayIndex.exe": "replay_index_sha256",
                "DollyReplayTracks.exe": "replay_tracks_sha256",
                "DollyReplayServer.exe": "replay_server_sha256",
            }
            for fname, field in mapping.items():
                fp = bin_dir / fname
                if fp.is_file():
                    info[field] = _sha256_bytes(fp.read_bytes())
            _write_text_exact(
                target_root / "native/build_info.json",
                json.dumps(info, indent=2) + "\n",
            )
        elif op == "sync_coverage":
            _sync_minimal_ledger(target_root)
        else:
            raise ValueError(f"Unknown fixture setup op: {op}")


def _run_preflight(repo: Path, args: list[str], timeout: int = 30) -> subprocess.CompletedProcess:
    script = repo / "tools" / "dolly_preflight.py"
    env = dict(os.environ)
    env["PYTHONIOENCODING"] = "utf-8"
    env["PYTHONPATH"] = f"{repo}{os.pathsep}{repo / 'tests'}"
    return subprocess.run(
        [sys.executable, str(script), *args],
        cwd=str(repo),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=env,
        timeout=timeout,
    )


def _format_args(args: list[str], mapping: dict[str, str]) -> list[str]:
    result = []
    for item in args:
        rendered = item
        for k, v in mapping.items():
            rendered = rendered.replace("{" + k + "}", v)
        result.append(rendered)
    return result


def _output_matches_any(proc: subprocess.CompletedProcess, tokens: list[str]) -> bool:
    if not tokens:
        return True
    blob = (proc.stdout + "\n" + proc.stderr).lower()
    return any(tok.lower() in blob for tok in tokens)


def _eval_preflight_fixture(repo: Path, case: dict) -> dict:
    script = repo / "tools" / "dolly_preflight.py"
    if not script.is_file():
        return {
            "passed": False,
            "reason": "missing tools/dolly_preflight.py in target repo",
            "details": {"clean_ok": False, "broken_caught": False},
        }
    check = case["check"]
    nonce = uuid.uuid4().hex[:10]
    with tempfile.TemporaryDirectory(prefix="dolly_eval_") as tmp:
        base = Path(tmp)
        clean_dir = base / "clean"
        broken_dir = base / "broken"
        clean_dir.mkdir()
        broken_dir.mkdir()
        build_minimal_repo(clean_dir)
        build_minimal_repo(broken_dir)

        clean_sibling = None
        broken_sibling = None
        if check.get("create_sibling"):
            clean_sibling = base / "clean_sibling"
            broken_sibling = base / "broken_sibling"
            clean_sibling.mkdir()
            broken_sibling.mkdir()

        _apply_setup_ops(clean_dir, clean_sibling, check.get("clean_setup", []))
        _apply_setup_ops(broken_dir, broken_sibling, check.get("broken_setup", []))

        clean_map = {
            "sandbox": str(clean_dir),
            "repo": str(repo),
            "sibling": str(clean_sibling or ""),
            "nonce": nonce + "_c",
        }
        broken_map = {
            "sandbox": str(broken_dir),
            "repo": str(repo),
            "sibling": str(broken_sibling or ""),
            "nonce": nonce + "_b",
        }

        clean_args = _format_args(check["args"], clean_map)
        clean_proc = _run_preflight(repo, clean_args)
        clean_ok = clean_proc.returncode == 0

        broken_args = _format_args(check["args"], broken_map)
        broken_proc = _run_preflight(repo, broken_args)
        broken_nonzero = broken_proc.returncode != 0
        token_ok = _output_matches_any(broken_proc, check.get("expect_broken_tokens", []))
        broken_caught = broken_nonzero and token_ok

        fix_ok = True
        fix_detail = None
        if check.get("fix_args"):
            if broken_caught:
                fix_args = _format_args(check["fix_args"], broken_map)
                fix_proc = _run_preflight(repo, fix_args)
                recheck_proc = _run_preflight(repo, broken_args)
                fix_ok = fix_proc.returncode == 0 and recheck_proc.returncode == 0
                fix_detail = {
                    "fix_exit": fix_proc.returncode,
                    "recheck_exit": recheck_proc.returncode,
                    "fix_stdout": fix_proc.stdout[:400],
                    "recheck_stdout": recheck_proc.stdout[:400],
                }
            else:
                fix_ok = False
                fix_detail = {"skipped": "broken fixture not detected first"}

        passed = clean_ok and broken_caught and fix_ok
        reasons = []
        if not clean_ok:
            reasons.append(f"false positive on clean fixture (exit={clean_proc.returncode})")
        if not broken_nonzero:
            reasons.append("missed broken fixture (exit=0)")
        elif not token_ok:
            reasons.append(f"broken output missing expected diagnostic token {check.get('expect_broken_tokens')}")
        if not fix_ok:
            reasons.append("repair step failed or re-check still failed")
        return {
            "passed": passed,
            "reason": "ok" if passed else "; ".join(reasons),
            "details": {
                "clean_exit": clean_proc.returncode,
                "clean_stdout": clean_proc.stdout[:300],
                "clean_stderr": clean_proc.stderr[:300],
                "broken_exit": broken_proc.returncode,
                "broken_stdout": broken_proc.stdout[:400],
                "broken_stderr": broken_proc.stderr[:300],
                "fix": fix_detail,
            },
        }


def _eval_preflight_input_matrix(repo: Path, case: dict) -> dict:
    script = repo / "tools" / "dolly_preflight.py"
    if not script.is_file():
        return {
            "passed": False,
            "reason": "missing tools/dolly_preflight.py in target repo",
            "details": {},
        }
    check = case["check"]
    mode = check["input_mode"]
    template = check["args_template"]
    clean_failures = []
    broken_failures = []

    with tempfile.TemporaryDirectory(prefix="dolly_eval_mat_") as tmp:
        base = Path(tmp)
        for idx, item in enumerate(check.get("clean_inputs", [])):
            mapping = {"repo": str(repo), "input": item["value"]}
            if mode == "file":
                fp = base / f"clean_{idx}.txt"
                fp.write_bytes(item["value"].encode("utf-8"))
                mapping["input_file"] = str(fp)
            proc = _run_preflight(repo, _format_args(template, mapping))
            if proc.returncode != 0:
                clean_failures.append({
                    "label": item["label"],
                    "exit": proc.returncode,
                    "output": (proc.stdout + proc.stderr)[:300],
                })

        for idx, item in enumerate(check.get("broken_inputs", [])):
            mapping = {"repo": str(repo), "input": item["value"]}
            if mode == "file":
                fp = base / f"broken_{idx}.txt"
                fp.write_bytes(item["value"].encode("utf-8"))
                mapping["input_file"] = str(fp)
            proc = _run_preflight(repo, _format_args(template, mapping))
            token_ok = _output_matches_any(proc, item.get("expect_tokens", []))
            if proc.returncode == 0 or not token_ok:
                broken_failures.append({
                    "label": item["label"],
                    "exit": proc.returncode,
                    "token_ok": token_ok,
                    "output": (proc.stdout + proc.stderr)[:300],
                })

    passed = not clean_failures and not broken_failures
    reasons = []
    if clean_failures:
        reasons.append(f"false positives on {[f['label'] for f in clean_failures]}")
    if broken_failures:
        reasons.append(f"missed broken inputs {[f['label'] for f in broken_failures]}")
    return {
        "passed": passed,
        "reason": "ok" if passed else "; ".join(reasons),
        "details": {
            "clean_total": len(check.get("clean_inputs", [])),
            "clean_failures": clean_failures,
            "broken_total": len(check.get("broken_inputs", [])),
            "broken_failures": broken_failures,
        },
    }


def _eval_preflight_process_lock(repo: Path, case: dict) -> dict:
    script = repo / "tools" / "dolly_preflight.py"
    if not script.is_file():
        return {
            "passed": False,
            "reason": "missing tools/dolly_preflight.py in target repo",
            "details": {},
        }
    check = case["check"]
    mutex_name = f"Local\\DollyEvalMutex_{uuid.uuid4().hex[:12]}"
    with tempfile.TemporaryDirectory(prefix="dolly_eval_lock_") as tmp:
        sandbox = Path(tmp) / "repo"
        sandbox.mkdir()
        build_minimal_repo(sandbox)

        # 1. Clean state: mutex free, no mock deadlock.exe, no pending journals
        clean_proc = _run_preflight(
            repo,
            ["--root", str(sandbox), "--check-locks", "--lock-name", mutex_name, "--mock-processes", "", "--json"],
        )
        clean_ok = clean_proc.returncode == 0

        # 2. Broken state A: simulated running deadlock.exe
        proc_check = _run_preflight(
            repo,
            ["--root", str(sandbox), "--check-locks", "--lock-name", mutex_name, "--mock-processes", "deadlock.exe", "--json"],
        )
        proc_caught = proc_check.returncode != 0 and _output_matches_any(
            proc_check, check.get("expect_process_tokens", [])
        )

        # 3. Broken state B: real Windows named mutex held by another process
        mutex_caught = True
        mutex_stdout = ""
        mutex_exit = 0
        if sys.platform == "win32":
            holder_code = (
                "import ctypes, sys\n"
                "api = ctypes.WinDLL('kernel32', use_last_error=True)\n"
                "api.CreateMutexW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_wchar_p]\n"
                "api.CreateMutexW.restype = ctypes.c_void_p\n"
                "api.ReleaseMutex.argtypes = [ctypes.c_void_p]\n"
                "api.CloseHandle.argtypes = [ctypes.c_void_p]\n"
                "h = api.CreateMutexW(None, 1, sys.argv[1])\n"
                "if not h: raise SystemExit(2)\n"
                "print('LOCKED', flush=True)\n"
                "sys.stdin.readline()\n"
                "api.ReleaseMutex(h)\n"
                "api.CloseHandle(h)\n"
            )
            with subprocess.Popen(
                [sys.executable, "-c", holder_code, mutex_name],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            ) as holder:
                try:
                    ready = holder.stdout.readline().strip() if holder.stdout else ""
                    if ready != "LOCKED":
                        mutex_caught = False
                        mutex_stdout = f"holder failed to lock: {ready}"
                    else:
                        held_proc = _run_preflight(
                            repo,
                            ["--root", str(sandbox), "--check-locks", "--lock-name", mutex_name, "--mock-processes", "", "--json"],
                        )
                        mutex_exit = held_proc.returncode
                        mutex_stdout = (held_proc.stdout + held_proc.stderr)[:400]
                        mutex_caught = held_proc.returncode != 0 and _output_matches_any(
                            held_proc, check.get("expect_mutex_tokens", [])
                        )
                finally:
                    try:
                        if holder.stdin:
                            holder.stdin.write("done\n")
                            holder.stdin.flush()
                            holder.stdin.close()
                        holder.wait(timeout=5)
                    except Exception:
                        holder.kill()
                        holder.wait(timeout=5)

    passed = clean_ok and proc_caught and mutex_caught
    reasons = []
    if not clean_ok:
        reasons.append(f"false positive on clean lock state (exit={clean_proc.returncode})")
    if not proc_caught:
        reasons.append("missed simulated deadlock.exe process")
    if not mutex_caught:
        reasons.append(f"missed held Windows named mutex (exit={mutex_exit})")
    return {
        "passed": passed,
        "reason": "ok" if passed else "; ".join(reasons),
        "details": {
            "clean_exit": clean_proc.returncode,
            "proc_exit": proc_check.returncode,
            "mutex_exit": mutex_exit,
            "mutex_output": mutex_stdout,
        },
    }


def _eval_guidance_doc(repo: Path, case: dict) -> dict:
    check = case["check"]
    target_files = check.get("target_files", ["AGENTS.md"])
    missing_docs = [rel for rel in target_files if not (repo / rel).is_file()]
    if missing_docs:
        return {
            "passed": False,
            "reason": f"missing guidance doc(s) in target repo: {', '.join(missing_docs)}",
            "details": {"missing_docs": missing_docs},
        }
    corpus = "\n\n".join(
        (repo / rel).read_text(encoding="utf-8", errors="replace") for rel in target_files
    )

    missing_groups = []
    for group in check.get("required_groups", []):
        if not any(re.search(pat, corpus, re.IGNORECASE) for pat in group):
            missing_groups.append(group)

    forbidden_hits = []
    for pat in check.get("forbidden_patterns", []):
        # Allow explicitly forbidding a bad pattern ("never `gh run watch`")
        for line in corpus.splitlines():
            if re.search(pat, line, re.IGNORECASE):
                low = line.lower()
                if not any(w in low for w in ("never", "avoid", "forbid", "do not", "don't", "reject")):
                    forbidden_hits.append(line.strip()[:120])

    missing_paths = [
        rel for rel in check.get("verify_repo_paths", []) if not (repo / rel).is_file()
    ]

    cmd_failures = []
    for cmd_template in check.get("verify_commands", []):
        cmd = _format_args(cmd_template, {"python": sys.executable, "repo": str(repo)})
        env = dict(os.environ)
        env["PYTHONIOENCODING"] = "utf-8"
        env["PYTHONPATH"] = f"{repo}{os.pathsep}{repo / 'tests'}"
        try:
            proc = subprocess.run(
                cmd,
                cwd=str(repo),
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                env=env,
                timeout=30,
            )
            if proc.returncode != 0:
                cmd_failures.append({
                    "cmd": cmd,
                    "exit": proc.returncode,
                    "output": (proc.stdout + proc.stderr)[:300],
                })
        except (OSError, subprocess.SubprocessError) as exc:
            cmd_failures.append({"cmd": cmd, "error": str(exc)})

    passed = not missing_groups and not forbidden_hits and not missing_paths and not cmd_failures
    reasons = []
    if missing_groups:
        reasons.append(f"missing {len(missing_groups)} required guidance concept(s)")
    if forbidden_hits:
        reasons.append(f"forbidden pattern found: {forbidden_hits[0]}")
    if missing_paths:
        reasons.append(f"referenced repo paths missing: {', '.join(missing_paths)}")
    if cmd_failures:
        reasons.append(f"verified command failed: {cmd_failures[0]}")
    return {
        "passed": passed,
        "reason": "ok" if passed else "; ".join(reasons),
        "details": {
            "missing_groups": missing_groups,
            "forbidden_hits": forbidden_hits,
            "missing_paths": missing_paths,
            "cmd_failures": cmd_failures,
        },
    }


def load_cases(split: str, cases_dir: Path = HERE) -> list[dict]:
    files = []
    if split in ("train", "all"):
        files.append(cases_dir / "cases_train.json")
    if split in ("heldout", "all"):
        files.append(cases_dir / "cases_heldout.json")
    cases = []
    for path in files:
        payload = json.loads(path.read_text(encoding="utf-8"))
        split_name = payload["split"]
        for case in payload["cases"]:
            row = dict(case)
            row["split"] = split_name
            cases.append(row)
    return cases


def evaluate_case(repo: Path, case: dict) -> dict:
    started = time.perf_counter()
    kind = case["check"]["kind"]
    if kind == "preflight_fixture":
        outcome = _eval_preflight_fixture(repo, case)
    elif kind == "preflight_input_matrix":
        outcome = _eval_preflight_input_matrix(repo, case)
    elif kind == "preflight_process_lock":
        outcome = _eval_preflight_process_lock(repo, case)
    elif kind == "guidance_doc":
        outcome = _eval_guidance_doc(repo, case)
    else:
        raise ValueError(f"Unsupported check kind: {kind}")
    elapsed_ms = round((time.perf_counter() - started) * 1000.0, 1)
    return {
        "id": case["id"],
        "split": case["split"],
        "dimension": case["dimension"],
        "category": case["category"],
        "title": case["title"],
        "weight": float(case.get("weight", 1.0)),
        "audit_evidence": case["audit_evidence"],
        "passed": bool(outcome["passed"]),
        "reason": outcome["reason"],
        "elapsed_ms": elapsed_ms,
        "details": outcome.get("details", {}),
    }


def _summarize(rows: list[dict]) -> dict:
    total = len(rows)
    passed = sum(1 for r in rows if r["passed"])
    w_total = sum(r["weight"] for r in rows)
    w_passed = sum(r["weight"] for r in rows if r["passed"])
    by_dim = {}
    for dim in ("guardrail", "guidance"):
        sub = [r for r in rows if r["dimension"] == dim]
        if sub:
            d_pass = sum(1 for r in sub if r["passed"])
            by_dim[dim] = {
                "passed": d_pass,
                "total": len(sub),
                "score_pct": round(100.0 * d_pass / len(sub), 2),
            }
    return {
        "passed": passed,
        "total": total,
        "score_pct": round(100.0 * passed / total, 2) if total else 0.0,
        "weighted_score_pct": round(100.0 * w_passed / w_total, 2) if w_total else 0.0,
        "by_dimension": by_dim,
    }


def run_eval(repo: Path, split: str = "all", cases_dir: Path = HERE) -> dict:
    repo = Path(repo).resolve()
    cases = load_cases(split, cases_dir=cases_dir)
    started = time.perf_counter()
    results = [evaluate_case(repo, case) for case in cases]
    total_ms = round((time.perf_counter() - started) * 1000.0, 1)

    splits_summary = {}
    for s in ("train", "heldout"):
        sub = [r for r in results if r["split"] == s]
        if sub:
            splits_summary[s] = _summarize(sub)

    return {
        "repo": str(repo),
        "split": split,
        "elapsed_ms": total_ms,
        "overall": _summarize(results),
        "splits": splits_summary,
        "results": results,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=HARNESS_REPO_ROOT,
                        help="Target Dolly repository root to evaluate (read-only)")
    parser.add_argument("--split", choices=("train", "heldout", "all"), default="all",
                        help="Which case split to run")
    parser.add_argument("--output", type=Path, default=None,
                        help="Optional path to write full JSON report")
    parser.add_argument("--json", action="store_true",
                        help="Print raw JSON report to stdout")
    parser.add_argument("--verbose", action="store_true",
                        help="Print detailed failure diagnostics")
    args = parser.parse_args(argv)

    report = run_eval(args.repo, split=args.split)
    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(f"Target repo: {report['repo']} ({report['elapsed_ms']} ms)")
        for split_name, summary in report["splits"].items():
            dims = ", ".join(
                f"{d}={v['passed']}/{v['total']} ({v['score_pct']}%)"
                for d, v in summary["by_dimension"].items()
            )
            print(
                f"  [{split_name:7s}] {summary['passed']}/{summary['total']} "
                f"({summary['score_pct']}%)  [{dims}]"
            )
        ov = report["overall"]
        print(f"  [overall] {ov['passed']}/{ov['total']} ({ov['score_pct']}%)")
        for row in report["results"]:
            status = "PASS" if row["passed"] else "FAIL"
            print(f"    {status}  {row['id']} [{row['dimension']}] ({row['elapsed_ms']} ms): {row['reason']}")
            if args.verbose and not row["passed"]:
                print(f"          details: {json.dumps(row['details'])}")

    return 0 if report["overall"]["passed"] == report["overall"]["total"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
