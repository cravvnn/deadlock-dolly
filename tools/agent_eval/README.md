# Deadlock Dolly Agent Failure Eval Harness

This harness turns recurring agent failures mined from historical transcripts
(`fleet_audit.json` and `wait_time_breakdown.json`) into a fast, reproducible,
zero-dependency regression suite with a **train / held-out split**.

Every check evaluates a target Dolly repository root (`--repo <path>`) read-only
across two independent dimensions:

1. **Guardrail (`preflight_fixture`, `preflight_input_matrix`, `preflight_process_lock`)**:
   Runs `tools/dolly_preflight.py` against isolated sandboxed fixtures and
   enforces BOTH detection of real failure mutations AND zero false positives on
   clean fixtures.
2. **Guidance (`guidance_doc`)**:
   Verifies that repo-local `AGENTS.md` documents concrete commands and
   invariants, checks that referenced repo files exist, and runs safe read-only
   validation commands.

## Quick Run (Windows PowerShell 5.1)

```powershell
py -3.12 tools/agent_eval/run_eval.py --repo . --split all
```

To benchmark a baseline checkout (for example `C:\Users\Andrew\deadlock\repos\dolly`)
and save the full JSON trace:

```powershell
py -3.12 tools/agent_eval/run_eval.py --repo C:\Users\Andrew\deadlock\repos\dolly --split all --output eval_baseline.json
```

Run only one split:

```powershell
py -3.12 tools/agent_eval/run_eval.py --repo . --split train
py -3.12 tools/agent_eval/run_eval.py --repo . --split heldout
```

## Add or Edit a Case in Under 30 Seconds

1. Open `tools/agent_eval/cases_train.json` (or `cases_heldout.json` for a new
   generalization check).
2. Append one JSON object under `"cases"`. Example adding a new guardrail check:

```json
{
  "id": "train_g11_example_check",
  "title": "Catch example failure mode",
  "dimension": "guardrail",
  "category": "formal_coverage_or_tla_drift",
  "audit_evidence": {
    "source": "fleet_audit.json",
    "pattern": "example_pattern",
    "count": 42
  },
  "description": "One-line explanation of what went wrong in real sessions.",
  "weight": 1.0,
  "check": {
    "kind": "preflight_fixture",
    "base_fixture": "minimal_repo",
    "args": ["--root", "{sandbox}", "--check-gameinfo", "--json"],
    "clean_setup": [],
    "broken_setup": [
      { "op": "append_bytes", "path": "assets/editing/gameinfo.gi", "text": "\nbad\n" }
    ],
    "expect_broken_tokens": ["gameinfo", "mismatch"]
  }
}
```

3. Re-run the evaluator and unit tests:

```powershell
py -3.12 tools/agent_eval/run_eval.py --repo . --split all
$env:PYTHONPATH = "$PWD;$PWD\tests"; $env:PYTHONIOENCODING = 'utf-8'; py -3.12 -m unittest discover -s tests -p "test_agent_eval_harness.py" -v
```

## Supported Declarative Check Kinds

| `check.kind` | What it tests |
| --- | --- |
| `preflight_fixture` | Builds clean + broken temp Dolly repos, runs `dolly_preflight.py`, checks clean exit `0`, broken exit `!= 0`, optional `fix_args` repair + re-check. |
| `preflight_input_matrix` | Runs stateless validators (`--check-commit-msg`, `--check-ps51`) across `clean_inputs` (all exit `0`) and `broken_inputs` (all exit `!= 0`). |
| `preflight_process_lock` | Verifies `--check-locks` on clean state, simulated `deadlock.exe`, and a real Windows named mutex held by a helper subprocess. |
| `guidance_doc` | Verifies required operational rule groups in `AGENTS.md`, checks referenced files exist in `--repo`, and optionally executes safe verification commands. |
