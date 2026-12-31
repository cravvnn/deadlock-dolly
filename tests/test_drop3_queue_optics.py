"""Drop 3 unit & contract tests (C4-3, C4-4, C2-1, C2-2):
- Crash-safe Render Queue WAL, PID-liveness-gated crash recovery, 4-copy
  corrupt quarantine, spec_sha256 external-edit reconciliation, DAG ordering,
  and Tk-free ControllerQueueRunner.
- DLYQUE01 4 KiB wire pack/unpack + Actions 264..269 dispatch.
- DLYOPT01 256 B Media SHM free-tail wire pack/unpack (0 B kMediaMappingBytes growth).
- Zero-relaunch off-axis tiled 4K/8K/16K planner, Lanczos-3 2x SSAA, AO overlap
  cosine cross-fade band stitching (<512 MB RAM), and True-Lens HDR still accumulation.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import numpy as np

from dolly import cli_render, editor_wire, media_wire, native_bridge, object_wire, path
from dolly import optical_still_wire as owire
from dolly import render_queue as rq
from dolly import render_queue_wire as qwire
from dolly import recording_session as rs
from dolly import screenshot, tiled_still


def _make_shot(folder: Path, name: str) -> Path:
    proj = path.Project(
        name=name,
        start_tick=100,
        tick_rate=64.0,
        keyframes=[
            path.Keyframe(0.0, 0, 0, 0, 0, 0, 0),
            path.Keyframe(1.0, 100, 0, 0, 0, 0, 0),
        ],
    )
    out = folder / f"{name}.dolly.json"
    proj.save(out)
    return out


class TestDrop3RenderQueueAndWal(unittest.TestCase):
    def test_wire_sizes_and_actions(self):
        self.assertEqual(object_wire.SCENE_RENDER_QUEUE_OFFSET, 2338816)
        self.assertEqual(object_wire.SCENE_RENDER_QUEUE_MAPPING_BYTES, 2342912)
        self.assertEqual(native_bridge.MAPPING_BYTES, 2531328)
        self.assertEqual(media_wire.MAPPING_BYTES, 12288)
        self.assertEqual(owire.WIRE_OFFSET, 7216)
        self.assertLessEqual(owire.WIRE_OFFSET + owire.WIRE_SIZE, media_wire.STATUS_OFFSET)
        self.assertEqual(editor_wire.LAST_ACTION, 287)
        from dolly.editor_actions import ACTION_ORDER
        action_names = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(len(action_names), 288)
        self.assertEqual(action_names[264], "render_queue_add_current")
        self.assertEqual(action_names[265], "render_queue_pause_resume")
        self.assertEqual(action_names[266], "render_queue_skip_job")
        self.assertEqual(action_names[267], "render_queue_retry_job")
        self.assertEqual(action_names[268], "render_queue_cancel_all")
        self.assertEqual(action_names[269], "set_optical_still_config")

    def test_dlyque01_wire_roundtrip(self):
        row = qwire.QueueRowSnapshot(
            item_id="shot-001",
            state="running",
            kind="film_shot",
            mode="stage",
            attempt=1,
            progress=0.5,
            active=True,
            can_skip=True,
            label="Midtown push",
            summary="60fps auto +depth",
        )
        snap = qwire.QueueWireSnapshot(
            queue_state="running",
            flags=qwire.FLAG_CAN_PAUSE | qwire.FLAG_CAN_SKIP | qwire.FLAG_CAN_CANCEL,
            total_count=2,
            completed_count=1,
            active_index=0,
            active_progress=0.5,
            wal_generation=4,
            active_label="Midtown push",
            status_line="1/2 done",
            rows=(row,),
        )
        raw = qwire.pack_queue_snapshot(snap, sequence=6)
        self.assertEqual(len(raw), qwire.WIRE_SIZE)
        dec = qwire.unpack_queue_snapshot(raw)
        self.assertTrue(dec["available"])
        self.assertEqual(dec["queue_state"], "running")
        self.assertEqual(len(dec["rows"]), 1)
        self.assertEqual(dec["rows"][0]["mode"], "stage")
        self.assertAlmostEqual(dec["rows"][0]["progress"], 0.5, places=3)

    def test_crash_recovery_pid_liveness_and_partial_cleanup(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            s1 = _make_shot(root, "shot1")
            s2 = _make_shot(root, "shot2")
            out1 = root / "out1.mp4"
            out2 = root / "out2.mp4"
            state_path = root / "queue.json.state.json"

            specs = [
                rq.QueueItemSpec("a", s1, out1, "Shot 1"),
                rq.QueueItemSpec("b", s2, out2, "Shot 2", depends_on=("a",)),
            ]
            eng = rq.RenderQueueEngine(specs, state_path=state_path)
            eng.mark_preparing("a")
            eng.mark_running("a", output_dir=str(out1.with_suffix("")))
            eng.update_progress("a", completed_pass="depth", force_persist=True)

            # Create a partial video artifact AND a completed depth artifact.
            partial = out1.with_name(out1.stem + ".partial.mp4")
            partial.write_bytes(b"half-encoded")
            take_dir = out1.with_suffix("")
            take_dir.mkdir(parents=True, exist_ok=True)
            part_exr = take_dir / "00000001.exr.part"
            part_exr.write_bytes(b"partial-exr")
            done_depth = take_dir / "depth.mov"
            done_depth.write_bytes(b"completed-depth")

            # Simulate another PID in the WAL still alive -> MUST refuse and preserve partials!
            wal = json.loads(state_path.read_text(encoding="utf-8"))
            wal["runner_pid"] = 999999
            state_path.write_text(json.dumps(wal), encoding="utf-8")
            with self.assertRaises(rq.ActiveRunnerConflictError):
                rq.RenderQueueEngine(specs, state_path=state_path, pid_alive_fn=lambda _p: True)
            self.assertTrue(partial.exists(), "Active runner conflict must NEVER delete partials")

            # Now old PID is dead -> crash recovery cleans partials, keeps completed depth,
            # enters paused_after_crash (never auto-resumes).
            recovered = rq.RenderQueueEngine(specs, state_path=state_path, pid_alive_fn=lambda _p: False)
            self.assertEqual(recovered.status, "paused_after_crash")
            self.assertEqual(recovered.items["a"].status, "paused_crash")
            self.assertEqual(recovered.items["a"].checkpoint.completed_passes, ["depth"])
            self.assertFalse(partial.exists())
            self.assertFalse(part_exr.exists())
            self.assertTrue(done_depth.exists(), "Completed pass artifacts must be preserved")

            # Runner must NOT auto-run while paused_after_crash.
            called: list[str] = []
            runner = rs.ControllerQueueRunner(recovered, lambda spec, **_kw: called.append(spec.item_id) or {"state": "completed"})
            runner.run_all()
            self.assertEqual(called, [])

            # Explicit resume unlocks execution in DAG order.
            recovered.resume()
            rc = runner.run_all()
            self.assertEqual(rc, 0)
            self.assertEqual(called, ["a", "b"])
            self.assertEqual(recovered.status, "completed")

    def test_corrupt_wal_quarantine_prunes_to_4_and_spec_reconciliation(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            s1 = _make_shot(root, "shot1")
            out1 = root / "out1.mp4"
            out1.write_bytes(b"keep-existing-output")
            state_path = root / "q.json.state.json"
            specs = [rq.QueueItemSpec("a", s1, out1, "Shot 1")]

            for _ in range(6):
                state_path.write_text("{corrupt json", encoding="utf-8")
                eng = rq.RenderQueueEngine(specs, state_path=state_path)
                self.assertEqual(eng.status, "idle")
                self.assertIsNotNone(eng.quarantined_state)
            corrupts = list(root.glob("q.json.state.corrupt-*.json"))
            self.assertLessEqual(len(corrupts), rq.MAX_CORRUPT_COPIES)
            self.assertTrue(out1.exists(), "Quarantine must never delete output files")

            # Mark completed, then modify spec externally -> reconciles to pending.
            eng.mark_preparing("a")
            eng.mark_completed("a")
            specs_edited = [rq.QueueItemSpec("a", s1, out1, "Shot 1", fps=120)]
            eng2 = rq.RenderQueueEngine(specs_edited, state_path=state_path)
            self.assertEqual(eng2.items["a"].status, "pending")

    def test_cli_render_v2_manifest_and_dag_validation(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            s1 = _make_shot(root, "s1")
            s2 = _make_shot(root, "s2")
            qpath = root / "queue.json"
            qpath.write_text(json.dumps({
                "format": "dolly-render-queue",
                "version": 2,
                "name": "Night batch",
                "defaults": {"fps": 60, "max_retries": 2},
                "items": [
                    {"id": "part-1", "kind": "film_shot", "shot": str(s1), "output": str(root / "p1.mp4")},
                    {"id": "stitch", "kind": "film_stitch", "shot": str(s2), "output": str(root / "final.mp4"), "depends_on": ["part-1"]},
                ],
            }), encoding="utf-8")
            q = cli_render.load_queue_manifest(qpath)
            self.assertEqual(len(q.items), 2)
            self.assertEqual(q.items[1].depends_on, ("part-1",))
            self.assertEqual(q.items[0].max_retries, 2)


class TestDrop3OpticalAndTiledStills(unittest.TestCase):
    def test_dlyopt01_wire_roundtrip(self):
        cfg = tiled_still.optical_config_for_true_lens_still(samples=32, aperture_fstop=1.8, blades=7)
        raw = owire.pack_optical_still(cfg, sequence=4)
        self.assertEqual(len(raw), owire.WIRE_SIZE)
        dec = owire.unpack_optical_still(raw)
        self.assertEqual(dec.mode, "still_optical_hdr")
        self.assertEqual(dec.optical_samples, 32)
        self.assertEqual(dec.sharp_index, 16)
        self.assertEqual(dec.blades, 7)
        self.assertAlmostEqual(dec.aperture_fstop, 1.8, places=4)

    def test_zero_relaunch_tiled_grid_stitch_and_ssaa_seam_free(self):
        self.assertEqual(screenshot.MAX_DIMENSION, 16384)
        # 16K plan on a 1920x1080 window keeps every rendered tile <= 1920x1080!
        tiles_16k = tiled_still.plan_tile_grid(15360, 8640, 1920, 1080, ssaa=1, ao_overlap=True)
        self.assertGreater(len(tiles_16k), 16)
        for t in tiles_16k:
            self.assertEqual((t.render_w, t.render_h), (1920, 1080))
            self.assertGreaterEqual(t.pad_l, tiled_still.MIN_CROP_PX)

        # Stitch a synthetic continuous gradient across a 2x2 tiled 4K canvas (with AO cross-fade)
        # and verify ZERO tile-seam discontinuity and valid EXR + PNG output!
        tiles = tiled_still.plan_tile_grid(1280, 720, 800, 500, ssaa=2, ao_overlap=True)
        full_w, full_h = tiles[0].full_w, tiles[0].full_h

        def synth_tile(ts: tiled_still.TileSpec) -> np.ndarray:
            xs = (np.arange(ts.render_w, dtype=np.float32) + ts.origin_x) / float(full_w)
            ys = (np.arange(ts.render_h, dtype=np.float32) + ts.origin_y) / float(full_h)
            gx, gy = np.meshgrid(np.clip(xs, 0.0, 1.0), np.clip(ys, 0.0, 1.0))
            return np.stack([gx * 1.5, gy * 1.2, 0.25 + 0.5 * gx * gy], axis=-1).astype(np.float32)

        with tempfile.TemporaryDirectory() as td:
            out = tiled_still.write_tiled_still_outputs(
                tiles,
                synth_tile,
                Path(td),
                target_w=1280,
                target_h=720,
                ssaa=2,
                write_exr=True,
                camera_metadata={"fov": 90.0},
            )
            self.assertTrue(out["png"].is_file() and out["png"].stat().st_size > 1000)
            self.assertTrue(out["exr"].is_file() and out["exr"].stat().st_size > 1000)
            self.assertTrue(out["camera_json"].is_file())
            from dolly import exr_io
            hdr = exr_io.read_exr(out["exr"])
            self.assertEqual((hdr.width, hdr.height), (1280, 720))
            # Check vertical & horizontal gradients are completely smooth across tile seams.
            r_ch = hdr.channels["R"].astype(np.float32)
            g_ch = hdr.channels["G"].astype(np.float32)
            max_step_x = float(np.max(np.abs(np.diff(r_ch[360, 10:-10]))))
            max_step_y = float(np.max(np.abs(np.diff(g_ch[10:-10, 640]))))
            self.assertLess(max_step_x, 0.02, f"Visible horizontal tile seam: max_step_x={max_step_x}")
            self.assertLess(max_step_y, 0.02, f"Visible vertical tile seam: max_step_y={max_step_y}")
            rgb = exr_io.read_exr_rgb(out["exr"])
            self.assertEqual(rgb.shape, (720, 1280, 3))

    def test_true_lens_hdr_still_accumulator(self):
        with tempfile.TemporaryDirectory() as td:
            frames = [np.full((64, 96, 3), 0.5 + 0.1 * i, dtype=np.float32) for i in range(16)]
            exr_p, png_p = tiled_still.accumulate_linear_still(frames, Path(td))
            self.assertTrue(exr_p.is_file() and png_p.is_file())
            from dolly import exr_io
            hdr = exr_io.read_exr(exr_p)
            self.assertAlmostEqual(float(hdr.channels["R"][32, 48]), 1.25, places=2)

    def test_red_team_queue_retry_bound_cycle_manifest_and_dispatch(self):
        from dolly import cli_render, editor_dispatch
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            shot = _make_shot(root, "s1")
            # AttemptsBounded: failed item with max_retries=0 refuses retry_item.
            sp = rq.QueueItemSpec(
                item_id="a1",
                shot_path=shot,
                output_path=root / "a1.mp4",
                shot_name="A1",
                max_retries=0,
            )
            eng = rq.RenderQueueEngine([sp], state_path=root / "q.state.json")
            eng.mark_preparing("a1")
            eng.mark_running("a1")
            eng.mark_failed("a1", "boom")
            self.assertFalse(eng.retry_item("a1"))

            # CLI manifest cycle detection + save_queue_manifest roundtrip.
            saved_manifest = cli_render.save_queue_manifest(root / "saved_queue.json", [sp])
            loaded = cli_render.load_queue_manifest(saved_manifest)
            self.assertEqual(len(loaded.items), 1)
            cyc_path = root / "cycle_queue.json"
            cyc_path.write_text(
                json.dumps({
                    "format": cli_render.QUEUE_FORMAT,
                    "version": 2,
                    "items": [
                        {"id": "x", "shot": str(shot), "output": str(root / "x.mp4"), "depends_on": ["y"]},
                        {"id": "y", "shot": str(shot), "output": str(root / "y.mp4"), "depends_on": ["x"]},
                    ],
                }),
                encoding="utf-8",
            )
            with self.assertRaises(cli_render.ValidationError):
                cli_render.load_queue_manifest(cyc_path)

            # Action 264..268 dispatch does not raise NameError for editor_publication.
            class _Var:
                def __init__(self): self.v = ""
                def set(self, v): self.v = v
            class _App:
                def __init__(self):
                    self.render_queue_engine = eng
                    self.status_text = _Var()
            app = _App()
            published = []
            editor_dispatch._dispatch_render_queue_action(
                app,
                "render_queue_cancel_all",
                {"action": "render_queue_cancel_all", "value": 0.0, "pose": [0.0]*7},
                None,
                lambda: published.append(True),
            )
            self.assertTrue(published)

    def test_screenshot_output_directory_creates_export_folder_and_respects_mode(self):
        from types import SimpleNamespace
        from dolly import screenshot_ui, video_export

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            export_dir = root / "custom_exports"
            mp4 = export_dir / "shot_01.mp4"
            app = SimpleNamespace(
                video_path=SimpleNamespace(get=lambda: str(mp4)),
                status_text=SimpleNamespace(set=lambda _s: None),
            )
            resolved = screenshot_ui._output_directory(app)
            self.assertEqual(resolved, export_dir)
            self.assertTrue(export_dir.is_dir())

            # Sidecar cleanup: finalize_take_sidecar removes .mp4.shot.json when disabled.
            sidecar = Path(str(mp4) + ".shot.json")
            sidecar.write_text('{"ok": true}', encoding="utf-8")
            res_off = video_export.finalize_take_sidecar(mp4, keep_timing_sidecar=False)
            self.assertIsNone(res_off.get("timing_sidecar"))
            self.assertFalse(sidecar.exists())
            # And keeps it under metadata/ when explicitly enabled.
            sidecar.write_text('{"ok": true}', encoding="utf-8")
            res_on = video_export.finalize_take_sidecar(mp4, keep_timing_sidecar=True)
            kept = res_on.get("timing_sidecar")
            self.assertIsNotNone(kept)
            self.assertTrue(kept.exists())
            self.assertEqual(kept.parent.name, "metadata")

            # Clean screenshot PNG writer regression (must pass row iterator, not 1-tuple blob,
            # and preserve linear->sRGB uint8 values without double-scaling to white).
            import struct
            import zlib
            from unittest.mock import patch
            import numpy as np
            from dolly import tiled_still

            out_png = export_dir / "clean_still.png"
            fake_lin = np.full((12, 16, 3), 0.25, dtype=np.float32)
            ctrl = SimpleNamespace(_native_bridge=lambda: object())
            with patch.object(tiled_still, "_capture_live_linear_frame", return_value=(fake_lin, (16, 12))):
                res = tiled_still.capture_clean_screenshot(ctrl, out_png, ffmpeg_path=root / "ffmpeg.exe")
            self.assertEqual(res["width"], 16)
            self.assertEqual(res["height"], 12)
            self.assertTrue(out_png.is_file())
            raw_png = out_png.read_bytes()
            self.assertEqual(raw_png[:8], b"\x89PNG\r\n\x1a\n")
            ihdr_w, ihdr_h, depth, color_type = struct.unpack(">IIBB", raw_png[16:26])
            self.assertEqual((ihdr_w, ihdr_h, depth, color_type), (16, 12, 8, 2))
            pos = 8
            idat = bytearray()
            while pos < len(raw_png):
                length, ctype = struct.unpack(">I4s", raw_png[pos:pos + 8])
                if ctype == b"IDAT":
                    idat.extend(raw_png[pos + 8:pos + 8 + length])
                pos += 12 + length
            rows = zlib.decompress(bytes(idat))
            self.assertEqual(len(rows), 12 * (1 + 16 * 3))
            # Filter byte 0, first pixel RGB ~137 (sRGB(0.25) * 255), never 255 white.
            self.assertEqual(rows[0], 0)
            self.assertAlmostEqual(rows[1], 137, delta=2)

            # PPM P6 decoder (zero-PIL path for frozen Windows EXE).
            ppm_bytes = b"P6\n# comment\n2 2\n255\n" + bytes([
                10, 20, 30, 40, 50, 60,
                70, 80, 90, 100, 110, 120,
            ])
            decoded = tiled_still._decode_ppm_rgb(ppm_bytes)
            self.assertEqual(decoded.shape, (2, 2, 3))
            self.assertEqual(tuple(int(x) for x in decoded[0, 0]), (10, 20, 30))
            self.assertEqual(tuple(int(x) for x in decoded[1, 1]), (100, 110, 120))
            # Ensure tiled_still.py has zero PIL imports (frozen EXE does not bundle Pillow).
            src_text = (Path(__file__).resolve().parents[1] / "dolly" / "tiled_still.py").read_text(encoding="utf-8")
            self.assertNotIn("from PIL", src_text)
            self.assertNotIn("import PIL", src_text)

    def test_render_queue_rejects_unplayable_shot_and_waits_for_playback_start(self):
        from types import SimpleNamespace
        from dolly import render_queue_gui, recording_session
        from dolly.path import Project

        # 1. add_current rejects 0- or 1-keyframe project cleanly instead of queuing a 0-frame failure.
        errors = []
        status = []
        fake_app = SimpleNamespace(
            project=Project(name="EmptyShot", keyframes=[]),
            status_text=SimpleNamespace(set=status.append),
            _error=lambda title, exc: errors.append((title, str(exc))),
        )
        actions = render_queue_gui.build_render_queue_actions(fake_app)
        actions.add_current()
        self.assertEqual(len(errors), 1)
        self.assertIn("2 camera keyframes", errors[0][1])

        # 2. RecordingSession does not prematurely stop when video state is "recording"
        # before controller reports playing=True (fixes 0-frame race).
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            shot = _make_shot(root, "race_shot")
            spec = rq.QueueItemSpec(
                item_id="r1",
                shot_path=shot,
                output_path=root / "r1.mp4",
                shot_name="RaceShot",
            )
            polls = [
                # Poll 1: recorder entered "recording" BEFORE playback thread flipped playing=True!
                ({"state": "recording", "frames_written": 0}, {"playing": False}),
                # Poll 2: playback starts and writes frames.
                ({"state": "recording", "frames_written": 15}, {"playing": True}),
                # Poll 3: playback finishes cleanly.
                ({"state": "recording", "frames_written": 60}, {"playing": False}),
            ]
            idx = {"i": 0}
            stopped_at = []

            class _FakeExport:
                _layer_folder = None
                def start(self, *a, **kw):
                    pass
                def status(self):
                    return polls[min(idx["i"], len(polls) - 1)][0]
                def stop(self, cancel=False):
                    stopped_at.append((idx["i"], cancel))
                    return {"state": "completed", "frames_written": 60}

            class _FakeCtrl:
                def status(self):
                    cur = polls[min(idx["i"], len(polls) - 1)][1]
                    idx["i"] += 1
                    return cur
                def play(self, *a, **kw):
                    pass
                def stop(self):
                    pass

            sess = recording_session.RecordingSession(_FakeCtrl(), _FakeExport(), poll_interval_s=0.01)
            res = sess.execute_item(spec)
            self.assertEqual(res["state"], "completed")
            # Must NOT stop on poll 0 (index 1); must stop only on poll 2 (index 3) after playing=True->False.
            self.assertEqual(stopped_at, [(3, False)])


class TestKeyframedOpticalDof(unittest.TestCase):
    def test_dlyodkf1_wire_layout_roundtrip_and_evaluation(self):
        from dolly import optical_dof as odof_mod

        self.assertEqual(odof_mod.KEYFRAMES_WIRE_OFFSET, 2329216)
        self.assertEqual(odof_mod.KEYFRAMES_WIRE_BYTES, 920)
        self.assertLessEqual(
            odof_mod.KEYFRAMES_WIRE_OFFSET + odof_mod.KEYFRAMES_WIRE_BYTES,
            object_wire.SCENE_CONSTRAINTS_OFFSET + object_wire.SCENE_CONSTRAINTS_PAGE_BYTES,
        )

        dof = odof_mod.OpticalDof(enabled=True)
        dof = dof.upsert_keyframe(1.0, focus_distance=1600.0, aperture_fstop=2.0,
                                  focal_length_mm=85.0, max_coc_px=28.0, easing="linear")
        dof = dof.upsert_keyframe(0.0, focus_distance=100.0, aperture_fstop=1.4,
                                  focal_length_mm=50.0, max_coc_px=20.0, easing="linear")
        self.assertEqual([k.time for k in dof.keyframes], [0.0, 1.0])

        raw = dof.pack_keyframes_wire(sequence=4)
        self.assertEqual(len(raw), odof_mod.KEYFRAMES_WIRE_BYTES)
        unpacked = odof_mod.OpticalDof.unpack_keyframes_wire(raw)
        self.assertEqual(len(unpacked), 2)
        self.assertAlmostEqual(unpacked[0].focus_distance, 100.0, places=3)
        self.assertAlmostEqual(unpacked[1].focus_distance, 1600.0, places=3)

        # Geometric focus midpoint sqrt(100 * 1600) == 400 in; linear aperture == 1.7.
        mid = dof.evaluate_at(0.5)
        self.assertAlmostEqual(mid.focus_distance, 400.0, places=2)
        self.assertAlmostEqual(mid.aperture_fstop, 1.7, places=3)
        self.assertAlmostEqual(mid.focal_length_mm, 67.5, places=2)
        self.assertAlmostEqual(mid.max_coc_px, 24.0, places=2)

        # Hold easing holds key 0 until key 1.
        dof_hold = dof.set_keyframe_easing(0.0, "hold")
        self.assertAlmostEqual(dof_hold.evaluate_at(0.8).focus_distance, 100.0, places=3)
        # Ease-in vs ease-out asymmetry at u=0.25.
        ein = dof.set_keyframe_easing(0.0, "ease_in").evaluate_at(0.25)
        eout = dof.set_keyframe_easing(0.0, "ease_out").evaluate_at(0.25)
        self.assertLess(ein.focus_distance, eout.focus_distance)

        # Project JSON roundtrip & omission when cleared.
        proj = path.Project(name="DofKeyTest", optical_dof=dof)
        saved = proj.to_dict()
        self.assertIn("optical_dof", saved)
        self.assertEqual(len(saved["optical_dof"]["keyframes"]), 2)
        loaded = path.Project.from_dict(saved)
        self.assertEqual(loaded.optical_dof, dof)

        cleared = dof.clear_keyframes().updated(enabled=False)
        self.assertEqual(cleared.keyframes, ())
        self.assertNotIn("keyframes", cleared.to_dict())
        self.assertEqual(odof_mod.OPTICAL_DOF_DEFAULT.to_dict(), {})

    def test_editor_dispatch_ops_12_to_15_and_click_to_focus_autokey(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch, optical_dof as odof_mod, viewport_pick

        class _Var:
            def __init__(self, v=""):
                self.v = v
            def get(self):
                return self.v
            def set(self, v):
                self.v = v

        written = []
        class _FakeBridge:
            def configure_optical_dof(self, cfg):
                written.append(cfg)

        proj = path.Project(name="DofDispatch", optical_dof=odof_mod.OpticalDof(enabled=True))
        undo_history = []
        dirty = []
        app = SimpleNamespace(
            project=proj,
            controller=SimpleNamespace(_stage_map=None, sync_optical_dof_suppression=lambda _on: None),
            status_text=_Var(),
            shot_time=_Var(1.25),
            _anim_playhead=0.0,
            _record_undo=lambda: undo_history.append(proj.optical_dof),
            _mark_dirty=lambda: dirty.append(True),
        )
        bridge = _FakeBridge()

        # op 12: upsert keyframes at 0.0s and 2.0s
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 12.0,
             "pose": [12.0, 0.0, 120.0, 1.8, 85.0, 28.0, 0.0]},
            bridge, publish=lambda: None,
        )
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 12.0,
             "pose": [12.0, 2.0, 1200.0, 2.8, 50.0, 20.0, 1.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(len(app.project.optical_dof.keyframes), 2)
        self.assertEqual(len(written), 2)
        self.assertEqual(len(undo_history), 2)

        # op 15: change easing of key at 0.0s to ease_out (3)
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 15.0,
             "pose": [15.0, 0.0, 3.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(app.project.optical_dof.keyframes[0].easing, "ease_out")

        # Click-to-Focus on a 3D surface while keyframed auto-keys at Replay shot_time (1.25s)!
        raw_val = viewport_pick.INTENT_DOF_FOCUS_TARGET | (viewport_pick.KIND_WORLD_SURFACE << 8)
        viewport_pick.handle_pick_commit(
            app,
            {"value": float(raw_val), "pose": [0.0, 0.0, 0.0, 480.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(len(app.project.optical_dof.keyframes), 3)
        mid_k = app.project.optical_dof.keyframes[1]
        self.assertAlmostEqual(mid_k.time, 1.25, places=3)
        self.assertAlmostEqual(mid_k.focus_distance, 480.0, places=2)

        # op 16: atomically retime middle keyframe from 1.25s -> 1.60s
        undo_before_retime = len(undo_history)
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 16.0,
             "pose": [16.0, 1.25, 1.60, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(len(undo_history), undo_before_retime + 1)
        self.assertAlmostEqual(app.project.optical_dof.keyframes[1].time, 1.60, places=3)
        self.assertAlmostEqual(app.project.optical_dof.keyframes[1].focus_distance, 480.0, places=2)

        # op 13: delete middle key at 1.60s
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 13.0,
             "pose": [13.0, 1.60, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(len(app.project.optical_dof.keyframes), 2)

        # op 14: clear all keyframes
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 14.0,
             "pose": [14.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=lambda: None,
        )
        self.assertEqual(app.project.optical_dof.keyframes, ())


if __name__ == "__main__":
    unittest.main()
