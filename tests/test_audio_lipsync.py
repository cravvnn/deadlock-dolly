"""Audio-driven lip-sync: WAV decoding, speech analysis, blinks, timeline writes,
and the Face Capture window's Audio File tab."""
from __future__ import annotations

import math
from pathlib import Path
import random
import struct
import tempfile
import time
import unittest
import wave

from dolly import audio_lipsync as al


def _synthetic_speech(rate: int = 22050) -> list[float]:
    """silence -> loud low-frequency vowel -> high-frequency sibilant -> silence."""
    rnd = random.Random(7)
    out: list[float] = []
    out += [0.001 * rnd.uniform(-1, 1) for _ in range(int(0.6 * rate))]
    for i in range(int(0.9 * rate)):
        t = i / rate
        out.append(0.55 * (math.sin(2 * math.pi * 220 * t) + 0.5 * math.sin(2 * math.pi * 440 * t)) / 1.5)
    for i in range(int(0.6 * rate)):
        t = i / rate
        out.append(0.3 * math.sin(2 * math.pi * 4500 * t) * rnd.uniform(0.6, 1.0))
    out += [0.001 * rnd.uniform(-1, 1) for _ in range(int(1.4 * rate))]
    return out


def _write_wav(path: Path, samples: list[float], rate: int, *, width: int = 2, channels: int = 1) -> None:
    frames = bytearray()
    for v in samples:
        v = max(-1.0, min(1.0, v))
        for _c in range(channels):
            if width == 1:
                frames.append(int(round(v * 127)) + 128)
            elif width == 2:
                frames += struct.pack("<h", int(round(v * 32767)))
            elif width == 3:
                frames += struct.pack("<i", int(round(v * 8388607)))[:3]
            else:
                frames += struct.pack("<i", int(round(v * 2147483647)))
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(channels)
        wav.setsampwidth(width)
        wav.setframerate(rate)
        wav.writeframes(bytes(frames))


def _frames_between(result, t0, t1):
    return [patch for t, patch in result.samples if t0 <= t <= t1]


class AudioLipSyncAnalysisTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.rate = 22050
        cls.samples = _synthetic_speech(cls.rate)
        cls.wav = Path(cls.tmp.name) / "speech.wav"
        _write_wav(cls.wav, cls.samples, cls.rate)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_vowel_opens_jaw_silence_closes_it_and_sibilant_narrows(self):
        result = al.analyze_audio_lipsync(self.wav, fps=30.0)
        self.assertEqual(result.sample_rate, self.rate)
        self.assertAlmostEqual(result.duration_s, len(self.samples) / self.rate, places=2)
        self.assertEqual(len(result.samples), int(len(self.samples) / self.rate * 30) + 1)

        lead = _frames_between(result, 0.0, 0.55)
        vowel = _frames_between(result, 0.75, 1.4)
        sibilant = _frames_between(result, 1.65, 2.05)
        tail = _frames_between(result, 2.6, result.duration_s)
        self.assertTrue(all(p["face"]["jaw"] == 0 for p in lead))
        self.assertTrue(all(p["face"]["jaw"] == 0 for p in tail))
        self.assertGreaterEqual(min(p["face"]["jaw"] for p in vowel), 60)
        # Sibilants: a narrower jaw than the vowel, with lip stretch / upper lip.
        avg_sib_jaw = sum(p["face"]["jaw"] for p in sibilant) / len(sibilant)
        self.assertLess(avg_sib_jaw, 0.5 * min(p["face"]["jaw"] for p in vowel))
        self.assertGreater(max(p["face_expr"]["sneer"] for p in sibilant), 10)
        self.assertLess(min(p["face_expr"]["pucker"] for p in sibilant), 0)
        # A low rounded vowel puckers; head emphasis stays subtle.
        self.assertGreater(max(p["face_expr"]["pucker"] for p in vowel), 20)
        for _t, p in result.samples:
            self.assertLessEqual(abs(p["controls"]["head_pitch"]), 8.0)
            self.assertLessEqual(abs(p["controls"]["head_yaw"]), 8.0)

    def test_waveform_peaks_are_normalized(self):
        result = al.analyze_audio_lipsync(self.wav)
        peaks = result.waveform_peaks
        self.assertEqual(len(peaks), al.WAVEFORM_BARS)
        self.assertTrue(all(0.0 <= v <= 1.0 for v in peaks))
        self.assertAlmostEqual(max(peaks), 1.0, places=3)
        self.assertLess(peaks[0], 0.05)
        self.assertLess(peaks[-1], 0.05)

    def test_blinks_are_deterministic_short_pulses(self):
        result = al.analyze_audio_lipsync(self.wav)
        onsets = al.blink_times(result.duration_s)
        self.assertGreaterEqual(len(onsets), 1)
        self.assertEqual(onsets, al.blink_times(result.duration_s))
        long_onsets = al.blink_times(60.0)
        gaps = [b - a for a, b in zip(long_onsets, long_onsets[1:])]
        self.assertTrue(gaps)
        self.assertTrue(all(3.2 - 1e-6 <= g <= 4.6 + 1e-6 for g in gaps))
        blinking = [t for t, p in result.samples if p["face"]["blink"] > 50]
        self.assertTrue(blinking)
        self.assertLessEqual(blinking[-1] - blinking[0], 0.2)
        self.assertTrue(all(p["face"]["blink"] == 0 for t, p in result.samples if t < onsets[0] - 0.01))

        quiet = al.analyze_audio_lipsync(self.wav, add_blinks=False, add_head_emphasis=False)
        self.assertTrue(all(p["face"]["blink"] == 0 for _t, p in quiet.samples))
        self.assertTrue(all(p["controls"] == {} for _t, p in quiet.samples))

    def test_quiet_and_loud_recordings_animate_alike(self):
        loud = al.analyze_samples(self.samples, self.rate)
        quiet = al.analyze_samples([v * 0.05 for v in self.samples], self.rate)
        loud_jaw = [p["face"]["jaw"] for _t, p in loud.samples]
        quiet_jaw = [p["face"]["jaw"] for _t, p in quiet.samples]
        self.assertGreaterEqual(max(quiet_jaw), 0.8 * max(loud_jaw))

    def test_pure_silence_stays_closed(self):
        result = al.analyze_samples([0.0] * 22050, 22050, add_blinks=False)
        self.assertTrue(all(p["face"]["jaw"] == 0 for _t, p in result.samples))
        self.assertTrue(all(v == 0.0 for v in result.waveform_peaks))

    def test_pcm_widths_and_stereo_downmix_read_alike(self):
        base = al.analyze_samples(self.samples, self.rate, add_blinks=False)
        base_jaw = max(p["face"]["jaw"] for _t, p in base.samples)
        for width, channels in ((1, 1), (3, 2), (4, 1)):
            path = Path(self.tmp.name) / f"w{width}c{channels}.wav"
            _write_wav(path, self.samples, self.rate, width=width, channels=channels)
            pcm, rate = al.load_audio_mono(path)
            self.assertEqual(rate, self.rate)
            self.assertEqual(len(pcm), len(self.samples))
            res = al.analyze_samples(pcm, rate, add_blinks=False)
            self.assertAlmostEqual(max(p["face"]["jaw"] for _t, p in res.samples), base_jaw, delta=6)

    def test_non_wav_without_ffmpeg_gives_friendly_error(self):
        from unittest import mock

        path = Path(self.tmp.name) / "voice.mp3"
        path.write_bytes(b"ID3\x03\x00\x00\x00\x00\x00\x00")
        with mock.patch.object(al, "find_ffmpeg", return_value=None):
            with self.assertRaises(al.AudioLipSyncError) as ctx:
                al.analyze_audio_lipsync(path)
        self.assertIn("FFmpeg", str(ctx.exception))
        self.assertIn(".wav", str(ctx.exception))

    def test_write_to_timeline_decimates_into_pose_keys(self):
        result = al.analyze_audio_lipsync(self.wav)
        timeline, written = al.write_audio_lipsync_to_timeline(
            {}, 21, result, base_pose={}, start_time_s=1.5, epsilon=3.0
        )
        poses = timeline["poses"]
        self.assertGreaterEqual(written, 4)
        self.assertLess(written, len(result.samples) // 2)
        self.assertEqual(len(poses), written)
        self.assertTrue(all(p["uid"] == 21 for p in poses))
        times = sorted(p["time_s"] for p in poses)
        self.assertAlmostEqual(times[0], 1.5, places=3)
        self.assertTrue(any(p["pose"].get("face", {}).get("jaw", 0) >= 60 for p in poses))
        self.assertTrue(any(p["pose"].get("face", {}).get("blink", 0) >= 60 for p in poses))

        # Drive routing: with morphs off only head controls are keyed.
        tl2, written2 = al.write_audio_lipsync_to_timeline(
            {}, 21, result, base_pose={}, drive_morphs=False
        )
        self.assertGreaterEqual(written2, 2)
        self.assertTrue(all(p["pose"].get("face", {}).get("jaw", 0) == 0 for p in tl2["poses"]))


class FaceCaptureAudioTabTests(unittest.TestCase):
    def test_audio_tab_loads_wav_previews_and_writes_lipsync_keys(self):
        import tkinter as tk
        from types import SimpleNamespace
        from dolly import face_capture_ui, gui_theme, object_model, path as path_mod

        try:
            root = tk.Tk()
        except tk.TclError:
            self.skipTest("Tk display unavailable")
        root.withdraw()
        errors: list[str] = []
        root.report_callback_exception = lambda *exc: errors.append(repr(exc[1]))
        tmp = tempfile.TemporaryDirectory()
        try:
            wav_path = Path(tmp.name) / "line.wav"
            _write_wav(wav_path, _synthetic_speech(16000), 16000)
            gui_theme.initialize(root)
            hero = object_model.PlacedObject(
                uid=31, name="Haze", model="models/heroes_staging/haze/haze.vmdl_c",
            )
            fake_app = SimpleNamespace(
                root=root,
                project=path_mod.Project(objects=[hero]),
                _anim_playhead=2.0,
            )
            win = face_capture_ui.open_face_capture_window(fake_app)
            root.update()

            win._set_source("audio")
            root.update()
            self.assertEqual(win._source_mode, "audio")
            self.assertEqual(str(win._rec_btn.cget("text")), "Write Lip-Sync Keys")
            self.assertEqual(str(win._start_btn.cget("text")), "Preview Meters")
            # All three source tabs fit inside the card row.
            tab_right = win._tab_audio.winfo_x() + win._tab_audio.winfo_width()
            self.assertLessEqual(tab_right, win._dp(613))
            self.assertGreater(win._tab_audio.winfo_width(), 1)

            win._load_audio(wav_path)
            win._audio_thread.join(timeout=20)
            deadline = time.monotonic() + 5.0
            while win._audio_result is None and time.monotonic() < deadline:
                root.update()
                time.sleep(0.01)
            root.update()
            self.assertIsNotNone(win._audio_result)
            self.assertEqual(win._audio_file_var.get(), "line.wav")
            self.assertEqual(len(win._waveform.peaks), al.WAVEFORM_BARS)
            self.assertAlmostEqual(max(win._waveform.peaks), 1.0, places=3)
            self.assertIn("16 kHz", win._audio_info_var.get())

            # Real-time preview drives the meters and the hero, then stops on tab switch.
            win._toggle_listen()
            self.assertEqual(str(win._start_btn.cget("text")), "Stop Preview")
            win._audio_preview_t0 = time.monotonic() - 1.0
            deadline = time.monotonic() + 2.0
            while (fake_app.project.objects[0].rig_pose or {}).get("face", {}).get("jaw", 0) < 40                     and time.monotonic() < deadline:
                root.update()
                time.sleep(0.01)
            self.assertGreaterEqual(fake_app.project.objects[0].rig_pose["face"]["jaw"], 40)
            win._set_source("iphone")
            root.update()
            self.assertIsNone(win._audio_preview_job)
            self.assertEqual(str(win._start_btn.cget("text")), "Start Listening")
            self.assertEqual(str(win._rec_btn.cget("text")), "Record to Anim Timeline")
            win._set_source("audio")
            root.update()

            win._write_audio_keys()
            root.update()
            poses = fake_app.project.anim_timeline["poses"]
            self.assertGreaterEqual(len(poses), 4)
            self.assertTrue(all(p["uid"] == 31 for p in poses))
            self.assertAlmostEqual(min(p["time_s"] for p in poses), 2.0, places=3)
            self.assertTrue(any(p["pose"].get("face", {}).get("jaw", 0) >= 50 for p in poses))
            self.assertIn("lip-sync keys", win._message_var.get())

            # Preview that runs past the clip end must reset button, pill and message cleanly.
            win._toggle_listen()
            self.assertTrue(win._audio_previewing)
            win._audio_preview_t0 = time.monotonic() - (win._audio_result.duration_s + 1.0)
            win._audio_preview_tick()
            root.update()
            self.assertFalse(win._audio_previewing)
            self.assertEqual(str(win._start_btn.cget("text")), "Preview Meters")
            self.assertEqual(win._pill._state_key, ("idle", "Audio ready"))
            self.assertEqual(win._message_var.get(), "Preview finished.")

            # Preview left running is stopped cleanly when the window closes.
            win._toggle_listen()
            self.assertIsNotNone(win._audio_preview_job)
            win.close()
            self.assertIsNone(win._audio_preview_job)
            self.assertIsNone(fake_app._face_capture_window)
            root.update()
            self.assertEqual(errors, [])
        finally:
            try:
                root.destroy()
            except tk.TclError:
                pass
            tmp.cleanup()

    def test_negative_start_time_trims_audio_instead_of_clamping(self):
        result = al.analyze_samples(_synthetic_speech(16000), 16000, fps=30.0)
        tl, written = al.write_audio_lipsync_to_timeline(
            {}, uid=5, result=result, start_time_s=-0.5, epsilon=2.0,
        )
        self.assertGreaterEqual(written, 2)
        times = [k["time_s"] for k in tl["poses"]]
        self.assertGreaterEqual(min(times), 0.0)
        self.assertLessEqual(max(times), result.duration_s - 0.4)


class RhubarbLipSyncTests(unittest.TestCase):
    def test_viseme_to_facs24_covers_all_shapes_and_controllers(self):
        from dolly import face_capture as fc
        expected_keys = {name for name, _sided in fc.FACS_24}
        for shape in al.RHUBARB_SHAPES:
            weights = al.viseme_to_facs24(shape)
            self.assertEqual(set(weights), expected_keys)
        self.assertEqual(al.viseme_to_facs24("X")["jawOpen"], 0.0)
        self.assertEqual(al.viseme_to_facs24("A")["jawOpen"], 0.0)
        self.assertGreater(al.viseme_to_facs24("A")["upperLipTightener"][0], 0.3)
        self.assertGreater(al.viseme_to_facs24("D")["jawOpen"], 0.85)
        self.assertGreater(al.viseme_to_facs24("F")["lipPuckerer"][0], 0.8)
        self.assertGreater(al.viseme_to_facs24("G")["upperLipRaiser"][0], 0.2)
        self.assertGreater(al.viseme_to_facs24("G")["lowerLipTightener"][0], 0.4)

    def test_parse_rhubarb_json_valid_and_malformed(self):
        import json
        raw = json.dumps({
            "metadata": {"duration": 1.6},
            "mouthCues": [
                {"start": 0.4, "end": 0.9, "value": "D"},
                {"start": 0.0, "end": 0.4, "value": "A"},
                {"start": 0.9, "end": 1.3, "value": "F"},
                {"start": 1.3, "end": 1.6, "value": "Z"},
            ],
        })
        dur, cues = al.parse_rhubarb_json(raw)
        self.assertEqual(dur, 1.6)
        self.assertEqual([c.value for c in cues], ["A", "D", "F", "X"])

        for bad in (
            "not json",
            "{}",
            json.dumps({"mouthCues": [{"start": 1.0, "end": 0.5, "value": "A"}]}),
            json.dumps({"mouthCues": [{"start": -0.1, "end": 0.5, "value": "A"}]}),
        ):
            with self.assertRaises(al.AudioLipSyncError):
                al.parse_rhubarb_json(bad)

    def test_analyze_rhubarb_cues_produces_distinct_visemes_and_timeline_keys(self):
        cues = (
            al.VisemeCue(0.0, 0.3, "X"),
            al.VisemeCue(0.3, 0.7, "A"),
            al.VisemeCue(0.7, 1.2, "D"),
            al.VisemeCue(1.2, 1.7, "F"),
            al.VisemeCue(1.7, 2.2, "H"),
            al.VisemeCue(2.2, 2.6, "X"),
        )
        res = al.analyze_rhubarb_cues(cues, duration_s=2.6, sample_rate=16000, fps=30.0, smoothing=0.2)
        self.assertEqual(res.backend, "rhubarb")
        self.assertEqual(len(res.viseme_cues), len(cues))

        closed_a = _frames_between(res, 0.45, 0.65)
        open_d = _frames_between(res, 0.9, 1.15)
        pucker_f = _frames_between(res, 1.4, 1.65)
        tongue_h = _frames_between(res, 1.9, 2.15)

        self.assertLessEqual(max(p["face"]["jaw"] for p in closed_a), 5)
        self.assertLess(min(p["face_lr"]["upper_lip"] for p in closed_a), -20)
        self.assertGreaterEqual(max(p["face"]["jaw"] for p in open_d), 75)
        self.assertGreaterEqual(max(p["face_expr"]["pucker"] for p in pucker_f), 60)
        self.assertGreaterEqual(max(p["face_expr"]["tongue"] for p in tongue_h), 20)

        tl, written = al.write_audio_lipsync_to_timeline({}, uid=9, result=res, start_time_s=1.0)
        self.assertGreaterEqual(written, 4)
        self.assertTrue(all(k["uid"] == 9 for k in tl["poses"]))

        routed_no_morphs = al.route_patch(open_d[0], drive_head=True, drive_morphs=False)
        self.assertEqual(routed_no_morphs["face_lr"], {})
        routed_morphs = al.route_patch(open_d[0], drive_head=False, drive_morphs=True)
        self.assertIn("upper_lip", routed_morphs["face_lr"])
        self.assertEqual(routed_morphs["controls"], {})

    def test_run_rhubarb_cues_uses_job_object_and_transcript(self):
        import json
        import subprocess
        from unittest import mock

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            fake_exe = root / ("rhubarb.exe" if Path.cwd().drive else "rhubarb")
            fake_exe.write_bytes(b"stub")
            wav = root / "line.wav"
            _write_wav(wav, _synthetic_speech(16000), 16000)

            self.assertEqual(al.find_rhubarb(fake_exe), fake_exe)
            self.assertEqual(al.find_rhubarb(root), fake_exe)

            captured_cmd: list[str] = []
            captured_dialog: list[str] = []

            def fake_run_in_job(cmd, **kwargs):
                captured_cmd[:] = list(cmd)
                if "--dialogFile" in cmd:
                    dialog_file = Path(cmd[cmd.index("--dialogFile") + 1])
                    captured_dialog.append(dialog_file.read_text(encoding="utf-8").strip())
                payload = json.dumps({
                    "metadata": {"duration": 1.2},
                    "mouthCues": [
                        {"start": 0.0, "end": 0.4, "value": "X"},
                        {"start": 0.4, "end": 0.9, "value": "D"},
                        {"start": 0.9, "end": 1.2, "value": "X"},
                    ],
                })
                return subprocess.CompletedProcess(cmd, 0, stdout=payload, stderr="")

            with mock.patch.object(al.process_job, "run_in_job", side_effect=fake_run_in_job):
                res = al.analyze_audio_lipsync(
                    wav,
                    backend="rhubarb",
                    rhubarb=fake_exe,
                    transcript="Watch the lane!",
                )
            self.assertEqual(res.backend, "rhubarb")
            self.assertIn("--extendedShapes", captured_cmd)
            self.assertIn("GHX", captured_cmd)
            self.assertIn("--dialogFile", captured_cmd)
            self.assertEqual(captured_dialog, ["Watch the lane!"])
            self.assertGreaterEqual(max(p["face"]["jaw"] for _t, p in res.samples), 60)

            # Failure propagates cleanly as AudioLipSyncError.
            with mock.patch.object(
                al.process_job, "run_in_job",
                return_value=subprocess.CompletedProcess([], 2, stdout="", stderr="decode failed"),
            ):
                with self.assertRaises(al.AudioLipSyncError):
                    al.analyze_audio_lipsync(wav, backend="rhubarb", rhubarb=fake_exe)

            with self.assertRaises(al.AudioLipSyncError):
                al.analyze_audio_lipsync(wav, backend="unknown_mode")


if __name__ == "__main__":
    unittest.main()
