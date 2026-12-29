"""Drop 5 Track B tests (C4-5 & C4-6): Multi-Shot `.dlyfilm`, FFmpeg xfade/concat,
OTIO/EDL, `DLYFLM01` wire, Render Queue + RecordingSession DAG, and FilmStripPanel.

Zero PIL/Pillow imports anywhere.
"""
from __future__ import annotations

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import tkinter as tk
import unittest

from dolly import film as film_mod
from dolly import film_export
from dolly import film_gui
from dolly import film_wire as fwire
from dolly import path as path_mod
from dolly import recording_session as rs
from dolly import render_queue as rq
from dolly.ffmpeg_run import run_ffmpeg


def _make_shot_file(folder: Path, name: str, duration_s: float = 2.0) -> tuple[Path, path_mod.Project]:
    proj = path_mod.Project(
        name=name,
        start_tick=100,
        tick_rate=64.0,
        keyframes=[
            path_mod.Keyframe(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
            path_mod.Keyframe(float(duration_s), 120.0, 40.0, 10.0, 0.0, 15.0, 0.0),
        ],
    )
    out = folder / f"{name}.dolly.json"
    proj.save(out)
    return out, proj


def _synth_mp4(
    ffmpeg: Path,
    dest: Path,
    *,
    duration_s: float = 0.6,
    with_audio: bool = True,
    color: str = "blue",
    fps: int = 30,
    size: str = "160x96",
) -> Path:
    cmd = [
        str(ffmpeg),
        "-hide_banner",
        "-loglevel",
        "error",
        "-y",
        "-f",
        "lavfi",
        "-i",
        f"testsrc=duration={duration_s}:size={size}:rate={fps}",
    ]
    if with_audio:
        cmd += [
            "-f",
            "lavfi",
            "-i",
            f"sine=frequency=440:sample_rate=48000:duration={duration_s}",
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            "-c:a",
            "aac",
            "-b:a",
            "128k",
            "-shortest",
        ]
    else:
        cmd += ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-an"]
    cmd.append(str(dest))
    res = run_ffmpeg(cmd, timeout=30.0)
    if res.returncode != 0 or not dest.is_file():
        raise RuntimeError(f"Failed to synthesize MP4 {dest}: {res.stderr}")
    return dest


class TestFilmModelAndPreflight(unittest.TestCase):
    def test_zero_pil_imports(self):
        self.assertNotIn("PIL", sys.modules)

    def test_atomic_save_load_and_duplicate_key_rejection(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            s1_path, s1_proj = _make_shot_file(root, "opener", duration_s=4.0)
            s2_path, s2_proj = _make_shot_file(root, "stage_hero", duration_s=3.0)
            demo = root / "match.dem"
            demo.write_bytes(b"PBDEMS2\x00")

            shot1 = film_mod.film_shot_from_project(
                s1_proj, s1_path, demo_path=demo, shot_id="shot-opener"
            )
            shot2 = film_mod.film_shot_from_project(
                s2_proj,
                s2_path,
                stage_map="dl_midtown",
                shot_id="shot-stage",
                transition_in="dissolve",
                transition_duration_s=0.5,
                audio_gain=0.8,
            )
            self.assertEqual(shot1.mode, "replay")
            self.assertEqual(shot2.mode, "stage")

            film = film_mod.Film(
                name="Midtown Edit",
                fps=60,
                resolution="1920x1080",
                codec="auto",
                output_path=str(root / "midtown_edit.mp4"),
                shots=[shot1, shot2],
            )
            film_file = root / "midtown.dlyfilm"
            film_mod.save_film(film, film_file)
            loaded = film_mod.load_film(film_file)
            self.assertEqual(loaded.name, "Midtown Edit")
            self.assertEqual(loaded.fps, 60)
            self.assertEqual(len(loaded.shots), 2)
            self.assertEqual(loaded.shots[1].transition_in, "dissolve")
            self.assertAlmostEqual(loaded.shots[1].transition_duration_s, 0.5)

            # Duplicate JSON key must be rejected by _unique_object.
            dup_file = root / "dup.dlyfilm"
            dup_file.write_text(
                '{"format":"dolly-film","version":1,"name":"A","name":"B","shots":[]}',
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                film_mod.load_film(dup_file)

    def test_strict_path_validation_and_overlap_math(self):
        with self.assertRaises(ValueError):
            film_mod.FilmShot(shot_id="bad1", shot_path="../escape.dolly.json", duration_s=2.0)
        with self.assertRaises(ValueError):
            film_mod.FilmShot(shot_id="bad2", shot_path="shot\x00.dolly.json", duration_s=2.0)
        with self.assertRaises(ValueError):
            film_mod.FilmShot(shot_id="bad3", shot_path="shot\n.dolly.json", duration_s=2.0)

        # Overlap validation: 2.0s shot + 1.0s shot -> limit is min(2, 1) * 0.5 = 0.5s (strict <).
        s1 = film_mod.FilmShot(shot_id="s1", shot_path="s1.dolly.json", duration_s=4.0, trim_in_s=0.5, trim_out_s=3.5)
        s2 = film_mod.FilmShot(
            shot_id="s2",
            shot_path="s2.dolly.json",
            duration_s=2.0,
            transition_in="dissolve",
            transition_duration_s=0.5,
        )
        s3 = film_mod.FilmShot(
            shot_id="s3",
            shot_path="s3.dolly.json",
            duration_s=2.0,
            transition_in="wipeleft",
            transition_duration_s=0.4,
        )
        film = film_mod.Film(name="CutMath", shots=[s1, s2, s3])
        film_mod.validate_film(film)

        # s1 eff=3.0 [0.0..3.0], s2 eff=2.0 overlap=0.5 [2.5..4.5], s3 eff=2.0 overlap=0.4 [4.1..6.1]
        cps = film.cut_points()
        self.assertEqual(len(cps), 3)
        self.assertEqual(cps[0], ("s1", 0.0, 3.0, "cut", 0.0))
        self.assertEqual(cps[1], ("s2", 2.5, 4.5, "dissolve", 0.5))
        self.assertEqual(cps[2], ("s3", 4.1, 6.1, "wipeleft", 0.4))
        self.assertAlmostEqual(film.total_duration_s(), 6.1, places=5)

        # Equal to half of shorter shot (1.0s on 2.0s shot) MUST fail validation.
        bad_s2 = film_mod.FilmShot(
            shot_id="s2",
            shot_path="s2.dolly.json",
            duration_s=2.0,
            transition_in="dissolve",
            transition_duration_s=1.0,
        )
        bad_film = film_mod.Film(name="BadOverlap", shots=[s1, bad_s2])
        with self.assertRaises(ValueError):
            film_mod.validate_film(bad_film)

        # Clamp helper stays strictly below limit.
        clamped = film_mod.clamp_transition_duration_s(s1, bad_s2, 1.5)
        self.assertGreater(clamped, 0.0)
        self.assertLess(clamped, 1.0)

    def test_mutations_and_preflight_checks(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ok_shot, ok_proj = _make_shot_file(root, "good", duration_s=3.0)
            corrupt_shot = root / "corrupt.dolly.json"
            corrupt_shot.write_text("{not-json", encoding="utf-8")
            missing_shot = root / "does_not_exist.dolly.json"
            missing_demo = root / "missing.dem"

            f = film_mod.Film(name="PreflightTest")
            film_mod.add_shot(
                f,
                film_mod.film_shot_from_project(ok_proj, ok_shot, demo_path=missing_demo, shot_id="s-ok-missing-dem"),
            )
            film_mod.add_shot(
                f,
                film_mod.FilmShot(shot_id="s-corrupt", shot_path=str(corrupt_shot), duration_s=2.0),
            )
            film_mod.add_shot(
                f,
                film_mod.FilmShot(
                    shot_id="s-custom-map",
                    shot_path=str(ok_shot),
                    mode="stage",
                    stage_map="my_custom_arena",
                    duration_s=3.0,
                ),
            )
            film_mod.add_shot(
                f,
                film_mod.FilmShot(shot_id="s-missing", shot_path=str(missing_shot), duration_s=2.0),
            )

            report = film_mod.preflight_film(f, base_dir=root, staged_custom_map=None)
            self.assertFalse(report.ok)
            codes = {i.code for i in report.issues}
            self.assertIn("missing_demo_file", codes)
            self.assertIn("unreadable_shot_project", codes)
            self.assertIn("unmounted_custom_map", codes)
            self.assertIn("missing_shot_file", codes)
            self.assertIn("s-custom-map", report.missing_shot_ids)

            # Move / update / remove helpers work cleanly.
            self.assertTrue(film_mod.move_shot(f, "s-custom-map", -1))
            self.assertEqual(f.shots[1].shot_id, "s-custom-map")
            film_mod.remove_shot(f, "s-corrupt")
            film_mod.remove_shot(f, "s-missing")
            film_mod.remove_shot(f, "s-ok-missing-dem")

            # Once custom map is staged, preflight succeeds!
            report_ok = film_mod.preflight_film(f, base_dir=root, staged_custom_map="my_custom_arena")
            self.assertTrue(report_ok.ok, report_ok.error_messages())


class TestFilmWireContract(unittest.TestCase):
    def test_dlyflm01_roundtrip_and_malformed_rejection(self):
        self.assertEqual(fwire.WIRE_OFFSET, 2375680)
        self.assertEqual(fwire.WIRE_PAGE_BYTES, 8192)
        self.assertEqual(fwire.HEADER_STRUCT.size, 172)
        self.assertEqual(fwire.ROW_STRUCT.size, 124)
        self.assertEqual(fwire.WIRE_SIZE, 2156)

        film = film_mod.Film(
            name="Night Film",
            shots=[
                film_mod.FilmShot(shot_id="r1", shot_path="r1.dolly.json", label="Midtown Replay", mode="replay", demo_path="a.dem", duration_s=4.2),
                film_mod.FilmShot(
                    shot_id="s1",
                    shot_path="s1.dolly.json",
                    label="Hideout Stage",
                    mode="stage",
                    stage_map="dl_hideout",
                    duration_s=3.5,
                    transition_in="wipeleft",
                    transition_duration_s=0.4,
                ),
            ],
        )
        snap = fwire.build_film_wire_snapshot(film, active_shot_id="s1", dirty=True)
        raw = fwire.pack_film_snapshot(snap, sequence=10)
        self.assertEqual(len(raw), fwire.WIRE_SIZE)

        dec = fwire.unpack_film_snapshot(raw)
        self.assertTrue(dec["available"])
        self.assertEqual(dec["sequence"], 10)
        self.assertTrue(dec["has_film"])
        self.assertTrue(dec["dirty"])
        self.assertTrue(dec["can_export"])
        self.assertEqual(dec["shot_count"], 2)
        self.assertEqual(dec["active_index"], 1)
        self.assertEqual(dec["film_name"], "Night Film")
        self.assertEqual(len(dec["rows"]), 2)
        self.assertEqual(dec["rows"][0]["mode"], "replay")
        self.assertEqual(dec["rows"][0]["detail"], "a.dem")
        self.assertEqual(dec["rows"][1]["mode"], "stage")
        self.assertEqual(dec["rows"][1]["transition"], "wipeleft")
        self.assertTrue(dec["rows"][1]["active"])
        self.assertEqual(dec["rows"][1]["transition_ms"], 400)
        self.assertEqual(dec["rows"][1]["duration_ds"], 35)

        # Zeroed page returns available=False
        self.assertFalse(fwire.unpack_film_snapshot(bytes(fwire.WIRE_SIZE))["available"])

        # Odd seqlock sequence rejected
        bad_seq = bytearray(raw)
        struct.pack_into("<I", bad_seq, 8, 11)
        with self.assertRaises(ValueError):
            fwire.unpack_film_snapshot(bytes(bad_seq))

        # Bad magic rejected
        bad_magic = bytearray(raw)
        bad_magic[0:4] = b"NOPE"
        with self.assertRaises(ValueError):
            fwire.unpack_film_snapshot(bytes(bad_magic))

        # Unknown flag bit rejected
        bad_flags = bytearray(raw)
        struct.pack_into("<I", bad_flags, 16, 0xFF)
        with self.assertRaises(ValueError):
            fwire.unpack_film_snapshot(bytes(bad_flags))

        # Invalid row transition rejected
        bad_row = bytearray(raw)
        bad_row[fwire.HEADER_STRUCT.size + 5] = 99
        with self.assertRaises(ValueError):
            fwire.unpack_film_snapshot(bytes(bad_row))

        # Verify C++ header mirrors exact constants and does not reference kMappingBytes yet.
        hpp = (Path(__file__).resolve().parents[1] / "native" / "include" / "dolly_film_wire.hpp").read_text(
            encoding="utf-8"
        )
        self.assertIn("2375680", hpp)
        self.assertIn("8192", hpp)
        self.assertIn("sizeof(WireHeader) == 172", hpp)
        self.assertIn("sizeof(WireRow) == 124", hpp)
        self.assertIn("sizeof(WireBlock) == 2156", hpp)
        self.assertIn("offsetof(WireBlock, sequence) == 8", hpp)
        self.assertNotIn("kMappingBytes", hpp)


class TestOtioEdlAndRealFfmpegStitch(unittest.TestCase):
    def test_otio_and_edl_exporters(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            film = film_mod.Film(
                name="Showreel",
                fps=60,
                shots=[
                    film_mod.FilmShot(shot_id="intro01", shot_path="a.dolly.json", label="Intro", duration_s=3.0),
                    film_mod.FilmShot(
                        shot_id="push02",
                        shot_path="b.dolly.json",
                        label="Mid Push",
                        mode="stage",
                        stage_map="dl_midtown",
                        duration_s=2.5,
                        transition_in="dissolve",
                        transition_duration_s=0.5,
                        audio_gain=0.0,
                    ),
                ],
            )
            clips = [root / "001_intro01.mp4", root / "002_push02.mp4"]
            otio_path = film_export.export_otio(film, clips, root / "showreel.otio", fps=60)
            edl_path = film_export.export_edl(film, clips, root / "showreel.edl", fps=60)

            otio = json.loads(otio_path.read_text(encoding="utf-8"))
            self.assertEqual(otio["OTIO_SCHEMA"], "Timeline.1")
            self.assertEqual(otio["tracks"]["OTIO_SCHEMA"], "Stack.1")
            tracks = otio["tracks"]["children"]
            self.assertEqual([t["kind"] for t in tracks], ["Video", "Audio"])
            v_children = tracks[0]["children"]
            self.assertEqual([c["OTIO_SCHEMA"] for c in v_children], ["Clip.2", "Transition.1", "Clip.2"])
            self.assertEqual(v_children[1]["transition_type"], "SMPTE_Dissolve")
            self.assertEqual(v_children[1]["in_offset"]["value"] + v_children[1]["out_offset"]["value"], 30.0)
            self.assertEqual(v_children[2]["metadata"]["dolly"]["stage_map"], "dl_midtown")
            self.assertEqual(v_children[0]["media_reference"]["OTIO_SCHEMA"], "ExternalReference.1")

            edl_text = edl_path.read_text(encoding="utf-8")
            self.assertIn("TITLE: Showreel", edl_text)
            self.assertIn("FCM: NON-DROP FRAME", edl_text)
            self.assertIn("AA/V  C        00:00:00:00 00:00:03:00 00:00:00:00 00:00:03:00", edl_text)
            self.assertIn("V     D    030 00:00:00:00 00:00:02:30 00:00:02:30 00:00:05:00", edl_text)
            self.assertIn("* FROM CLIP NAME: 001_intro01.mp4", edl_text)
            self.assertIn("* FROM CLIP NAME: 002_push02.mp4", edl_text)

    def test_real_ffmpeg_concat_copy_and_xfade_mixed_audio_anullsrc(self):
        try:
            ffmpeg = film_export.resolve_stitch_ffmpeg()
        except RuntimeError:
            self.skipTest("No FFmpeg binary available on this machine")

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            c_audio_1 = _synth_mp4(ffmpeg, root / "clip_audio_1.mp4", duration_s=0.6, with_audio=True)
            c_audio_2 = _synth_mp4(ffmpeg, root / "clip_audio_2.mp4", duration_s=0.6, with_audio=True)
            c_silent = _synth_mp4(ffmpeg, root / "clip_silent.mp4", duration_s=0.6, with_audio=False)

            # 1. All-cuts fast path: lossless concat stream copy (-c copy).
            concat_out = root / "stitched_cuts.mp4"
            res_copy = film_export.stitch_film_outputs(
                [c_audio_1, c_audio_2],
                concat_out,
                fps=30,
                codec="libx264",
                ffmpeg_path=ffmpeg,
                export_otio=True,
                export_edl=True,
            )
            self.assertEqual(res_copy["state"], "completed")
            self.assertEqual(res_copy["stitch_mode"], "concat_copy")
            self.assertTrue(concat_out.is_file() and concat_out.stat().st_size > 1000)
            self.assertFalse(concat_out.with_name("stitched_cuts.partial.mp4").exists())
            info_copy = film_export.probe_clip_media(concat_out, ffmpeg_path=ffmpeg)
            self.assertTrue(info_copy.has_video)
            self.assertTrue(info_copy.has_audio)
            self.assertGreater(info_copy.duration_s, 1.0)

            # 2. Mixed audio + silent clip with dissolve xfade -> MUST synthesize anullsrc cleanly!
            xfade_out = root / "stitched_dissolve.mp4"
            res_xfade = film_export.stitch_film_outputs(
                [
                    {"path": c_audio_1, "transition_in": "cut", "transition_duration_s": 0.0, "audio_gain": 1.0},
                    {"path": c_silent, "transition_in": "dissolve", "transition_duration_s": 0.2, "audio_gain": 1.0},
                ],
                xfade_out,
                fps=30,
                codec="libx264",
                ffmpeg_path=ffmpeg,
                export_otio=True,
                export_edl=True,
            )
            self.assertEqual(res_xfade["state"], "completed")
            self.assertEqual(res_xfade["stitch_mode"], "xfade_reencode")
            self.assertTrue(xfade_out.is_file() and xfade_out.stat().st_size > 1000)
            self.assertTrue(Path(res_xfade["otio_path"]).is_file())
            self.assertTrue(Path(res_xfade["edl_path"]).is_file())
            info_xfade = film_export.probe_clip_media(xfade_out, ffmpeg_path=ffmpeg)
            self.assertTrue(info_xfade.has_video)
            self.assertTrue(info_xfade.has_audio)
            # 0.6 + 0.6 - 0.2 = 1.0s
            self.assertGreater(info_xfade.duration_s, 0.85)
            self.assertLess(info_xfade.duration_s, 1.2)

            # 3. Cancelled stitch cleans partial and writes no final output.
            cancel = threading.Event()
            cancel.set()
            cancel_out = root / "cancelled.mp4"
            res_cancel = film_export.stitch_film_outputs(
                [c_audio_1, c_silent],
                cancel_out,
                fps=30,
                ffmpeg_path=ffmpeg,
                cancel_event=cancel,
            )
            self.assertEqual(res_cancel["state"], "cancelled")
            self.assertFalse(cancel_out.exists())


class _FakeVideoExport:
    def __init__(self, ffmpeg: Path):
        self.ffmpeg = ffmpeg
        self._state = "idle"
        self._frames = 0
        self._opts = None

    def start(self, options, project=None, frozen=False):
        self._opts = options
        self._state = "recording"
        self._frames = 10
        # Synthesize a real playable tiny MP4 at options.path so terminal film_stitch can stitch it!
        _synth_mp4(self.ffmpeg, Path(options.path), duration_s=0.5, with_audio=(options.fps > 0), fps=30)

    def status(self):
        return {"state": "completed", "frames_written": self._frames}

    def stop(self, cancel=False):
        self._state = "cancelled" if cancel else "completed"
        return {"state": self._state, "frames_written": self._frames}


class _FakeController:
    def __init__(self):
        self.switches: list[dict] = []
        self.played: list[str] = []

    def switch_session_for_shot(self, *, target_mode, demo_path=None, stage_map=None, cancel_event=None):
        self.switches.append({
            "target_mode": target_mode,
            "demo_path": str(demo_path) if demo_path else None,
            "stage_map": stage_map,
        })

    def play(self, project, window=None):
        self.played.append(project.name)

    def stop(self):
        pass

    def status(self):
        return {"playing": False, "shot_finished": True}


class TestFilmQueueAndRecordingSessionE2E(unittest.TestCase):
    def test_film_dag_hotswitch_wal_recovery_and_stitch_order(self):
        try:
            ffmpeg = film_export.resolve_stitch_ffmpeg()
        except RuntimeError:
            self.skipTest("No FFmpeg binary available on this machine")

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            s1_path, s1_proj = _make_shot_file(root, "replay_shot", duration_s=2.0)
            s2_path, s2_proj = _make_shot_file(root, "stage_shot", duration_s=2.0)
            demo = root / "game1.dem"
            demo.write_bytes(b"PBDEMS2\x00")

            film = film_mod.Film(
                name="ReplayToStage",
                fps=30,
                codec="libx264",
                shots=[
                    film_mod.film_shot_from_project(s1_proj, s1_path, demo_path=demo, shot_id="sh1"),
                    film_mod.film_shot_from_project(
                        s2_proj,
                        s2_path,
                        stage_map="dl_hideout",
                        shot_id="sh2",
                        transition_in="dissolve",
                        transition_duration_s=0.2,
                    ),
                ],
            )
            final_mp4 = root / "final_film.mp4"
            state_path = root / "film_queue.json.state.json"

            engine = rq.RenderQueueEngine.from_film(
                film,
                output_path=final_mp4,
                state_path=state_path,
                export_otio=True,
                export_edl=True,
                pid_alive_fn=lambda _p: False,
            )
            self.assertEqual(len(engine.order), 3)
            shot1_id, shot2_id, stitch_id = engine.order
            self.assertEqual(engine.specs[shot1_id].kind, "film_shot")
            self.assertEqual(engine.specs[shot2_id].kind, "film_shot")
            self.assertEqual(engine.specs[stitch_id].kind, "film_stitch")
            self.assertEqual(engine.specs[stitch_id].depends_on, (shot1_id, shot2_id))

            # Execute shot 1, then simulate crash while shot 2 was running!
            ctrl = _FakeController()
            vexp = _FakeVideoExport(ffmpeg)
            session = rs.RecordingSession(ctrl, vexp, ffmpeg_path=ffmpeg, poll_interval_s=0.01)

            engine.mark_preparing(shot1_id)
            engine.mark_running(shot1_id)
            res1 = session.execute_item(engine.specs[shot1_id])
            self.assertEqual(res1["state"], "completed")
            engine.mark_completed(shot1_id, output_final=res1["output_path"])
            self.assertEqual(len(ctrl.switches), 1)
            self.assertEqual(ctrl.switches[0]["target_mode"], "replay")
            self.assertEqual(ctrl.switches[0]["demo_path"], str(demo.resolve()))

            # Simulate crash during shot 2 with dead runner PID and partial file.
            engine.mark_preparing(shot2_id)
            engine.mark_running(shot2_id)
            partial2 = engine.specs[shot2_id].output_path.with_name(
                engine.specs[shot2_id].output_path.stem + ".partial.mp4"
            )
            partial2.parent.mkdir(parents=True, exist_ok=True)
            partial2.write_bytes(b"corrupt-partial")
            wal = json.loads(state_path.read_text(encoding="utf-8"))
            wal["runner_pid"] = 999999
            state_path.write_text(json.dumps(wal), encoding="utf-8")

            # Reload engine from WAL -> recovers cleanly, skips completed shot 1!
            specs = film_export.compile_film_to_queue_specs(
                film, output_path=final_mp4, export_otio=True, export_edl=True
            )
            recovered = rq.RenderQueueEngine(specs, state_path=state_path, pid_alive_fn=lambda _p: False)
            self.assertEqual(recovered.status, "paused_after_crash")
            self.assertEqual(recovered.items[shot1_id].status, "completed")
            self.assertEqual(recovered.items[shot2_id].status, "paused_crash")
            self.assertFalse(partial2.exists())

            # Explicit resume finishes shot 2 (Stage switch) and then terminal film_stitch!
            ctrl2 = _FakeController()
            vexp2 = _FakeVideoExport(ffmpeg)
            session2 = rs.RecordingSession(ctrl2, vexp2, ffmpeg_path=ffmpeg, poll_interval_s=0.01)
            executed_order: list[str] = []

            def _wrapped_exec(spec, **kw):
                executed_order.append(spec.item_id)
                return session2.execute_item(spec, **kw)

            recovered.resume()
            runner = rs.ControllerQueueRunner(recovered, _wrapped_exec)
            rc = runner.run_all()
            self.assertEqual(rc, 0)
            self.assertEqual(executed_order, [shot2_id, stitch_id])
            self.assertEqual(recovered.status, "completed")
            self.assertEqual(len(ctrl2.switches), 1)
            self.assertEqual(ctrl2.switches[0]["target_mode"], "stage")
            self.assertEqual(ctrl2.switches[0]["stage_map"], "dl_hideout")
            self.assertTrue(final_mp4.is_file() and final_mp4.stat().st_size > 1000)
            self.assertTrue(final_mp4.with_suffix(".otio").is_file())
            self.assertTrue(final_mp4.with_suffix(".edl").is_file())


class TestFilmStripPanelSmoke(unittest.TestCase):
    def test_film_strip_panel_controls_and_callbacks(self):
        try:
            root = tk.Tk()
            root.withdraw()
        except tk.TclError:
            self.skipTest("Tk display unavailable")
        try:
            with tempfile.TemporaryDirectory() as td:
                folder = Path(td)
                s1, p1 = _make_shot_file(folder, "shot_a", duration_s=3.0)
                s2, p2 = _make_shot_file(folder, "shot_b", duration_s=2.5)
                film = film_mod.Film(
                    name="Desktop Strip",
                    shots=[
                        film_mod.film_shot_from_project(p1, s1, shot_id="a1"),
                        film_mod.film_shot_from_project(p2, s2, stage_map="dl_midtown", shot_id="b2"),
                    ],
                )
                jumped: list[str] = []
                queued: list[str] = []
                panel = film_gui.FilmStripPanel(
                    root,
                    film=film,
                    film_path=folder / "strip.dlyfilm",
                    callbacks=film_gui.FilmStripCallbacks(
                        on_jump_to_shot=lambda sh: jumped.append(sh.shot_id),
                        on_queue_and_stitch=lambda flm, _p: queued.append(flm.name),
                    ),
                )
                panel.pack(fill="both", expand=True)
                root.update_idletasks()

                self.assertEqual(panel.badge_var.get(), "Preflight OK")
                self.assertEqual(len(panel.tree.get_children()), 2)
                panel.tree.selection_set("b2")
                panel._on_jump()
                self.assertEqual(jumped, ["b2"])

                panel.transition_var.set("dissolve")
                panel.transition_dur_var.set("0.50")
                panel._on_apply_transition()
                self.assertEqual(panel.film.get_shot("b2").transition_in, "dissolve")

                panel._on_queue_stitch()
                self.assertEqual(queued, ["Desktop Strip"])
                self.assertIsNotNone(panel.export_pack_btn)
                self.assertIsNotNone(panel.import_pack_btn)
        finally:
            root.destroy()


class TestFilmPackPortableBundle(unittest.TestCase):
    def test_export_and_import_film_pack_roundtrip(self):
        import zipfile

        with tempfile.TemporaryDirectory() as src_td, tempfile.TemporaryDirectory() as dst_td:
            src_root = Path(src_td)
            dst_root = Path(dst_td) / "unpacked"
            s1_path, s1_proj = _make_shot_file(src_root, "opener", duration_s=3.5)
            s2_path, s2_proj = _make_shot_file(src_root, "hero_stage", duration_s=2.5)
            demo = src_root / "match_555.dem"
            demo.write_bytes(b"PBDEMS2\x00demo")

            shot1 = film_mod.film_shot_from_project(
                s1_proj, s1_path, demo_path=demo, shot_id="opener-01"
            )
            shot2 = film_mod.film_shot_from_project(
                s2_proj,
                s2_path,
                stage_map="dl_midtown",
                shot_id="stage-02",
                transition_in="dissolve",
                transition_duration_s=0.4,
            )
            film = film_mod.Film(
                name="Portable Edit",
                fps=60,
                resolution="1920x1080",
                shots=[shot1, shot2],
            )
            pack_path = src_root / f"portable{film_mod.FILM_PACK_EXTENSION}"
            out = film_mod.export_film_pack(film, pack_path, base_dir=src_root)
            self.assertEqual(out, pack_path)
            self.assertTrue(pack_path.is_file())

            with zipfile.ZipFile(pack_path, "r") as zf:
                names = set(zf.namelist())
                self.assertIn("manifest.json", names)
                self.assertIn("film.dlyfilm", names)
                self.assertIn("shots/01_opener-01.dolly.json", names)
                self.assertIn("shots/02_stage-02.dolly.json", names)
                manifest = json.loads(zf.read("manifest.json").decode("utf-8"))
                self.assertEqual(manifest["format"], "dolly-film-pack")
                self.assertEqual(manifest["version"], 1)
                self.assertEqual(manifest["film_entry"], "film.dlyfilm")
                self.assertIn("shots/01_opener-01.dolly.json", manifest["shots"])

            loaded, film_file = film_mod.import_film_pack(pack_path, dst_root)
            self.assertEqual(loaded.name, "Portable Edit")
            self.assertEqual(film_file, (dst_root / "film.dlyfilm").resolve())
            self.assertEqual(loaded.shots[0].shot_path, "shots/01_opener-01.dolly.json")
            self.assertEqual(loaded.shots[1].shot_path, "shots/02_stage-02.dolly.json")
            self.assertEqual(loaded.shots[0].demo_path, str(demo))
            self.assertEqual(
                (dst_root / "shots/01_opener-01.dolly.json").read_bytes(),
                s1_path.read_bytes(),
            )
            self.assertEqual(
                (dst_root / "shots/02_stage-02.dolly.json").read_bytes(),
                s2_path.read_bytes(),
            )
            report = film_mod.preflight_film(loaded, base_dir=film_file.parent)
            self.assertTrue(report.ok, report.error_messages())

    def test_export_pack_rejects_missing_shot_and_symlink(self):
        from unittest.mock import patch

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            missing_film = film_mod.Film(
                name="MissingShot",
                shots=[film_mod.FilmShot(shot_id="gone", shot_path="missing.dolly.json", duration_s=2.0)],
            )
            with self.assertRaises(FileNotFoundError):
                film_mod.export_film_pack(missing_film, root / "out.dlyfilmpack", base_dir=root)

            shot_file, proj = _make_shot_file(root, "real_shot", duration_s=2.0)
            symlink_film = film_mod.Film(
                name="SymlinkShot",
                shots=[film_mod.film_shot_from_project(proj, shot_file.name, shot_id="sym1")],
            )
            orig_is_symlink = Path.is_symlink

            def fake_is_symlink(p: Path) -> bool:
                if p.name == shot_file.name:
                    return True
                return orig_is_symlink(p)

            with patch.object(Path, "is_symlink", fake_is_symlink):
                with self.assertRaisesRegex(ValueError, "symlink"):
                    film_mod.export_film_pack(symlink_film, root / "sym.dlyfilmpack", base_dir=root)

    def test_import_pack_hardening_zip_slip_symlink_bomb_tamper_dups(self):
        import hashlib
        import stat
        import zipfile
        from unittest.mock import patch

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            s1_path, s1_proj = _make_shot_file(root, "valid_shot", duration_s=2.0)
            film = film_mod.Film(
                name="Valid",
                shots=[film_mod.film_shot_from_project(s1_proj, s1_path, shot_id="v1")],
            )
            good_pack = root / "good.dlyfilmpack"
            film_mod.export_film_pack(film, good_pack, base_dir=root)

            # 1. Zip-Slip traversal, absolute path, Windows drive letter, backslash
            for bad_name in ("../escape.txt", "shots/../../evil.json", "/etc/passwd", "C:/evil.json", "shots\\evil.json"):
                bad_zip = root / f"slip_{abs(hash(bad_name))}.dlyfilmpack"
                with zipfile.ZipFile(bad_zip, "w") as zf:
                    zf.writestr(bad_name, b"evil")
                with self.assertRaises(ValueError, msg=bad_name):
                    film_mod.import_film_pack(bad_zip, root / "extract_slip")

            # 2. Symlink entry inside ZIP
            sym_zip = root / "symlink.dlyfilmpack"
            with zipfile.ZipFile(sym_zip, "w") as zf:
                info = zipfile.ZipInfo("shots/link.dolly.json")
                info.external_attr = (stat.S_IFLNK | 0o777) << 16
                zf.writestr(info, b"/etc/passwd")
            with self.assertRaisesRegex(ValueError, "symlink"):
                film_mod.import_film_pack(sym_zip, root / "extract_sym")

            # 3. Duplicate member names (case-insensitive collision on Windows)
            dup_zip = root / "dup.dlyfilmpack"
            with zipfile.ZipFile(dup_zip, "w") as zf:
                zf.writestr("film.dlyfilm", b"{}")
                zf.writestr("Film.dlyfilm", b"{}")
            with self.assertRaisesRegex(ValueError, "duplicate"):
                film_mod.import_film_pack(dup_zip, root / "extract_dup")

            # 4. Too many entries
            many_zip = root / "many.dlyfilmpack"
            with zipfile.ZipFile(many_zip, "w") as zf:
                for i in range(film_mod.MAX_FILM_PACK_ENTRIES + 1):
                    zf.writestr(f"shots/f_{i:04d}.json", b"{}")
            with self.assertRaisesRegex(ValueError, "entry limit"):
                film_mod.import_film_pack(many_zip, root / "extract_many")

            # 5. Zip bomb (compressible zeros exceeding MAX_FILM_PACK_BYTES)
            bomb_zip = root / "bomb.dlyfilmpack"
            with zipfile.ZipFile(bomb_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("manifest.json", b"0" * 4096)
            with patch.object(film_mod, "MAX_FILM_PACK_BYTES", 1024):
                with self.assertRaisesRegex(ValueError, "size"):
                    film_mod.import_film_pack(bomb_zip, root / "extract_bomb")

            # 6. SHA-256 tamper on shot file (same length byte-flip catches digest mismatch directly)
            tamper_zip = root / "tamper.dlyfilmpack"
            with zipfile.ZipFile(good_pack, "r") as zin, zipfile.ZipFile(tamper_zip, "w") as zout:
                for info in zin.infolist():
                    data = zin.read(info.filename)
                    if info.filename.startswith("shots/"):
                        flipped = bytearray(data)
                        flipped[-1] ^= 0x01
                        data = bytes(flipped)
                    zout.writestr(info.filename, data)
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                film_mod.import_film_pack(tamper_zip, root / "extract_tamper")

            # 7. Duplicate JSON keys in manifest.json
            dup_json_zip = root / "dupjson.dlyfilmpack"
            with zipfile.ZipFile(dup_json_zip, "w") as zf:
                zf.writestr(
                    "manifest.json",
                    b'{"format":"dolly-film-pack","version":1,"version":1,"film_entry":"film.dlyfilm","shots":{}}',
                )
                zf.writestr("film.dlyfilm", b'{"format":"dolly-film","version":1,"shots":[]}')
            with self.assertRaises(ValueError):
                film_mod.import_film_pack(dup_json_zip, root / "extract_dupjson")


class TestFilmStripDispatchAndPublication(unittest.TestCase):
    def test_dispatch_ops_and_dlyflm01_publish(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch, editor_publication, film_wire

        class _Var:
            def __init__(self, v=""):
                self.v = v

            def get(self):
                return self.v

            def set(self, v):
                self.v = v

        class _Bridge:
            def __init__(self):
                self.snaps = []
                self.rq_snaps = []

            def configure_film_strip(self, snap):
                self.snaps.append(snap)
                return len(self.snaps) * 2

            def configure_render_queue(self, snap):
                self.rq_snaps.append(snap)
                return len(self.rq_snaps) * 2

        with tempfile.TemporaryDirectory() as td:
            folder = Path(td)
            s1, p1 = _make_shot_file(folder, "shot_replay", duration_s=3.0)
            s2, p2 = _make_shot_file(folder, "shot_stage", duration_s=2.5)
            dem = folder / "match.dem"
            dem.write_bytes(b"PBDEMS2\0" + b"\0" * 32)
            bridge = _Bridge()
            switches = []

            class _Ctrl:
                _stage_map = None
                _demo = dem
                _session = SimpleNamespace(custom_map=None)

                def _native_bridge(self):
                    return bridge

                def switch_session_for_shot(self, target_mode, *, demo_path=None, stage_map="dl_midtown", cancel_event=None):
                    switches.append((target_mode, str(demo_path) if demo_path else None, stage_map))
                    return {"stage": target_mode == "stage"}

            loaded_projects = []
            app = SimpleNamespace(
                controller=_Ctrl(),
                project=p1,
                file_path=s1,
                video_path=_Var(str(folder / "out.mp4")),
                status_text=_Var(""),
                _adopt_loaded_project=lambda proj, file_path: loaded_projects.append((proj.name, file_path)),
                _submit=lambda _label, fn, complete=None: complete(fn()) if complete else fn(),
            )
            published = []
            pub = lambda: published.append(True)

            # Op 0: add current replay shot + stage shot
            editor_dispatch._dispatch_film_strip_action(app, {"value": 0.0, "pose": [0.0]}, bridge, pub)
            self.assertEqual(len(app.active_film.shots), 1)
            app.controller._stage_map = "dl_midtown"
            app.project, app.file_path = p2, s2
            editor_dispatch._dispatch_film_strip_action(app, {"value": 0.0, "pose": [0.0]}, bridge, pub)
            self.assertEqual(len(app.active_film.shots), 2)

            sh1, sh2 = app.active_film.shots[0], app.active_film.shots[1]
            h2 = float(film_wire.shot_hash32(sh2.shot_id))

            # Op 3: cycle transition to dissolve (also clamps huge durations without raising!)
            editor_dispatch._dispatch_film_strip_action(app, {"value": 3.0, "pose": [h2, 1.0, 99.0]}, bridge, pub)
            self.assertEqual(app.active_film.get_shot(sh2.shot_id).transition_in, "dissolve")
            self.assertLess(app.active_film.get_shot(sh2.shot_id).transition_duration_s, 2.5)

            # Op 1: jump shot via 4-way hot switcher (tests resolve_film_asset_path + _adopt_loaded_project!)
            h1 = float(film_wire.shot_hash32(sh1.shot_id))
            editor_dispatch._dispatch_film_strip_action(app, {"value": 1.0, "pose": [h1]}, bridge, pub)
            self.assertEqual(len(switches), 1)
            self.assertEqual(switches[0][0], "replay")
            self.assertEqual(loaded_projects[-1][1], s1)

            # Op 6: export .otio and .edl (clip targets match *_stitched_clips directory)
            editor_dispatch._dispatch_film_strip_action(app, {"value": 6.0, "pose": [0.0]}, bridge, pub)
            otio_files = list(folder.glob("*.otio"))
            self.assertTrue(otio_files, app.status_text.get())
            self.assertTrue(list(folder.glob("*.edl")), app.status_text.get())
            self.assertIn("_stitched_clips/", otio_files[0].read_text(encoding="utf-8"))

            # Op 5: queue & stitch into RenderQueueEngine
            editor_dispatch._dispatch_film_strip_action(app, {"value": 5.0, "pose": [0.0]}, bridge, pub)
            self.assertEqual(len(app.render_queue_engine.order), 3)

            # Op 4: remove shot 2
            editor_dispatch._dispatch_film_strip_action(app, {"value": 4.0, "pose": [h2]}, bridge, pub)
            self.assertEqual(len(app.active_film.shots), 1)
            self.assertGreaterEqual(len(bridge.snaps), 5)

    def test_redteam_hardening_stage_map_utf8_otio_trim_and_stream_copy(self):
        # P2-3: stage_map rejects shell/console metacharacters.
        with self.assertRaises(ValueError):
            film_mod.FilmShot(shot_id="bad1", shot_path="a.dolly.json", mode="stage", stage_map="dl_midtown; quit")

        # P2-5: UTF-8 multi-byte truncation never slices mid-codepoint.
        packed = fwire._pack_utf8("🔥" * 30, 16)
        self.assertEqual(len(packed), 16)
        # Must decode cleanly without replacement chars!
        decoded = packed.split(b"\0", 1)[0].decode("utf-8", errors="strict")
        self.assertEqual(decoded, "🔥" * 3)

        # P1-6: Trimmed clips default to src_start = 0 in OTIO/EDL while preserving metadata.
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            f = film_mod.Film(
                name="Trimmed",
                fps=60,
                shots=[
                    film_mod.FilmShot(
                        shot_id="trim01",
                        shot_path="a.dolly.json",
                        duration_s=10.0,
                        trim_in_s=2.0,
                        trim_out_s=5.0,
                    )
                ],
            )
            otio_p = film_export.export_otio(f, [root / "001_trim01.mp4"], root / "t.otio")
            edl_p = film_export.export_edl(f, [root / "001_trim01.mp4"], root / "t.edl")
            otio = json.loads(otio_p.read_text(encoding="utf-8"))
            clip = otio["tracks"]["children"][0]["children"][0]
            self.assertEqual(clip["source_range"]["start_time"]["value"], 0.0)
            self.assertEqual(clip["source_range"]["duration"]["value"], 180.0)
            self.assertEqual(clip["metadata"]["dolly"]["trim_in_s"], 2.0)
            self.assertIn("00:00:00:00 00:00:03:00", edl_p.read_text(encoding="utf-8"))

        # P2-4: _can_stream_copy refuses when explicit resolution or fps differs from source probes.
        clip_a = film_export.StitchClip(path=Path("a.mp4"))
        probe_a = film_export.ClipMediaInfo(
            path=Path("a.mp4"), has_video=True, has_audio=False,
            video_codec="h264", audio_codec="", width=1920, height=1080, fps=60.0, duration_s=2.0,
        )
        self.assertTrue(film_export._can_stream_copy([clip_a], [probe_a], fps=60, resolution="1920x1080"))
        self.assertFalse(film_export._can_stream_copy([clip_a], [probe_a], fps=60, resolution="1280x720"))
        self.assertFalse(film_export._can_stream_copy([clip_a], [probe_a], fps=30, resolution="1920x1080"))


if __name__ == "__main__":
    unittest.main()
