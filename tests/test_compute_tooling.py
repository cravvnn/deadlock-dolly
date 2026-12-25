"""Unit tests for compute-optimized dev tooling: check_tla, run_tests, dev_build, build_native."""
from __future__ import annotations

import contextlib
import ctypes
from ctypes import wintypes
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import build_native
import check_tla
import dev_build
import run_tests


class CheckTlaComputeTests(unittest.TestCase):
    """Verify parallel defaults, LPT sharding, --filter, and --changed mapping in check_tla."""

    def test_default_tla_jobs_scales_safely_and_honors_env_and_cli(self):
        self.assertEqual(check_tla.default_tla_jobs(1), 1)
        self.assertEqual(check_tla.default_tla_jobs(2), 1)
        self.assertEqual(check_tla.default_tla_jobs(4), 2)
        self.assertEqual(check_tla.default_tla_jobs(8), 4)
        self.assertEqual(check_tla.default_tla_jobs(24), 6)
        self.assertEqual(check_tla.default_tla_jobs(64), 6)

        # Precedence: CLI > DOLLY_TLA_JOBS > DOLLY_TEST_JOBS > default_tla_jobs().
        self.assertEqual(check_tla.resolve_tla_jobs(3, {"DOLLY_TLA_JOBS": "5"}), 3)
        self.assertEqual(check_tla.resolve_tla_jobs(None, {"DOLLY_TLA_JOBS": "5", "DOLLY_TEST_JOBS": "2"}), 5)
        self.assertEqual(check_tla.resolve_tla_jobs(None, {"DOLLY_TEST_JOBS": "2"}), 2)
        self.assertEqual(check_tla.resolve_tla_jobs(None, {}), check_tla.default_tla_jobs())

        with self.assertRaises(ValueError):
            check_tla.resolve_tla_jobs(0, {})
        with self.assertRaises(ValueError):
            check_tla.resolve_tla_jobs(None, {"DOLLY_TLA_JOBS": "33"})

    def test_filter_targets_matches_specs_and_configs_and_rejects_empty(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for rel in (
                "dolly/Alpha.tla",
                "dolly/Alpha.cfg",
                "dolly/Alpha-fast.cfg",
                "native/src/Beta.tla",
                "native/src/Beta.cfg",
            ):
                p = root / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text("---- MODULE M ----\n====\n", encoding="utf-8")

            # Spec substring collapses all configs of Alpha into Alpha.tla so mutants run once.
            alpha = check_tla.filter_targets(root, "alpha")
            self.assertEqual([p.relative_to(root).as_posix() for p in alpha], ["dolly/Alpha.tla"])

            # Config-only substring selects just the matching variant config.
            fast = check_tla.filter_targets(root, "fast")
            self.assertEqual([p.relative_to(root).as_posix() for p in fast], ["dolly/Alpha-fast.cfg"])

            # Unmatched filter fails closed instead of silently checking zero specs.
            with self.assertRaisesRegex(ValueError, "No TLA\\+ models matched"):
                check_tla.filter_targets(root, "does-not-exist")

    def test_affected_targets_maps_formal_coverage_owners_and_helper_apis(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for rel, body in (
                ("dolly/owner.py", "x = 1\n"),
                ("dolly/other.py", "y = 2\n"),
                ("dolly/SharedApi.tla", "---- MODULE SharedApi ----\n====\n"),
                ("dolly/OwnerSpec.tla", "---- MODULE OwnerSpec ----\nINSTANCE SharedApi\n====\n"),
                ("dolly/OwnerSpec.cfg", "INIT Init\n"),
                ("dolly/OwnerSpec.mutants.json", "[]\n"),
            ):
                p = root / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(body, encoding="utf-8")

            cov = {
                "models": {
                    "dolly/OwnerSpec.tla": {
                        "path": "dolly/owner.py",
                        "configs": ["dolly/OwnerSpec.cfg"],
                        "instances": ["SharedApi"],
                    }
                }
            }
            cov_path = root / "docs" / "internal" / "FORMAL_COVERAGE.json"
            cov_path.parent.mkdir(parents=True, exist_ok=True)
            cov_path.write_text(json.dumps(cov), encoding="utf-8")

            # Owner source edit maps to its TLA+ spec.
            self.assertEqual(
                [p.relative_to(root).as_posix() for p in check_tla.affected_targets(root, ["dolly/owner.py"])],
                ["dolly/OwnerSpec.tla"],
            )
            # Mutant JSON edit maps to its TLA+ spec.
            self.assertEqual(
                [p.relative_to(root).as_posix() for p in check_tla.affected_targets(root, ["dolly/OwnerSpec.mutants.json"])],
                ["dolly/OwnerSpec.tla"],
            )
            # Helper API edit fans out to specs referencing it.
            self.assertEqual(
                [p.relative_to(root).as_posix() for p in check_tla.affected_targets(root, ["dolly/SharedApi.tla"])],
                ["dolly/OwnerSpec.tla"],
            )
            # Unmodeled file produces an empty target list.
            self.assertEqual(check_tla.affected_targets(root, ["dolly/other.py"]), [])

        # Real repo FORMAL_COVERAGE.json maps dolly/file_ops.py to AtomicMode.tla.
        real_targets = [p.relative_to(ROOT).as_posix() for p in check_tla.affected_targets(ROOT, ["dolly/file_ops.py"])]
        self.assertIn("dolly/AtomicMode.tla", real_targets)

    def test_pack_shards_balances_heavy_specs_across_workers(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            specs = []
            for name, size, mutants in (("HeavyA", 5000, 10), ("HeavyB", 4500, 8), ("LightC", 200, 1), ("LightD", 150, 0)):
                spec = root / f"{name}.tla"
                spec.write_text("x" * size, encoding="utf-8")
                if mutants:
                    (root / f"{name}.mutants.json").write_text(
                        json.dumps([{"name": f"m{i}"} for i in range(mutants)]), encoding="utf-8"
                    )
                specs.append(spec)

            shards = check_tla._pack_shards(specs, 2)
            self.assertEqual(len(shards), 2)
            names_per_shard = [{Path(p).stem for p in shard} for shard in shards]
            # The two heaviest specs must be placed on separate shards.
            self.assertTrue(
                ("HeavyA" in names_per_shard[0] and "HeavyB" in names_per_shard[1])
                or ("HeavyB" in names_per_shard[0] and "HeavyA" in names_per_shard[1])
            )

    def test_plan_shards_respects_thread_budget_with_collab_room_hotspot(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            specs = [root / name for name in ("CollabRoom.tla", "DollyRoot.tla", "SmallA.tla", "SmallB.tla")]
            for p in specs:
                p.write_text("---- MODULE M ----\n====\n", encoding="utf-8")

            plan = check_tla._plan_shards(specs, worker_jobs=6)
            total_threads = sum(w for w, _ in plan)
            self.assertLessEqual(total_threads, 6)
            # CollabRoom gets its own dedicated multi-worker shard.
            collab_shard = next(entry for entry in plan if any(Path(a).name == "CollabRoom.tla" for a in entry[1]))
            self.assertEqual(len(collab_shard[1]), 1)
            self.assertGreaterEqual(collab_shard[0], 2)
            # Every spec appears exactly once across all shards.
            all_planned = [Path(a).name for _, args in plan for a in args]
            self.assertEqual(sorted(all_planned), sorted(p.name for p in specs))


class RunTestsComputeTests(unittest.TestCase):
    """Verify safe parallelism, env injection, LPT scheduling, --changed AST selection, and execution."""

    def test_default_test_jobs_and_env_setup(self):
        self.assertEqual(run_tests.default_test_jobs(1), 1)
        self.assertEqual(run_tests.default_test_jobs(2), 2)
        self.assertEqual(run_tests.default_test_jobs(4), 2)
        self.assertEqual(run_tests.default_test_jobs(8), 3)
        self.assertEqual(run_tests.default_test_jobs(24), 8)
        self.assertEqual(run_tests.default_test_jobs(64), 8)

        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            env = run_tests.build_test_env(root, {"PYTHONPATH": f"{root / 'tests'}{os.pathsep}custom_dir"})
            parts = env["PYTHONPATH"].split(os.pathsep)
            self.assertEqual(parts[0], str(root))
            self.assertEqual(parts[1], str(root / "tests"))
            self.assertEqual(parts[2], "custom_dir")
            self.assertEqual(len(parts), 3)
            self.assertEqual(env["PYTHONIOENCODING"], "utf-8")

    def test_lpt_scheduling_and_bin_packing(self):
        bins = run_tests.pack_lpt_bins([("tiny", 10), ("huge", 1000), ("big", 900), ("mid", 200)], 2)
        self.assertEqual(len(bins), 2)
        self.assertIn("huge", bins[0])
        self.assertIn("big", bins[1])
        self.assertEqual(sum(len(b) for b in bins), 4)

    def test_expand_shardable_targets_checks_fixture_safety(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            tests_dir = root / "tests"
            tests_dir.mkdir()
            (tests_dir / "test_stage_ui.py").write_text(
                "import unittest\n"
                "class C1(unittest.TestCase):\n"
                "    def test_a(self): pass\n"
                "    def test_b(self): pass\n",
                encoding="utf-8",
            )
            (tests_dir / "test_export_page_layout.py").write_text(
                "import unittest\n"
                "class C2(unittest.TestCase):\n"
                "    @classmethod\n"
                "    def setUpClass(cls): pass\n"
                "    def test_a(self): pass\n"
                "    def test_b(self): pass\n",
                encoding="utf-8",
            )

            # jobs=1 keeps modules unexpanded.
            self.assertEqual(
                run_tests.expand_shardable_targets(root, ["tests.test_stage_ui"], jobs=1),
                ["tests.test_stage_ui"],
            )
            # Fixture-free shardable module expands to method targets when jobs > 1.
            self.assertEqual(
                run_tests.expand_shardable_targets(root, ["tests.test_stage_ui"], jobs=4),
                ["tests.test_stage_ui.C1.test_a", "tests.test_stage_ui.C1.test_b"],
            )
            # Module with setUpClass is NOT sharded.
            self.assertEqual(
                run_tests.expand_shardable_targets(root, ["tests.test_export_page_layout"], jobs=4),
                ["tests.test_export_page_layout"],
            )
            # Multi-GB RAM modules stay unsharded so they never multiply peak memory.
            self.assertEqual(
                run_tests.expand_shardable_targets(root, ["tests.test_blender_export"], jobs=4),
                ["tests.test_blender_export"],
            )

    def test_select_changed_tests_uses_ast_imports_and_contracts(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "dolly").mkdir()
            (root / "tests").mkdir()
            (root / "dolly" / "alpha.py").write_text("VAL = 1\n", encoding="utf-8")
            (root / "tests" / "shared_helper.py").write_text("H = 1\n", encoding="utf-8")
            (root / "tests" / "test_alpha.py").write_text(
                "from dolly import alpha\nimport unittest\n", encoding="utf-8"
            )
            (root / "tests" / "test_other.py").write_text(
                "import shared_helper\nimport unittest\n", encoding="utf-8"
            )
            (root / "tests" / "test_camera_session_contracts.py").write_text(
                "import unittest\n", encoding="utf-8"
            )

            selected = run_tests.select_changed_tests(root, ["dolly/alpha.py"])
            self.assertEqual(set(selected), {"tests.test_alpha", "tests.test_camera_session_contracts"})

            helper_selected = run_tests.select_changed_tests(root, ["tests/shared_helper.py"])
            self.assertEqual(helper_selected, ["tests.test_other"])

            direct_selected = run_tests.select_changed_tests(root, ["tests/test_other.py"])
            self.assertEqual(direct_selected, ["tests.test_other"])

    def test_worker_pool_runs_pass_fail_unicode_and_k_filter(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "tests").mkdir()
            (root / "tests" / "helper_mod.py").write_text("VALUE = 42\n", encoding="utf-8")
            (root / "tests" / "test_one.py").write_text(
                "import unittest\n"
                "import helper_mod\n"
                "class One(unittest.TestCase):\n"
                "    def test_ok_unicode(self):\n"
                "        print('check -> \u2713')\n"
                "        self.assertEqual(helper_mod.VALUE, 42)\n"
                "    def test_boom(self):\n"
                "        self.assertEqual(1, 2)\n",
                encoding="utf-8",
            )
            (root / "tests" / "test_two.py").write_text(
                "import unittest\n"
                "class Two(unittest.TestCase):\n"
                "    def test_ok_two(self):\n"
                "        self.assertTrue(True)\n",
                encoding="utf-8",
            )

            # Filtered to passing tests: succeeds even without PYTHONPATH/PYTHONIOENCODING in env.
            out_ok = io.StringIO()
            with patch.dict(os.environ, {}, clear=False), contextlib.redirect_stdout(out_ok):
                os.environ.pop("PYTHONPATH", None)
                os.environ.pop("PYTHONIOENCODING", None)
                rc_ok = run_tests.main(["--root", str(root), "--jobs", "2", "-k", "test_ok"])
            self.assertEqual(rc_ok, 0, out_ok.getvalue())
            self.assertIn("Ran 2 tests across 2 module(s)", out_ok.getvalue())
            self.assertIn("[OK]", out_ok.getvalue())

            # Full run including test_boom fails with exit code 1 and reports failure.
            out_fail, err_fail = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out_fail), contextlib.redirect_stderr(err_fail):
                rc_fail = run_tests.main(["--root", str(root), "--jobs", "2"])
            self.assertEqual(rc_fail, 1)
            self.assertIn("FAIL: tests.test_one", err_fail.getvalue())
            self.assertIn("[FAILED]", out_fail.getvalue())


class DevBuildComputeTests(unittest.TestCase):
    """Verify lock detection, CRLF checks, target filtering, MF serialization, and coverage sync."""

    def test_parse_targets_and_default_jobs(self):
        self.assertEqual(
            dev_build.parse_targets(["DollyNative, depth_tests", "path_tests,DollyNative"]),
            ["DollyNative", "depth_tests", "path_tests"],
        )
        self.assertEqual(dev_build.parse_targets(None), [])
        self.assertEqual(dev_build.default_build_jobs(24), 8)
        self.assertEqual(dev_build.default_build_jobs(64), 8)
        self.assertEqual(dev_build.default_build_jobs(1), 1)
        self.assertEqual(dev_build.default_ctest_jobs(24), 6)
        self.assertEqual(dev_build.default_ctest_jobs(1), 1)
        self.assertEqual(build_native.default_build_jobs(24), 8)
        self.assertEqual(build_native.default_build_jobs(1), 1)

    @unittest.skipUnless(sys.platform == "win32", "Win32 file-sharing lock test")
    def test_lock_detection_catches_real_windows_file_lock(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            dll = root / dev_build.DLL_RELATIVE
            dll.parent.mkdir(parents=True, exist_ok=True)
            dll.write_bytes(b"fake-dll")

            # Unlocked binary passes immediately.
            self.assertFalse(dev_build.is_file_locked(dll))
            status_free = dev_build.check_binary_locks(root, ["DollyNative"])
            self.assertTrue(status_free.ok)

            # Hold a read-only handle without FILE_SHARE_WRITE (as LoadLibrary does).
            kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel32.CreateFileW.argtypes = [
                wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
            ]
            kernel32.CreateFileW.restype = wintypes.HANDLE
            kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
            kernel32.CloseHandle.restype = wintypes.BOOL
            handle = kernel32.CreateFileW(str(dll), 0x80000000, 0x1, None, 3, 0x80, None)
            self.assertNotEqual(handle, ctypes.c_void_p(-1).value)
            try:
                self.assertTrue(dev_build.is_file_locked(dll))
                status_locked = dev_build.check_binary_locks(root, ["DollyNative"])
                self.assertFalse(status_locked.ok)
                self.assertEqual(status_locked.locked_files, (dev_build.DLL_RELATIVE.as_posix(),))
            finally:
                kernel32.CloseHandle(handle)

            # Released handle unlocks immediately.
            self.assertFalse(dev_build.is_file_locked(dll))

    def test_crlf_detection_and_normalization(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            src = root / "native" / "src"
            src.mkdir(parents=True)
            good = src / "good.cpp"
            mixed = src / "mixed.cpp"
            lf_only = src / "lf_only.hpp"
            good.write_bytes(b"int a = 1;\r\nint b = 2;\r\n")
            mixed.write_bytes(b"int a = 1;\r\nint b = 2;\nint c = 3;\r\n")
            lf_only.write_bytes(b"#pragma once\nint x;\n")

            findings = dev_build.check_crlf_files(root, all_files=True, fix=False)
            by_path = {f.path: f for f in findings}
            self.assertNotIn("native/src/good.cpp", by_path)
            self.assertEqual(by_path["native/src/mixed.cpp"].bare_lf_count, 1)
            self.assertEqual(by_path["native/src/mixed.cpp"].first_bad_line, 2)
            self.assertEqual(by_path["native/src/lf_only.hpp"].bare_lf_count, 2)
            self.assertEqual(by_path["native/src/lf_only.hpp"].first_bad_line, 1)

            # Normalization fixes offending files in place without altering valid CRLF files.
            dev_build.check_crlf_files(root, all_files=True, fix=True)
            self.assertEqual(dev_build.check_crlf_files(root, all_files=True, fix=False), [])
            self.assertEqual(mixed.read_bytes(), b"int a = 1;\r\nint b = 2;\r\nint c = 3;\r\n")
            self.assertEqual(lf_only.read_bytes(), b"#pragma once\r\nint x;\r\n")

    def test_mf_test_serialization_partitions_and_runs_two_phases(self):
        sample_tests = [
            {"name": "native_depth_tests", "command": ["build/depth_tests.exe"]},
            {"name": "native_path_tests", "command": ["build/path_tests.exe"]},
            {"name": "native_video_encoder_smoke", "command": ["build/video_smoke.exe"]},
            {"name": "native_camera_only_smoke", "command": ["build/video_smoke.exe", "--camera-only"]},
            {"name": "native_camera_pairing_smoke", "command": ["build/video_smoke.exe", "--camera-pairing"]},
            {"name": "native_video_stalled_encoder_smoke", "command": ["build/video_stalled_encoder_smoke.exe"]},
            {"name": "native_video_late_fault_smoke", "command": ["build/video_late_fault_smoke.exe"]},
        ]
        parallel_names, serial_names = dev_build.partition_ctests(sample_tests)
        self.assertEqual(parallel_names, ["native_depth_tests", "native_path_tests"])
        self.assertEqual(
            serial_names,
            [
                "native_video_encoder_smoke",
                "native_camera_only_smoke",
                "native_camera_pairing_smoke",
                "native_video_stalled_encoder_smoke",
                "native_video_late_fault_smoke",
            ],
        )

        calls: list[list[str]] = []

        def fake_run(cmd, **kwargs):
            calls.append(list(cmd))
            if "--show-only=json-v1" in cmd:
                return subprocess.CompletedProcess(cmd, 0, json.dumps({"tests": sample_tests}), "")
            return subprocess.CompletedProcess(cmd, 0, "", "")

        with patch.object(dev_build.subprocess, "run", side_effect=fake_run):
            rc = dev_build.run_ctests(
                Path("build/native-ninja"),
                ctest=Path("ctest"),
                config="Release",
                test_regex="native_",
                test_jobs=4,
                env={},
            )
        self.assertEqual(rc, 0)
        self.assertEqual(len(calls), 3)
        # Phase 1: parallel-safe tests run with --parallel 2 (capped to test count).
        self.assertEqual(calls[1][calls[1].index("--parallel") + 1], "2")
        self.assertIn("native_depth_tests", calls[1][-1])
        self.assertNotIn("video", calls[1][-1])
        # Phase 2: Media Foundation video smoke tests run strictly with --parallel 1.
        self.assertEqual(calls[2][calls[2].index("--parallel") + 1], "1")
        self.assertIn("native_video_encoder_smoke", calls[2][-1])

    def test_reconcile_coverage_updates_sha_models_and_census(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "dolly").mkdir()
            (root / "tests").mkdir()
            (root / "docs" / "internal").mkdir(parents=True)
            (root / "dolly" / "a.py").write_text("a = 1\n", encoding="utf-8")
            (root / "dolly" / "new_mod.py").write_text("b = 2\n", encoding="utf-8")
            (root / "tests" / "test_a.py").write_text("import unittest\n", encoding="utf-8")
            (root / "SOURCE_FILES.txt").write_text(
                "dolly/a.py\ndolly/new_mod.py\ntests/test_a.py\n", encoding="utf-8"
            )

            cov_data = {
                "files": [
                    {
                        "path": "dolly/a.py",
                        "family": "L01",
                        "disposition": "unit_tested",
                        "reason": "kept",
                        "sha256": "stale-sha",
                        "bounded_models": [],
                    },
                    {
                        "path": "dolly/deleted.py",
                        "family": "L01",
                        "disposition": "unit_tested",
                        "reason": "old",
                        "sha256": "dead",
                        "bounded_models": [],
                    },
                ],
                "models": {
                    "dolly/A.tla": {
                        "path": "dolly/a.py",
                        "configs": ["dolly/A.cfg"],
                        "owner_utf8_lf_sha256": "stale-sha",
                    }
                },
                "export_census": [
                    {"path": "dolly/a.py", "kind": "code"},
                ],
            }
            cov_path = root / "docs" / "internal" / "FORMAL_COVERAGE.json"
            cov_path.write_text(json.dumps(cov_data, indent=2) + "\n", encoding="utf-8")

            # Check-only detects drift without modifying the file.
            check_report = dev_build.reconcile_coverage(root, check_only=True)
            self.assertFalse(check_report.wrote_changes)
            self.assertEqual(check_report.updated_shas, 1)
            self.assertEqual(check_report.added_files, ("dolly/new_mod.py",))
            self.assertEqual(check_report.removed_files, ("dolly/deleted.py",))
            self.assertEqual(check_report.updated_models, 1)

            # Reconcile writes synced SHAs, files, models, and export_census.
            write_report = dev_build.reconcile_coverage(root, check_only=False)
            self.assertTrue(write_report.wrote_changes)
            updated = json.loads(cov_path.read_text(encoding="utf-8"))
            expected_a_sha = hashlib.sha256(b"a = 1\n").hexdigest()
            by_path = {row["path"]: row for row in updated["files"]}
            self.assertEqual(set(by_path), {"dolly/a.py", "dolly/new_mod.py"})
            self.assertEqual(by_path["dolly/a.py"]["sha256"], expected_a_sha)
            self.assertEqual(updated["models"]["dolly/A.tla"]["owner_utf8_lf_sha256"], expected_a_sha)
            self.assertEqual(
                [row["path"] for row in updated["export_census"]],
                ["dolly/a.py", "dolly/new_mod.py", "tests/test_a.py"],
            )

            # Second pass is clean with zero changes.
            clean_report = dev_build.reconcile_coverage(root, check_only=True)
            self.assertEqual(clean_report.updated_shas, 0)
            self.assertEqual(clean_report.added_files, ())
            self.assertEqual(clean_report.removed_files, ())
            self.assertEqual(clean_report.updated_models, 0)

    def test_configure_and_build_skips_reconfigure_and_filters_targets(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            build_dir = root / "build" / "native-ninja"
            toolchain = dev_build.Toolchain(
                vs_dir=Path("C:/VS"),
                vcvars64=Path("C:/VS/vcvars64.bat"),
                ninja=Path("C:/VS/ninja.exe"),
                cmake=Path("cmake"),
                ctest=Path("ctest"),
                compiler_launcher=None,
            )
            calls: list[list[str]] = []

            def fake_run(cmd, **kwargs):
                calls.append(list(cmd))
                if "-G" in cmd:
                    build_dir.mkdir(parents=True, exist_ok=True)
                    (build_dir / "build.ninja").write_text("# ninja\n", encoding="utf-8")
                    (build_dir / "CMakeCache.txt").write_text("CMAKE_GENERATOR:INTERNAL=Ninja\n", encoding="utf-8")
                return subprocess.CompletedProcess(cmd, 0)

            with patch.object(dev_build.subprocess, "run", side_effect=fake_run):
                # First invocation configures Ninja and builds only depth_tests.
                dev_build.configure_and_build(
                    root,
                    build_dir=build_dir,
                    toolchain=toolchain,
                    env={},
                    config="Release",
                    targets=["depth_tests"],
                    jobs=6,
                )
                self.assertEqual(len(calls), 2)
                self.assertIn("-G", calls[0])
                self.assertIn("Ninja", calls[0])
                self.assertEqual(calls[1][-4:], ["--parallel", "6", "--target", "depth_tests"])

                # Second invocation skips redundant CMake configure.
                calls.clear()
                dev_build.configure_and_build(
                    root,
                    build_dir=build_dir,
                    toolchain=toolchain,
                    env={},
                    config="Release",
                    targets=["depth_tests", "path_tests"],
                    jobs=6,
                )
                self.assertEqual(len(calls), 1)
                self.assertEqual(calls[0][-5:], ["--parallel", "6", "--target", "depth_tests", "path_tests"])

    def test_load_msvc_env_uses_raw_cmd_string_and_reuses_cache(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            vcvars = root / "Program Files" / "vcvars64.bat"
            vcvars.parent.mkdir(parents=True)
            vcvars.write_text("@echo off\r\n", encoding="utf-8")
            ninja = root / "ninja" / "ninja.exe"
            ninja.parent.mkdir(parents=True)
            ninja.write_bytes(b"")
            cache_path = root / "build" / ".msvc-env.json"
            toolchain = dev_build.Toolchain(
                vs_dir=root, vcvars64=vcvars, ninja=ninja,
                cmake=Path("cmake"), ctest=Path("ctest"), compiler_launcher=None,
            )
            calls = []

            def fake_run(cmd, **kwargs):
                calls.append(cmd)
                return subprocess.CompletedProcess(cmd, 0, "PATH=C:\\Windows\\System32\nINCLUDE=C:\\VS\\include\n", "")

            with patch.object(dev_build.shutil, "which", return_value=None), \
                    patch.object(dev_build.subprocess, "run", side_effect=fake_run):
                env1 = dev_build.load_msvc_env(toolchain, cache_path=cache_path)
                self.assertEqual(len(calls), 1)
                # Must pass a raw string so cmd.exe quotes around Program Files are preserved.
                self.assertIsInstance(calls[0], str)
                self.assertIn(f'"{vcvars}"', calls[0])
                self.assertIn(str(ninja.parent), env1["PATH"])
                self.assertEqual(env1["INCLUDE"], "C:\\VS\\include")

                # Second call hits cache without invoking cmd.exe again.
                env2 = dev_build.load_msvc_env(toolchain, cache_path=cache_path)
                self.assertEqual(len(calls), 1)
                self.assertEqual(env2["INCLUDE"], "C:\\VS\\include")


if __name__ == "__main__":
    unittest.main()
