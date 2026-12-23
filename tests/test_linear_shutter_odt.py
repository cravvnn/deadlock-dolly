"""Unit tests for W3-1: Pre-Tonemap Scene-Linear Weighted Shutter, ODT, and 600 Hz Players Shutter."""
from __future__ import annotations

import math
import struct
import tempfile
import unittest
from unittest import mock
from pathlib import Path

import numpy as np


class LinearShutterOdtTests(unittest.TestCase):
    def test_shutter_weights_sum_symmetric_and_centered_plan(self):
        from dolly import shutter

        for prof in shutter.PROFILES:
            for n in (4, 8, 16, 32):
                ws = shutter.weights(prof, n)
                self.assertEqual(len(ws), n)
                self.assertAlmostEqual(sum(ws), 1.0, places=6)
                for k in range(n):
                    self.assertGreater(ws[k], 0.0)
                    self.assertAlmostEqual(ws[k], ws[n - 1 - k], places=6)
        self.assertGreater(shutter.weight("bell", 3, 8), shutter.weight("bell", 0, 8) * 3.0)
        self.assertLess(shutter.weight("trapezoid", 0, 16), shutter.weight("trapezoid", 8, 16))

        p_fwd = shutter.plan(4, 180, "bell", centered=False)
        self.assertEqual((p_fwd.sub_steps, p_fwd.win_start, p_fwd.sharp), (8, 0, 2))
        p_ctr = shutter.plan(4, 180, "bell", centered=True)
        self.assertEqual((p_ctr.sub_steps, p_ctr.win_start, p_ctr.sharp, p_ctr.centered), (8, 2, 4, True))
        p_90 = shutter.plan(4, 90, "trapezoid", centered=True)
        self.assertEqual((p_90.sub_steps, p_90.win_start, p_90.sharp), (16, 6, 8))

    def test_players_600hz_admission_and_hdr_shutter_allowed(self):
        from dolly import aov_profile, shutter, video_export

        self.assertEqual(shutter.limit_samples(60, 1.0, 4, 180, max_engine_fps=600.0), 4)
        self.assertEqual(shutter.limit_samples(60, 1.0, 8, 180, max_engine_fps=600.0), 4)
        self.assertEqual(shutter.limit_samples(120, 1.0, 4, 180, max_engine_fps=600.0), 1)

        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "shot.mp4"
            # Beauty HDR + 8x 180deg weighted centered linear shutter is now ALLOWED!
            prof = aov_profile.AovProfile(
                beauty_hdr=True,
                shutter_linear=True,
                shutter_profile="bell",
                shutter_centered=True,
                odt_mode="agx",
                lut_shaper="agx_log",
            )
            opts = video_export.VideoOptions(
                out, codec="builtin", fixed_step=True, fps=60,
                shutter_samples=8, shutter_angle=180, aov_profile=prof,
            ).validated()
            self.assertEqual(opts.shutter_plan.profile, "bell")
            self.assertTrue(opts.shutter_plan.centered)

            # Players + 4x 180deg @ 60 FPS = 480 Hz (<= 600 Hz) ALLOWED!
            fake_ffmpeg = Path(td) / "ffmpeg.exe"
            fake_ffmpeg.write_bytes(b"")
            out_mkv = Path(td) / "shot_players.mkv"
            with mock.patch.object(video_export, "ffmpeg_encoder_names", return_value={"ffv1"}):
                opts_p_ok = video_export.VideoOptions(
                    out_mkv, codec="lossless", ffmpeg_path=fake_ffmpeg, fixed_step=True, fps=60,
                    layers=("players",), shutter_samples=4, shutter_angle=180,
                ).validated()
                self.assertEqual(opts_p_ok.shutter_samples, 4)

                # Players + 8x 180deg @ 60 FPS = 960 Hz (> 600 Hz) REJECTED with Players limit!
                with self.assertRaisesRegex(ValueError, "Players limit 600"):
                    video_export.VideoOptions(
                        out_mkv, codec="lossless", ffmpeg_path=fake_ffmpeg, fixed_step=True, fps=60,
                        layers=("players",), shutter_samples=8, shutter_angle=180,
                    ).validated()

    def test_players_fold_shutter_frames_preserves_hdr_and_alpha(self):
        from dolly import exr_io, player_layer, shutter

        w, h = 8, 8
        plan = shutter.plan(4, 180, "box", centered=True)  # sub_steps=8, win_start=2..5
        with tempfile.TemporaryDirectory() as td:
            bundle = Path(td) / "players.bin"
            # Write 8 sub-frames for 1 output frame:
            # Sub-frames 0,1,6,7 (outside centered window!) have 50.0 (must be ignored!)
            # Sub-frame 3 (inside window) has premultiplied linear (10.0, 2.0, 0.4, 0.8)
            # Sub-frames 2,4,5 (inside window) are transparent zero.
            with bundle.open("wb") as fh:
                for step in range(8):
                    arr = np.zeros((h, w, 4), dtype="<f2")
                    if step in (0, 1, 6, 7):
                        arr[:, :, :] = np.array([50.0, 50.0, 50.0, 1.0], dtype="<f2")
                    elif step == 3:
                        arr[:, :, :] = np.array([10.0, 2.0, 0.4, 0.8], dtype="<f2")
                    hdr = struct.pack("<8Q", player_layer.BUNDLE_MAGIC, w, h, 1, 1, 1, 0, 8)
                    fh.write(hdr)
                    fh.write(arr.tobytes())

            exr_dir = Path(td) / "players_hdr"
            manifest = player_layer.encode_bundle_exr(
                bundle, exr_dir, fps=60, compression="zip", shutter_plan=plan,
            )
            self.assertEqual(manifest["frames_written"], 1)
            self.assertGreater(manifest["max_luminance"], 2.4)
            exr = exr_io.read_exr(exr_dir / "frame_000001.exr")
            # Box 4 samples: 0.25 * (10.0, 2.0, 0.4, 0.8) == (2.5, 0.5, 0.1, 0.2)
            self.assertAlmostEqual(float(exr.channels["R"][0, 0]), 2.5, places=2)
            self.assertAlmostEqual(float(exr.channels["G"][0, 0]), 0.5, places=2)
            self.assertAlmostEqual(float(exr.channels["A"][0, 0]), 0.2, places=2)

    def test_wire_roundtrips_and_schema_v30_default_omission(self):
        from dolly import aov_profile, editor_dispatch, editor_wire, media_wire, path, wave2_wire

        # DLYPFX02 Pre-Tonemap Post-FX + ODT + LUT Shaper
        raw_pfx2 = wave2_wire.pack_post_fx_ext({
            "pre_tonemap_post_fx": True,
            "odt_mode": 1,
            "lut_shaper": 2,
        }, sequence=4)
        self.assertEqual(len(raw_pfx2), 64)
        dec = wave2_wire.unpack_post_fx_ext(raw_pfx2)
        self.assertTrue(dec["pre_tonemap_post_fx"])
        self.assertEqual(dec["odt_mode"], 1)
        self.assertEqual(dec["lut_shaper"], 2)

        # DLYAOV01 zero-EXR shutter block + DLYAOS01 shutter_linear_active
        prof = aov_profile.AovProfile(
            shutter_linear=True, shutter_profile="trapezoid", shutter_centered=True,
            odt_mode="aces", lut_shaper="acescct",
        )
        pkt = media_wire.pack_aov_command(2, **prof.shutter_aov_dict(pre_tonemap_post_fx=True))
        self.assertEqual(len(pkt), 1024)
        unpacked = media_wire.AOV_COMMAND.unpack(pkt)
        self.assertEqual(unpacked[3], 0)  # aov_mask == 0
        self.assertTrue(unpacked[4] & media_wire.AOV_FLAG_LINEAR_SHUTTER)
        self.assertTrue(unpacked[4] & media_wire.AOV_FLAG_CENTERED_SHUTTER)
        self.assertTrue(unpacked[4] & media_wire.AOV_FLAG_PRE_TONEMAP_POST_FX)
        self.assertEqual((unpacked[9], unpacked[10], unpacked[11]), (1, 2, 2))

        st_pkt = media_wire.AOV_STATUS.pack(
            b"DLYAOS01", 2, 1, 3, 1920, 1080, 10, 2, 1, 0, 1, 1, 2, 10, 5, 0,
            4.5, 0.1, 12, 0, 1, 0, 0, 0, 0, 0, b"ok".ljust(384, b"\0"),
        )
        st = media_wire.unpack_aov_status(st_pkt)
        self.assertTrue(st["shutter_linear_active"])

        # EditorConfig.flags bits 13..15 and 26..31
        cfg_bytes = editor_wire.pack_config(
            2, 0, 0, {
                "video_shutter_samples": 8,
                "video_shutter_angle": 180,
                "video_shutter_profile": "bell",
                "video_shutter_centered": True,
                "video_shutter_linear": True,
                "video_odt_mode": "agx",
                "video_aov_crypto_hero": True,
            },
        )
        flags = editor_wire.CONFIG.unpack(cfg_bytes)[9]
        self.assertEqual((flags >> 13) & 3, 2)
        self.assertEqual((flags >> 15) & 1, 1)
        self.assertEqual((flags >> 26) & 1, 1)
        self.assertEqual((flags >> 29) & 1, 1)
        self.assertEqual((flags >> 30) & 3, 1)

        # Schema v30 default omission vs emission
        p_v29 = path.Project(aov_profile=aov_profile.AovProfile(beauty_hdr=True))
        d_v29 = p_v29.to_dict()
        self.assertEqual(d_v29["version"], path.AOV_PROFILE_FORMAT_VERSION)
        self.assertNotIn("shutter_linear", d_v29["aov_profile"])

        p_v30 = path.Project(aov_profile=prof)
        d_v30 = p_v30.to_dict()
        self.assertEqual(d_v30["version"], path.CINEMA_CRAFT_FORMAT_VERSION)
        self.assertEqual(d_v30["aov_profile"]["odt_mode"], "aces")
        reloaded = path.Project.from_dict(d_v30)
        self.assertEqual(reloaded.aov_profile, prof)

        # editor_dispatch fields 11..15 + SetWave2PostFx op 7
        class Var:
            def __init__(self, v): self.v = v
            def get(self): return self.v
            def set(self, v): self.v = v

        class DummyApp:
            video_shutter_profile = Var("Box")
            video_shutter_centered = Var(False)
            video_shutter_linear = Var(False)
            video_odt_mode = Var("Deadlock")
            video_lut_shaper = Var("sRGB")
            _wave2_post_fx = wave2_wire.default_post_fx_ext()
            camera_tree = None
            key_tree = None
            busy = False
            def _selection_index(self, *_):
                return None

        app = DummyApp()
        editor_dispatch.dispatch(app, {"action": "set_video_aov", "value": 11 * 256 + 2, "pose": [0.0] * 7}, None, publish=lambda: None)
        editor_dispatch.dispatch(app, {"action": "set_video_aov", "value": 12 * 256 + 1, "pose": [0.0] * 7}, None, publish=lambda: None)
        editor_dispatch.dispatch(app, {"action": "set_video_aov", "value": 13 * 256 + 1, "pose": [0.0] * 7}, None, publish=lambda: None)
        editor_dispatch.dispatch(app, {"action": "set_video_aov", "value": 14 * 256 + 1, "pose": [0.0] * 7}, None, publish=lambda: None)
        editor_dispatch.dispatch(app, {"action": "set_video_aov", "value": 15 * 256 + 2, "pose": [0.0] * 7}, None, publish=lambda: None)
        self.assertEqual(app.video_shutter_profile.get(), "Bell")
        self.assertTrue(app.video_shutter_centered.get())
        self.assertTrue(app.video_shutter_linear.get())
        self.assertEqual(app.video_odt_mode.get(), "AgX")
        self.assertEqual(app.video_lut_shaper.get(), "ACEScct")

        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 7.0, "pose": [7.0, 1.0, 2.0, 1.0, 0.0, 0.0, 0.0]},
            None,
            publish=lambda: None,
        )
        self.assertTrue(app._wave2_post_fx["pre_tonemap_post_fx"])
        self.assertEqual(app._wave2_post_fx["odt_mode"], 2)
        self.assertEqual(app._wave2_post_fx["lut_shaper"], 1)


if __name__ == "__main__":
    unittest.main()
