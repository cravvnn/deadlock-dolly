"""Tests for L1-06 Render Take History & 1-Click Recall Settings."""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from dolly import demo_workspace as dw
from dolly import render_history as rh

KEY = "0123456789abcdef01234567"


def make_take(index: int = 1, **overrides) -> rh.RenderTakeEntry:
    """Build a valid RenderTakeEntry for tests with optional overrides."""
    base = {
        "codec": "h264_nvenc",
        "passes": ("color", "depth"),
        "fps": 60,
        "shutter_samples": 8,
        "shutter_angle": 180,
        "resolution": "1920x1080",
        "output_path": rf"C:\Renders\take_{index:02d}.mp4",
        "timestamp_utc": f"2026-12-12T10:{index // 60:02d}:{index % 60:02d}Z",
        "shot_name": f"midboss_{index:02d}",
        "preset_summary": f"h264_nvenc · 60 FPS · 1920x1080 · take {index:02d}",
    }
    base.update(overrides)
    return rh.RenderTakeEntry(**base)


class RenderHistoryModelTests(unittest.TestCase):
    def test_fifo_cap_20_prunes_oldest_entries(self):
        """Adding more than 20 takes keeps only the newest 20 in FIFO order."""
        history: tuple[rh.RenderTakeEntry, ...] = ()
        for idx in range(1, 26):
            history = rh.add_entry(history, make_take(idx))

        self.assertEqual(len(history), rh.MAX_ENTRIES)
        self.assertEqual(history[0].shot_name, "midboss_06")
        self.assertEqual(history[-1].shot_name, "midboss_25")
        self.assertEqual([e.shot_name for e in history], [f"midboss_{i:02d}" for i in range(6, 26)])

    def test_sanitize_entry_normalizes_and_fills_defaults(self):
        """sanitize_entry normalizes passes/resolution and populates timestamp and summary."""
        cleaned = rh.sanitize_entry({
            "codec": "  hevc_nvenc\t",
            "passes": ["Color", "depth", "COLOR", "World"],
            "fps": 120,
            "shutter_samples": 16,
            "shutter_angle": 360,
            "resolution": " 2560×1440 ",
            "output_path": r"  C:\Renders\clip.mp4  ",
            "shot_name": "final\x07shot",
        })

        self.assertEqual(cleaned.codec, "hevc_nvenc")
        self.assertEqual(cleaned.passes, ("color", "depth", "world"))
        self.assertEqual(cleaned.resolution, "2560x1440")
        self.assertEqual(cleaned.output_path, r"C:\Renders\clip.mp4")
        self.assertEqual(cleaned.shot_name, "finalshot")
        self.assertRegex(cleaned.timestamp_utc, r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$")
        self.assertIn("hevc_nvenc", cleaned.preset_summary)
        self.assertIn("120 FPS", cleaned.preset_summary)
        self.assertIn("16x 360deg", cleaned.preset_summary)

    def test_malformed_entries_are_rejected(self):
        """Strict parsing rejects missing/unknown keys, bad types, and out-of-range fields."""
        good = make_take().to_dict()
        mutations = [
            lambda d: d.pop("codec"),
            lambda d: d.update(extra_key=True),
            lambda d: d.update(codec=""),
            lambda d: d.update(codec="bad codec with spaces"),
            lambda d: d.update(passes="color"),
            lambda d: d.update(passes=["color", "color"]),
            lambda d: d.update(passes=["INVALID UPPER"]),
            lambda d: d.update(passes=[f"p{i}" for i in range(17)]),
            lambda d: d.update(fps=True),
            lambda d: d.update(fps=0),
            lambda d: d.update(fps=1001),
            lambda d: d.update(shutter_samples=3),
            lambda d: d.update(shutter_samples=False),
            lambda d: d.update(shutter_angle=45),
            lambda d: d.update(shutter_angle=True),
            lambda d: d.update(resolution="1920*1080"),
            lambda d: d.update(resolution="8x8"),
            lambda d: d.update(output_path="   "),
            lambda d: d.update(output_path="C:\\bad\x00path.mp4"),
            lambda d: d.update(timestamp_utc="2026-13-99T99:99:99Z"),
            lambda d: d.update(timestamp_utc="not-a-timestamp"),
            lambda d: d.update(shot_name="bad\nname"),
            lambda d: d.update(preset_summary="x" * (rh.MAX_PRESET_SUMMARY_LEN + 1)),
        ]
        for index, mutate in enumerate(mutations):
            with self.subTest(index=index):
                payload = json.loads(json.dumps(good))
                mutate(payload)
                with self.assertRaises(ValueError):
                    rh.RenderTakeEntry.from_dict(payload)

    def test_parse_history_rejects_over_cap_and_non_list(self):
        """parse_history rejects non-list input and arrays longer than 20."""
        with self.assertRaises(ValueError):
            rh.parse_history({})
        too_many = [make_take(i).to_dict() for i in range(1, 22)]
        with self.assertRaises(ValueError):
            rh.parse_history(too_many)

    def test_recall_settings_extracts_export_payload_without_output_path(self):
        """1-click recall extracts export controls and omits output_path/timestamp_utc."""
        take = make_take(
            codec="lossless",
            passes=("color", "depth", "depth_exr", "world", "effects", "audio", "camera_track"),
            fps=300,
            shutter_samples=16,
            shutter_angle=90,
            resolution="3840x2160",
            shot_name="ult_combo",
            preset_summary="Lossless 4K VFX",
        )

        recalled = rh.recall_settings(take)

        self.assertEqual(recalled["codec"], "lossless")
        self.assertEqual(recalled["passes"], ["color", "depth", "depth_exr", "world", "effects", "audio", "camera_track"])
        self.assertEqual(recalled["fps"], 300)
        self.assertEqual(recalled["shutter_samples"], 16)
        self.assertEqual(recalled["shutter_angle"], 90)
        self.assertEqual(recalled["resolution"], "3840x2160")
        self.assertTrue(recalled["depth"])
        self.assertTrue(recalled["depth_exr"])
        self.assertEqual(recalled["layers"], ["world", "effects"])
        self.assertTrue(recalled["bundle_audio"])
        self.assertTrue(recalled["camera_track"])
        self.assertEqual(recalled["shot_name"], "ult_combo")
        self.assertEqual(recalled["preset_summary"], "Lossless 4K VFX")
        self.assertNotIn("output_path", recalled)
        self.assertNotIn("timestamp_utc", recalled)
        self.assertEqual(take.recall_settings(), recalled)


class DemoWorkspaceRenderHistoryTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        root = Path(self._tmp.name)
        self.wsdir = root / "workspaces"
        self.replays = root / "replays"
        self.replays.mkdir()
        patcher = patch.object(dw, "workspace_dir", lambda: self.wsdir)
        patcher.start()
        self.addCleanup(patcher.stop)
        dw._INDEX_CACHE.clear()
        dw._KEY_CACHE.clear()
        dw._UNREAD.clear()

    def _demo(self, name: str = "match.dem") -> Path:
        path = self.replays / name
        path.write_bytes(b"PBDEMS2" + bytes(range(256)) * 200)
        return path

    def test_workspace_round_trip_and_fifo_cap_20(self):
        """DemoWorkspace persists render_history atomically and enforces cap-20 FIFO."""
        demo = self._demo()
        loaded = dw.load(demo)
        ws = loaded.workspace
        self.assertTrue(ws.is_empty())

        # Record 23 takes; workspace should become non-empty and retain newest 20.
        for idx in range(1, 24):
            ws = dw.with_render_take(ws, make_take(idx))
        self.assertFalse(ws.is_empty())
        self.assertEqual(len(ws.render_history), 20)
        self.assertEqual(ws.render_history[0].shot_name, "midboss_04")
        self.assertEqual(ws.render_history[-1].shot_name, "midboss_23")

        # Persist to disk and reload from JSON.
        dw.save(loaded.key, ws)
        reloaded = dw.load(demo)
        self.assertEqual(reloaded.state, "ok")
        self.assertEqual(reloaded.workspace.render_history, ws.render_history)

        # Clearing history returns workspace to empty and removes the file on save.
        cleared = dw.without_render_history(reloaded.workspace)
        self.assertTrue(cleared.is_empty())
        dw.save(loaded.key, cleared)
        self.assertFalse(dw.workspace_path(loaded.key).exists())

    def test_backward_compatible_when_render_history_omitted(self):
        """Legacy v1 workspace JSON without render_history loads with an empty tuple."""
        ws = dw.DemoWorkspace(
            key=KEY,
            name="legacy.dem",
            size=1024,
            updated="2026-12-09T18:04:11Z",
            notes="kept",
        )
        legacy_dict = ws.to_dict()
        legacy_dict.pop("render_history")

        parsed = dw.DemoWorkspace.from_dict(legacy_dict, key=KEY)
        self.assertEqual(parsed.notes, "kept")
        self.assertEqual(parsed.render_history, ())

    def test_malformed_render_history_in_workspace_json_rejected(self):
        """Workspace JSON containing malformed render_history raises ValueError."""
        ws = dw.DemoWorkspace(
            key=KEY,
            name="bad.dem",
            size=1024,
            updated="2026-12-09T18:04:11Z",
            notes="kept",
        )
        bad_dict = ws.to_dict()
        bad_dict["render_history"] = [{"codec": "auto"}]  # missing required fields
        with self.assertRaises(ValueError):
            dw.DemoWorkspace.from_dict(bad_dict, key=KEY)


if __name__ == "__main__":
    unittest.main()
