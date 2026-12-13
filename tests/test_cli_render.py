"""Tests for L1-04 Headless dolly-render CLI (--no-ui / dolly-render)."""
from __future__ import annotations

import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from dolly import __main__ as dolly_main
from dolly import cli_render as cli
from dolly.path import Keyframe, Project

ROOT = Path(__file__).resolve().parents[1]


def parse_jsonl(text: str) -> list[dict]:
    """Parse every stdout line as a JSON object with an 'event' field."""
    lines = [line for line in text.splitlines() if line.strip()]
    events = [json.loads(line) for line in lines]
    for event in events:
        assert isinstance(event, dict), f"Expected JSON object, got {type(event)}"
        assert "event" in event, f"Missing 'event' key in {event}"
        assert "timestamp_utc" in event, f"Missing 'timestamp_utc' key in {event}"
    return events


def write_shot(path: Path, name: str = "Mid Boss") -> Path:
    """Save a minimal valid .dolly.json project to disk."""
    project = Project(
        name=name,
        keyframes=[
            Keyframe(time=0.0, x=0.0, y=0.0, z=100.0, pitch=0.0, yaw=0.0, roll=0.0),
            Keyframe(time=2.0, x=100.0, y=50.0, z=120.0, pitch=-5.0, yaw=45.0, roll=0.0),
        ],
    )
    project.save(path)
    return path


class CliRenderTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.shots = self.root / "shots"
        self.outputs = self.root / "renders"
        self.shots.mkdir()
        self.outputs.mkdir()

    def _write_queue(self, payload: dict, name: str = "queue.json") -> Path:
        path = self.root / name
        path.write_text(json.dumps(payload, indent=2), encoding="utf-8")
        return path

    def test_validate_only_and_dry_run_emit_valid_jsonl(self):
        """--validate-only and --dry-run emit structured JSONL without calling the runner."""
        shot_a = write_shot(self.shots / "a.dolly.json", "Take A")
        shot_b = write_shot(self.shots / "b.dolly.json", "Take B")
        queue_file = self._write_queue({
            "format": cli.QUEUE_FORMAT,
            "version": cli.QUEUE_VERSION,
            "defaults": {"codec": "h264_nvenc", "fps": 60, "resolution": "1920x1080"},
            "items": [
                {"id": "take-a", "shot": str(shot_a.relative_to(self.root)), "output": "renders/a.mp4"},
                {
                    "id": "take-b",
                    "shot": str(shot_b.relative_to(self.root)),
                    "output": "renders/b.mp4",
                    "enabled": False,
                },
            ],
        })

        called = []

        def spy_runner(item, emit):
            called.append(item.item_id)
            return None

        # --validate-only validates manifest and exits 0 without invoking runner.
        buf_val = io.StringIO()
        code_val = cli.run_cli(["--no-ui", "--queue", str(queue_file), "--validate-only"],
                               runner=spy_runner, stream=buf_val)
        self.assertEqual(code_val, cli.EXIT_OK)
        self.assertEqual(called, [])
        val_events = parse_jsonl(buf_val.getvalue())
        self.assertEqual([e["event"] for e in val_events], ["run_started", "validation_ok", "run_finished"])
        self.assertEqual(val_events[-1]["exit_code"], cli.EXIT_OK)

        # --dry-run emits item_started, item_completed(dry_run), and item_skipped.
        buf_dry = io.StringIO()
        code_dry = cli.run_cli(["dolly-render", "--queue", str(queue_file), "--dry-run"],
                               runner=spy_runner, stream=buf_dry)
        self.assertEqual(code_dry, cli.EXIT_OK)
        self.assertEqual(called, [])
        dry_events = parse_jsonl(buf_dry.getvalue())
        event_names = [e["event"] for e in dry_events]
        self.assertEqual(event_names, [
            "run_started", "validation_ok",
            "item_started", "item_completed",
            "item_skipped", "run_finished",
        ])
        self.assertEqual(dry_events[3]["status"], "dry_run")
        self.assertEqual(dry_events[4]["item_id"], "take-b")
        self.assertEqual(dry_events[-1]["completed"], 1)
        self.assertEqual(dry_events[-1]["skipped"], 1)
        self.assertEqual(dry_events[-1]["failed"], 0)

    def test_offline_default_runner_validates_without_launching_game(self):
        """Default runner validates every shot and output path safely offline."""
        shot = write_shot(self.shots / "clip.dolly.json", "Offline Clip")
        out_path = self.outputs / "clip.mp4"
        buf = io.StringIO()

        code = cli.run_cli(
            ["--no-ui", "--shot", str(shot), "--output", str(out_path), "--fps", "120", "--passes", "color,depth"],
            stream=buf,
        )
        self.assertEqual(code, cli.EXIT_OK)
        events = parse_jsonl(buf.getvalue())
        self.assertIn("item_progress", [e["event"] for e in events])
        completed = [e for e in events if e["event"] == "item_completed"]
        self.assertEqual(len(completed), 1)
        self.assertEqual(completed[0]["status"], "validated")
        self.assertFalse(out_path.exists())

    def test_pluggable_runner_success_failure_stop_on_error_and_interrupt(self):
        """Pluggable runner callback reports progress, runtime errors (4), and interrupt (130)."""
        shot1 = write_shot(self.shots / "s1.dolly.json", "S1")
        shot2 = write_shot(self.shots / "s2.dolly.json", "S2")
        queue_file = self._write_queue({
            "items": [
                {"id": "one", "shot": str(shot1), "output": str(self.outputs / "1.mp4")},
                {"id": "two", "shot": str(shot2), "output": str(self.outputs / "2.mp4")},
            ],
        })

        # Failure on item 1 with --stop-on-error stops before item 2 and returns exit code 4.
        seen: list[str] = []

        def failing_runner(item, emit):
            seen.append(item.item_id)
            emit({"event": "item_progress", "progress": 0.25})
            raise RuntimeError("encoder unavailable")

        buf_fail = io.StringIO()
        code_fail = cli.run_cli(["dolly-render", str(queue_file), "--stop-on-error"],
                                runner=failing_runner, stream=buf_fail)
        self.assertEqual(code_fail, cli.EXIT_RUNTIME_ERROR)
        self.assertEqual(seen, ["one"])
        fail_events = parse_jsonl(buf_fail.getvalue())
        self.assertIn("item_failed", [e["event"] for e in fail_events])
        self.assertEqual(fail_events[-1]["exit_code"], cli.EXIT_RUNTIME_ERROR)

        # KeyboardInterrupt returns EXIT_INTERRUPTED (130).
        def interrupted_runner(item, emit):
            raise KeyboardInterrupt()

        buf_int = io.StringIO()
        code_int = cli.run_cli(["dolly-render", str(queue_file)],
                               runner=interrupted_runner, stream=buf_int)
        self.assertEqual(code_int, cli.EXIT_INTERRUPTED)
        int_events = parse_jsonl(buf_int.getvalue())
        self.assertIn("interrupted", [e["event"] for e in int_events])
        self.assertEqual(int_events[-1]["exit_code"], cli.EXIT_INTERRUPTED)

    def test_usage_and_validation_exit_codes(self):
        """Missing/invalid CLI flags exit 2; missing/malformed queues and shots exit 3."""
        # Usage errors (exit code 2)
        for bad_argv in (
            ["--no-ui"],
            ["dolly-render", "--unknown-flag"],
            ["--no-ui", "--shot", "a.dolly.json", "--validate-only", "--dry-run"],
        ):
            with self.subTest(bad_argv=bad_argv):
                buf = io.StringIO()
                code = cli.run_cli(bad_argv, stream=buf)
                self.assertEqual(code, cli.EXIT_USAGE_ERROR)
                events = parse_jsonl(buf.getvalue())
                self.assertEqual(events[0]["event"], "cli_error")
                self.assertEqual(events[-1]["exit_code"], cli.EXIT_USAGE_ERROR)

        # Missing queue file (exit code 3)
        buf = io.StringIO()
        code = cli.run_cli(["--no-ui", "--queue", str(self.root / "missing_queue.json")], stream=buf)
        self.assertEqual(code, cli.EXIT_VALIDATION_ERROR)
        events = parse_jsonl(buf.getvalue())
        self.assertEqual(events[0]["code"], "queue_not_found")

        # Malformed queue JSON and invalid schema cases (exit code 3)
        bad_json = self.root / "broken.json"
        bad_json.write_text("{not valid json", encoding="utf-8")
        valid_shot = write_shot(self.shots / "ok.dolly.json")
        bad_shot = self.shots / "corrupt.dolly.json"
        bad_shot.write_text('{"format": "wrong"}', encoding="utf-8")

        bad_queues = [
            bad_json,
            self._write_queue({"items": []}, "empty_queue.json"),
            self._write_queue({"format": "other", "items": [{"shot": str(valid_shot), "output": "x.mp4"}]}, "bad_fmt.json"),
            self._write_queue({"items": [{"shot": str(bad_shot), "output": "x.mp4"}]}, "bad_shot_q.json"),
            self._write_queue({"items": [
                {"id": "dup", "shot": str(valid_shot), "output": "a.mp4"},
                {"id": "dup", "shot": str(valid_shot), "output": "b.mp4"},
            ]}, "dup_id_q.json"),
            self._write_queue({"items": [
                {"shot": str(valid_shot), "output": "a.mp4", "shutter_samples": 99},
            ]}, "bad_shutter_q.json"),
        ]
        for qpath in bad_queues:
            with self.subTest(queue=qpath.name):
                buf = io.StringIO()
                code = cli.run_cli(["dolly-render", "--queue", str(qpath), "--validate-only"], stream=buf)
                self.assertEqual(code, cli.EXIT_VALIDATION_ERROR)
                events = parse_jsonl(buf.getvalue())
                self.assertEqual(events[0]["event"], "validation_error")
                self.assertEqual(events[-1]["exit_code"], cli.EXIT_VALIDATION_ERROR)

    def test_main_entrypoint_routes_headless_and_preserves_gui_startup(self):
        """dolly.__main__.main dispatches --no-ui/dolly-render and keeps default GUI startup intact."""
        shot = write_shot(self.shots / "entry.dolly.json", "Entry Shot")
        buf = io.StringIO()

        # Headless dispatch via dolly.__main__.main never touches dolly.gui.
        with patch("sys.stdout", buf), patch("dolly.gui.main") as gui_mock:
            code = dolly_main.main(["dolly-render", "--shot", str(shot), "--dry-run"])
        self.assertEqual(code, cli.EXIT_OK)
        gui_mock.assert_not_called()
        events = parse_jsonl(buf.getvalue())
        self.assertEqual(events[-1]["exit_code"], cli.EXIT_OK)

        # Normal startup with empty args still invokes dolly.gui.main.
        with patch("dolly.branding.set_taskbar_identity"), patch("dolly.gui.main") as gui_mock:
            code = dolly_main.main([], initial_shot=str(shot))
        self.assertEqual(code, 0)
        gui_mock.assert_called_once_with(initial_shot=str(shot))

    def test_subprocess_module_invocation_outputs_parseable_jsonl(self):
        """Running `python -m dolly dolly-render --dry-run` works cleanly in a real subprocess."""
        shot = write_shot(self.shots / "sub.dolly.json", "Subprocess Shot")
        env = dict(os.environ)
        env["PYTHONPATH"] = str(ROOT)
        proc = subprocess.run(
            [sys.executable, "-m", "dolly", "dolly-render", "--shot", str(shot), "--dry-run"],
            cwd=str(ROOT),
            env=env,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(proc.returncode, cli.EXIT_OK, msg=proc.stderr)
        events = parse_jsonl(proc.stdout)
        self.assertEqual(events[0]["event"], "run_started")
        self.assertEqual(events[-1]["event"], "run_finished")
        self.assertTrue(events[-1]["ok"])


if __name__ == "__main__":
    unittest.main()
