"""Unit tests for the agent failure eval harness and tools/dolly_preflight.py."""
from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import dolly_preflight as preflight
from agent_eval import run_eval


class CaseSchemaAndDisjointness(unittest.TestCase):
    def setUp(self):
        self.train = run_eval.load_cases("train")
        self.heldout = run_eval.load_cases("heldout")

    def test_minimum_split_sizes_and_dimensions(self):
        self.assertGreaterEqual(len(self.train), 10)
        self.assertGreaterEqual(len(self.heldout), 6)
        for split_name, cases in (("train", self.train), ("heldout", self.heldout)):
            dims = {c["dimension"] for c in cases}
            self.assertEqual(dims, {"guardrail", "guidance"}, f"{split_name} must cover both dimensions")

    def test_train_and_heldout_are_strictly_disjoint(self):
        train_ids = {c["id"] for c in self.train}
        heldout_ids = {c["id"] for c in self.heldout}
        self.assertEqual(len(train_ids), len(self.train), "duplicate train IDs")
        self.assertEqual(len(heldout_ids), len(self.heldout), "duplicate heldout IDs")
        self.assertFalse(train_ids & heldout_ids, "train and heldout share case IDs")

        train_titles = {c["title"].strip().lower() for c in self.train}
        heldout_titles = {c["title"].strip().lower() for c in self.heldout}
        self.assertFalse(train_titles & heldout_titles, "train and heldout share titles")

    def test_every_case_matches_schema_and_cites_audit_evidence(self):
        valid_kinds = {
            "preflight_fixture",
            "preflight_input_matrix",
            "preflight_process_lock",
            "guidance_doc",
        }
        for case in self.train + self.heldout:
            with self.subTest(case_id=case["id"]):
                for key in ("id", "title", "dimension", "category", "audit_evidence", "description", "check"):
                    self.assertIn(key, case)
                self.assertIn(case["dimension"], ("guardrail", "guidance"))
                ev = case["audit_evidence"]
                self.assertIn(ev.get("source"), ("fleet_audit.json", "wait_time_breakdown.json"))
                self.assertTrue(ev.get("pattern"))
                self.assertIsInstance(ev.get("count"), int)
                self.assertGreater(ev["count"], 0)
                self.assertIn(case["check"].get("kind"), valid_kinds)


class PreflightCleanAndBrokenFixtures(unittest.TestCase):
    def _make_sandbox(self) -> Path:
        tmp = tempfile.TemporaryDirectory(prefix="dolly_unit_")
        self.addCleanup(tmp.cleanup)
        sandbox = Path(tmp.name)
        run_eval.build_minimal_repo(sandbox)
        return sandbox

    def test_clean_minimal_sandbox_has_zero_false_positives(self):
        sandbox = self._make_sandbox()
        self.assertTrue(preflight.check_source_files(sandbox)["ok"])
        self.assertTrue(preflight.check_coverage(sandbox)["ok"])
        self.assertTrue(preflight.check_crlf(sandbox)["ok"])
        self.assertTrue(preflight.check_gameinfo(sandbox)["ok"])
        self.assertTrue(preflight.check_stale_bins(sandbox)["ok"])
        self.assertTrue(
            preflight.check_locks(sandbox, lock_name="Local\\DollyUnitCleanMutex", mock_processes="")["ok"]
        )
        self.assertTrue(preflight.check_release_version(sandbox, latest_tag="v0.9.21-beta")["ok"])

    def test_gameinfo_cfg_manifest_and_unlocker_mutations_are_caught(self):
        sandbox = self._make_sandbox()
        # Mutate gameinfo.gi
        (sandbox / "assets/editing/gameinfo.gi").write_bytes(b"corrupted")
        res = preflight.check_gameinfo(sandbox)
        self.assertFalse(res["ok"])
        self.assertTrue(any("gameinfo.gi" in f for f in res["findings"]))

        # Fresh sandbox: mutate only cfg file and unlocker server.dll
        sandbox2 = self._make_sandbox()
        (sandbox2 / "assets/editing/cfg/autoexec.cfg").write_bytes(b"tampered\n")
        (sandbox2 / "third_party/cvar_unlocker/bin/win64/server.dll").write_bytes(b"bad")
        res2 = preflight.check_gameinfo(sandbox2)
        self.assertFalse(res2["ok"])
        self.assertTrue(any("autoexec.cfg" in f for f in res2["findings"]))
        self.assertTrue(any("server.dll" in f for f in res2["findings"]))

    def test_crlf_catches_bare_and_mixed_lf_and_repairs_cleanly(self):
        sandbox = self._make_sandbox()
        hpp = sandbox / "native/include/sample.hpp"
        hpp.write_bytes(b"#pragma once\r\nint a();\nint b();\r\n")
        res = preflight.check_crlf(sandbox)
        self.assertFalse(res["ok"])
        self.assertTrue(any("sample.hpp" in f and "mixed" in f for f in res["findings"]))
        fix = preflight.fix_crlf(sandbox)
        self.assertTrue(fix["ok"])
        self.assertTrue(preflight.check_crlf(sandbox)["ok"])

    def test_formal_coverage_detects_drift_and_fix_reconciles(self):
        sandbox = self._make_sandbox()
        (sandbox / "dolly/sample_mod.py").write_text("def value() -> int:\n    return 2\n", encoding="utf-8")
        self.assertFalse(preflight.check_coverage(sandbox)["ok"])
        self.assertTrue(preflight.fix_coverage(sandbox)["ok"])
        self.assertTrue(preflight.check_coverage(sandbox)["ok"])

    def test_source_files_catches_missing_unsorted_and_duplicate_entries(self):
        sandbox = self._make_sandbox()
        sf = sandbox / "SOURCE_FILES.txt"
        original = sf.read_text(encoding="utf-8")
        sf.write_text(original + "README.md\n", encoding="utf-8")
        res = preflight.check_source_files(sandbox)
        self.assertFalse(res["ok"])
        self.assertTrue(any("Duplicate" in f for f in res["findings"]))
        self.assertTrue(any("sort order" in f for f in res["findings"]))

    def test_commit_msg_rules_and_git_comments(self):
        clean = (
            "tools: add preflight validator\n\n"
            "Verify source accounting and line endings cleanly.\n\n"
            "Signed-off-by: Cravvnn <Cravvnn@gmail.com>\n"
            "# ------------------------ >8 ------------------------\n"
            "# diff --git a/x b/x\n"
        )
        self.assertTrue(preflight.check_commit_msg(clean)["ok"])
        for bad in (
            "Tools: uppercase subject\n\nSigned-off-by: Cravvnn <Cravvnn@gmail.com>\n",
            "tools: bad \u2014 dash\n\nSigned-off-by: Cravvnn <Cravvnn@gmail.com>\n",
            "tools: bad \u2013 dash\n\nSigned-off-by: Cravvnn <Cravvnn@gmail.com>\n",
            "tools: bad -- dash\n\nSigned-off-by: Cravvnn <Cravvnn@gmail.com>\n",
            "tools: ai footer\n\nCo-Authored-By: Claude <a@b.com>\nSigned-off-by: Cravvnn <Cravvnn@gmail.com>\n",
            "missing topic colon\n\nSigned-off-by: Cravvnn <Cravvnn@gmail.com>\n",
            "tools: missing signoff trailer\n",
        ):
            self.assertFalse(preflight.check_commit_msg(bad)["ok"], f"expected reject for {bad!r}")

    def test_ps51_quote_aware_clean_and_broken(self):
        self.assertTrue(preflight.check_ps51("py -3.12 -c \"print('a && b || c')\"")["ok"])
        self.assertTrue(preflight.check_ps51("Get-Content SOURCE_FILES.txt | Select-Object -First 5")["ok"])
        for bad in (
            "cd foo && py -3.12 bar.py",
            "py -3.12 bar.py || echo fail",
            "rm -rf build/",
            "head -n 5 SOURCE_FILES.txt",
            "tail -n 5 SOURCE_FILES.txt",
            "export FOO=1",
            "git status 2>/dev/null",
        ):
            self.assertFalse(preflight.check_ps51(bad)["ok"], f"expected PS5.1 reject for {bad!r}")

    def test_stale_orphan_and_misplaced_binaries(self):
        sandbox = self._make_sandbox()
        (sandbox / "native/bin/win64").mkdir(parents=True, exist_ok=True)
        (sandbox / "native/bin/win64/DollyReplayTracks.exe").write_bytes(b"orphan")
        (sandbox / "native/replay_tracks").mkdir(parents=True, exist_ok=True)
        (sandbox / "native/replay_tracks/DollyReplayTracks.exe").write_bytes(b"wrong-path")
        res = preflight.check_stale_bins(sandbox)
        self.assertFalse(res["ok"])
        self.assertTrue(any("Orphan" in f for f in res["findings"]))
        self.assertTrue(any("Misplaced" in f for f in res["findings"]))

    def test_pending_journal_and_tla_sibling_discovery(self):
        sandbox = self._make_sandbox()
        journal = sandbox / "logs/sess1/session.json"
        journal.parent.mkdir(parents=True, exist_ok=True)
        journal.write_text(json.dumps({"owner": "Deadlock Dolly", "config_state": "patched"}), encoding="utf-8")
        lock_res = preflight.check_locks(sandbox, lock_name="Local\\DollyUnitJournalMutex", mock_processes="")
        self.assertFalse(lock_res["ok"])
        self.assertTrue(any("session.json" in f for f in lock_res["findings"]))

        # Sibling tla-ts discovery
        with tempfile.TemporaryDirectory(prefix="dolly_sib_") as sib_tmp:
            sib = Path(sib_tmp)
            pkg = sib / "tools/tla/node_modules/tla-ts/package.json"
            pkg.parent.mkdir(parents=True, exist_ok=True)
            pkg.write_text('{"name":"tla-ts"}\n', encoding="utf-8")
            self.assertFalse(preflight.locate_tla_ts(sandbox, no_sibling_search=True)["ok"])
            found = preflight.locate_tla_ts(sandbox, sibling_root=sib)
            self.assertTrue(found["ok"])
            self.assertEqual(found["source"], "sibling")


class HarnessEndToEnd(unittest.TestCase):
    def test_empty_repo_reproduces_baseline_failures(self):
        with tempfile.TemporaryDirectory(prefix="dolly_empty_") as tmp:
            report = run_eval.run_eval(Path(tmp), split="all")
            self.assertEqual(report["overall"]["passed"], 0)
            self.assertGreater(report["overall"]["total"], 0)

    def test_current_repo_passes_train_and_heldout(self):
        report = run_eval.run_eval(ROOT, split="all")
        failures = [r for r in report["results"] if not r["passed"]]
        self.assertEqual(failures, [], f"Unexpected eval failures: {failures}")


if __name__ == "__main__":
    unittest.main()
