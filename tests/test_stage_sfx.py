"""Reference SFX for Stage takes (dolly/stage_sfx.py): cue collection from
clip tagged sounds and Stage FX cues, .vsnd decoding, the mix and the
written .wav / cue sheet. Synthetic assets only; FFmpeg is never run."""
import io
import json
import math
import struct
import tempfile
import unittest
import wave
from array import array
from pathlib import Path
from unittest import mock

from dolly import stage_fx, stage_sfx

from stage_asset_fixtures import MemoryArchive, json_decoder, kv3, resource

HAZE = "models/heroes_staging/haze/haze.vmdl"
CLIP = "models/heroes_staging/haze/clips/reload_mid.vnmclip_c"
MUZZLE = "particles/weapon_fx/haze/haze_muzzle_flash.vpcf"
SINGULARITY = "particles/abilities/dynamo/dynamo_singularity.vpcf"
RELOAD = "sounds/weapons/haze/haze_reload_mid.vsnd_c"
FIRE = "sounds/weapons/haze/haze_weapon_fire_01.vsnd_c"
CAST = "sounds/abilities/dynamo/dynamo_singularity_cast.vsnd_c"


def tone(frames, rate, channels=1, level=8000):
    samples = array("h", (int(level * math.sin(i / 7.0)) for i in range(frames * channels)))
    return samples


def wav_bytes(samples, rate, channels):
    out = io.BytesIO()
    with wave.open(out, "wb") as writer:
        writer.setnchannels(channels)
        writer.setsampwidth(2)
        writer.setframerate(rate)
        writer.writeframes(samples.tobytes())
    return out.getvalue()


def vsnd_pcm(samples, rate, channels=1):
    ctrl = {"m_vSound": {"m_nRate": rate, "m_nFormat": "PCM16", "m_nChannels": channels}}
    return resource([("RED2", b""), ("DATA", b""), ("CTRL", json.dumps(ctrl).encode())],
                    trailing=samples.tobytes())


def vsnd_wav(samples, rate, channels=1):
    return resource([("DATA", b"")], trailing=wav_bytes(samples, rate, channels))


def vsnd_mp3():
    ctrl = {"m_vSound": {"m_nRate": 44100, "m_nFormat": "MP3", "m_nChannels": 2}}
    return resource([("CTRL", json.dumps(ctrl).encode())], trailing=b"ID3\x04" + b"\0" * 64)


def stock(extra=None):
    files = {
        HAZE + "_c": kv3("DATA", {"TaggedSoundSettings_t": {
            "m_taggedSounds": ["scripts/tagged_sounds/haze_anim_sounds.vdata"]}}),
        "scripts/tagged_sounds/haze_anim_sounds.vdata_c": kv3("DATA", {
            "reload_mid": {"m_soundEvent": "Haze.Wpn.Reload.Mid"},
            "footstep": {"m_soundEvent": "Haze.Footstep"}}),
        "soundevents/hero/haze.vsndevts_c": kv3("DATA", {
            "Haze.Wpn.Reload.Mid": {"vsnd_files": ["sounds/weapons/haze/haze_reload_mid.vsnd"],
                                    "volume": -6.0},
            "Haze.Footstep": {"vsnd_files": "sounds/weapons/haze/missing.vsnd"}}),
        CLIP: kv3("DATA", {"m_flDuration": 2.0, "m_events": [
            {"_class": "CNmTaggedSoundEvent", "m_flStartTime": {"m_flValue": 0.25},
             "m_flDuration": {"m_flValue": 0.0}, "m_name": "reload_mid"},
            {"_class": "CNmTaggedSoundEvent", "m_flStartTime": {"m_flValue": 0.5},
             "m_flDuration": {"m_flValue": 0.0}, "m_name": "unmapped_tag"}]}),
        RELOAD: vsnd_pcm(tone(2400, 24000), 24000),
        FIRE: vsnd_wav(tone(4800, 48000, 2), 48000, 2),
        "sounds/weapons/haze/haze_weapon_fire_first_01.vsnd_c": vsnd_mp3(),
        "sounds/weapons/haze/haze_weapon_fire_lp.vsnd_c": vsnd_mp3(),
        CAST: vsnd_mp3(),
        "sounds/abilities/dynamo/dynamo_singularity_lp.vsnd_c": vsnd_mp3(),
        "sounds/abilities/dynamo/dynamo_other.vsnd_c": vsnd_mp3(),
    }
    files.update(extra or {})
    return MemoryArchive(files)


def timeline(*, clips=True, fx=True):
    value = {"duration_s": 4.0, "loop": False}
    if clips:
        value["clips"] = [{"uid": 3, "clip_id": 1, "path": CLIP, "start_s": 1.0,
                           "duration_s": 2.0, "trim_in_s": 0.0, "speed": 1.0, "loop": False}]
    if fx:
        cues, _ = stage_fx.add_cue([], MUZZLE, start_s=0.5, duration_s=0.25, uid=3,
                                   anchor="muzzle")
        cues, _ = stage_fx.add_cue(cues, SINGULARITY, start_s=2.0)
        value["fx"] = cues
    return value


OBJECTS = [{"uid": 3, "model": HAZE}]


class CollectTests(unittest.TestCase):
    def test_clip_tags_and_fx_cues_resolve_to_stock_sounds(self):
        sounds = stage_sfx.StockSounds(stock(), json_decoder)
        cues = stage_sfx.collect_cues(timeline(), OBJECTS, sounds)
        rows = [(c.time_s, c.source, c.vsnd, bool(c.reason)) for c in cues]
        self.assertEqual(rows, [
            (0.5, "fx", FIRE, False),          # the muzzle flash plays the gun
            (1.5, "clip", RELOAD, False),      # 0.25 of a 2 s clip, the strip starts at 1 s
            (2.0, "clip", "", True),           # a tag the hero does not map
            (2.0, "fx", CAST, False),          # the cast, not the loop
        ])
        self.assertAlmostEqual(cues[1].gain, 10 ** (-6 / 20), places=6)
        self.assertEqual(cues[1].event, "Haze.Wpn.Reload.Mid")
        self.assertEqual(cues[1].label, "Haze Reload Mid - reload_mid")

    def test_clip_paths_fill_a_strip_without_a_path(self):
        value = timeline(fx=False)
        del value["clips"][0]["path"]
        sounds = stage_sfx.StockSounds(stock(), json_decoder)
        self.assertEqual(stage_sfx.collect_cues(value, OBJECTS, sounds), [])
        cues = stage_sfx.collect_cues(value, OBJECTS, sounds, clip_paths={1: CLIP})
        self.assertEqual([c.vsnd for c in cues], [RELOAD, ""])

    def test_tagged_sounds_fall_back_to_the_hero_vdata(self):
        archive = stock({HAZE + "_c": kv3("DATA", {"m_name": "no tagged sound settings"})})
        sounds = stage_sfx.StockSounds(archive, json_decoder)
        self.assertEqual(sounds.tagged_sounds(HAZE)["reload_mid"], "Haze.Wpn.Reload.Mid")
        self.assertIsNone(sounds.sound_event("Haze.Footstep"))  # its file is not a .vsnd path
        self.assertIsNone(sounds.sound_event("Nobody.Event"))
        self.assertIsNone(sounds.sound_event(None))

    def test_fx_sound_matching(self):
        sounds = stage_sfx.StockSounds(stock(), json_decoder)
        self.assertEqual(sounds.fx_sound(MUZZLE), FIRE)
        self.assertEqual(sounds.fx_sound(SINGULARITY), CAST)
        self.assertEqual(sounds.fx_sound("particles/abilities/dynamo/dynamo_other.vpcf"),
                         "sounds/abilities/dynamo/dynamo_other.vsnd_c")
        for path in ("particles/abilities/dynamo/unrelated.vpcf", "particles/x.vpcf",
                     "models/x.vmdl", "", None):
            with self.subTest(path=path):
                self.assertEqual(sounds.fx_sound(path), "")

    def test_has_sources(self):
        self.assertFalse(stage_sfx.has_sources(None))
        self.assertFalse(stage_sfx.has_sources({"duration_s": 3.0}))
        self.assertTrue(stage_sfx.has_sources(timeline(clips=False)))
        self.assertTrue(stage_sfx.has_sources(timeline(fx=False)))


class DecodeTests(unittest.TestCase):
    def test_pcm16_and_wav_decode_to_48k_stereo(self):
        mono = stage_sfx.decode_vsnd(vsnd_pcm(tone(2400, 24000), 24000), decoder=json_decoder)
        self.assertEqual(len(mono), 2 * 4800)          # 0.1 s at 48 kHz, two channels
        self.assertEqual(mono[0], mono[1])             # mono is duplicated
        stereo = stage_sfx.decode_vsnd(vsnd_wav(tone(4800, 48000, 2), 48000, 2))
        self.assertEqual(len(stereo), 2 * 4800)
        resampled = stage_sfx.decode_vsnd(vsnd_wav(tone(4410, 44100), 44100))
        self.assertEqual(len(resampled), 2 * 4800)

    def test_compressed_sounds_need_ffmpeg(self):
        with self.assertRaises(ValueError):
            stage_sfx.decode_vsnd(vsnd_mp3(), ffmpeg=None, decoder=json_decoder)
        with self.assertRaises(ValueError):
            stage_sfx.decode_vsnd(resource([("DATA", b"")]), ffmpeg=None)
        with mock.patch.object(stage_sfx, "_pcm_with_ffmpeg",
                               return_value=array("h", [1, 2, 3, 4])) as run:
            self.assertEqual(list(stage_sfx.decode_vsnd(vsnd_mp3(), ffmpeg="ffmpeg.exe",
                                                        decoder=json_decoder)), [1, 2, 3, 4])
        self.assertTrue(run.call_args.args[0].startswith(b"ID3"))

    def test_eight_bit_wav_is_refused(self):
        out = io.BytesIO()
        with wave.open(out, "wb") as writer:
            writer.setnchannels(1)
            writer.setsampwidth(1)
            writer.setframerate(8000)
            writer.writeframes(b"\x80" * 80)
        with self.assertRaises(ValueError):
            stage_sfx.decode_vsnd(resource([("DATA", b"")], trailing=out.getvalue()))


class MixTests(unittest.TestCase):
    def test_mix_places_sums_and_normalizes(self):
        burst = array("h", [16000, -16000] * 480)       # 10 ms
        samples, gain = stage_sfx.mix([(0.0, burst, 1.0), (0.0, burst, 1.0), (0.5, burst, 0.5)],
                                      1.0)
        self.assertEqual(len(samples), 2 * 48000)
        peak = max(abs(v) for v in samples)
        self.assertAlmostEqual(peak / 32767.0, stage_sfx.PEAK, places=3)
        self.assertAlmostEqual(gain * 2 * 16000 / 32768.0, stage_sfx.PEAK, places=4)
        second = 2 * 24000
        self.assertAlmostEqual(samples[second] / samples[0], 0.25, places=2)
        self.assertEqual(samples[2 * 1000], 0)           # silence between the cues

    def test_silence_and_late_cues(self):
        samples, gain = stage_sfx.mix([(5.0, array("h", [100, 100]), 1.0)], 1.0)
        self.assertEqual((max(samples), gain), (0, 1.0))
        samples, _gain = stage_sfx.mix([], 0.0)
        self.assertEqual(len(samples), 0)


class ExportTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.video = Path(self.folder.name) / "shot_take_01.mp4"

    def export(self, value=None, **kwargs):
        options = {"duration_s": 4.0, "archive": stock(), "decoder": json_decoder,
                   "ffmpeg": None}
        options.update(kwargs)
        return stage_sfx.export_reference(timeline() if value is None else value, OBJECTS,
                                          self.video, **options)

    def test_writes_the_wav_and_the_cue_sheet(self):
        result = self.export()
        self.assertEqual((result.mixed, result.total), (2, 4))
        self.assertEqual(result.wav.name, "shot_take_01_sfx_ref.wav")
        self.assertEqual(result.cues.name, "shot_take_01_sfx_cues.json")
        with wave.open(str(result.wav), "rb") as reader:
            self.assertEqual((reader.getframerate(), reader.getnchannels(), reader.getsampwidth()),
                             (48000, 2, 2))
            self.assertEqual(reader.getnframes(), 4 * 48000)
            frames = array("h")
            frames.frombytes(reader.readframes(reader.getnframes()))
        self.assertAlmostEqual(max(abs(v) for v in frames) / 32767.0, stage_sfx.PEAK, places=3)
        self.assertEqual(max(abs(v) for v in frames[:2 * 24000 - 2]), 0)  # nothing before 0.5 s
        sheet = json.loads(result.cues.read_text(encoding="utf-8"))
        self.assertEqual((sheet["format"], sheet["video"], sheet["wav"], sheet["mixed"],
                          sheet["total"], sheet["sample_rate"]),
                         (stage_sfx.FORMAT, self.video.name, result.wav.name, 2, 4, 48000))
        mixed = [row for row in sheet["cues"] if row["mixed"]]
        self.assertEqual([row["vsnd"] for row in mixed], [FIRE, RELOAD])
        skipped = {row["label"]: row["skipped"] for row in sheet["cues"] if not row["mixed"]}
        self.assertIn("could not be decoded", skipped["Dynamo Singularity"])
        self.assertIn("Reference SFX: mixed 2 of 4 cues", result.message())
        self.assertEqual(list(Path(self.folder.name).glob("*.partial")), [])

    def test_play_speed_moves_the_cues_on_the_video_clock(self):
        result = self.export(speed=2.0)
        sheet = json.loads(result.cues.read_text(encoding="utf-8"))
        times = {row["vsnd"]: row["video_time_s"] for row in sheet["cues"] if row["mixed"]}
        self.assertEqual(times, {FIRE: 0.25, RELOAD: 0.75})
        self.assertEqual(sheet["duration_s"], 2.0)

    def test_skips_cleanly_without_sources_or_vpk(self):
        result = self.export({"duration_s": 4.0})
        self.assertIn("no Stage clips or FX", result.message())
        self.assertIsNone(result.wav)
        result = stage_sfx.export_reference(timeline(), OBJECTS, self.video, duration_s=4.0,
                                            vpk_path=None)
        self.assertIn("VPK was not found", result.message())
        self.assertEqual(list(Path(self.folder.name).iterdir()), [])

    def test_nothing_decodable_still_writes_the_cue_sheet(self):
        archive = stock({FIRE: vsnd_mp3(), RELOAD: vsnd_mp3()})
        result = self.export(archive=archive)
        self.assertIsNone(result.wav)
        self.assertEqual(result.mixed, 0)
        self.assertTrue(result.cues.is_file())
        self.assertIn("no stock sound decoded", result.message())

    def test_never_raises(self):
        class Broken(MemoryArchive):
            def read(self, path, max_bytes=None):
                raise OSError("disk gone")
        result = self.export(archive=Broken())
        self.assertEqual(result.mixed, 0)
        with mock.patch.object(stage_sfx, "write_wav", side_effect=OSError("disk full")),                 self.assertLogs("dolly", "WARNING"):
            result = self.export()
        self.assertIsNone(result.wav)
        self.assertIn("could not be written", result.message())
        self.assertTrue(result.problems)

    def test_write_wav_is_atomic(self):
        target = Path(self.folder.name) / "x.wav"
        stage_sfx.write_wav(target, array("h", [0, 0, 1, -1]))
        with wave.open(str(target), "rb") as reader:
            self.assertEqual(reader.getnframes(), 2)
        with self.assertRaises(ValueError):
            stage_sfx.write_wav(target, array("i", [0, 0]))
        self.assertEqual(sorted(p.name for p in Path(self.folder.name).iterdir()), ["x.wav"])
        self.assertEqual(struct.unpack_from("<4s", target.read_bytes())[0], b"RIFF")


class InstalledTests(unittest.TestCase):
    """A real Haze reload clip and muzzle flash against the installed stock
    archive (read-only), decoded with FFmpeg into a temporary folder."""

    REAL_VPK = Path(r"B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk")

    def test_a_real_reload_and_muzzle_flash_mix(self):
        from dolly import source2_assets, vpk_clip_events
        if not self.REAL_VPK.is_file():
            self.skipTest("stock pak01_dir.vpk is not installed on this machine")
        if source2_assets._native_decoder() is None:
            self.skipTest("DollyNative.dll is not built")
        if stage_sfx._ffmpeg() is None:
            self.skipTest("FFmpeg is not available")
        archive = source2_assets.open_archive(self.REAL_VPK)
        clip = "models/heroes_staging/haze/clips/reload_crouch_idle.vnmclip_c"
        events = vpk_clip_events.read_clip_events(archive, clip)
        self.assertEqual([s.name for s in events.sounds], ["reload_mid", "reload_end"])
        cues, _ = stage_fx.add_cue([], vpk_clip_events.muzzle_flash_for(HAZE, archive.exists),
                                   start_s=0.2, duration_s=0.25, uid=3, anchor="muzzle")
        value = {"duration_s": 3.0, "loop": False, "fx": cues,
                 "clips": [{"uid": 3, "clip_id": 1, "path": clip, "start_s": 0.5,
                            "duration_s": events.duration_s, "trim_in_s": 0.0, "speed": 1.0,
                            "loop": False}]}
        with tempfile.TemporaryDirectory() as folder:
            result = stage_sfx.export_reference(value, OBJECTS, Path(folder) / "take.mp4",
                                                duration_s=3.0, vpk_path=self.REAL_VPK)
            self.assertEqual((result.mixed, result.total), (3, 3), result.problems)
            sheet = json.loads(result.cues.read_text(encoding="utf-8"))
            self.assertTrue(sheet["cues"][0]["vsnd"].startswith("sounds/weapons/haze/"))
            with wave.open(str(result.wav), "rb") as reader:
                self.assertEqual(reader.getnframes(), 3 * 48000)


class WiringTests(unittest.TestCase):
    def test_editor_action_and_flag(self):
        from dolly import editor_wire
        self.assertEqual(editor_wire.STAGE_EXPORT_ACTIONS, ("set_video_sfx_ref",))
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-25], "set_video_sfx_ref")
        root = Path(__file__).resolve().parents[1]
        header = (root / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        self.assertIn("SetVideoSfxRef) == 198", header)
        drawer = (root / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        self.assertIn("Export reference SFX (.wav)", drawer)

    def test_the_choice_rides_bit_2_of_camera_export_flags(self):
        from dolly import editor_wire
        off = editor_wire.CONFIG.unpack(editor_wire.pack_config(2, 0, 0, {"video_usd_camera": True}))
        on = editor_wire.CONFIG.unpack(editor_wire.pack_config(
            2, 0, 0, {"video_usd_camera": True, "video_sfx_ref": True}))
        changed = [i for i, (a, b) in enumerate(zip(off, on)) if a != b]
        self.assertEqual(len(changed), 1)
        self.assertEqual((off[changed[0]], on[changed[0]]), (1, 5))
        with self.assertRaises(ValueError):
            editor_wire.pack_config(2, 0, 0, {"video_sfx_ref": 1})

    def test_dispatch_is_stage_only(self):
        from types import SimpleNamespace
        from dolly import editor_dispatch

        class Var:
            def __init__(self, value):
                self.value = value

            def get(self):
                return self.value

            def set(self, value):
                self.value = value

        def run(app, value):
            editor_dispatch.dispatch(app, {"action": "set_video_sfx_ref", "value": value,
                                           "pose": [0.0] * 7, "tick": 0, "paused": 1,
                                           "sequence": 1}, bridge=None, publish=lambda: None)

        def make(stage_map):
            return SimpleNamespace(controller=SimpleNamespace(_stage_map=stage_map),
                                   video_sfx_ref=Var(True), camera_tree=None,
                                   _selection_index=lambda _tree: -1, busy=False)

        stage = make("dev_stage")
        run(stage, 0)
        self.assertFalse(stage.video_sfx_ref.get())
        run(stage, 1)
        self.assertTrue(stage.video_sfx_ref.get())
        for value in (2, -1):
            with self.subTest(value=value), self.assertRaises(ValueError):
                run(stage, value)
        replay = make(None)
        with self.assertRaises(ValueError):
            run(replay, 0)
        self.assertTrue(replay.video_sfx_ref.get())


if __name__ == "__main__":
    unittest.main()
