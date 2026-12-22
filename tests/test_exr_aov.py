"""Unit tests for Pillar 1 EXR I/O, linear Players HDR EXR, and world-space normals (W1-2)."""
from __future__ import annotations

import json
import math
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np

from dolly import aov_normals, exr_io, player_layer, screenshot


def _make_players_bundle(path: Path, frames: list[np.ndarray]) -> Path:
    with path.open("wb") as handle:
        for idx, rgba in enumerate(frames):
            h, w, c = rgba.shape
            assert c == 4
            buf = np.ascontiguousarray(rgba, dtype="<f2").tobytes()
            header = struct.pack("<8Q", player_layer.BUNDLE_MAGIC, w, h, 4, idx, idx, 0, 8)
            handle.write(header)
            handle.write(buf)
    return path


class ExrIoTests(unittest.TestCase):
    def test_single_part_none_zips_zip16_round_trip_preserves_hdr(self):
        rng = np.random.default_rng(42)
        h, w = 37, 53  # Non-multiple of 16 to exercise partial trailing ZIP16 chunk
        r = (rng.random((h, w)).astype(np.float32) * 24.0).astype(np.float16)
        g = (rng.random((h, w)).astype(np.float32) * 6.0).astype(np.float16)
        b = (rng.random((h, w)).astype(np.float32) * 1.5).astype(np.float16)
        r[0, 0] = np.float16(19.25)
        g[0, 0] = np.float16(2.5)
        b[0, 0] = np.float16(0.0625)

        with tempfile.TemporaryDirectory() as td:
            for comp in ("none", "zips", "zip"):
                with self.subTest(compression=comp):
                    out = Path(td) / f"hdr_{comp}.exr"
                    exr_io.write_exr(
                        out,
                        {"R": r, "G": g, "B": b},
                        compression=comp,
                        string_attrs={"dollyColorSpace": "lin_rec709", "dollyAovPass": "beauty_hdr"},
                        float_attrs={"dollyExposureScale": 1.25},
                        write_rec709=True,
                    )
                    part = exr_io.read_exr(out)
                    self.assertEqual((part.width, part.height), (w, h))
                    self.assertEqual(part.compression, comp)
                    self.assertEqual(sorted(part.channels.keys()), ["B", "G", "R"])
                    np.testing.assert_array_equal(part.channels["R"], r)
                    np.testing.assert_array_equal(part.channels["G"], g)
                    np.testing.assert_array_equal(part.channels["B"], b)
                    self.assertEqual(part.string_attrs.get("dollyColorSpace"), "lin_rec709")
                    self.assertAlmostEqual(part.float_attrs["dollyExposureScale"], 1.25, places=5)
                    self.assertIsNotNone(part.chromaticities)
                    self.assertAlmostEqual(part.chromaticities[0], 0.64, places=4)

    def test_multipart_exr_round_trip(self):
        h, w = 24, 32
        r = np.full((h, w), 11.5, dtype=np.float16)
        g = np.full((h, w), 0.75, dtype=np.float16)
        b = np.full((h, w), 0.25, dtype=np.float16)
        z = np.linspace(10.0, 500.0, h * w, dtype=np.float32).reshape(h, w)
        nx = np.zeros((h, w), dtype=np.float16)
        ny = np.zeros((h, w), dtype=np.float16)
        nz = np.ones((h, w), dtype=np.float16)

        parts = [
            exr_io.ExrPart("beauty", w, h, {"R": r, "G": g, "B": b}, compression="zip",
                           string_attrs={"dollyColorSpace": "lin_rec709"}),
            exr_io.ExrPart("depth", w, h, {"Z": z}, compression="zip", write_rec709=False),
            exr_io.ExrPart("normal", w, h, {"normal.X": nx, "normal.Y": ny, "normal.Z": nz},
                           compression="zip", write_rec709=False),
        ]
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "combined.exr"
            exr_io.write_multipart_exr(out, parts)
            read_parts = exr_io.read_exr_parts(out)
            self.assertEqual([p.name for p in read_parts], ["beauty", "depth", "normal"])
            np.testing.assert_array_equal(read_parts[0].channels["R"], r)
            np.testing.assert_array_equal(read_parts[1].channels["Z"], z)
            np.testing.assert_array_equal(read_parts[2].channels["normal.Z"], nz)


class PlayersHdrExrTests(unittest.TestCase):
    def test_encode_bundle_exr_bypasses_reinhard_and_preserves_hdr(self):
        h, w = 16, 20
        frame1 = np.zeros((h, w, 4), dtype=np.float16)
        frame1[2:8, 2:10] = np.array([14.5, 2.25, 0.125, 1.0], dtype=np.float16)
        frame1[10:14, 4:8] = np.array([3.0, 1.5, 0.5, 0.5], dtype=np.float16)

        frame2 = frame1.copy()
        frame2[0, 0] = np.array([22.0, 4.0, 0.25, 1.0], dtype=np.float16)

        with tempfile.TemporaryDirectory() as td:
            bundle = _make_players_bundle(Path(td) / "players.bin", [frame1, frame2])
            out_dir = Path(td) / "players_exr"
            manifest = player_layer.encode_bundle_exr(bundle, out_dir, fps=60, compression="zip")
            self.assertEqual(manifest["frames_written"], 2)
            self.assertEqual(manifest["color_space"], "lin_rec709")
            self.assertEqual(manifest["alpha_mode"], "premultiplied")
            self.assertAlmostEqual(manifest["max_luminance"], 22.0, places=2)
            self.assertTrue((out_dir / "aov_manifest.json").is_file())

            p1 = exr_io.read_exr(out_dir / "frame_000001.exr")
            self.assertEqual(sorted(p1.channels.keys()), ["A", "B", "G", "R"])
            self.assertEqual(p1.string_attrs.get("dollyColorSpace"), "lin_rec709")
            self.assertEqual(p1.string_attrs.get("dollyPremultipliedAlpha"), "1")
            self.assertAlmostEqual(float(p1.channels["R"][3, 3]), 14.5, places=2)
            self.assertAlmostEqual(float(p1.channels["G"][3, 3]), 2.25, places=2)
            self.assertAlmostEqual(float(p1.channels["B"][3, 3]), 0.125, places=3)
            self.assertAlmostEqual(float(p1.channels["A"][3, 3]), 1.0, places=3)
            self.assertAlmostEqual(float(p1.channels["R"][11, 5]), 3.0, places=2)
            self.assertAlmostEqual(float(p1.channels["A"][11, 5]), 0.5, places=3)
            self.assertEqual(float(p1.channels["A"][0, 0]), 0.0)

            # Still hero_hdr.exr also preserves linear >1.0 HDR values.
            still_path = screenshot.write_hero_hdr_exr(
                w, h, np.ascontiguousarray(frame1, dtype="<f2").tobytes(), Path(td)
            )
            self.assertEqual(still_path.name, "hero_hdr.exr")
            ps = exr_io.read_exr(still_path)
            self.assertAlmostEqual(float(ps.channels["R"][3, 3]), 14.5, places=2)

    def test_encode_bundle_exr_rejects_bad_alpha_and_non_finite_rgb(self):
        h, w = 4, 4
        bad_alpha = np.zeros((h, w, 4), dtype=np.float16)
        bad_alpha[0, 0] = np.array([1.0, 1.0, 1.0, 1.5], dtype=np.float16)
        bad_rgb = np.zeros((h, w, 4), dtype=np.float16)
        bad_rgb[0, 0] = np.array([np.nan, 1.0, 1.0, 1.0], dtype=np.float16)

        with tempfile.TemporaryDirectory() as td:
            b1 = _make_players_bundle(Path(td) / "bad_a.bin", [bad_alpha])
            with self.assertRaises(ValueError):
                player_layer.encode_bundle_exr(b1, Path(td) / "out1")
            b2 = _make_players_bundle(Path(td) / "bad_rgb.bin", [bad_rgb])
            with self.assertRaises(ValueError):
                player_layer.encode_bundle_exr(b2, Path(td) / "out2")


class WorldNormalTests(unittest.TestCase):
    def test_decode_normal_ws_and_sky_mask(self):
        # Floor normal (0, 0, +1) -> encoded as (0.5, 0.5, 1.0)
        enc = np.zeros((8, 8, 3), dtype=np.float32)
        enc[:, :, 0] = 0.5
        enc[:, :, 1] = 0.5
        enc[:, :, 2] = 1.0
        depth = np.full((8, 8), 120.0, dtype=np.float32)
        depth[0:2, :] = np.inf  # Sky strip at top

        decoded = aov_normals.decode_normal_ws_buffer(enc, depth)
        np.testing.assert_allclose(decoded[4, 4], [0.0, 0.0, 1.0], atol=1e-4)
        np.testing.assert_allclose(decoded[0, 4], [0.0, 0.0, 0.0], atol=1e-6)

        pol = aov_normals.check_floor_normal_polarity(decoded)
        self.assertTrue(pol["z_up_plausible"])
        self.assertEqual(pol["valid_pixels"], 48)
        self.assertEqual(pol["upward_pixels"], 48)

    def test_zero_pass_depth_normals_floor_wall_and_edge_preservation(self):
        h, w = 48, 64
        hfov = 90.0
        aspect = w / h
        tan_x = math.tan(math.radians(hfov) * 0.5)
        tan_y = tan_x / aspect
        rows = 1.0 - (np.arange(h, dtype=np.float32) + 0.5) / h * 2.0

        # 1. Flat horizontal floor Z_world = -64 below level camera (F=+X, R=-Y, U=+Z).
        # For bottom half (rows < 0), z * (ndc_y * tan_y) = -64 => z = -64 / (ndc_y * tan_y).
        floor_z = np.full((h, w), np.inf, dtype=np.float32)
        for y in range(h // 2 + 2, h):
            floor_z[y, :] = -64.0 / (rows[y] * tan_y)
        n_floor = aov_normals.reconstruct_depth_normals(
            floor_z, angles=(0.0, 0.0, 0.0), horizontal_fov_deg=hfov
        )
        # Interior floor pixels must have world normal (0, 0, +1); sky rows stay (0, 0, 0).
        floor_roi = n_floor[h // 2 + 6:h - 2, 4:w - 4]
        np.testing.assert_allclose(floor_roi, np.broadcast_to([0.0, 0.0, 1.0], floor_roi.shape), atol=1e-3)
        sky_roi = n_floor[0:h // 2, :]
        np.testing.assert_allclose(sky_roi, np.zeros_like(sky_roi), atol=1e-6)

        # 2. Step edge between near vertical wall (z=100) and far vertical wall (z=500).
        # Edge-preserving min-discontinuity tangent selection prevents silhouette halo bleeding!
        wall_z = np.full((h, w), 500.0, dtype=np.float32)
        wall_z[:, :w // 2] = 100.0
        n_wall = aov_normals.reconstruct_depth_normals(
            wall_z, angles=(0.0, 0.0, 0.0), horizontal_fov_deg=hfov
        )
        # Both sides right up to the discontinuity seam (w//2 - 1 and w//2) must remain (-1, 0, 0)!
        left_seam = n_wall[4:h - 4, w // 2 - 1]
        right_seam = n_wall[4:h - 4, w // 2]
        np.testing.assert_allclose(left_seam, np.broadcast_to([-1.0, 0.0, 0.0], left_seam.shape), atol=1e-3)
        np.testing.assert_allclose(right_seam, np.broadcast_to([-1.0, 0.0, 0.0], right_seam.shape), atol=1e-3)

        # 3. Write normal EXR and verify normal.X/Y/Z HALF ZIP16 round-trip.
        with tempfile.TemporaryDirectory() as td:
            out = aov_normals.write_normal_exr(Path(td) / "normal.exr", n_wall)
            part = exr_io.read_exr(out)
            self.assertEqual(sorted(part.channels.keys()), ["normal.X", "normal.Y", "normal.Z"])
            self.assertAlmostEqual(float(part.channels["normal.X"][10, 10]), -1.0, places=3)
            self.assertEqual(part.string_attrs.get("dollyNormalSpace"), "world_z_up")


if __name__ == "__main__":
    unittest.main()
