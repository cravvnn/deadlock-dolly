"""Windows Job Object helper tests (E-02)."""
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

from dolly.process_job import ProcessJob, run_in_job


class ProcessJobTests(unittest.TestCase):
    def test_run_in_job_captures_output_and_exit_code(self):
        result = run_in_job(
            [sys.executable, "-c", "import sys; print('ok'); sys.stderr.write('err\\n')"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=15.0,
        )
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout.strip(), "ok")
        self.assertEqual(result.stderr.strip(), "err")

    @unittest.skipUnless(os.name == "nt", "Windows Job Object test")
    def test_run_in_job_timeout_kills_grandchild_process_tree(self):
        with tempfile.TemporaryDirectory(prefix="dolly-job-tree-") as tmp:
            pid_file = Path(tmp) / "grandchild.pid"
            script = (
                "import subprocess, sys, time\n"
                "gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'], "
                "creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))\n"
                "open(sys.argv[1], 'w').write(str(gc.pid))\n"
                "time.sleep(60)\n"
            )
            with self.assertRaises(subprocess.TimeoutExpired):
                run_in_job(
                    [sys.executable, "-c", script, str(pid_file)],
                    capture_output=True,
                    text=True,
                    timeout=1.0,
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
