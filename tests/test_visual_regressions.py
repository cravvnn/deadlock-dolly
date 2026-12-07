"""Unit tests for the Visual Regression & DPI Harness."""
from __future__ import annotations

from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = str(ROOT / "tools")
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import check_visual_regressions as vr


def _write_ppm(path: Path, width: int, height: int, fill: tuple[int, int, int],
               box: tuple[int, int, int, int, tuple[int, int, int]] | None = None) -> None:
    buf = bytearray([fill[0], fill[1], fill[2]] * (width * height))
    if box is not None:
        x0, y0, x1, y1, col = box
        for py in range(max(0, y0), min(height, y1)):
            for px in range(max(0, x0), min(width, x1)):
                off = (py * width + px) * 3
                buf[off:off + 3] = bytes(col)
    header = f"P6\n{width} {height}\n255\n".encode("ascii")
    path.write_bytes(header + bytes(buf))


class VisualRegressionHarnessTests(unittest.TestCase):
    def test_record_and_check_detects_pass_and_toolbar_regression(self):
        with tempfile.TemporaryDirectory() as tmp:
            cap = Path(tmp) / "caps"
            cap.mkdir()
            manifest = Path(tmp) / "baselines.json"
            screen = "studio_prop_selected_1080p.ppm"
            _write_ppm(cap / screen, 160, 120, (16, 18, 22),
                       box=(48, 87, 112, 91, (78, 120, 255)))

            vr.record_baselines(cap, manifest, screens=(screen,))
            ok = vr.check_baselines(cap, manifest)
            self.assertEqual(len(ok), 1)
            self.assertTrue(ok[0].passed)
            self.assertEqual(ok[0].mean_delta, 0.0)

            # Paint a bright regression strictly inside the studio_toolbar ROI.
            _write_ppm(cap / screen, 160, 120, (16, 18, 22),
                       box=(48, 87, 112, 91, (255, 40, 40)))
            bad = vr.check_baselines(cap, manifest)
            self.assertFalse(bad[0].passed)
            self.assertEqual(bad[0].worst_roi, "studio_toolbar")
            self.assertGreater(bad[0].worst_roi_delta, 40.0)

            report = Path(tmp) / "report.html"
            vr.write_html_report(bad, report)
            text = report.read_text(encoding="utf-8")
            self.assertIn("FAIL", text)
            self.assertIn("studio_toolbar", text)

    def test_geometry_mismatch_fails_immediately(self):
        with tempfile.TemporaryDirectory() as tmp:
            cap = Path(tmp) / "caps"
            cap.mkdir()
            manifest = Path(tmp) / "baselines.json"
            screen = "anim_dock_ui_warp.ppm"
            _write_ppm(cap / screen, 160, 120, (16, 18, 22))
            vr.record_baselines(cap, manifest, screens=(screen,))
            _write_ppm(cap / screen, 128, 96, (16, 18, 22))
            res = vr.check_baselines(cap, manifest)
            self.assertFalse(res[0].passed)
            self.assertIn("Expected 160x120", res[0].reason)


if __name__ == "__main__":
    unittest.main()
