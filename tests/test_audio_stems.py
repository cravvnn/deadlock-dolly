"""Multi-bus audio stems (Voice / SFX / Music) and FFmpeg sidechain auto-ducking tests."""
from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock
import wave

from dolly import anim_audio as aa
from dolly import audio_lipsync
from dolly import movie_audio
from dolly import shot_bundle
from dolly import video_export
from dolly.path import Keyframe, Project


def _write_tone_wav(path: Path, freq_hz: float, duration_s: float, *,
                    amplitude: float = 0.5, sample_rate: int = 48000,
                    channels: int = 1) -> None:
    count = int(round(duration_s * sample_rate))
    frames = bytearray()
    for i in range(count):
        val = int(max(-1.0, min(1.0, amplitude * math.sin(2.0 * math.pi * freq_hz * i / sample_rate))) * 32767)
        if channels == 2:
            frames.extend(struct.pack("<hh", val, val))
        else:
            frames.extend(struct.pack("<h", val))
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(bytes(frames))


def _read_wav_mono_float(path: Path) -> tuple[list[float], int, int, int]:
    with wave.open(str(path), "rb") as wf:
        rate = wf.getframerate()
        ch = wf.getnchannels()
        width = wf.getsampwidth()
        raw = wf.readframes(wf.getnframes())
    samples = struct.unpack(f"<{len(raw) // 2}h", raw)
    if ch == 2:
        mono = [0.5 * (samples[i] + samples[i + 1]) / 32768.0 for i in range(0, len(samples), 2)]
    else:
        mono = [s / 32768.0 for s in samples]
    return mono, rate, ch, width


def _tone_magnitude(samples: list[float], rate: int, freq_hz: float, t0: float, t1: float) -> float:
    """Single-frequency DFT amplitude (phase-invariant) over ``[t0, t1)``."""
    a = max(0, int(round(t0 * rate)))
    b = min(len(samples), int(round(t1 * rate)))
    n = b - a
    if n <= 0:
        return 0.0
    w = 2.0 * math.pi * freq_hz / rate
    re = 0.0
    im = 0.0
    for k in range(n):
        v = samples[a + k]
        ang = w * k
        re += v * math.cos(ang)
        im += v * math.sin(ang)
    return 2.0 * math.hypot(re, im) / n


class MultiBusModelTests(unittest.TestCase):
    def test_legacy_track_omits_default_multibus_fields(self):
        track = aa.validate({"path": "C:/music/bgm.wav", "gain_db": -3.0})
        self.assertIsNotNone(track)
        for key in ("bus", "clips", "export_stems", "auto_duck", "duck_amount_db"):
            self.assertNotIn(key, track)
        self.assertFalse(aa.has_multibus_features(track))

    def test_bus_validation_and_editing_helpers(self):
        track = aa.validate({"path": "C:/music/bgm.wav"})
        voiced = aa.set_bus(track, "VOICE")
        self.assertEqual(voiced["bus"], "voice")
        back = aa.set_bus(voiced, "music")
        self.assertNotIn("bus", back)

        with self.assertRaises(ValueError):
            aa.set_bus(track, "ambient")

        t = aa.toggle_export_stems(track)
        self.assertTrue(t["export_stems"])
        self.assertTrue(aa.has_multibus_features(t))
        t = aa.toggle_auto_duck(t)
        self.assertTrue(t["auto_duck"])
        t = aa.set_duck_amount_db(t, -30.0)
        self.assertEqual(t["duck_amount_db"], aa.DUCK_RANGE_DB[0])
        t = aa.set_duck_amount_db(t, -1.0)
        self.assertEqual(t["duck_amount_db"], aa.DUCK_RANGE_DB[1])
        t = aa.set_duck_amount_db(t, aa.DUCK_DEFAULT_DB)
        self.assertNotIn("duck_amount_db", t)

    def test_clip_crud_ordering_and_caps(self):
        track = aa.add_clip(None, "C:/vo/line2.wav", bus="voice", start_s=2.0, duration_s=1.5, gain_db=1.5)
        self.assertEqual(track["path"], "")
        self.assertEqual(len(track["clips"]), 1)
        self.assertEqual(track["clips"][0]["id"], 1)
        self.assertEqual(track["clips"][0]["bus"], "voice")

        track = aa.add_clip(track, "C:/sfx/boom.wav", bus="sfx", start_s=0.5, duration_s=0.8)
        self.assertEqual([c["bus"] for c in track["clips"]], ["sfx", "voice"])
        self.assertEqual([c["id"] for c in track["clips"]], [2, 1])

        updated = aa.update_clip(track, 2, bus="music", gain_db=-4.0, muted=True)
        clip2 = next(c for c in updated["clips"] if c["id"] == 2)
        self.assertEqual(clip2["bus"], "music")
        self.assertEqual(clip2["gain_db"], -4.0)
        self.assertTrue(clip2["muted"])

        audible = aa.all_clips(updated, include_muted=False)
        self.assertEqual(len(audible), 1)
        self.assertEqual(audible[0]["id"], 1)

        with self.assertRaises(KeyError):
            aa.update_clip(updated, 999, gain_db=0.0)

        removed = aa.remove_clip(updated, 2)
        self.assertEqual([c["id"] for c in removed["clips"]], [1])
        self.assertIsNone(aa.remove_clip(removed, 1))

    def test_project_round_trip_with_multibus_clips(self):
        track = aa.validate({"path": "C:/music/theme.wav", "bus": "music", "include_in_export": True})
        track = aa.add_clip(track, "C:/vo/hero.wav", bus="voice", start_s=1.0, duration_s=2.0)
        track = aa.toggle_export_stems(track, True)
        track = aa.toggle_auto_duck(track, True)
        track = aa.set_duck_amount_db(track, -15.0)
        project = Project(
            keyframes=[Keyframe(0.0, 0, 0, 0, 0, 0, 90), Keyframe(4.0, 10, 0, 0, 0, 0, 90)],
            anim_audio=track,
        )
        raw = json.loads(json.dumps(project.to_dict()))
        loaded = Project.from_dict(raw)
        self.assertEqual(loaded.anim_audio, track)

    def test_export_ready_supports_stems_only_and_clips(self):
        with tempfile.TemporaryDirectory() as folder:
            vo = Path(folder) / "line.wav"
            _write_tone_wav(vo, 220.0, 0.2, sample_rate=16000)
            track = aa.add_clip(None, vo, bus="voice", start_s=0.0, duration_s=0.2)
            self.assertFalse(aa.export_ready(track))
            stems_on = aa.toggle_export_stems(track, True)
            self.assertTrue(aa.export_ready(stems_on))
            muted = aa.update_clip(stems_on, 1, muted=True)
            self.assertFalse(aa.export_ready(muted))


class CommandBuilderTests(unittest.TestCase):
    def test_sidechain_duck_params_monotonic(self):
        light = movie_audio.sidechain_duck_params(-6.0)
        heavy = movie_audio.sidechain_duck_params(-18.0)
        self.assertGreater(heavy["ratio"], light["ratio"])
        self.assertLess(heavy["threshold"], light["threshold"])

    def test_build_bus_mix_args_offsets_and_amix(self):
        args = movie_audio.build_bus_mix_args(
            [
                {"path": "a.wav", "start_s": 1.25, "gain_db": -3.0},
                {"path": "b.wav", "start_s": -0.5, "gain_db": 2.0},
            ],
            "out_voice.wav",
            duration_s=5.0,
            ffmpeg="ff",
        )
        self.assertEqual(args[0], "ff")
        self.assertIn("-ss", args)
        self.assertEqual(args[args.index("-ss") + 1], "0.5000")
        graph = args[args.index("-filter_complex") + 1]
        self.assertIn("adelay=1250:all=1", graph)
        self.assertIn("volume=-3.0dB", graph)
        self.assertIn("volume=2.0dB", graph)
        self.assertIn("amix=inputs=2:duration=longest:dropout_transition=0:normalize=0,apad[out]", graph)
        self.assertEqual(args[args.index("-ar") + 1], "48000")
        self.assertEqual(args[args.index("-c:a") + 1], "pcm_s16le")

    def test_build_master_mix_args_sidechain_and_plain(self):
        plain = movie_audio.build_master_mix_args(
            {"voice": "v.wav", "sfx": "s.wav", "music": "m.wav"},
            "master.wav",
            duration_s=4.0,
            auto_duck=False,
            ffmpeg="ff",
        )
        plain_graph = plain[plain.index("-filter_complex") + 1]
        self.assertNotIn("sidechaincompress", plain_graph)
        self.assertIn("alimiter=limit=0.95", plain_graph)

        ducked = movie_audio.build_master_mix_args(
            {"voice": "v.wav", "sfx": "s.wav", "music": "m.wav"},
            "master.wav",
            duration_s=4.0,
            auto_duck=True,
            duck_amount_db=-16.0,
            ffmpeg="ff",
        )
        duck_graph = ducked[ducked.index("-filter_complex") + 1]
        self.assertIn("asplit=2[v_mix][v_sc]", duck_graph)
        self.assertIn("[m_in][v_sc]sidechaincompress=", duck_graph)
        self.assertIn("[v_mix][m_duck][s_mix]amix=inputs=3", duck_graph)


class RealFFmpegStemMixdownTests(unittest.TestCase):
    def test_export_audio_stems_and_sidechain_auto_duck_real_ffmpeg(self):
        ffmpeg = audio_lipsync.find_ffmpeg()
        if ffmpeg is None:
            self.skipTest("FFmpeg is not installed on this machine")

        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            music_wav = root / "music.wav"
            voice_wav = root / "voice.wav"
            sfx_wav = root / "sfx.wav"

            # Steady 440 Hz music bed for 3.5 s, clear 220 Hz voice burst at 1.2..2.4 s
            # (combined peak 0.35 + 0.50 = 0.85 < 0.95 limiter ceiling),
            # and a short 1200 Hz SFX hit at 0.3..0.5 s.
            _write_tone_wav(music_wav, 440.0, 3.5, amplitude=0.35, sample_rate=48000, channels=2)
            _write_tone_wav(voice_wav, 220.0, 1.2, amplitude=0.50, sample_rate=48000, channels=1)
            _write_tone_wav(sfx_wav, 1200.0, 0.2, amplitude=0.40, sample_rate=48000, channels=1)

            track = aa.validate({
                "path": str(music_wav),
                "bus": "music",
                "duration_s": 3.5,
                "include_in_export": True,
                "export_stems": True,
                "auto_duck": True,
                "duck_amount_db": -18.0,
            })
            track = aa.add_clip(track, voice_wav, bus="voice", start_s=1.2, duration_s=1.2)
            track = aa.add_clip(track, sfx_wav, bus="sfx", start_s=0.3, duration_s=0.2)

            out_duck = root / "out_duck"
            res_duck = movie_audio.export_audio_stems(
                track, out_duck, "Shot 01!", duration_s=3.5, ffmpeg=ffmpeg, write_stems=True,
            )
            self.assertTrue(res_duck.auto_duck_applied)
            self.assertEqual(set(res_duck.stems.keys()), {"voice", "sfx", "music"})
            self.assertIsNotNone(res_duck.master_wav)
            self.assertIsNotNone(res_duck.manifest_path)

            # Verify every stem + master is 48 kHz 16-bit stereo PCM of exact duration.
            for bus, stem_path in {**res_duck.stems, "master": res_duck.master_wav}.items():
                mono, rate, ch, width = _read_wav_mono_float(stem_path)
                self.assertEqual(rate, 48000, msg=bus)
                self.assertEqual(ch, 2, msg=bus)
                self.assertEqual(width, 2, msg=bus)
                self.assertAlmostEqual(len(mono) / rate, 3.5, delta=0.02, msg=bus)

            # Verify manifest checksums match disk files.
            manifest = json.loads(res_duck.manifest_path.read_text(encoding="utf-8"))
            self.assertEqual(manifest["format"], movie_audio.STEM_MANIFEST_FORMAT)
            self.assertTrue(manifest["auto_duck_applied"])
            for bus, meta in manifest["stems"].items():
                actual = hashlib.sha256(res_duck.stems[bus].read_bytes()).hexdigest()
                self.assertEqual(meta["sha256"], actual)
            self.assertEqual(
                manifest["master"]["sha256"],
                hashlib.sha256(res_duck.master_wav.read_bytes()).hexdigest(),
            )

            # Compare against non-ducked master to prove sidechaincompress attenuated music under voice.
            out_flat = root / "out_flat"
            res_flat = movie_audio.export_audio_stems(
                track, out_flat, "Shot 01!", duration_s=3.5, ffmpeg=ffmpeg,
                auto_duck=False, write_stems=True,
            )
            self.assertFalse(res_flat.auto_duck_applied)

            m_duck, rate, _, _ = _read_wav_mono_float(res_duck.master_wav)
            m_flat, _, _, _ = _read_wav_mono_float(res_flat.master_wav)

            # Measure exact 440 Hz music tone and 220 Hz voice tone in the finished master WAVs
            # (phase-invariant so alimiter lookahead never skews the measurement).
            music_pre_duck = _tone_magnitude(m_duck, rate, 440.0, 0.6, 1.0)
            music_pre_flat = _tone_magnitude(m_flat, rate, 440.0, 0.6, 1.0)
            music_during_duck = _tone_magnitude(m_duck, rate, 440.0, 1.45, 2.2)
            music_during_flat = _tone_magnitude(m_flat, rate, 440.0, 1.45, 2.2)
            voice_during_duck = _tone_magnitude(m_duck, rate, 220.0, 1.45, 2.2)
            voice_during_flat = _tone_magnitude(m_flat, rate, 220.0, 1.45, 2.2)

            # Before voice starts, ducked and flat music beds match closely.
            self.assertAlmostEqual(music_pre_duck, music_pre_flat, delta=0.02)
            # Voice energy stays intact in the ducked master.
            self.assertAlmostEqual(voice_during_duck, voice_during_flat, delta=0.03)
            # During voice, music bed drops significantly (> 12 dB attenuation at -18 dB setting).
            attenuation_db = 20.0 * math.log10(max(1e-6, music_during_duck) / max(1e-6, music_during_flat))
            self.assertLess(attenuation_db, -12.0, msg=f"Expected >12 dB ducking, got {attenuation_db:.2f} dB")


class VideoMuxAndBundleIntegrationTests(unittest.TestCase):
    def test_mux_anim_audio_multibus_writes_stems_and_replaces_video(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            video = root / "take.mp4"
            video.write_bytes(b"orig_video")
            music = root / "bgm.wav"
            voice = root / "vo.wav"
            _write_tone_wav(music, 440.0, 0.3, sample_rate=16000)
            _write_tone_wav(voice, 220.0, 0.2, sample_rate=16000)

            track = aa.validate({
                "path": str(music), "bus": "music", "duration_s": 0.3,
                "include_in_export": True, "export_stems": True, "auto_duck": True,
            })
            track = aa.add_clip(track, voice, bus="voice", start_s=0.05, duration_s=0.2)

            fake_master = root / "take_master.wav"
            fake_stem = root / "take_voice.wav"

            def fake_stems(_track, out_dir, prefix, **_kwargs):
                fake_master.write_bytes(b"RIFFmaster")
                fake_stem.write_bytes(b"RIFFvoice")
                return movie_audio.StemExportResult(
                    stems={"voice": fake_stem},
                    master_wav=fake_master,
                    manifest_path=out_dir / f"{prefix}_stems.json",
                    auto_duck_applied=True,
                )

            def fake_run(command, **_kwargs):
                if "-filter_complex" in command:
                    Path(command[-1]).write_bytes(b"muxed_multibus_video")
                return mock.Mock(returncode=0, stderr="")

            with mock.patch.object(movie_audio, "export_audio_stems", side_effect=fake_stems) as stem_call, \
                    mock.patch.object(video_export, "run_ffmpeg", side_effect=fake_run), \
                    mock.patch("dolly.audio_lipsync.find_ffmpeg", return_value=Path("ffmpeg.exe")):
                ok = video_export.mux_anim_audio(video, track, duration_s=0.3)

            self.assertTrue(ok)
            stem_call.assert_called_once()
            self.assertEqual(video.read_bytes(), b"muxed_multibus_video")

    def test_dlypack_bundles_and_rebinds_multibus_clips(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            music = root / "theme.wav"
            voice = root / "abrams_vo.wav"
            _write_tone_wav(music, 440.0, 0.2, sample_rate=16000)
            _write_tone_wav(voice, 220.0, 0.2, sample_rate=16000)

            track = aa.validate({"path": str(music), "bus": "music", "export_stems": True, "auto_duck": True})
            track = aa.add_clip(track, voice, bus="voice", start_s=0.1, duration_s=0.2)
            project = Project(
                name="MultiBusShot",
                keyframes=[Keyframe(0.0, 0, 0, 0, 0, 0, 90), Keyframe(2.0, 10, 0, 0, 0, 0, 90)],
                anim_audio=track,
            )
            pack_file = root / "multibus.dlypack"
            pack_res = shot_bundle.pack_shot(project, pack_file)
            self.assertIn("audio_clips", pack_res.manifest["assets"])

            unpack_dir = root / "unpacked"
            unpack_res = shot_bundle.unpack_shot(pack_file, unpack_dir)
            rebound = unpack_res.project.anim_audio
            self.assertEqual(len(rebound["clips"]), 1)
            rebound_clip_path = Path(rebound["clips"][0]["path"])
            self.assertTrue(rebound_clip_path.is_file())
            self.assertTrue(str(rebound_clip_path).startswith(str(unpack_dir.resolve())))
            self.assertEqual(rebound["clips"][0]["bus"], "voice")
            self.assertTrue(rebound["export_stems"])
            self.assertTrue(rebound["auto_duck"])


if __name__ == "__main__":
    unittest.main()
