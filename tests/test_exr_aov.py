"""Unit tests for Pillar 1 EXR I/O, linear Players HDR EXR, and world-space normals (W1-2)."""
from __future__ import annotations

import json
import math
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np

from dolly import aov_export, aov_normals, aov_profile, exr_io, path as dolly_path, player_layer, screenshot, video_export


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

    def test_zip_predictor_bit_exact_on_all_byte_pairs_edges_and_odd_lengths(self):
        """Verify uint8 OpenEXR predictor matches reference int64/int16 math across all transitions."""
        import zlib

        def _ref_compress(raw: bytes) -> bytes:
            if not raw:
                return raw
            src = np.frombuffer(raw, dtype=np.uint8)
            reordered = np.empty_like(src)
            half = (len(src) + 1) // 2
            reordered[:half] = src[0::2]
            reordered[half:] = src[1::2]
            pred = np.empty_like(reordered)
            pred[0] = reordered[0]
            if len(reordered) > 1:
                pred[1:] = ((reordered[1:].astype(np.int16) - reordered[:-1].astype(np.int16) + 128) & 0xFF).astype(np.uint8)
            packed = zlib.compress(pred.tobytes(), level=4)
            return packed if len(packed) < len(raw) else raw

        rng = np.random.default_rng(2026)
        a = np.repeat(np.arange(256, dtype=np.uint8), 256)
        b = np.tile(np.arange(256, dtype=np.uint8), 256)
        all_pairs = np.empty(256 * 256 * 2, dtype=np.uint8)
        all_pairs[0::2] = a
        all_pairs[1::2] = b

        blocks = [
            b"",
            b"\x00",
            b"\x7f",
            b"\x80",
            b"\xff",
            b"\x00\x7f\x80\xff",
            b"\xff\x80\x7f\x00\x01",
            bytes([0x00, 0x01, 0x7E, 0x7F, 0x80, 0x81, 0xFE, 0xFF] * 33),
            all_pairs.tobytes(),
            rng.random(257).astype(np.float16).tobytes(),
            rng.random(257).astype(np.float32).tobytes(),
            rng.integers(0, 0xFFFFFFFF, size=257, dtype=np.uint32).tobytes(),
        ]
        for length in (1, 2, 3, 7, 8, 9, 15, 16, 17, 255, 256, 257):
            blocks.append(rng.integers(0, 256, size=length, dtype=np.uint8).tobytes())
            blocks.append((np.arange(length, dtype=np.uint32) * 5).view(np.uint8)[:length].tobytes())

        for raw in blocks:
            got_packed = exr_io._zip_compress_block(raw)
            self.assertEqual(got_packed, _ref_compress(raw))
            self.assertEqual(exr_io._zip_decompress_block(got_packed, len(raw)), raw)

    def test_parallel_large_frame_and_edge_shapes_round_trip(self):
        """Verify threaded multi-chunk encode/decode and degenerate 1-row/odd-width shapes."""
        rng = np.random.default_rng(77)
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            # 1x1 and 1-row odd width across all compressions.
            for h, w in ((1, 1), (1, 53), (17, 19)):
                r = (rng.random((h, w)) * 8.0).astype(np.float16)
                z = (10.0 + rng.random((h, w)) * 100.0).astype(np.float32)
                for comp in ("none", "zips", "zip"):
                    p = td_p / f"edge_{h}x{w}_{comp}.exr"
                    exr_io.write_exr(p, {"R": r, "Z": z}, compression=comp)
                    got = exr_io.read_exr(p)
                    np.testing.assert_array_equal(got.channels["R"].view("<u2"), r.view("<u2"))
                    np.testing.assert_array_equal(got.channels["Z"].view("<u4"), z.view("<u4"))

            # Large frame (>2 MiB) exercises the bounded ThreadPoolExecutor encode and decode paths.
            lh, lw = 540, 960
            lr = (rng.random((lh, lw)) * 12.0).astype(np.float16)
            lg = (rng.random((lh, lw)) * 4.0).astype(np.float16)
            lb = (rng.random((lh, lw)) * 2.0).astype(np.float16)
            lz = (50.0 + rng.random((lh, lw)) * 400.0).astype(np.float32)
            for comp in ("zip", "zips"):
                lp = td_p / f"large_{comp}.exr"
                exr_io.write_exr(lp, {"R": lr, "G": lg, "B": lb, "Z": lz}, compression=comp)
                got = exr_io.read_exr(lp)
                np.testing.assert_array_equal(got.channels["R"].view("<u2"), lr.view("<u2"))
                np.testing.assert_array_equal(got.channels["G"].view("<u2"), lg.view("<u2"))
                np.testing.assert_array_equal(got.channels["B"].view("<u2"), lb.view("<u2"))
                np.testing.assert_array_equal(got.channels["Z"].view("<u4"), lz.view("<u4"))

    def test_multipart_raw_passthrough_mixed_fallback_and_corrupt_rejection(self):
        """Verify raw chunk passthrough, clean decode fallback on mismatch, and fail-closed errors."""
        from dolly import depth_exr

        rng = np.random.default_rng(314)
        h, w = 37, 43
        beauty = (rng.random((h, w, 3)) * 10.0).astype(np.float16)
        world = (rng.random((h, w, 3)) * 3.0).astype(np.float16)
        players = (rng.random((h, w, 4)) * 6.0).astype(np.float16)
        z_zip = (100.0 + rng.random((h, w)) * 500.0).astype(np.float32)

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            b_dir = root / "beauty"
            w_dir = root / "world"
            p_dir = root / "players"
            d_zip_dir = root / "depth_zip"
            d_none_dir = root / "depth_none"

            exr_io.write_rgba16f_exr(b_dir / "frame_000001.exr", beauty, include_alpha=False, compression="zip")
            exr_io.write_rgba16f_exr(w_dir / "frame_000001.exr", world, include_alpha=False, compression="zip")
            exr_io.write_rgba16f_exr(p_dir / "frame_000001.exr", players, include_alpha=True, compression="zips")
            exr_io.write_exr(d_zip_dir / "00000000.exr", {"Z": z_zip}, compression="zip", write_rec709=False)
            exr_io.write_exr(d_none_dir / "00000000.exr", {"Z": z_zip}, compression="none", write_rec709=False)

            # Matching ZIP16 parts use RawExrPart zero-copy passthrough; mismatched ZIPS falls back to ExrPart.
            b_loaded = exr_io.load_exr_parts_for_assembly(b_dir / "frame_000001.exr", target_compression="zip")
            p_loaded = exr_io.load_exr_parts_for_assembly(p_dir / "frame_000001.exr", target_compression="zip")
            self.assertIsInstance(b_loaded[0], exr_io.RawExrPart)
            self.assertIsInstance(p_loaded[0], exr_io.ExrPart)
            self.assertIsInstance(
                exr_io.try_load_depth_part_raw(d_zip_dir / "00000000.exr", target_compression="zip"),
                exr_io.RawExrPart,
            )
            self.assertIsNone(
                exr_io.try_load_depth_part_raw(d_none_dir / "00000000.exr", target_compression="zip")
            )

            # Mixed multi-part source (part 0 ZIP16, part 1 ZIPS) keeps passthrough on part 0 and decodes part 1.
            mix_src = root / "mix_multi.exr"
            exr_io.write_multipart_exr(
                mix_src,
                [
                    exr_io.ExrPart("p0", w, h, {"R": beauty[:, :, 0]}, compression="zip", write_rec709=False),
                    exr_io.ExrPart("p1", w, h, {"R": world[:, :, 0]}, compression="zips", write_rec709=False),
                ],
            )
            mix_loaded = exr_io.load_exr_parts_for_assembly(mix_src, target_compression="zip")
            self.assertIsInstance(mix_loaded[0], exr_io.RawExrPart)
            self.assertIsInstance(mix_loaded[1], exr_io.ExrPart)

            # Full sequence assembly with mixed ZIP16 + ZIPS + NONE depth produces valid ZIP16 multi-part EXR.
            out_mix = root / "out_mix"
            aov_export.assemble_multipart_exr_sequence(
                {"beauty": b_dir, "world": w_dir, "players": p_dir},
                out_mix,
                depth_exr_dir=d_none_dir,
                compression="zip",
            )
            mp_parts = exr_io.read_exr_parts(out_mix / "frame_000001.exr")
            self.assertEqual([p.name for p in mp_parts], ["beauty", "world", "players", "depth"])
            self.assertTrue(all(p.compression == "zip" for p in mp_parts))
            np.testing.assert_array_equal(mp_parts[0].channels["R"].view("<u2"), beauty[:, :, 0].view("<u2"))
            np.testing.assert_array_equal(mp_parts[2].channels["A"].view("<u2"), players[:, :, 3].view("<u2"))
            np.testing.assert_array_equal(mp_parts[3].channels["Z"].view("<u4"), z_zip.view("<u4"))

            # All-matching ZIP16 (including ZIP16 depth) assembly also matches bit-for-bit.
            out_fast = root / "out_fast"
            aov_export.assemble_multipart_exr_sequence(
                {"beauty": b_dir, "world": w_dir},
                out_fast,
                depth_exr_dir=d_zip_dir,
                compression="zip",
            )
            fast_parts = exr_io.read_exr_parts(out_fast / "frame_000001.exr")
            self.assertEqual([p.name for p in fast_parts], ["beauty", "world", "depth"])
            np.testing.assert_array_equal(fast_parts[2].channels["Z"].view("<u4"), z_zip.view("<u4"))

            # Corrupt / truncated parts fail closed with ExrError or DepthExrError.
            raw_good = (b_dir / "frame_000001.exr").read_bytes()
            trunc_dir = root / "trunc_beauty"
            trunc_dir.mkdir()
            (trunc_dir / "frame_000001.exr").write_bytes(raw_good[:-32])
            with self.assertRaises(exr_io.ExrError):
                aov_export.assemble_multipart_exr_sequence({"beauty": trunc_dir}, root / "err1")

            bad_zip_dir = root / "bad_zip_beauty"
            bad_zip_dir.mkdir()
            corrupted = bytearray(raw_good)
            _mp, _vw, _hdrs, tbls, _te = exr_io._parse_exr_container(raw_good)
            c0 = int(tbls[0][0]) + 8
            corrupted[c0:c0 + 2] = b"\xFF\xFF"
            (bad_zip_dir / "frame_000001.exr").write_bytes(bytes(corrupted))
            with self.assertRaises(exr_io.ExrError):
                aov_export.assemble_multipart_exr_sequence({"beauty": bad_zip_dir}, root / "err2")

            trunc_depth_dir = root / "trunc_depth"
            trunc_depth_dir.mkdir()
            (trunc_depth_dir / "00000000.exr").write_bytes((d_zip_dir / "00000000.exr").read_bytes()[:-24])
            with self.assertRaises(depth_exr.DepthExrError):
                aov_export.assemble_multipart_exr_sequence(
                    {"beauty": b_dir}, root / "err3", depth_exr_dir=trunc_depth_dir
                )

    def test_atomic_write_cleans_temp_on_failure_and_honors_explicit_fsync(self):
        """Verify sibling temp cleanup on write error and opt-in fsync behavior."""
        from unittest.mock import patch
        import os as _os

        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "atomic.exr"
            ch = {"R": np.ones((4, 4), dtype=np.float16)}
            fsync_calls: list[int] = []
            real_fsync = _os.fsync

            def _track_fsync(fd: int) -> None:
                fsync_calls.append(fd)
                real_fsync(fd)

            with patch.object(exr_io.os, "fsync", side_effect=_track_fsync):
                exr_io.write_exr(out, ch, fsync=False)
                self.assertEqual(len(fsync_calls), 0)
                exr_io.write_exr(out, ch, fsync=True)
                self.assertEqual(len(fsync_calls), 1)

            with patch.object(exr_io.os, "replace", side_effect=OSError("simulated replace failure")):
                with self.assertRaises(OSError):
                    exr_io.write_exr(out, ch)
            self.assertEqual(list(Path(td).glob("*.dolly_tmp")), [])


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


class EmissionAndShadowAovTests(unittest.TestCase):
    def test_emission_static_lightmap_residual_preflight(self):
        # Clean emission pass: matte background ~0, emissive signs bright (12.0 on 5% of frame).
        clean = np.zeros((20, 20, 3), dtype=np.float32)
        clean[0:1, :, :] = 12.0
        res_clean = aov_export.analyze_emission_residual(clean)
        self.assertFalse(res_clean["residual_detected"])
        self.assertEqual(res_clean["warning"], "")
        self.assertAlmostEqual(res_clean["max_luminance"], 12.0, places=3)

        # Map with static baked lightmap residual (matte surfaces at 0.08 > 1e-3).
        baked = np.full((20, 20, 3), 0.08, dtype=np.float32)
        res_baked = aov_export.analyze_emission_residual(baked)
        self.assertTrue(res_baked["residual_detected"])
        self.assertIn("Static baked lightmap", res_baked["warning"])
        self.assertGreater(res_baked["median_luminance"], 0.05)

    def test_shadow_multiply_math_edge_cases(self):
        h, w = 1, 7
        lit = np.zeros((h, w, 3), dtype=np.float32)
        unsh = np.zeros((h, w, 3), dtype=np.float32)
        em = np.zeros((h, w, 3), dtype=np.float32)

        # px 0: fully lit wall (2.0 / 2.0 -> 1.0)
        lit[0, 0] = [2.0, 2.0, 2.0]
        unsh[0, 0] = [2.0, 2.0, 2.0]
        # px 1: half-shadowed wall (1.0 / 2.0 -> 0.5)
        lit[0, 1] = [1.0, 1.0, 1.0]
        unsh[0, 1] = [2.0, 2.0, 2.0]
        # px 2: colored indirect shadow tint
        lit[0, 2] = [0.3, 0.4, 0.6]
        unsh[0, 2] = [1.0, 1.0, 1.0]
        # px 3: pure black albedo (0 / 0 -> neutral 1.0, no NaN!)
        lit[0, 3] = [0.0, 0.0, 0.0]
        unsh[0, 3] = [0.0, 0.0, 0.0]
        # px 4: mid floor ramp (den = 2.5e-4 = 0.5 * 5e-4, raw=0 -> smoothstep(0.5)=0.5 -> 0.5)
        lit[0, 4] = [0.0, 0.0, 0.0]
        unsh[0, 4] = [2.5e-4, 2.5e-4, 2.5e-4]
        # px 5: emissive subtraction ((5.5 - 5.0) / (6.0 - 5.0) = 0.5)
        lit[0, 5] = [5.5, 5.5, 5.5]
        unsh[0, 5] = [6.0, 6.0, 6.0]
        em[0, 5] = [5.0, 5.0, 5.0]
        # px 6: non-finite input -> safe 1.0
        lit[0, 6] = [np.nan, 1.0, 1.0]
        unsh[0, 6] = [1.0, 1.0, 1.0]

        s = aov_export.compute_shadow_multiply(lit, unsh, em)
        self.assertTrue(bool(np.all(np.isfinite(s))))
        np.testing.assert_allclose(s[0, 0], [1.0, 1.0, 1.0], atol=1e-5)
        np.testing.assert_allclose(s[0, 1], [0.5, 0.5, 0.5], atol=1e-5)
        np.testing.assert_allclose(s[0, 2], [0.3, 0.4, 0.6], atol=1e-5)
        np.testing.assert_allclose(s[0, 3], [1.0, 1.0, 1.0], atol=1e-5)
        np.testing.assert_allclose(s[0, 4], [0.5, 0.5, 0.5], atol=1e-5)
        np.testing.assert_allclose(s[0, 5], [0.5, 0.5, 0.5], atol=1e-5)
        np.testing.assert_allclose(s[0, 6], [1.0, 1.0, 1.0], atol=1e-5)

    def test_aov_pass_session_journals_and_fault_retry(self):
        sent: list[str] = []
        fail_once = {"mat_debug NONE"}
        cvar_values = {
            "sv_cheats": "sv_cheats = false",
            "r_indirectlighting": "r_indirectlighting = true",
            "r_citadel_shadow_quality": "r_citadel_shadow_quality = 2",
            "r_citadel_distancefield_shadows": "r_citadel_distancefield_shadows = true",
            "r_shadows": "r_shadows = true",
            "r_citadel_ssao_quality": "r_citadel_ssao_quality = 3",
            "r_citadel_distancefield_ao_quality": "r_citadel_distancefield_ao_quality = 1",
        }

        def fake_request(cmd: str) -> str:
            sent.append(cmd)
            if cmd in fail_once:
                fail_once.remove(cmd)
                raise RuntimeError("transient console drop")
            return cvar_values.get(cmd, "")

        session = aov_export.AovPassSession(
            request=fake_request,
            scene_classes_fn=lambda: ["BarnLight", "OmniLight", "EnvMap", "Skybox", "ShadowDecal", "Default"],
        )

        # NoAovPassAtUnpinnedRenderScale: must refuse unpinned render scale.
        with self.assertRaises(RuntimeError):
            session.begin_normal_ws()

        session.pin_render_scale()
        session.begin_normal_ws()
        self.assertTrue(session.debug_journal)
        self.assertIn("mat_debug NORMAL_WS", sent)

        # Transient fault during restore leaves debug_view in pending_restores honestly.
        with self.assertRaises(RuntimeError):
            session.restore_all()
        self.assertIn("debug_view", session.pending_restores)
        self.assertTrue(session.debug_journal)

        # Retry succeeds and clears pending_restores!
        session.restore_all()
        self.assertEqual(session.pending_restores, set())
        self.assertFalse(session.debug_journal)

        # Emission -> Shadows transition automatically restores emission classes + r_indirectlighting.
        session.begin_emission()
        self.assertIn("BarnLight", session.hidden_classes)
        self.assertIn("r_indirectlighting", session.cvar_journal)

        session.begin_unshadowed(include_ao=True)
        self.assertIn("sc_setclassflags BarnLight 0", sent)
        self.assertIn("r_indirectlighting 1", sent)
        self.assertIn("r_citadel_shadow_quality 0", sent)
        self.assertIn("r_citadel_ssao_quality 0", sent)
        self.assertIn("ShadowDecal", session.hidden_classes)

        session.restore_all(release_render_scale=True)
        self.assertEqual(session.pending_restores, set())
        self.assertFalse(session.render_scale_pinned)
        self.assertFalse(session.cheats_owned)
        self.assertIn("r_citadel_shadow_quality 2", sent)
        self.assertIn("r_citadel_ssao_quality 3", sent)
        self.assertIn("sv_cheats 0", sent)

    def test_finalize_take_aovs_end_to_end_multipart(self):
        h, w = 16, 20
        with tempfile.TemporaryDirectory() as td:
            take = Path(td) / "shot01"
            aov_root = take / "aov"
            # Beauty HDR (lit) + Unshadowed + Emission + Players HDR
            lit = np.full((h, w, 3), 2.0, dtype=np.float16)
            lit[:, :w // 2, :] = 1.0  # Left half in shadow -> ratio 0.5
            unsh = np.full((h, w, 3), 2.0, dtype=np.float16)
            em = np.full((h, w, 3), 0.05, dtype=np.float16)  # Triggers baked lightmap residual warning
            players = np.zeros((h, w, 4), dtype=np.float16)
            players[4:12, 4:12] = [8.0, 2.0, 0.5, 1.0]

            exr_io.write_rgba16f_exr(aov_root / "beauty_hdr" / "frame_000001.exr", lit, include_alpha=False)
            exr_io.write_rgba16f_exr(aov_root / "unshadowed" / "frame_000001.exr", unsh, include_alpha=False)
            exr_io.write_rgba16f_exr(aov_root / "emission" / "frame_000001.exr", em, include_alpha=False)
            exr_io.write_rgba16f_exr(aov_root / "players_hdr" / "frame_000001.exr", players, include_alpha=True)

            # Synthetic depth EXR (uncompressed float Z) + camera.json for 0-pass depth normals
            depth_dir = take / "depth"
            z = np.full((h, w), 200.0, dtype=np.float32)
            exr_io.write_exr(depth_dir / "exr" / "00000000.exr", {"Z": z}, compression="none", write_rec709=False)
            cam = {
                "format": "deadlock-dolly-camera",
                "version": 1,
                "complete": True,
                "frames": 1,
                "width": w,
                "height": h,
                "color_width": w,
                "color_height": h,
                "records": [{
                    "frame": 0, "sample": 0, "replay_time": 0.0, "capture_pts_100ns": 0, "state": "complete",
                    "view": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1],
                    "position": [0.0, 0.0, 64.0],
                    "forward": [1.0, 0.0, 0.0],
                    "up": [0.0, 0.0, 1.0],
                    "projection": [1.0, 0, 0, 0, 0, 1.25, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0],
                    "inverse_z": [0.0, 1.0, 1.0, 0.0],
                    "viewport": [0.0, 1.0], "near": 7.0, "far": None,
                }],
            }
            (depth_dir / "camera.json").write_text(json.dumps(cam), encoding="utf-8")

            profile = aov_profile.AovProfile(
                beauty_hdr=True,
                players_hdr=True,
                normal_mode="depth_geometric",
                emission=True,
                shadows=True,
                include_ao_in_shadows=False,
                compression="zip",
                multipart=True,
            )
            logs: list[str] = []
            summary = aov_export.finalize_take_aovs(take, profile, log=logs.append)
            self.assertEqual(len(summary["warnings"]), 1)
            self.assertIn("normal_depth", summary["passes"])
            self.assertIn("shadows", summary["passes"])
            self.assertIn("multipart", summary["passes"])

            # Verify shadow multiply skips subtracting baked-lightmap residual Emission
            # so matte walls stay clean (ratio = 1.0/2.0 = 0.5, lit = 1.0).
            sh_part = exr_io.read_exr(aov_root / "shadows" / "frame_000001.exr")
            self.assertFalse(summary["passes"]["shadows"]["emission_subtracted"])
            self.assertAlmostEqual(float(sh_part.channels["shadow.R"][8, 2]), 0.5, places=2)
            self.assertAlmostEqual(float(sh_part.channels["shadow.R"][8, 15]), 1.0, places=2)

            # Verify multi-part EXR contains all 6 parts!
            mp_parts = exr_io.read_exr_parts(aov_root / "aov_multipart" / "frame_000001.exr")
            self.assertEqual([p.name for p in mp_parts],
                             ["beauty", "players", "normal", "emission", "shadows", "depth"])


class SchemaV29AndVideoOptionsTests(unittest.TestCase):
    def test_schema_v29_default_omitted_and_round_trip(self):
        self.assertEqual(dolly_path.AOV_PROFILE_FORMAT_VERSION, 29)
        self.assertGreaterEqual(dolly_path.LATEST_FORMAT_VERSION, 29)

        plain = dolly_path.Project(
            keyframes=[
                dolly_path.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
                dolly_path.Keyframe(2.0, 100.0, 0.0, 64.0, 0.0, 0.0, 0.0),
            ]
        )
        plain_dict = plain.to_dict()
        self.assertLess(plain_dict["version"], dolly_path.AOV_PROFILE_FORMAT_VERSION)
        self.assertNotIn("aov_profile", plain_dict)

        prof = aov_profile.AovProfile(
            beauty_hdr=True,
            players_hdr=True,
            normal_mode="depth_geometric",
            emission=True,
            shadows=True,
            include_ao_in_shadows=True,
            compression="piz",
            multipart=True,
            tap_mode="tap_b",
        )
        with_aov = dolly_path.Project(
            keyframes=plain.keyframes,
            aov_profile=prof,
        )
        encoded = with_aov.to_dict()
        self.assertEqual(encoded["version"], 29)
        self.assertIn("aov_profile", encoded)
        reloaded = dolly_path.Project.from_dict(encoded)
        self.assertEqual(reloaded.aov_profile, prof)

        # v28 project with aov_profile is rejected by strict version gating.
        bad_v28 = dict(encoded, version=28)
        with self.assertRaises(ValueError):
            dolly_path.Project.from_dict(bad_v28)

    def test_video_options_aov_validation_and_max_path_budget(self):
        prof_depth_norm = aov_profile.AovProfile(beauty_hdr=True, normal_mode="depth_geometric")
        with tempfile.TemporaryDirectory() as td:
            out_mp4 = Path(td) / "shot.mp4"
            # Multi-pass AOVs reject fixed_step=False.
            with self.assertRaises(ValueError):
                video_export.VideoOptions(
                    out_mp4, codec="builtin", fixed_step=False, aov_profile=prof_depth_norm
                ).validated()

            # Single-pass Beauty HDR pins full_resolution=True.
            prof_beauty = aov_profile.AovProfile(beauty_hdr=True)
            opts = video_export.VideoOptions(
                out_mp4, codec="builtin", fixed_step=True, full_resolution=False, aov_profile=prof_beauty
            ).validated()
            self.assertTrue(opts.full_resolution)

            # Deep output path exceeds Windows MAX_PATH when AOV subdirs are budgeted.
            deep_name = "a" * 200 + ".mp4"
            with self.assertRaises(ValueError):
                video_export.VideoOptions(
                    Path(td) / deep_name, codec="builtin", fixed_step=True, aov_profile=prof_beauty
                ).validated()

            # Motion blur can now be combined with HDR EXR AOVs (W3-1 linear shutter).
            opts_blur_hdr = video_export.VideoOptions(
                out_mp4, codec="builtin", fixed_step=True,
                shutter_samples=4, shutter_angle=180, aov_profile=prof_beauty
            ).validated()
            self.assertEqual(opts_blur_hdr.shutter_samples, 4)

            # PIZ compression is rejected when Python EXR passes are enabled.
            prof_piz_mp = aov_profile.AovProfile(beauty_hdr=True, multipart=True, compression="piz")
            with self.assertRaises(ValueError):
                video_export.VideoOptions(
                    out_mp4, codec="builtin", fixed_step=True, aov_profile=prof_piz_mp
                ).validated()

            # Secondary AOV sub-pass does not re-enable depth capture when depth_geometric is set.
            sub_opts = video_export.VideoOptions(
                out_mp4, codec="builtin", fixed_step=True,
                aov_profile=prof_depth_norm, aov_pass="emission", aov_dir=Path(td),
            ).validated()
            self.assertFalse(sub_opts.depth)
            self.assertFalse(sub_opts.depth_exr)

    def test_red_team_regressions_layer_modes_exr_sanitization_and_multipart_strict(self):
        from dolly.layer_modes import LayerModesMixin

        # 1. LayerModesMixin + AovPassSession: hiding classes in Emission must invalidate
        # _layer_modes_clean_session and restore every hidden class even after a clean reset.
        class _DummyController(LayerModesMixin):
            def __init__(self):
                self._session = object()
                self._layer_hidden = None
                self._layer_modes_clean_session = self._session
                self.cmds: list[str] = []

            def _request(self, cmd: str) -> str:
                self.cmds.append(cmd)
                if cmd == "sc_showclasses":
                    return "BarnLight\nOmniLight\nSkinnedObject\nShadowDecal\n"
                if cmd == "sv_cheats":
                    return "sv_cheats = false"
                if cmd == "r_indirectlighting":
                    return "r_indirectlighting = true"
                return ""

        ctrl = _DummyController()
        sess = ctrl.aov_pass_session()
        sess.pin_render_scale()
        sess.begin_emission()
        self.assertIsNone(ctrl._layer_modes_clean_session)
        self.assertIn("BarnLight", ctrl._layer_hidden)
        self.assertTrue(sess.has_pending_state())
        sess.restore_all(release_render_scale=True)
        self.assertIn("sc_setclassflags BarnLight 0", ctrl.cmds)
        self.assertIn("sc_setclassflags OmniLight 0", ctrl.cmds)
        self.assertFalse(sess.has_pending_state())

        # 2. begin_normal_ws enables sv_cheats and keeps it enabled if mat_debug NONE fails.
        ctrl2 = _DummyController()
        fail_none = [True]
        orig_req = ctrl2._request
        def _flaky_req(cmd: str) -> str:
            if cmd == "mat_debug NONE" and fail_none[0]:
                raise RuntimeError("transient console timeout")
            return orig_req(cmd)
        ctrl2._request = _flaky_req
        sess2 = ctrl2.aov_pass_session()
        sess2.pin_render_scale()
        sess2.begin_normal_ws()
        self.assertIn("sv_cheats 1", ctrl2.cmds)
        with self.assertRaises(RuntimeError):
            sess2.restore_all()
        self.assertNotIn("sv_cheats 0", ctrl2.cmds)
        self.assertTrue(sess2.cheats_owned)
        fail_none[0] = False
        sess2.restore_all(release_render_scale=True)
        self.assertIn("mat_debug NONE", ctrl2.cmds)
        self.assertIn("sv_cheats 0", ctrl2.cmds)

        # 3. Transparent players pixel with NaN RGB is zero-sanitized in validate_linear_rgba16f.
        raw = np.zeros((2, 2, 4), dtype="<u2")
        raw[0, 0] = [0x7E00, 0x7C00, 0xFC00, 0x0000]  # NaN/+Inf/-Inf with alpha=0
        raw[0, 1] = [np.float16(6.0).view("<u2"), np.float16(2.0).view("<u2"),
                     np.float16(1.0).view("<u2"), np.float16(1.0).view("<u2")]
        clean = player_layer.validate_linear_rgba16f(2, 2, raw.tobytes())
        self.assertTrue(bool(np.all(np.isfinite(clean))))
        self.assertEqual(float(clean[0, 0, 0]), 0.0)
        self.assertAlmostEqual(float(clean[0, 1, 0]), 6.0, places=2)

        # 4. exr_io rejects reserved header attribute collisions and handles empty part names uniquely.
        with tempfile.TemporaryDirectory() as td:
            ch = {"R": np.zeros((4, 4), dtype=np.float16)}
            with self.assertRaises(exr_io.ExrError):
                exr_io.write_exr(Path(td) / "bad.exr", ch, string_attrs={"channels": "bad"})
            mp_path = Path(td) / "anon_parts.exr"
            exr_io.write_multipart_exr(
                mp_path,
                [exr_io.ExrPart("", 4, 4, ch), exr_io.ExrPart("", 4, 4, ch)],
            )
            parts = exr_io.read_exr_parts(mp_path)
            self.assertEqual([p.name for p in parts], ["part_0", "part_1"])

            # 5. assemble_multipart_exr_sequence fails closed when a secondary pass frame is missing.
            b_dir = Path(td) / "b"
            e_dir = Path(td) / "e"
            exr_io.write_exr(b_dir / "frame_000001.exr", ch)
            exr_io.write_exr(b_dir / "frame_000002.exr", ch)
            exr_io.write_exr(e_dir / "frame_000001.exr", ch)
            with self.assertRaises(RuntimeError):
                aov_export.assemble_multipart_exr_sequence({"beauty": b_dir, "emission": e_dir}, Path(td) / "mp")

    def test_in_game_export_drawer_aov_wire_and_dispatch(self):
        from types import SimpleNamespace as NS
        from dolly import editor_dispatch, editor_wire
        from dolly.gui import export_shutter

        # 1. EditorConfig.flags bits 16..25 pack cleanly and stay byte-identical at defaults.
        def flags(**vals):
            return editor_wire.CONFIG.unpack(editor_wire.pack_config(2, 0, 0, vals))[9]

        self.assertEqual(editor_wire.LAST_ACTION, 287)
        self.assertEqual(flags(), 0)
        self.assertEqual(
            editor_wire.pack_config(2, 0, 0, {}),
            editor_wire.pack_config(
                2, 0, 0,
                {
                    "video_aov_beauty_hdr": False,
                    "video_aov_players_hdr": False,
                    "video_aov_emission": False,
                    "video_aov_shadows": False,
                    "video_aov_shadow_ao": False,
                    "video_aov_multipart": False,
                    "video_aov_normal_mode": "off",
                    "video_aov_compression": "zip",
                },
            ),
        )
        self.assertEqual(
            flags(
                video_aov_beauty_hdr=True,
                video_aov_players_hdr=True,
                video_aov_emission=True,
                video_aov_shadows=True,
                video_aov_shadow_ao=True,
                video_aov_multipart=True,
                video_aov_normal_mode="depth_geometric",
                video_aov_compression="none",
            ),
            (0x3F << 16) | (2 << 22) | (2 << 24),
        )
        for bad in (
            {"video_aov_beauty_hdr": 1},
            {"video_aov_normal_mode": "invalid"},
            {"video_aov_normal_mode": 3},
            {"video_aov_compression": "piz"},
            {"video_aov_compression": 3},
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                editor_wire.pack_config(2, 0, 0, bad)

        # 2. Dispatching set_video_aov updates desktop vars, auto-enables fixed-step, and clears AO.
        store: dict[str, object] = {}

        def var(name, init):
            store[name] = init
            return NS(get=lambda: store[name], set=lambda new: store.__setitem__(name, new))

        synced: list[str] = []

        def layer_toggled():
            if (store["video_aov_players_hdr"] or store["video_aov_emission"]
                    or store["video_aov_shadows"] or store["video_aov_normal_mode"] != "Off"):
                store["video_fixed_step"] = True

        app = NS(
            video_aov_beauty_hdr=var("video_aov_beauty_hdr", False),
            video_aov_players_hdr=var("video_aov_players_hdr", False),
            video_aov_emission=var("video_aov_emission", False),
            video_aov_shadows=var("video_aov_shadows", False),
            video_aov_shadow_ao=var("video_aov_shadow_ao", False),
            video_aov_multipart=var("video_aov_multipart", False),
            video_aov_normal_mode=var("video_aov_normal_mode", "Off"),
            video_aov_compression=var("video_aov_compression", "ZIP16"),
            video_fixed_step=var("video_fixed_step", False),
            video_shutter_samples=var("video_shutter_samples", "8×"),
            video_shutter_angle=var("video_shutter_angle", "180°"),
            video_layer_players=var("video_layer_players", False),
            video_world_hide_shadows=var("video_world_hide_shadows", False),
            video_layer_npcs=var("video_layer_npcs", False),
            video_players_edge_aa=var("video_players_edge_aa", True),
            video_game_audio=var("video_game_audio", False),
            video_reconstructed_audio=var("video_reconstructed_audio", False),
            controller=NS(_stage_map=None),
            _layer_toggled=layer_toggled,
            export_page=NS(
                sync_pass_options=lambda: synced.append("pass"),
                sync_motion_blur=lambda: synced.append("blur"),
            ),
            camera_tree=None,
            key_tree=None,
            _selection_index=lambda *_: None,
            busy=False,
        )
        pubs: list[str] = []
        pub = lambda: pubs.append("pub")
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 0 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertTrue(store["video_aov_beauty_hdr"])
        self.assertFalse(store["video_fixed_step"])  # beauty_hdr alone does not force fixed_step
        # W3-1 lifted the HDR+shutter ban: beauty_hdr keeps the configured shutter count.
        store["video_fixed_step"] = True
        self.assertEqual(export_shutter(app, 60, 1.0)[0], 8)

        # Shadows + AO enable, then disabling Shadows clears AO automatically.
        store["video_fixed_step"] = False
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 3 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertTrue(store["video_aov_shadows"])
        self.assertTrue(store["video_fixed_step"])
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 4 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertTrue(store["video_aov_shadow_ao"])
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 3 * 256 + 0, "pose": [0.0] * 7}, None, publish=pub))
        self.assertFalse(store["video_aov_shadows"])
        self.assertFalse(store["video_aov_shadow_ao"])

        # Normals and compression dropdown codes.
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 6 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertEqual(store["video_aov_normal_mode"], "World Normals (mat_debug)")
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 7 * 256 + 2, "pose": [0.0] * 7}, None, publish=pub))
        self.assertEqual(store["video_aov_compression"], "None")
        self.assertIn("pass", synced)
        self.assertIn("blur", synced)
        self.assertEqual(len(pubs), 6)

        # Drop 1 C1-2 fields 16..18 (world_hide_shadows, layer_npcs, players_edge_aa).
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 16 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertTrue(store["video_world_hide_shadows"])
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 17 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertTrue(store["video_layer_npcs"])
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 18 * 256 + 0, "pose": [0.0] * 7}, None, publish=pub))
        self.assertFalse(store["video_players_edge_aa"])

        # Fields 19..20: in-game Export audio toggles (game audio & reconstructed audio).
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 19 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertTrue(store["video_game_audio"])
        self.assertTrue(editor_dispatch.dispatch(
            app, {"action": "set_video_aov", "value": 20 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub))
        self.assertTrue(store["video_reconstructed_audio"])
        packed_audio = editor_wire.pack_config(
            2, 0, 0, {"video_game_audio": True, "video_reconstructed_audio": True}
        )
        cfg_flags = struct.unpack_from("<I", packed_audio, 40)[0]
        self.assertTrue(cfg_flags & editor_wire.CONFIG_VIDEO_GAME_AUDIO)
        self.assertTrue(cfg_flags & editor_wire.CONFIG_VIDEO_RECONSTRUCTED_AUDIO)
        # Reconstructed audio is Replay-only and rejected when Stage mode is active.
        app.controller._stage_map = "dl_hideout"
        with self.assertRaises(ValueError):
            editor_dispatch.dispatch(
                app, {"action": "set_video_aov", "value": 20 * 256 + 1, "pose": [0.0] * 7}, None, publish=pub)
        app.controller._stage_map = None

        for bad_val in (
            -1.0,
            2.0,
            6 * 256 + 3,
            8 * 256 + 2,
            11 * 256 + 3,
            14 * 256 + 4,
            16 * 256 + 2,
            17 * 256 + 2,
            18 * 256 + 2,
            19 * 256 + 2,
            20 * 256 + 2,
            21 * 256,
            float("nan"),
        ):
            with self.assertRaises(ValueError):
                editor_dispatch.dispatch(
                    app, {"action": "set_video_aov", "value": bad_val, "pose": [0.0] * 7}, None, publish=pub)

    def test_depth_exr_reads_zip16_zips_and_legacy_uncompressed_losslessly(self):
        from dolly import depth_exr, exr_io

        h, w = 40, 48
        z = np.full((h, w), np.inf, dtype=np.float32)
        ys, xs = np.mgrid[10:h, 0:w]
        z[10:, :] = (120.0 + ys * 5.25 + xs * 0.5).astype(np.float32)
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            sizes: dict[str, int] = {}
            for comp in ("none", "zips", "zip"):
                p = td_p / f"depth_{comp}.exr"
                exr_io.write_exr(p, {"Z": z}, compression=comp, write_rec709=False)
                sizes[comp] = p.stat().st_size
                got = depth_exr.read_distances(p)
                self.assertEqual(got.dtype, np.float32)
                np.testing.assert_array_equal(got.view("<u4"), z.view("<u4"))
            # ZIP16 compresses realistic smooth depth + sky dramatically smaller than uncompressed.
            self.assertLess(sizes["zip"], sizes["none"] * 0.5)

            # Corrupt compressed payload must raise DepthExrError cleanly.
            bad = bytearray((td_p / "depth_zip.exr").read_bytes())
            bad[-4:] = b"\x00\xFF\x00\xFF"
            bad_p = td_p / "corrupt_zip.exr"
            bad_p.write_bytes(bytes(bad))
            with self.assertRaises(depth_exr.DepthExrError):
                depth_exr.read_distances(bad_p)


if __name__ == "__main__":
    unittest.main()
