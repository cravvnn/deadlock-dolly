"""Behavioral regression tests for Player Layer, Effects matte modes, layered
finalization, and Commit 1-3 runtime hardening.
"""
from __future__ import annotations

import builtins
import io
import json
from pathlib import Path
import struct
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import numpy as np

from dolly import (
    console,
    depth_exr,
    export_audit,
    layer_modes,
    media_wire,
    object_picker,
    player_encode,
    player_layer,
    player_pixels,
    replay_catalog,
    replay_stream,
    session_cleanup,
    video_export,
)
from dolly.object_model import PlacedObject
from dolly.path import Project
from dolly.ui.layer_pipeline import LayerPipeline
from dolly.video_export import VideoOptions


class PlayerPixelsTests(unittest.TestCase):
    def test_numpy_lut_and_semi_paths_match_scalar_fallback_bit_for_bit(self):
        rng = np.random.default_rng(2026)
        arr = np.zeros((2048, 4), dtype="<f2")
        # Opaque hero interior (uses 64 KiB float16 LUT fast path)
        arr[:800, 3] = 1.0
        arr[:800, :3] = rng.uniform(-0.25, 6.0, (800, 3)).astype("<f2")
        # Semi-transparent AA edge pixels (uses exact float64 unpremultiply path)
        arr[800:1600, 3] = rng.uniform(0.002, 0.998, 800).astype("<f2")
        arr[800:1600, :3] = rng.uniform(-0.1, 4.0, (800, 3)).astype("<f2")
        # Negative-zero alpha with NaN RGB must stay transparent (matches scalar)
        arr[1600:1800, 3] = np.float16(-0.0)
        arr[1600:1800, :3] = np.float16(np.nan)
        raw = arr.tobytes()

        fast = player_pixels.convert_rgba(raw)

        real_import = builtins.__import__

        def block_numpy(name, *args, **kwargs):
            if name == "numpy":
                raise ImportError("forced scalar fallback")
            return real_import(name, *args, **kwargs)

        with patch.object(builtins, "__import__", side_effect=block_numpy):
            scalar = player_pixels.convert_rgba(raw)
        self.assertEqual(fast, scalar)

    def test_rejects_truncated_and_invalid_alpha_or_color_and_honors_cancel(self):
        with self.assertRaises(ValueError):
            player_pixels.convert_rgba(b"\x00" * 7)
        for bad in (
            struct.pack("<4e", 0.5, 0.5, 0.5, -0.01),
            struct.pack("<4e", 0.5, 0.5, 0.5, 1.01),
            struct.pack("<4e", 0.5, 0.5, 0.5, float("nan")),
            struct.pack("<4e", float("nan"), 0.5, 0.5, 1.0),
            struct.pack("<4e", float("inf"), 0.5, 0.5, 0.5),
        ):
            with self.assertRaises(ValueError):
                player_pixels.convert_rgba(bad)
        with self.assertRaises(InterruptedError):
            player_pixels.convert_rgba(b"\x00" * 16, cancelled=lambda: True)


class PlayerLayerContractsTests(unittest.TestCase):
    def test_validate_engine_rate_and_dimension_bounds(self):
        self.assertAlmostEqual(player_layer.validate_engine_rate(60, 0.1), 600.0)
        with self.assertRaisesRegex(RuntimeError, "600"):
            player_layer.validate_engine_rate(120, 0.1)
        with tempfile.TemporaryDirectory(prefix="dolly-space-") as tmp:
            with self.assertRaises(RuntimeError):
                player_layer.check_capture_space(Path(tmp), 8193, 1080, 10)
            with self.assertRaises(RuntimeError):
                player_layer.check_capture_space(Path(tmp), 1920, 8193, 10)

    def test_capture_status_rejects_foreign_request_id_and_empty_frame_check(self):
        with tempfile.TemporaryDirectory(prefix="dolly-status-") as tmp:
            root = Path(tmp)
            player_layer.begin_capture(root, 48, 10)
            req = player_layer.capture_request_id(root)
            (root / player_layer.STATUS_NAME).write_text(f"complete\nrequest {req}\n", encoding="ascii")
            self.assertTrue(player_layer.capture_status(root, request_id=req).startswith("complete"))
            self.assertEqual(player_layer.capture_status(root, request_id="0" * 32), "")

            # Empty scene frame (draws == 0) must reject non-zero pixels and accept zeros.
            bundle = root / player_layer.BUNDLE_NAME
            header = struct.pack("<8Q", player_layer.BUNDLE_MAGIC, 2, 2, 0, 0, 0, 0, 8)
            bundle.write_bytes(header + b"\x00" * (2 * 2 * 8))
            frames = list(player_layer.iter_frames(bundle))
            self.assertEqual(len(frames), 1)
            bundle.write_bytes(header + b"\x00" * 31 + b"\x01")
            with self.assertRaisesRegex(RuntimeError, "unexpected pixels"):
                list(player_layer.iter_frames(bundle))

    def test_resource_policy_bounds_and_cleanup_filenames(self):
        bg_threads, bg_prio = player_encode.resource_policy("Background")
        bal_threads, bal_prio = player_encode.resource_policy("Balanced")
        fast_threads, fast_prio = player_encode.resource_policy("Fast")
        self.assertGreaterEqual(bg_threads, 1)
        self.assertLessEqual(bg_threads, bal_threads)
        self.assertLessEqual(bal_threads, fast_threads)
        self.assertEqual(bal_prio, 0)
        self.assertEqual(fast_prio, 0)
        with self.assertRaises(ValueError):
            player_encode.resource_policy("Turbo")
        for name in ("dolly_owner_start.txt.tmp", "dolly_owner_stop.txt.tmp", "dolly_owner_status.txt.tmp"):
            self.assertIn("cvar_unlocker/bin/win64/" + name, session_cleanup.GENERATED_FILES)
        self.assertIn("effects", export_audit._LAYERS)
        self.assertIn("sky", export_audit._LAYERS)


class LayerModesAndFinalizationTests(unittest.TestCase):
    def test_matte_cvars_lock_auto_exposure_and_restore_idempotently(self):
        self.assertIn("mat_tonemap_force_rate", layer_modes.LayerModesMixin.MATTE_CVARS)
        sent = []
        values = {
            "r_effects_bloom": "r_effects_bloom = 1",
            "r_post_bloom": "r_post_bloom = 1",
            "r_post_bloom_strength": "r_post_bloom_strength = 0.5",
            "mat_tonemap_force_rate": "mat_tonemap_force_rate = 1",
            "r_citadel_snow": "r_citadel_snow = -1",
            "citadel_snow_footstep_material_enable": "citadel_snow_footstep_material_enable = 1",
        }

        class DummyController(layer_modes.LayerModesMixin):
            def _request(self, cmd, **_kw):
                sent.append(cmd)
                if cmd in values:
                    return values[cmd]
                return ""

        ctrl = DummyController()
        ctrl.begin_matte_layer()
        self.assertTrue(any("mat_tonemap_force_rate 0" in cmd for cmd in sent))
        self.assertTrue(any("r_citadel_snow 0" in cmd for cmd in sent))
        count_after_first = len(sent)
        ctrl.begin_matte_layer()  # Idempotent when already active
        self.assertEqual(len(sent), count_after_first)
        ctrl.end_matte_layer()
        self.assertTrue(any("mat_tonemap_force_rate 1" in cmd for cmd in sent))
        self.assertTrue(any("r_citadel_snow -1" in cmd for cmd in sent))
        self.assertIsNone(ctrl._matte_cvar_restore)
        self.assertIsNone(ctrl._snow_cvar_restore)

    def test_media_wire_effects_plates_and_players_full_resolution(self):
        for plate_name, code in (("effects_black", 4), ("effects_white", 5)):
            packed = media_wire.pack_command(
                2, "start_video", path="C:/take/effects.mp4",
                fixed_step=True, white_clear=(plate_name == "effects_white"),
                plate=plate_name, clean_world_plate=True,
            )
            reserved = media_wire.COMMAND.unpack(packed)[6]
            self.assertEqual((reserved >> 7) & 7, code)
            self.assertEqual(bool(reserved & (1 << 4)), plate_name == "effects_white")
            self.assertTrue(bool(reserved & (1 << 10)))
        with self.assertRaises(ValueError):
            media_wire.pack_command(2, "start_video", path="C:/take/x.mp4", plate="invalid_plate")
        with tempfile.TemporaryDirectory(prefix="dolly-opts-") as tmp:
            fake_ffmpeg = Path(tmp) / "ffmpeg.exe"
            fake_ffmpeg.write_bytes(b"MZ")
            with patch.object(video_export, "ffmpeg_supports_encoder", return_value=True, create=True), \
                    patch.object(video_export.encoder_select, "probe_encoders", return_value={"libx264"}, create=True), \
                    patch.object(video_export.encoder_select, "ffmpeg_has_encoder", return_value=True, create=True):
                opts = VideoOptions(Path(tmp) / "clip.mp4", codec="h264_nvenc", ffmpeg_path=fake_ffmpeg,
                                    fixed_step=True, layers=("players",), full_resolution=False)
                # Patch encoder availability probe on the module regardless of helper name
                with patch.object(video_export.encoder_select, "ffmpeg_encoders", return_value={"h264_nvenc"}, create=True):
                    validated = opts.validated()
                self.assertTrue(validated.full_resolution)

    def test_layer_pipeline_is_active_defers_sidecar_finalization_until_last_pass(self):
        from dolly.gui import DollyApp

        with tempfile.TemporaryDirectory(prefix="dolly-layered-sidecar-") as tmp:
            take_path = Path(tmp) / "shot_01.mp4"
            take_folder = take_path.with_suffix("")
            take_folder.mkdir()
            (take_folder / "shot.json").write_text('{"format":"deadlock-dolly-shot"}\n', encoding="utf-8")

            pipe = LayerPipeline(
                base_capture=SimpleNamespace(path=take_path, layers=("effects",)),
                queue=[("effects", "black"), ("effects", "white")],
            )
            # Color pass finishes -> pipeline stays active
            self.assertTrue(pipe.completed({"state": "completed"}))
            self.assertTrue(pipe.is_active())
            # Effects black pass finishes -> completed() is False, but is_active() is STILL True!
            pipe.active_take = pipe.queue.pop(0)
            self.assertFalse(pipe.completed({"state": "completed"}))
            self.assertTrue(pipe.is_active())
            self.assertTrue((take_folder / "shot.json").is_file())

            # Only when _finalize_layered_take runs at pipeline end should shot.json be cleaned up
            logs = []
            app = SimpleNamespace(
                _take_sidecar_policy=(False, False, None),
                video_export=SimpleNamespace(output_path=take_path, _layer_folder=take_folder),
                _log=logs.append,
                _audit_finished_layers=lambda _base: None,
            )
            DollyApp._finalize_layered_take(app, pipe.base_capture)
            self.assertFalse((take_folder / "shot.json").is_file())

    def test_toggle_hero_prop_inherits_character_include_in_players(self):
        from dolly import hero_props
        model = "models/heroes_staging/abrams/abrams.vmdl_c"
        identity = next(i for i in range(len(hero_props.HERO_PROPS))
                        if hero_props.can_hold(model, i))
        for include in (True, False):
            proj = Project()
            char = PlacedObject(
                library_id=object_picker.STOCK_PROP_ID,
                model=model,
                position=[0.0, 0.0, 0.0],
                angles=[0.0, 0.0, 0.0],
                kind="prop",
                name="Abrams",
                uid=1,
                include_in_players=include,
            )
            proj.objects = [char]
            updated, added = object_picker.toggle_hero_prop(proj, 0, identity)
            self.assertTrue(added)
            self.assertEqual(len(updated.objects), 2)
            self.assertEqual(updated.objects[1].include_in_players, include)

    def test_controller_stop_propagates_reset_layer_modes_error(self):
        from dolly.controller import Controller

        messages = []
        ctrl = Controller.__new__(Controller)
        ctrl._op_lock = threading.RLock()
        ctrl._state_lock = threading.RLock()
        ctrl._state = {"playing": True}
        ctrl._session = None
        ctrl._replay_header = None
        ctrl._stage_map = None
        ctrl._fast = None
        ctrl._console = SimpleNamespace(is_connected=True)
        ctrl._alive = lambda: True
        ctrl._halt = lambda **_kw: None
        ctrl._restore_playback_settings = lambda: None
        ctrl._restore_game_ui_settings = lambda: None
        ctrl._restore = {}
        ctrl._look_restore = {}
        ctrl._ae_lock_restore = {}
        ctrl._playback_restore = {}
        ctrl._game_ui_restore = {}
        ctrl._replay_hud_restore = {}
        ctrl._demo_speed_changed = False
        ctrl._speed_owned = False
        ctrl._speed = 1.0
        ctrl.end_matte_layer = lambda: None
        ctrl.reset_layer_modes = lambda: (_ for _ in ()).throw(RuntimeError("sc_setclassflags refused"))
        ctrl._message = lambda msg, **kw: messages.append(msg)

        ctrl.stop()
        self.assertTrue(messages)
        self.assertIn("Scene classes could not be restored", messages[-1])
        self.assertIn("sc_setclassflags refused", messages[-1])


class RuntimeHardeningTests(unittest.TestCase):
    def test_depth_exr_contiguous_fast_path_and_non_contiguous_fallback(self):
        w, h = 16, 8
        with tempfile.TemporaryDirectory(prefix="dolly-exr-") as tmp:
            def build_exr(extra_gap=0):
                hdr = bytearray(b"v/1\x01\x02\x00\x00\x00")
                def attr(name, kind, payload):
                    hdr.extend(name.encode() + b"\0" + kind.encode() + b"\0" + struct.pack("<i", len(payload)) + payload)
                attr("channels", "chlist", b"Z\0" + struct.pack("<i4B2i", 2, 0, 0, 0, 0, 1, 1) + b"\0")
                attr("compression", "compression", b"\x00")
                attr("dataWindow", "box2i", struct.pack("<4i", 0, 0, w - 1, h - 1))
                attr("lineOrder", "lineOrder", b"\x00")
                hdr.append(0)
                first_off = len(hdr) + h * 8
                stride = 8 + w * 4 + extra_gap
                for y in range(h):
                    hdr.extend(struct.pack("<Q", first_off + y * stride))
                expected = np.arange(w * h, dtype=np.float32).reshape(h, w) + 1.5
                for y in range(h):
                    hdr.extend(struct.pack("<2i", y, w * 4))
                    hdr.extend(expected[y].astype("<f4").tobytes())
                    if extra_gap:
                        hdr.extend(b"\x00" * extra_gap)
                return bytes(hdr), expected

            p_contig = Path(tmp) / "contig.exr"
            raw_c, exp_c = build_exr(0)
            p_contig.write_bytes(raw_c)
            np.testing.assert_array_equal(depth_exr.read_distances(p_contig), exp_c)

            p_gap = Path(tmp) / "gapped.exr"
            raw_g, exp_g = build_exr(4)
            p_gap.write_bytes(raw_g)
            np.testing.assert_array_equal(depth_exr.read_distances(p_gap), exp_g)

    def test_ring_view_closed_raises_instead_of_dereferencing_null(self):
        rv = replay_stream.RingView.__new__(replay_stream.RingView)
        rv._ring_lock = threading.RLock()
        rv.address = 0
        rv._handle = None
        rv.capacity = 4096
        with self.assertRaisesRegex(replay_stream.ReplayStreamError, "closed"):
            rv.header()
        with self.assertRaisesRegex(replay_stream.ReplayStreamError, "closed"):
            rv.field("version")
        with self.assertRaisesRegex(replay_stream.ReplayStreamError, "closed"):
            rv.read(0, 16)

    def test_console_compiled_error_text(self):
        self.assertIsNone(console.error_text("Playing back demo: 'match.dem' at tick 100\n"))
        self.assertEqual(console.error_text("Unknown command: foo_bar\n"), "Unknown command: foo_bar")
        self.assertEqual(console.error_text("[Net] Error: bad state\n"), "[Net] Error: bad state")

    def test_replay_catalog_collate_nocase_search(self):
        import sqlite3
        with tempfile.TemporaryDirectory(prefix="dolly-cat-") as tmp:
            db_path = Path(tmp) / "catalog.sqlite"
            cat = replay_catalog.ReplayCatalog(db_path)
            try:
                conn = sqlite3.connect(db_path)
                try:
                    conn.execute(
                        "INSERT INTO demos(sha256, demo_path, demo_name, size_bytes, mtime_ns, "
                        "match_id, map_name, duration_s, tick_rate, total_ticks, event_source, indexed_utc) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        ("a" * 64, "C:/replays/match.dem", "match.dem", 1234, 1, "999",
                         "dl_midtown", 120.0, 60.0, 7200, "indexer", "2026-12-16T00:00:00Z"),
                    )
                    conn.execute(
                        "INSERT INTO moments(demo_sha256, kind, tick, time_s, hero, player_name, description, score) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
                        ("a" * 64, "Kill", 1200, 20.0, "Haze", "Cravvnn", "double kill", 1.0),
                    )
                    conn.commit()
                finally:
                    conn.close()
                hits = cat.search_moments(hero="HAZE", kind="kill", map_name="DL_MIDTOWN")
                self.assertEqual(len(hits), 1)
                self.assertEqual(hits[0].hero, "Haze")
            finally:
                cat.close()

    def test_player_layer_parent_offset_parsing_and_marker(self):
        schema_text = (
            "  0  48  CGameSceneNode  m_pOwner   CEntityInstance* (layout)\n"
            "  0  56  CGameSceneNode  m_pParent  CGameSceneNode*  (layout)\n"
        )
        self.assertEqual(player_layer.parse_owner_offset(schema_text), 48)
        self.assertEqual(player_layer.parse_parent_offset(schema_text), 56)
        self.assertIsNone(player_layer.parse_parent_offset("no parent field here"))
        req = "a" * 32
        marker_with_parent = player_layer.marker_text(48, 120, 816, fps=60, request_id=req, parent_offset=56)
        self.assertIn(" players 48 816 parent 56 fps 60 request " + req, marker_with_parent)
        marker_without_parent = player_layer.marker_text(48, 120, 816, fps=60, request_id=req)
        self.assertIn(" players 48 816 fps 60 request " + req, marker_without_parent)
        self.assertNotIn(" parent ", marker_without_parent)
        with self.assertRaises(ValueError):
            player_layer.marker_text(48, 120, 816, fps=60, request_id=req, parent_offset=4)
        with tempfile.TemporaryDirectory(prefix="dolly-parent-marker-") as tmp:
            deploy = Path(tmp) / "deploy"
            scratch = Path(tmp) / "scratch"
            deploy.mkdir()
            scratch.mkdir()
            marker = player_layer.begin_capture(
                deploy, 48, 60, 816, fps=60, speed=0.5,
                scratch_root=scratch, output=Path(tmp) / "out" / "players.mov",
                parent_offset=56,
            )
            raw = marker.read_text(encoding="ascii")
            self.assertTrue(raw.startswith("color-sequence-v4 0 60 players 48 816 parent 56 fps 60 request "))
            self.assertIn(" speed 0.5 scratch ", raw)


if __name__ == "__main__":
    unittest.main()
