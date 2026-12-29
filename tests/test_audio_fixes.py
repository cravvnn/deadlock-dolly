"""Regression tests for the 4 audio bug fixes and vectorized audio DSP paths."""
from __future__ import annotations

from array import array
import contextlib
import csv
import io
import json
import math
from pathlib import Path
import sys
import tempfile
import threading
from types import SimpleNamespace as NS
import unittest
from unittest.mock import patch
import wave

import numpy as np
import soundfile as sf

from dolly import (
    anim_audio,
    audio_lipsync,
    clip_audio,
    movie_audio,
    path as path_mod,
    recording_session,
    render_queue,
    render_queue_gui,
    stage_sfx,
)
from tools import export_captured_audio, fit_reference_voices


def _make_shot(folder: Path, name: str = "shot") -> Path:
    proj = path_mod.Project(
        name=name,
        start_tick=128,
        tick_rate=64.0,
        keyframes=[
            path_mod.Keyframe(0.0, 0, 0, 0, 0, 0, 0),
            path_mod.Keyframe(2.0, 100, 0, 0, 0, 0, 0),
        ],
    )
    out = folder / f"{name}.dolly.json"
    proj.save(out)
    return out


class Bug1ExportTimingFocusAudioTests(unittest.TestCase):
    def test_replay_fixed_step_sets_and_restores_snd_mute_losefocus(self):
        import test_stage_mode as stage_mod

        controller, console = stage_mod.stage_controller(stage=None)
        controller._demo = Path("/chosen/example.dem")
        console.demo_output = None
        console.values.update(host_framerate=0.0, r_wait_on_present=0.0, snd_mute_losefocus=1.0)

        controller.set_export_timing(60, 0.5, 16)
        self.assertEqual(console.values["host_framerate"], 1920.0)
        self.assertEqual(console.values["r_wait_on_present"], 1.0)
        self.assertEqual(console.values["snd_mute_losefocus"], 0.0)
        self.assertEqual(console.values["demo_timescale"], 0.5)

        controller.suspend_export_timing()
        self.assertEqual(console.values["host_framerate"], 0.0)
        self.assertEqual(console.values["snd_mute_losefocus"], 0.0)

        controller.resume_export_timing()
        self.assertEqual(console.values["host_framerate"], 1920.0)
        self.assertEqual(console.values["snd_mute_losefocus"], 0.0)

        controller.clear_export_timing()
        self.assertEqual(console.values["host_framerate"], 0.0)
        self.assertEqual(console.values["r_wait_on_present"], 0.0)
        self.assertEqual(console.values["snd_mute_losefocus"], 1.0)


class Bug2ReconstructedAudioIsolationTests(unittest.TestCase):
    def test_fit_skips_empty_and_missing_source_wav_rows(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            source = root / "sources"
            (source / "sounds").mkdir(parents=True)
            rng = np.random.default_rng(42)
            tone = (rng.normal(size=4096) * 0.05).astype("float32")
            stereo = np.column_stack((tone, tone * 0.5))
            sf.write(source / "sounds/valid.wav", stereo, 48000, subtype="FLOAT")

            reference = np.zeros((20000, 2), dtype="float32")
            reference[2000:2000 + len(stereo)] = stereo * 0.6
            ref_path = root / "reference.wav"
            sf.write(ref_path, reference, 48000, subtype="FLOAT")

            fields = [
                "source_wav", "voice_id", "start_engine_seconds", "stop_engine_seconds",
                "start_qpc", "stop_qpc", "soundevent", "stop_reason",
            ]
            rows = [
                {"source_wav": "", "voice_id": "1", "start_engine_seconds": "0",
                 "stop_engine_seconds": "0.1", "start_qpc": "1000", "stop_qpc": "1100",
                 "soundevent": "failed.export", "stop_reason": "voice_released"},
                {"source_wav": "sounds/missing.wav", "voice_id": "2", "start_engine_seconds": "0",
                 "stop_engine_seconds": "0.1", "start_qpc": "1000", "stop_qpc": "1100",
                 "soundevent": "missing.file", "stop_reason": "voice_released"},
                {"source_wav": "sounds/valid.wav", "voice_id": "3", "start_engine_seconds": "0",
                 "stop_engine_seconds": "0.1", "start_qpc": "1000", "stop_qpc": "1100",
                 "soundevent": "good.voice", "stop_reason": "voice_released"},
            ]
            with (source / "audio_usage.csv").open("w", newline="", encoding="utf-8") as stream:
                writer = csv.DictWriter(stream, fieldnames=fields)
                writer.writeheader()
                writer.writerows(rows)

            state = root / "state.csv"
            state.write_text("voice_id,slot_20\n1,1\n2,1\n3,1\n", encoding="utf-8")

            args = NS(
                source_dir=source, reference_wav=ref_path, reference_json=None,
                state_csv=state, output=root / "fitted", engine_start=0.0,
                speed=1.0, passes=2, clip_offset=0.0, clip_duration=None,
            )
            with contextlib.redirect_stdout(io.StringIO()), np.errstate(divide="raise", invalid="raise"):
                report = fit_reference_voices.fit(args)
            self.assertEqual(report["fitted_uses"], 1)
            self.assertGreater(report["correlation"], 0.9999)

            # All rows empty -> completes cleanly with zero fitted uses and finite correlation.
            with (source / "audio_usage.csv").open("w", newline="", encoding="utf-8") as stream:
                writer = csv.DictWriter(stream, fieldnames=fields)
                writer.writeheader()
                writer.writerow(rows[0])
            args_empty = NS(
                source_dir=source, reference_wav=ref_path, reference_json=None,
                state_csv=state, output=root / "fitted_empty", engine_start=0.0,
                speed=1.0, passes=2, clip_offset=0.0, clip_duration=None,
            )
            with contextlib.redirect_stdout(io.StringIO()), np.errstate(divide="raise", invalid="raise"):
                empty_report = fit_reference_voices.fit(args_empty)
            self.assertEqual(empty_report["fitted_uses"], 0)
            self.assertEqual(empty_report["correlation"], 0.0)

    def test_clip_audio_muxes_game_audio_before_reconstruction_failure(self):
        for fixed_step in (False, True):
            with self.subTest(fixed_step=fixed_step), tempfile.TemporaryDirectory() as td:
                root = Path(td)
                recorder = root / "native/bin/win64/DollyGameAudio.exe"
                recorder.parent.mkdir(parents=True, exist_ok=True)
                recorder.write_bytes(b"fixture")
                vpk = root / "game/citadel/pak01_dir.vpk"
                vpk.parent.mkdir(parents=True, exist_ok=True)
                vpk.write_bytes(b"vpk")
                game_exe = root / "game/bin/win64/deadlock.exe"
                game_exe.parent.mkdir(parents=True, exist_ok=True)
                game_exe.write_bytes(b"exe")
                video = root / "take.mp4"
                video.write_bytes(b"silent video")

                controller = NS(
                    movie_output_context=lambda: movie_audio.MovieOutputContext(
                        root / "movie", lambda owner: None
                    )
                )
                with patch.object(clip_audio, "_ffmpeg", return_value=Path(sys.executable)), \
                        patch.object(clip_audio, "_viewer", return_value=Path(sys.executable)), \
                        patch.object(clip_audio, "resource_root", return_value=root):
                    capture = clip_audio.ClipAudioCapture(
                        video, game_audio=True, reconstructed=True, bridge=NS(),
                        game=game_exe, game_pid=1234, controller=controller,
                        fixed_step=fixed_step, start_engine_seconds=1.0,
                    )

                sf.write(capture.reference, np.zeros((4800, 2), dtype="float32"), 48000, subtype="FLOAT")
                Path(str(capture.reference) + ".clock.json").write_text(
                    json.dumps({"first_sample_qpc_seconds": 1.0}), encoding="utf-8"
                )
                if fixed_step:
                    capture.movie = NS(
                        movie_engine_seconds=1.0,
                        finish=lambda *a, **kw: capture.reference,
                        cancel=lambda *a, **kw: None,
                    )

                events: list[str] = []

                def fake_mux(vid, tracks, ffmpeg, duration=0.0):
                    events.append("mux")
                    vid.write_bytes(b"video WITH game audio")

                def boom(*args, **kwargs):
                    events.append("reconstruct_fail")
                    raise RuntimeError("broken source export")

                with patch.object(clip_audio, "_mux", side_effect=fake_mux), \
                        patch("tools.export_captured_audio.export", side_effect=boom), \
                        patch("tools.filter_captured_audio_window.filter_window", lambda *a, **kw: {}):
                    with self.assertRaisesRegex(RuntimeError, "game audio was kept"):
                        capture.finish({
                            "video_first_qpc": 1000,
                            "qpc_frequency": 1000,
                            "duration": 0.05,
                        })

                self.assertEqual(events, ["mux", "reconstruct_fail"])
                self.assertEqual(video.read_bytes(), b"video WITH game audio")
                self.assertTrue((root / "take_game_audio.wav").is_file())
                self.assertFalse(capture.work.exists())


class Bug3MovieAudioCoalesceTests(unittest.TestCase):
    def test_align_movie_samples_coalesces_contiguous_runs_and_matches_exact_samples(self):
        windows = [(i * 800, (i + 1) * 800) for i in range(120)]
        self.assertEqual(movie_audio._coalesce_windows(windows), [(0, 96000)])
        disjoint = [(0, 800), (800, 1600), (2400, 3200), (3200, 4000)]
        self.assertEqual(movie_audio._coalesce_windows(disjoint), [(0, 1600), (2400, 4000)])

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src.wav"
            dst = root / "dst.wav"
            data = np.linspace(-0.5, 0.5, 96000 * 2, dtype=np.float32).reshape(96000, 2)
            sf.write(src, data, 48000, subtype="FLOAT")

            seek_calls: list[int] = []
            orig_seek = sf.SoundFile.seek

            def tracked_seek(self_sf, frames, whence=sf.SEEK_SET):
                if str(self_sf.name) == str(src) and whence == sf.SEEK_SET:
                    seek_calls.append(frames)
                return orig_seek(self_sf, frames, whence)

            with patch.object(sf.SoundFile, "seek", tracked_seek):
                movie_audio._align_movie_samples(src, dst, 48000, windows)

            # 120 contiguous windows collapsed to a single run (no per-window seeks at 800, 1600, ...).
            for interior in (800, 1600, 2400, 8000, 48000):
                self.assertNotIn(interior, seek_calls)
            self.assertLessEqual(len(seek_calls), 5)
            out, sr = sf.read(dst, dtype="float32", always_2d=True)
            self.assertEqual(sr, 48000)
            np.testing.assert_allclose(out, data, atol=1e-6)

            # Disjoint runs preserve exact slices and seek once per contiguous run.
            seek_calls.clear()
            dst2 = root / "dst2.wav"
            with patch.object(sf.SoundFile, "seek", tracked_seek):
                movie_audio._align_movie_samples(src, dst2, 48000, disjoint)
            self.assertIn(2400, seek_calls)
            self.assertNotIn(800, seek_calls)
            self.assertNotIn(3200, seek_calls)
            out2, _ = sf.read(dst2, dtype="float32", always_2d=True)
            expected2 = np.concatenate([data[0:1600], data[2400:4000]], axis=0)
            np.testing.assert_allclose(out2, expected2, atol=1e-6)


class Bug4RenderQueueAudioTests(unittest.TestCase):
    def test_render_queue_gui_propagates_audio_timing_and_shutter(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)

            def var(value):
                return NS(get=lambda: value, set=lambda _v: None)

            proj = path_mod.Project(
                name="AudioShot",
                keyframes=[
                    path_mod.Keyframe(0.0, 0, 0, 0, 0, 0, 0),
                    path_mod.Keyframe(2.0, 100, 0, 0, 0, 0, 0),
                ],
            )
            statuses: list[str] = []
            fake_app = NS(
                project=proj,
                controller=NS(_stage_map=None),
                video_path=var(str(root / "clip.mp4")),
                video_fps=var("60"),
                video_fixed_step=var(True),
                video_export_speed=var("0.5"),
                video_shutter_samples=var("8×"),
                video_shutter_angle=var("360°"),
                video_game_audio=var(True),
                video_reconstructed_audio=var(True),
                video_depth=var(False),
                video_depth_exr=var(False),
                video_layer_world=var(False),
                video_layer_players=var(False),
                video_layer_effects=var(False),
                video_layer_sky=var(False),
                video_timing_sidecar=var(False),
                video_save_project=var(False),
                status_text=NS(set=statuses.append),
                _error=lambda title, exc: self.fail(f"Unexpected error: {title}: {exc}"),
            )

            with patch.object(render_queue_gui, "default_desktop_queue_dir", return_value=root / "qdir"):
                actions = render_queue_gui.build_render_queue_actions(fake_app)
                actions.add_current()
                spec = fake_app.render_queue_engine.specs[fake_app.render_queue_engine.order[0]]
                self.assertTrue(spec.game_audio)
                self.assertTrue(spec.reconstructed_audio)
                self.assertIn("audio", spec.passes)
                self.assertEqual(spec.shutter_samples, 8)
                self.assertEqual(spec.shutter_angle, 360)
                self.assertTrue(spec.overrides["fixed_step"])
                self.assertAlmostEqual(spec.overrides["speed"], 0.5)
                self.assertTrue(spec.overrides["game_audio"])
                self.assertTrue(spec.overrides["reconstructed_audio"])

                # Stage mode keeps game_audio but disables reconstructed_audio.
                fake_app.controller._stage_map = "dl_midtown"
                actions.add_current()
                stage_spec = fake_app.render_queue_engine.specs[fake_app.render_queue_engine.order[1]]
                self.assertTrue(stage_spec.game_audio)
                self.assertFalse(stage_spec.reconstructed_audio)
                self.assertFalse(stage_spec.overrides["reconstructed_audio"])

    def test_recording_session_wires_clip_audio_capture_and_cancel(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            shot = _make_shot(root, "queued_audio")
            game_exe = root / "game/bin/win64/deadlock.exe"
            game_exe.parent.mkdir(parents=True, exist_ok=True)
            game_exe.write_bytes(b"exe")
            spec = render_queue.QueueItemSpec(
                item_id="qa-1",
                shot_path=shot,
                output_path=root / "qa1.mp4",
                shot_name="QueuedAudio",
                fps=60,
                passes=("color", "audio"),
                game_audio=True,
                overrides={"fixed_step": True, "speed": 1.0, "game_audio": True},
            )

            events: list[str] = []

            class FakeAudio:
                def __init__(self, video, **kwargs):
                    self.video = video
                    self.kwargs = kwargs
                    events.append(f"init:game={kwargs['game_audio']}:fixed={kwargs['fixed_step']}")

                def start(self):
                    events.append("audio_start")

                def start_movie(self):
                    events.append("start_movie")

                def finish(self, status):
                    events.append("audio_finish")
                    return None

                def cancel(self):
                    events.append("audio_cancel")

            polls = [
                ({"state": "recording", "frames_written": 10}, {"playing": True}),
                ({"state": "recording", "frames_written": 60}, {"playing": False}),
            ]
            idx = {"i": 0}

            class FakeExport:
                _layer_folder = None

                def start(self, options, project=None, frozen=False, before_record=None):
                    events.append("export_start")
                    if before_record is not None:
                        before_record()

                def status(self):
                    return polls[min(idx["i"], len(polls) - 1)][0]

                def stop(self, cancel=False):
                    events.append(f"export_stop:cancel={cancel}")
                    return {"state": "completed", "frames_written": 60, "duration": 1.0}

            class FakeCtrl:
                def _native_bridge(self):
                    return object()

                def game_pid(self):
                    return 4242

                def status(self):
                    cur = polls[min(idx["i"], len(polls) - 1)][1]
                    idx["i"] += 1
                    return cur

                def play(self, *a, **kw):
                    pass

                def stop(self):
                    pass

            done_passes: list[str] = []
            with patch.object(clip_audio, "ClipAudioCapture", FakeAudio):
                sess = recording_session.RecordingSession(
                    FakeCtrl(), FakeExport(), game_path=game_exe, poll_interval_s=0.01
                )
                res = sess.execute_item(spec, on_pass_done=done_passes.append)
            self.assertEqual(res["state"], "completed")
            self.assertEqual(
                events,
                ["init:game=True:fixed=True", "audio_start", "export_start",
                 "start_movie", "export_stop:cancel=False", "audio_finish"],
            )
            self.assertEqual(done_passes, ["audio", "color"])

            # Cancel path must invoke audio.cancel().
            events.clear()
            cancel_ev = threading.Event()
            cancel_ev.set()
            with patch.object(clip_audio, "ClipAudioCapture", FakeAudio):
                sess2 = recording_session.RecordingSession(
                    FakeCtrl(), FakeExport(), game_path=game_exe, poll_interval_s=0.01
                )
                res2 = sess2.execute_item(spec, cancel_event=cancel_ev)
            self.assertEqual(res2["state"], "cancelled")
            self.assertIn("audio_cancel", events)


class DspVectorizationParityTests(unittest.TestCase):
    def test_anim_audio_vectorized_paths_accept_ndarray_and_list(self):
        rate = 16000
        pcm = array("h", [int(12000 * math.sin(2 * math.pi * 200 * i / rate)) for i in range(rate * 2)])
        mono, mono_rate = anim_audio._pcm_to_analysis_mono(pcm, rate, 1)
        self.assertIsInstance(mono, np.ndarray)
        self.assertEqual(mono.dtype, np.float32)
        env_np = anim_audio.energy_envelope(mono, mono_rate)
        env_list = anim_audio.energy_envelope(mono.tolist(), mono_rate)
        self.assertEqual(len(env_np), len(env_list))
        np.testing.assert_allclose(env_np, env_list, atol=1e-6)

        # Short buffer (< num_bins) edge case in compute_waveform_profile.
        short_pcm = array("h", [1000, -1000, 2000, -2000])
        p_short, r_short = anim_audio.compute_waveform_profile(short_pcm, channels=2, num_bins=16, is_int16=True)
        self.assertEqual(len(p_short), 16)
        self.assertEqual(len(r_short), 16)

        # Chunked 48k stereo resampler parity on 44.1k -> 48k.
        pcm44 = array("h", [int(8000 * math.sin(i / 17.0)) for i in range(44100 * 2 * 2)])
        stereo48 = anim_audio._to_stereo_48k_float(pcm44, 44100, 2)
        self.assertEqual(stereo48.shape, (96000, 2))
        self.assertEqual(stereo48.dtype, np.float32)
        self.assertTrue(np.isfinite(stereo48).all())

    def test_export_captured_audio_direct_vpk_pcm16_skips_source2viewer(self):
        from stage_asset_fixtures import MemoryArchive, resource

        samples = array("h", [1000, -1000] * 480)
        ctrl = {"m_vSound": {"m_nRate": 48000, "m_nFormat": "PCM16", "m_nChannels": 2}}
        vsnd_bytes = resource(
            [("CTRL", json.dumps(ctrl).encode("utf-8"))],
            trailing=samples.tobytes(),
        )
        archive = MemoryArchive({"sounds/hero/test.vsnd_c": vsnd_bytes})

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            dest = root / "test.wav"
            with patch("dolly.source2_assets.kv3_block", side_effect=lambda payload, block="DATA", index=0: ctrl), \
                    patch.object(export_captured_audio.subprocess, "run", side_effect=AssertionError("should not spawn subprocess")):
                export_captured_audio._convert_asset(
                    "sounds/hero/test.vsnd", dest,
                    vpk=root / "pak01_dir.vpk", viewer=root / "viewer.exe",
                    ffmpeg=root / "ffmpeg.exe", temporary=root, archive=archive,
                )
            self.assertTrue(dest.is_file())
            with wave.open(str(dest), "rb") as wf:
                self.assertEqual((wf.getnchannels(), wf.getsampwidth(), wf.getframerate(), wf.getnframes()),
                                 (2, 2, 48000, 480))


if __name__ == "__main__":
    unittest.main()
