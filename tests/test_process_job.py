"""Windows Job Object helper tests (E-02)."""
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

from dolly.process_job import (
    HELPER_POOL,
    HelperPool,
    PARSER_MEMORY_LIMIT_BYTES,
    ProcessJob,
    helper_env,
    is_memory_limit_exit,
    run_in_job,
)


class ProcessJobTests(unittest.TestCase):
    def test_helper_env_sets_go_and_dotnet_limits_without_overwriting(self):
        go_env = helper_env("go", {"PATH": "x"})
        assert go_env is not None
        self.assertEqual(go_env["GOMEMLIMIT"], "1700MiB")
        self.assertEqual(go_env["GOGC"], "75")
        preserved = helper_env("go", {"GOMEMLIMIT": "512MiB", "GOGC": "50"})
        assert preserved is not None
        self.assertEqual(preserved["GOMEMLIMIT"], "512MiB")
        self.assertEqual(preserved["GOGC"], "50")

        dotnet_env = helper_env("dotnet", {"PATH": "x"})
        assert dotnet_env is not None
        self.assertEqual(dotnet_env["DOTNET_GCHeapHardLimit"], "0x60000000")
        self.assertIsNone(helper_env(None))

    def test_is_memory_limit_exit_classification(self):
        self.assertFalse(is_memory_limit_exit(0, PARSER_MEMORY_LIMIT_BYTES, PARSER_MEMORY_LIMIT_BYTES))
        self.assertFalse(is_memory_limit_exit(None, PARSER_MEMORY_LIMIT_BYTES, PARSER_MEMORY_LIMIT_BYTES))
        self.assertTrue(is_memory_limit_exit(0xC0000017))
        self.assertTrue(is_memory_limit_exit(-1073741801))
        self.assertTrue(is_memory_limit_exit(0xC00000FD))
        self.assertTrue(is_memory_limit_exit(0x8007000E))
        self.assertTrue(is_memory_limit_exit(1, int(PARSER_MEMORY_LIMIT_BYTES * 0.96), PARSER_MEMORY_LIMIT_BYTES))
        self.assertFalse(is_memory_limit_exit(1, int(PARSER_MEMORY_LIMIT_BYTES * 0.5), PARSER_MEMORY_LIMIT_BYTES))

    def test_helper_pool_limits_concurrency_and_honors_cancel(self):
        pool = HelperPool(max_concurrent=1)
        entered = threading.Event()
        release = threading.Event()
        second_acquired = threading.Event()

        def holder():
            with pool.acquire():
                entered.set()
                release.wait(5.0)

        t1 = threading.Thread(target=holder, daemon=True)
        t1.start()
        self.assertTrue(entered.wait(5.0))
        self.assertEqual(pool.active, 1)

        cancel = threading.Event()
        cancel.set()
        with self.assertRaises(InterruptedError):
            with pool.acquire(cancel_event=cancel):
                second_acquired.set()
        self.assertFalse(second_acquired.is_set())

        release.set()
        t1.join(5.0)
        self.assertEqual(pool.active, 0)

    def test_run_in_job_captures_output_and_exit_code(self):
        result = run_in_job(
            [sys.executable, "-c", "import os, sys; print(os.environ.get('GOMEMLIMIT', '')); sys.stderr.write('err\\n')"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=15.0,
            memory_limit_bytes=PARSER_MEMORY_LIMIT_BYTES,
            helper_kind="go",
            pool=HELPER_POOL,
        )
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.strip(), "1700MiB")
        self.assertEqual(result.stderr.strip(), "err")
        if os.name == "nt":
            self.assertFalse(getattr(result, "memory_limit_exceeded", True))

    @unittest.skipUnless(os.name == "nt", "Windows Job Object test")
    def test_run_in_job_timeout_kills_grandchild_process_tree(self):
        with tempfile.TemporaryDirectory(prefix="dolly-job-tree-") as tmp:
            pid_file = Path(tmp) / "grandchild.pid"
            script = (
                "import subprocess, sys, time\n"
                "gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'], "
                "creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))\n"
                "with open(sys.argv[1], 'w', encoding='utf-8') as f:\n"
                "    f.write(str(gc.pid))\n"
                "    f.flush()\n"
                "time.sleep(60)\n"
            )
            with self.assertRaises(subprocess.TimeoutExpired):
                run_in_job(
                    [sys.executable, "-c", script, str(pid_file)],
                    capture_output=True,
                    text=True,
                    timeout=3.5,
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                )
            self.assertTrue(pid_file.is_file(), "Grandchild PID was not written before timeout")
            gc_pid = int(pid_file.read_text().strip())
            # Give Windows a brief moment to finish terminating the job tree.
            import ctypes
            kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
            SYNCHRONIZE = 0x00100000
            for _ in range(20):
                handle = kernel32.OpenProcess(SYNCHRONIZE, False, gc_pid)
                if not handle:
                    break
                wait = kernel32.WaitForSingleObject(handle, 50)
                kernel32.CloseHandle(handle)
                if wait == 0:
                    break
                time.sleep(0.05)
            else:
                self.fail(f"Grandchild process {gc_pid} survived Job Object termination")

    def test_process_job_context_manager(self):
        proc = subprocess.Popen(
            [sys.executable, "-c", "import time; time.sleep(30)"],
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        try:
            with ProcessJob(proc) as job:
                if os.name == "nt":
                    self.assertIsNotNone(job.handle)
            # Closing the kill-on-close job on Windows terminates the child.
            if os.name == "nt":
                self.assertIsNotNone(proc.wait(timeout=5))
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
