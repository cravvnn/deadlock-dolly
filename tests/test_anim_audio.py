"""Anim timeline audio track: model, beats, markers, face activity, project JSON,
export mux arguments and the live player's lifecycle."""
from __future__ import annotations

import json
import math
from pathlib import Path
import random
import struct
import tempfile
import unittest
from unittest import mock
import wave

from dolly import anim_audio as aa
from dolly import video_export
from dolly.path import ANIM_AUDIO_FORMAT_VERSION, Keyframe, Project


def _click_track(bpm: float, duration_s: float, rate: int = 22050, start_s: float = 0.25) -> list[float]:
    rnd = random.Random(3)
    out = [0.005 * rnd.uniform(-1.0, 1.0) for _ in range(int(duration_s * rate))]
    period = 60.0 / bpm
    t = start_s
    length = int(0.03 * rate)
    while t < duration_s:
        a = int(t * rate)
        for k in range(length):
            if a + k < len(out):
                out[a + k] += 0.8 * math.exp(-k / (0.005 * rate)) * math.sin(2 * math.pi * 1000 * k / rate)
        t += period
    return out


def _write_wav(path: Path, samples: list[float], rate: int) -> None:
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(b"".join(struct.pack("<h", int(max(-1.0, min(1.0, v)) * 32767)) for v in samples))


class BeatDetectionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.rate = 22050
        cls.wav = Path(cls.tmp.name) / "click120.wav"
        _write_wav(cls.wav, _click_track(120.0, 8.0, cls.rate), cls.rate)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_detect_beats_on_120_bpm_click_track(self):
        bpm, beats = aa.detect_beats(_click_track(120.0, 8.0, self.rate), self.rate)
        self.assertAlmostEqual(bpm, 120.0, delta=5.0)
        self.assertGreaterEqual(len(beats), 14)
        self.assertAlmostEqual(beats[0], 0.25, delta=0.03)
        for a, b in zip(beats, beats[1:]):
            self.assertAlmostEqual(b - a, 0.5, delta=0.03)

    def test_detect_beats_other_tempos(self):
        for tempo in (90.0, 150.0):
            bpm, _beats = aa.detect_beats(_click_track(tempo, 8.0, self.rate), self.rate)
            self.assertAlmostEqual(bpm, tempo, delta=5.0, msg=tempo)

    def test_silence_has_no_beats(self):
        self.assertEqual(aa.detect_beats([0.0] * self.rate * 2, self.rate), (0.0, []))
        self.assertEqual(aa.detect_beats([], self.rate), (0.0, []))

    def test_analyze_anim_audio_wav(self):
        track = aa.analyze_anim_audio(self.wav, num_bars=64)
        self.assertEqual(track["name"], "click120.wav")
        self.assertEqual(track["path"], str(self.wav))
        self.assertAlmostEqual(track["duration_s"], 8.0, places=2)
        self.assertAlmostEqual(track["bpm"], 120.0, delta=5.0)
        self.assertEqual(len(track["waveform_peaks"]), 64)
        self.assertTrue(all(0.0 <= p <= 1.0 for p in track["waveform_peaks"]))
        self.assertEqual(max(track["waveform_peaks"]), 1.0)
        self.assertTrue(all(len(repr(p)) <= 5 for p in track["waveform_peaks"]))  # 3 decimals
        self.assertEqual(track["beats"], sorted(track["beats"]))
        self.assertFalse(track["include_in_export"])

    def test_missing_file_raises_anim_audio_error(self):
        with self.assertRaises(aa.AnimAudioError):
            aa.analyze_anim_audio(Path(self.tmp.name) / "missing.wav")

    def test_load_track_keeps_markers_and_settings(self):
        base = aa.set_gain_db(aa.add_marker(None, 2.0, "Drop"), -6.0)
        track = aa.load_track(base, self.wav, num_bars=16)
        self.assertEqual(track["markers"], [{"time_s": 2.0, "label": "Drop"}])
        self.assertEqual(track["gain_db"], -6.0)
        self.assertEqual(len(track["waveform_peaks"]), 16)


class ValidationAndEditingTests(unittest.TestCase):
    def test_validate_empty_and_normalization(self):
        self.assertIsNone(aa.validate(None))
        self.assertIsNone(aa.validate({}))
        self.assertIsNone(aa.validate({"path": "", "markers": []}))
        track = aa.validate({"path": "C:/music/song.mp3", "gain_db": 99, "offset_s": -9999,
                             "bpm": 20, "beats": [2.0, 1.0, 1.0, 1.00001], "duration_s": 5000,
                             "waveform_peaks": [0.12345, 2.0]})
        self.assertEqual(track["name"], "song.mp3")
        self.assertEqual(track["gain_db"], 12.0)
        self.assertEqual(track["offset_s"], -600.0)
        self.assertEqual(track["bpm"], 40.0)
        self.assertEqual(track["beats"], [1.0, 2.0])
        self.assertEqual(track["duration_s"], 3600.0)
        self.assertEqual(track["waveform_peaks"], [0.123, 1.0])
        self.assertEqual(aa.validate({"path": "x.wav", "bpm": 0})["bpm"], 0.0)
        for bad in ({"path": 3}, {"path": "x", "muted": 1}, {"path": "x", "gain_db": float("nan")},
                    {"path": "x", "beats": "1,2"}, {"path": "x", "unknown": 1}, [1]):
            with self.assertRaises(ValueError, msg=bad):
                aa.validate(bad)

    def test_caps(self):
        track = aa.validate({"path": "a.wav", "beats": [i * 0.1 for i in range(2000)],
                             "markers": [{"time_s": i * 1.0} for i in range(200)],
                             "waveform_peaks": [0.5] * 1000})
        self.assertEqual(len(track["beats"]), aa.MAX_BEATS)
        self.assertEqual(len(track["markers"]), aa.MAX_MARKERS)
        self.assertEqual(len(track["waveform_peaks"]), aa.MAX_PEAKS)

    def test_markers_add_dedupe_rename_remove(self):
        track = aa.add_marker(None, 3.0)
        self.assertEqual(track["path"], "")
        self.assertEqual(track["markers"], [{"time_s": 3.0, "label": "M1"}])
        track = aa.add_marker(track, 1.0)
        track = aa.add_marker(track, 5.0, "Drop")
        self.assertEqual([m["label"] for m in track["markers"]], ["M2", "M1", "Drop"])
        # Within 0.05 s updates the existing marker instead of adding one.
        updated = aa.add_marker(track, 3.03, "Hit")
        self.assertEqual(len(updated["markers"]), 3)
        self.assertEqual(updated["markers"][1], {"time_s": 3.03, "label": "Hit"})
        self.assertEqual(track["markers"][1]["label"], "M1")  # immutable input
        renamed = aa.rename_marker(updated, 0, "  Intro with a very long label that is cut  ")
        self.assertEqual(renamed["markers"][0]["label"], "Intro with a very long label tha")
        self.assertEqual(len(renamed["markers"][0]["label"]), aa.MARKER_LABEL_MAX)
        with self.assertRaises(IndexError):
            aa.rename_marker(renamed, 9, "x")
        removed = aa.remove_marker(renamed, 5.02)
        self.assertEqual([m["time_s"] for m in removed["markers"]], [1.0, 3.03])
        removed = aa.remove_marker(removed, 0)
        self.assertEqual([m["time_s"] for m in removed["markers"]], [3.03])
        self.assertEqual(aa.remove_marker(removed, 9.0), removed)
        self.assertIsNone(aa.remove_marker(removed, 0))  # nothing left: cleared

    def test_snap_time(self):
        track = aa.validate({"path": "a.wav", "beats": [0.5, 1.0, 1.5], "offset_s": 0.25,
                             "markers": [{"time_s": 3.0, "label": "A"}]})
        self.assertEqual(aa.snap_time(track, 1.3), 1.3)  # snap off
        track = aa.toggle_snap_beats(track)
        self.assertEqual(aa.snap_time(track, 1.3), 1.25)  # beat 1.0 + offset
        self.assertEqual(aa.snap_time(track, 2.95), 3.0)  # marker
        self.assertEqual(aa.snap_time(track, 2.2), 2.2)  # nothing near
        self.assertEqual(aa.snap_time(track, 2.2, threshold_s=1.0), 1.75)
        self.assertEqual(aa.snap_time(None, 1.0), 1.0)

    def test_toggles_gain_clear(self):
        track = aa.validate({"path": "a.wav", "markers": [{"time_s": 1.0, "label": "A"}]})
        self.assertTrue(aa.toggle_mute(track)["muted"])
        self.assertTrue(aa.toggle_export(track)["include_in_export"])
        self.assertFalse(aa.toggle_export(aa.toggle_export(track))["include_in_export"])
        self.assertEqual(aa.set_gain_db(track, -50)["gain_db"], -36.0)
        self.assertEqual(aa.set_offset_s(track, 2.5)["offset_s"], 2.5)
        self.assertIsNone(aa.clear_audio(track))
        kept = aa.clear_audio(track, keep_markers=True)
        self.assertEqual(kept["path"], "")
        self.assertEqual(kept["markers"], track["markers"])
        self.assertIsNone(aa.clear_audio(aa.validate({"path": "a.wav"}), keep_markers=True))


class FaceActivityTests(unittest.TestCase):
    def test_face_activity_bars_and_spans(self):
        timeline = {"duration_s": 10.0, "poses": [
            {"uid": 3, "time_s": 0.0, "easing": "smooth", "pose": {"face": {"jaw": 0}}},
            {"uid": 3, "time_s": 2.0, "easing": "smooth", "pose": {"face": {"jaw": 80, "look_at": 1}}},
            {"uid": 3, "time_s": 4.0, "easing": "smooth", "pose": {"face": {"jaw": 0}}},
            {"uid": 3, "time_s": 5.0, "easing": "smooth", "pose": {"face": {"jaw": 0}}},
            {"uid": 3, "time_s": 6.0, "easing": "smooth",
             "pose": {"face_expr": {"preset": "happy", "strength": 100}}},
            {"uid": 3, "time_s": 7.0, "easing": "smooth", "pose": {"face": {"smile": 0}}},
            # Other characters and body-only keys are ignored.
            {"uid": 9, "time_s": 9.0, "easing": "smooth", "pose": {"face": {"jaw": 100}}},
            {"uid": 3, "time_s": 9.0, "easing": "smooth", "pose": {"controls": {"lean": 5}}},
        ]}
        bars, spans = aa.compute_face_activity_bars(timeline, 3, 10.0, num_bars=100)
        self.assertEqual(len(bars), 100)
        self.assertTrue(all(0.0 <= b <= 1.0 for b in bars))
        self.assertAlmostEqual(bars[20], 0.8, delta=0.02)
        self.assertEqual(bars[90], 0.0)
        self.assertEqual(max(bars[60:62]), 1.0)
        self.assertEqual(len(spans), 2)
        (a0, a1), (b0, b1) = spans
        self.assertLess(a0, 0.2)
        self.assertAlmostEqual(a1, 4.0, delta=0.15)
        self.assertAlmostEqual(b0, 5.0, delta=0.15)
        self.assertAlmostEqual(b1, 7.0, delta=0.15)

    def test_face_activity_empty(self):
        bars, spans = aa.compute_face_activity_bars({}, 3, 10.0, num_bars=8)
        self.assertEqual((bars, spans), ([0.0] * 8, []))
        bars, spans = aa.compute_face_activity_bars(
            {"poses": [{"uid": 3, "time_s": 1.0, "pose": {"face": {"jaw": 50}}}]}, 3, 0.0, num_bars=4)
        self.assertEqual(bars, [0.0] * 4)


class ProjectRoundTripTests(unittest.TestCase):
    def _project(self, **kwargs):
        return Project(keyframes=[Keyframe(0.0, 0, 0, 0, 0, 0, 90), Keyframe(2.0, 10, 0, 0, 0, 0, 90)],
                       **kwargs)

    def test_omitted_when_empty(self):
        for value in (None, {}, {"path": "", "markers": []}):
            data = self._project(anim_audio=value).to_dict()
            self.assertNotIn("anim_audio", data)
            self.assertLess(data["version"], ANIM_AUDIO_FORMAT_VERSION)
            loaded = Project.from_dict(json.loads(json.dumps(data)))
            self.assertIsNone(loaded.anim_audio)
            self.assertEqual(loaded.to_dict(), data)

    def test_preserved_when_populated(self):
        track = aa.add_marker(aa.validate({
            "path": "C:/music/song.wav", "duration_s": 12.5, "offset_s": -1.5, "gain_db": -3.0,
            "snap_beats": True, "include_in_export": True, "bpm": 120.0, "beats": [0.5, 1.0],
            "waveform_peaks": [0.1, 0.9]}), 4.0, "Drop")
        data = self._project(anim_audio=track).to_dict()
        self.assertEqual(data["version"], ANIM_AUDIO_FORMAT_VERSION)
        self.assertEqual(data["anim_audio"], track)
        loaded = Project.from_dict(json.loads(json.dumps(data)))
        self.assertEqual(loaded.anim_audio, track)
        self.assertEqual(loaded.to_dict(), data)

    def test_marker_only_track_round_trips(self):
        track = aa.add_marker(None, 1.5)
        loaded = Project.from_dict(json.loads(json.dumps(self._project(anim_audio=track).to_dict())))
        self.assertEqual(loaded.anim_audio["markers"], [{"time_s": 1.5, "label": "M1"}])

    def test_older_version_rejects_field_and_invalid_raises(self):
        data = self._project(anim_audio=aa.validate({"path": "a.wav"})).to_dict()
        data["version"] = ANIM_AUDIO_FORMAT_VERSION - 1
        with self.assertRaises(ValueError):
            Project.from_dict(data)
        with self.assertRaises(ValueError):
            self._project(anim_audio={"path": 5}).validate()


class MuxArgsTests(unittest.TestCase):
    def _track(self, **kwargs):
        return aa.validate({"path": "C:/music/song.wav", "include_in_export": True, **kwargs})

    def test_skipped_when_not_exportable(self):
        for track in (None, self._track(muted=True), self._track(include_in_export=False),
                      aa.add_marker(None, 1.0)):
            self.assertEqual(video_export.build_anim_audio_mux_args("v.mp4", track, "o.mp4"), [])

    def test_positive_offset_and_gain_no_existing_audio(self):
        args = video_export.build_anim_audio_mux_args(
            "v.mp4", self._track(offset_s=1.25, gain_db=-4.5), "o.mp4", duration_s=10.0, ffmpeg="ff")
        self.assertEqual(args[0], "ff")
        self.assertNotIn("-ss", args)
        graph = args[args.index("-filter_complex") + 1]
        self.assertIn("adelay=1250:all=1", graph)
        self.assertIn("volume=-4.5dB", graph)
        self.assertIn("apad", graph)
        self.assertNotIn("amix", graph)
        self.assertEqual(args[args.index("-t") + 1], "10.000")
        self.assertIn("copy", args[args.index("-c:v") + 1])
        self.assertEqual(args[-1], "o.mp4")
        self.assertEqual(args[args.index("-map") + 1], "0:v:0")

    def test_negative_offset_seeks_audio_input(self):
        args = video_export.build_anim_audio_mux_args("v.mp4", self._track(offset_s=-2.0), "o.mp4")
        ss = args.index("-ss")
        self.assertEqual(args[ss + 1], "2.000")
        self.assertEqual(args[ss + 2:ss + 4], ["-i", "C:/music/song.wav"])  # input option
        graph = args[args.index("-filter_complex") + 1]
        self.assertNotIn("adelay", graph)
        self.assertNotIn("volume", graph)
        self.assertIn("-shortest", args)

    def test_mixes_with_existing_game_audio(self):
        args = video_export.build_anim_audio_mux_args(
            "v.mp4", self._track(), "o.mp4", duration_s=5.0, video_audio_streams=2)
        graph = args[args.index("-filter_complex") + 1]
        self.assertIn("[0:a:0]", graph)
        self.assertIn("amix=inputs=2:duration=first", graph)
        self.assertIn("0:a:1", args)
        self.assertEqual(args[args.index("-c:a:1") + 1], "copy")

    def test_mux_failure_keeps_video_untouched(self):
        with tempfile.TemporaryDirectory() as folder:
            video = Path(folder) / "take.mp4"
            video.write_bytes(b"original")
            audio = Path(folder) / "song.wav"
            _write_wav(audio, [0.0] * 100, 8000)
            track = aa.validate({"path": str(audio), "include_in_export": True})
            failed = mock.Mock(returncode=1, stderr="boom")
            with mock.patch.object(video_export, "run_ffmpeg", return_value=failed), \
                    mock.patch("dolly.audio_lipsync.find_ffmpeg", return_value=Path("ffmpeg.exe")):
                with self.assertLogs(video_export.LOG, "WARNING"):
                    self.assertFalse(video_export.mux_anim_audio(video, track, duration_s=1.0))
            self.assertEqual(video.read_bytes(), b"original")
            self.assertEqual(sorted(p.name for p in Path(folder).iterdir()), ["song.wav", "take.mp4"])
            # Missing file / not opted in: nothing runs.
            with mock.patch.object(video_export, "run_ffmpeg") as run:
                self.assertFalse(video_export.mux_anim_audio(
                    video, aa.validate({"path": str(audio)})))
                self.assertFalse(video_export.mux_anim_audio(
                    video, aa.validate({"path": str(audio) + ".gone", "include_in_export": True})))
                run.assert_not_called()

    def test_mux_success_replaces_video(self):
        with tempfile.TemporaryDirectory() as folder:
            video = Path(folder) / "take.mp4"
            video.write_bytes(b"original")
            audio = Path(folder) / "song.wav"
            _write_wav(audio, [0.0] * 100, 8000)
            track = aa.validate({"path": str(audio), "include_in_export": True})

            def fake_run(command, **_kwargs):
                if "-filter_complex" in command:
                    Path(command[-1]).write_bytes(b"muxed")
                return mock.Mock(returncode=0, stderr="")

            with mock.patch.object(video_export, "run_ffmpeg", side_effect=fake_run), \
                    mock.patch("dolly.audio_lipsync.find_ffmpeg", return_value=Path("ffmpeg.exe")):
                self.assertTrue(video_export.mux_anim_audio(video, track, duration_s=1.0))
            self.assertEqual(video.read_bytes(), b"muxed")
            self.assertEqual(sorted(p.name for p in Path(folder).iterdir()), ["song.wav", "take.mp4"])

    def test_take_eligibility(self):
        with tempfile.TemporaryDirectory() as folder:
            audio = Path(folder) / "song.wav"
            _write_wav(audio, [0.0] * 100, 8000)
            project = Project(anim_audio=aa.validate({"path": str(audio), "include_in_export": True}))
            options = video_export.VideoOptions(path=Path(folder) / "take.mp4")
            self.assertIsNotNone(video_export._anim_audio_for_take(options, project))
            from dataclasses import replace
            self.assertIsNone(video_export._anim_audio_for_take(replace(options, speed=0.5), project))
            self.assertIsNone(video_export._anim_audio_for_take(replace(options, bundle_audio=True), project))
            self.assertIsNone(video_export._anim_audio_for_take(options, None))
            self.assertIsNone(video_export._anim_audio_for_take(options, Project()))


class _FakeOutput:
    def __init__(self, rate):
        self.rate = rate
        self.writes: list[tuple[int, int]] = []
        self.closed = False

    def write(self, pcm, *, loops=0):
        self.writes.append((len(pcm), loops))

    def close(self):
        self.closed = True


class PlayerTests(unittest.TestCase):
    def setUp(self):
        self.outputs: list[_FakeOutput] = []

        def factory(rate):
            out = _FakeOutput(rate)
            self.outputs.append(out)
            return out

        self.player = aa.AnimAudioPlayer(output_factory=factory)
        self.player.load_samples([0.5] * 16000 * 2, 16000, path="x.wav")  # 2 s

    def tearDown(self):
        self.player.close()

    def test_play_seek_offset_and_stop(self):
        self.assertTrue(self.player.loaded)
        self.assertAlmostEqual(self.player.duration_s, 2.0)
        self.assertTrue(self.player.play(0.5))
        self.assertEqual(self.outputs[-1].writes, [(int(1.5 * 16000) * 2, 0)])
        self.assertTrue(self.player.playing)
        # Audio placed 1 s later on the timeline: playhead 0 renders 1 s silence + 2 s.
        self.assertTrue(self.player.play(0.0, offset_s=1.0))
        self.assertTrue(self.outputs[0].closed)
        self.assertEqual(self.outputs[-1].writes, [(3 * 16000 * 2, 0)])
        pcm = self.player.render(0.0, 2.0, offset_s=1.0)
        self.assertEqual(pcm[:4], b"\x00\x00\x00\x00")
        self.assertNotEqual(pcm[-2:], b"\x00\x00")
        self.player.stop()
        self.assertFalse(self.player.playing)
        self.assertTrue(self.outputs[-1].closed)
        self.assertFalse(self.player.play(5.0))  # past the end

    def test_loop_and_gain(self):
        self.assertTrue(self.player.play(0.2, loop_start=0.0, loop_end=1.0, gain_db=6.0))
        head, loop = self.outputs[-1].writes
        self.assertEqual(head, (int(0.8 * 16000) * 2, 0))
        self.assertEqual(loop[0], 16000 * 2)
        self.assertGreater(loop[1], 1000)
        loud = struct.unpack("<h", self.player.render(0.0, 0.01, gain_db=6.0)[:2])[0]
        quiet = struct.unpack("<h", self.player.render(0.0, 0.01, gain_db=-6.0)[:2])[0]
        self.assertGreater(loud, 30000)
        self.assertLess(quiet, 9000)
        self.player.set_gain_db(-6.0)
        self.assertEqual(len(self.outputs), 2)  # restarted at the current playhead
        self.assertTrue(self.outputs[0].closed)

    def test_mute_does_not_open_device(self):
        self.assertFalse(self.player.play(0.0, muted=True))
        self.assertEqual(self.outputs, [])
        self.assertTrue(self.player.playing)  # transport still runs for unmute
        self.player.set_muted(False)
        self.assertEqual(len(self.outputs), 1)
        self.player.set_muted(True)
        self.assertTrue(self.outputs[0].closed)

    def test_shutdown_all_players(self):
        self.player.play(0.0)
        other = aa.AnimAudioPlayer(output_factory=lambda rate: None)
        other.load_samples([0.1] * 800, 8000)
        self.assertFalse(other.play(0.0))  # no device: graceful no-op
        aa.shutdown_all_players()
        self.assertTrue(self.outputs[-1].closed)
        self.assertFalse(self.player.playing)
        self.assertFalse(self.player.loaded)
        self.assertFalse(self.player.play(0.0))
        self.player.stop()
        self.player.close()  # idempotent

    def test_render_caps_huge_span(self):
        pcm = self.player.render(0.0, 3600.0, offset_s=3000.0)
        self.assertEqual(len(pcm), int(round(aa.MAX_RENDER_S * 16000)) * 2)

    def test_mux_args_edge_cases(self):
        track = aa.validate({
            "path": "C:/music/song.wav",
            "offset_s": 0.0002,
            "include_in_export": True,
        })
        args = video_export.build_anim_audio_mux_args(
            "take.mp4", track, "out.mp4", duration_s=5.0, video_audio_streams=2)
        self.assertNotIn("adelay=0:all=1", " ".join(args))
        self.assertNotIn("-t", args)
        self.assertIn("-c:a:0", args)
        self.assertIn("-c:a:1", args)

    def test_builtin_mf_rejects_high_fps_before_recording(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder) / "high_fps.mp4"
            for bad_fps in (300, 600):
                opts = video_export.VideoOptions(path=out, fps=bad_fps, codec="auto", ffmpeg_path=None)
                with self.assertRaises(ValueError) as ctx:
                    opts.validated()
                self.assertIn("Media Foundation", str(ctx.exception))
                self.assertIn("FFmpeg", str(ctx.exception))
            ok_opts = video_export.VideoOptions(path=out, fps=60, codec="auto", ffmpeg_path=None)
            self.assertEqual(ok_opts.validated().fps, 60)

    def test_unloaded_player_is_noop(self):
        player = aa.AnimAudioPlayer(output_factory=lambda rate: self.fail("opened"))
        self.assertFalse(player.play(0.0))
        player.set_gain_db(3.0)
        player.set_muted(True)
        player.stop()
        player.close()

    def test_resample_to_device_rate(self):
        self.player.load_samples([0.0] * 12345, 12345)
        self.assertIn(self.player._rate, aa.PLAYBACK_RATES)



class FaceLrActivityTests(unittest.TestCase):
    def test_face_capture_left_right_splits_count_as_activity(self):
        timeline = {"duration_s": 4.0, "poses": [
            {"uid": 1, "time_s": 0.0, "easing": "smooth", "pose": {"face_lr": {"smile_delta": 0}}},
            {"uid": 1, "time_s": 2.0, "easing": "smooth", "pose": {"face_lr": {"cheek_l": 60}}},
            {"uid": 1, "time_s": 4.0, "easing": "smooth", "pose": {"face_lr": {"smile_delta": 0}}},
        ]}
        bars, spans = aa.compute_face_activity_bars(timeline, 1, 4.0, num_bars=8)
        self.assertGreater(max(bars), 0.3)
        self.assertLess(bars[0], bars[3])
        self.assertEqual(len(spans), 1)


class AnimAudioDispatchTests(unittest.TestCase):
    """scene_anim_audio (213) and scene_open_face_capture (214) from the Anim dock."""

    def make_app(self):
        import test_scene_sandbox_wire as sandbox_cases
        app = sandbox_cases.DispatchTests.make_app(self, history=True)
        app.project = Project(name="Audio")
        from dolly.shot_history import ShotHistory
        app.shot_history = ShotHistory(app.project)
        app.history_keys = []
        app.scheduled = []
        app.root = type("Root", (), {"after": lambda _self, delay, fn: app.scheduled.append((delay, fn))})()
        app.browsed = 0
        app._browse_anim_audio = lambda: setattr(app, "browsed", app.browsed + 1)
        app.face_capture_opened = 0
        app._open_face_capture = lambda: setattr(app, "face_capture_opened", app.face_capture_opened + 1)
        return app

    def dispatch(self, app, action, value, pose=None):
        from dolly import editor_dispatch
        event = {"action": action, "value": value, "pose": list(pose or [0.0] * 7),
                 "tick": 0, "paused": 1, "sequence": 1}
        return editor_dispatch.dispatch(app, event, bridge=None, publish=lambda: None)

    def op(self, app, op, a=0.0, b=0.0, c=0.0, d=0.0):
        return self.dispatch(app, "scene_anim_audio", 0, [op, a, b, c, d, 0, 0])

    def loaded_app(self):
        app = self.make_app()
        app.project = Project(name="Audio", anim_audio=aa.validate({
            "path": "C:/music/song.wav", "duration_s": 8.0, "bpm": 120.0,
            "beats": [0.5, 1.0, 1.5]}))
        return app

    def test_import_schedules_the_desktop_dialog_once(self):
        app = self.make_app()
        self.op(app, 0)
        self.op(app, 0)  # already pending: no second dialog
        self.assertEqual(len(app.scheduled), 1)
        app.scheduled[0][1]()
        self.assertEqual(app.browsed, 1)
        self.assertIsNone(app.project.anim_audio)

    def test_markers_add_and_remove_with_undo(self):
        app = self.make_app()
        self.op(app, 1, 2.5)
        self.op(app, 1, 1.0)
        self.assertEqual([m["time_s"] for m in app.project.anim_audio["markers"]], [1.0, 2.5])
        steps = len(app.history_keys)
        self.op(app, 2, 0)
        self.assertEqual([m["time_s"] for m in app.project.anim_audio["markers"]], [2.5])
        self.assertEqual(len(app.history_keys), steps + 1)
        with self.assertRaises(ValueError):
            from dolly import editor_dispatch
            editor_dispatch._scene_anim_audio(
                app, {"value": 0, "pose": [2, 7, 0, 0, 0, 0, 0]}, lambda: None)
        with self.assertRaises(ValueError):
            from dolly import editor_dispatch
            editor_dispatch._scene_anim_audio(
                app, {"value": 0, "pose": [1, -1, 0, 0, 0, 0, 0]}, lambda: None)

    def test_snap_gain_mute_export_and_clear(self):
        app = self.loaded_app()
        self.op(app, 3)
        self.assertTrue(app.project.anim_audio["snap_beats"])
        self.op(app, 5, -6.0)
        self.op(app, 5, -9.0)
        self.assertEqual(app.project.anim_audio["gain_db"], -9.0)
        self.assertEqual(app.history_keys[-2:], ["anim_audio:gain", "anim_audio:gain"])
        self.op(app, 6)
        self.assertTrue(app.project.anim_audio["muted"])
        self.op(app, 7)
        self.assertTrue(app.project.anim_audio["include_in_export"])
        self.op(app, 8)
        self.assertIsNone(app.project.anim_audio)

    def test_gain_mute_export_need_audio(self):
        from dolly import editor_dispatch
        app = self.make_app()
        for op in (5, 6, 7):
            with self.assertRaises(ValueError):
                editor_dispatch._scene_anim_audio(
                    app, {"value": 0, "pose": [op, 0, 0, 0, 0, 0, 0]}, lambda: None)
        for bad in ({"value": 1, "pose": [3, 0, 0, 0, 0, 0, 0]},
                    {"value": 0, "pose": [12, 0, 0, 0, 0, 0, 0]},
                    {"value": 0, "pose": [1.5, 0, 0, 0, 0, 0, 0]}):
            with self.assertRaises(ValueError):
                editor_dispatch._scene_anim_audio(app, bad, lambda: None)

    def test_detect_beats_replaces_the_beat_grid(self):
        app = self.loaded_app()
        with mock.patch.object(aa, "analyze_anim_audio",
                               return_value={"bpm": 90.0, "beats": [0.25, 0.9]}):
            self.op(app, 4)
        self.assertEqual(app.project.anim_audio["bpm"], 90.0)
        self.assertEqual(app.project.anim_audio["beats"], [0.25, 0.9])

    def test_playback_sync_drives_the_player_without_undo(self):
        app = self.loaded_app()
        app.busy = True  # playback sync still follows the dock
        player = mock.Mock()
        player.loaded, player.path = True, "C:/music/song.wav"
        app._anim_audio_player = player
        steps = len(app.history_keys)
        self.assertTrue(self.op(app, 9, 1.0, 2.0, 1.0, 3.0))
        player.play.assert_called_once()
        args, kwargs = player.play.call_args
        self.assertEqual(args, (2.0,))
        self.assertEqual((kwargs["loop_start"], kwargs["loop_end"]), (1.0, 3.0))
        self.assertTrue(app._anim_playing)
        self.op(app, 9, 0.0, 2.0)
        player.stop.assert_called_once()
        self.assertFalse(app._anim_playing)
        self.assertEqual(len(app.history_keys), steps)

    def test_move_and_rename_marker_ops(self):
        from dolly import editor_dispatch
        app = self.make_app()
        self.op(app, 1, 2.0)
        self.op(app, 1, 5.0)
        self.assertEqual([m["label"] for m in app.project.anim_audio["markers"]], ["M1", "M2"])
        # Op 10: move M1 from 2.0 s -> 6.5 s (sorts past M2, keeps label M1).
        self.op(app, 10, 0, 6.5)
        self.assertEqual([(m["label"], m["time_s"]) for m in app.project.anim_audio["markers"]],
                         [("M2", 5.0), ("M1", 6.5)])
        # Op 11: rename index 1 ("M1") -> "Beat Drop" via four 48-bit LE chunks.
        raw = b"Beat Drop".ljust(24, b"\x00")
        chunks = [float(int.from_bytes(raw[k * 6:(k + 1) * 6], "little")) for k in range(4)]
        self.dispatch(app, "scene_anim_audio", 0, [11, 1, chunks[0], chunks[1], chunks[2], chunks[3], 0])
        self.assertEqual(app.project.anim_audio["markers"][1]["label"], "Beat Drop")
        with self.assertRaises(ValueError):
            editor_dispatch._scene_anim_audio(
                app, {"value": 0, "pose": [10, 9, 1.0, 0, 0, 0, 0]}, lambda: None)

    def test_stereo_48khz_playback_and_2048_waveform_wire(self):
        import struct
        import tempfile
        import wave
        from dolly import editor_wire as wire
        with tempfile.TemporaryDirectory() as tmp:
            wav_path = Path(tmp) / "stereo48.wav"
            rate = 48000
            frames = rate // 4  # 0.25 s stereo 48 kHz
            samples = bytearray()
            for i in range(frames):
                left = int(16000 * math.sin(2.0 * math.pi * 440.0 * i / rate))
                right = int(8000 * math.sin(2.0 * math.pi * 880.0 * i / rate))
                samples.extend(struct.pack("<hh", left, right))
            with wave.open(str(wav_path), "wb") as wf:
                wf.setnchannels(2)
                wf.setsampwidth(2)
                wf.setframerate(rate)
                wf.writeframes(bytes(samples))
            track, pcm, out_rate, channels, peaks, rms = aa.load_track_studio(None, wav_path)
            self.assertEqual(out_rate, 48000)
            self.assertEqual(channels, 2)
            self.assertEqual(len(peaks), aa.WAVE_BINS)
            self.assertEqual(len(rms), aa.WAVE_BINS)
            self.assertGreater(max(peaks), 0.9)
            self.assertGreater(max(rms), 0.4)
            opened = []

            class FakeOut:
                def __init__(self, r, ch):
                    opened.append((r, ch))
                    self.chunks = []
                def write(self, data, *, loops=0):
                    self.chunks.append((len(data), loops))
                def close(self):
                    pass

            player = aa.AnimAudioPlayer(output_factory=FakeOut)
            player.load_pcm(pcm, out_rate, channels=channels, path=str(wav_path))
            self.assertEqual(player.channels, 2)
            self.assertEqual(player.sample_rate, 48000)
            self.assertAlmostEqual(player.duration_s, 0.25, places=3)
            self.assertTrue(player.play(0.0))
            self.assertEqual(opened, [(48000, 2)])
            player.close()
            packed = wire.pack_anim_wave(4, peaks, rms)
            self.assertEqual(len(packed), 4120)
            unpacked = wire.unpack_anim_wave(packed)
            self.assertEqual(unpacked["magic"], b"DLYWAV01")
            self.assertEqual(unpacked["bin_count"], 2048)
            self.assertEqual(len(unpacked["peaks"]), 2048)
            self.assertEqual(len(unpacked["rms"]), 2048)
            # End-to-end NativeBridge.configure_anim_audio must publish both DLYAUD01 and DLYWAV01.
            from dolly import native_bridge
            buf = bytearray(native_bridge.MAPPING_BYTES)
            bridge = native_bridge.NativeBridge.create(mapping_factory=lambda _n, _s: buf, start_heartbeat=False)
            try:
                seq = bridge.configure_anim_audio({
                    "track": track, "face_peaks": [], "wave_peaks": peaks, "wave_rms": rms,
                })
                self.assertEqual(seq, 2)
                aud = wire.unpack_anim_audio(buf[wire.ANIM_AUDIO_OFFSET:wire.ANIM_AUDIO_OFFSET + wire.ANIM_AUDIO.size])
                wav = wire.unpack_anim_wave(buf[wire.ANIM_WAVE_OFFSET:wire.ANIM_WAVE_OFFSET + wire.ANIM_WAVE.size])
                self.assertEqual(aud["magic"], b"DLYAUD01")
                self.assertEqual(aud["sequence"], 2)
                self.assertEqual(wav["magic"], b"DLYWAV01")
                self.assertEqual(wav["sequence"], 2)
                self.assertEqual(wav["bin_count"], 2048)
            finally:
                bridge.close()

    def test_open_face_capture(self):
        app = self.make_app()
        self.dispatch(app, "scene_open_face_capture", 0)
        self.assertEqual(len(app.scheduled), 1)
        app.scheduled[0][1]()
        self.assertEqual(app.face_capture_opened, 1)
        from dolly import editor_dispatch
        with self.assertRaises(ValueError):
            editor_dispatch._scene_open_face_capture(
                app, {"value": 1, "pose": [0] * 7}, lambda: None)
        with self.assertRaises(ValueError):
            editor_dispatch._scene_open_face_capture(
                app, {"value": 0, "pose": [1, 0, 0, 0, 0, 0, 0]}, lambda: None)


if __name__ == "__main__":
    unittest.main()
