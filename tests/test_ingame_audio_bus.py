"""Tests for in-game multi-bus audio wire (DLYBUS01), bus mute/solo, and dispatch ops."""
from __future__ import annotations

import math
import struct
import tempfile
import unittest
import wave
from pathlib import Path
from types import SimpleNamespace

from dolly import anim_audio, editor_dispatch, editor_publication, editor_wire, native_bridge


def _write_test_wav(path: Path, freq: float = 440.0, duration_s: float = 0.5, rate: int = 48000) -> Path:
    n = int(rate * duration_s)
    samples = [int(16000 * math.sin(2.0 * math.pi * freq * i / rate)) for i in range(n)]
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        wf.writeframes(struct.pack(f"<{n}h", *samples))
    return path


class TestAnimBusMuteSolo(unittest.TestCase):
    def test_bus_mute_and_solo_omitted_at_defaults(self):
        track = anim_audio.add_clip(None, "line01.wav", bus="voice", start_s=1.0, duration_s=2.0, name="Abrams 01")
        self.assertIsNotNone(track)
        self.assertNotIn("bus_muted", track)
        self.assertNotIn("bus_solo", track)

    def test_bus_mute_silences_clips_on_that_bus(self):
        track = anim_audio.add_clip(None, "v.wav", bus="voice", start_s=0.5, duration_s=1.5, name="Abrams 01")
        track = anim_audio.add_clip(track, "s.wav", bus="sfx", start_s=1.0, duration_s=0.8, name="Siphon Life")
        muted = anim_audio.toggle_bus_mute(track, "sfx")
        self.assertTrue(anim_audio.bus_effective_muted(muted, "sfx"))
        self.assertFalse(anim_audio.bus_effective_muted(muted, "voice"))
        audible = anim_audio.all_clips(muted, include_muted=False)
        self.assertEqual([c["bus"] for c in audible], ["voice"])
        # Unmuting returns cleanly to default (bus_muted omitted)
        unmuted = anim_audio.toggle_bus_mute(muted, "sfx")
        self.assertNotIn("bus_muted", unmuted)

    def test_bus_solo_silences_other_buses(self):
        track = anim_audio.add_clip(None, "v.wav", bus="voice", start_s=0.5, duration_s=1.5, name="Abrams 01")
        track = anim_audio.add_clip(track, "s.wav", bus="sfx", start_s=1.0, duration_s=0.8, name="Siphon Life")
        solo = anim_audio.toggle_bus_solo(track, "voice")
        self.assertEqual(solo["bus_solo"], "voice")
        self.assertFalse(anim_audio.bus_effective_muted(solo, "voice"))
        self.assertTrue(anim_audio.bus_effective_muted(solo, "sfx"))
        self.assertTrue(anim_audio.bus_effective_muted(solo, "music"))
        audible = anim_audio.all_clips(solo, include_muted=False)
        self.assertEqual([c["bus"] for c in audible], ["voice"])
        # Toggling same bus clears solo
        cleared = anim_audio.toggle_bus_solo(solo, "voice")
        self.assertNotIn("bus_solo", cleared)

    def test_cycle_duck_presets(self):
        track = anim_audio.add_clip(None, "v.wav", bus="voice", start_s=0.5, duration_s=1.5)
        t1 = anim_audio.cycle_duck_amount_db(track)  # from default -12 -> -18
        self.assertTrue(t1["auto_duck"])
        self.assertEqual(t1["duck_amount_db"], -18.0)
        t2 = anim_audio.cycle_duck_amount_db(t1)
        self.assertEqual(t2["duck_amount_db"], -24.0)
        t3 = anim_audio.cycle_duck_amount_db(t2)
        self.assertEqual(t3["duck_amount_db"], -6.0)
        t4 = anim_audio.cycle_duck_amount_db(t3)
        self.assertNotIn("duck_amount_db", t4)  # back to default -12.0


class TestAnimBusWire(unittest.TestCase):
    def test_dlybus01_layout_and_roundtrip(self):
        self.assertEqual(editor_wire.ANIM_BUS_OFFSET, 2275008)
        self.assertEqual(editor_wire.ANIM_BUS_BYTES, 2232)
        self.assertEqual(native_bridge.MAPPING_BYTES, 2297856)

        track = anim_audio.add_clip(None, "v1.wav", bus="voice", start_s=0.6, duration_s=2.3, name="Abrams 01")
        track = anim_audio.add_clip(track, "s1.wav", bus="sfx", start_s=2.0, duration_s=0.8, name="Siphon Life")
        track = anim_audio.toggle_auto_duck(track, True)
        track = anim_audio.toggle_export_stems(track, True)
        track = anim_audio.toggle_bus_mute(track, "sfx", True)
        track = anim_audio.toggle_bus_solo(track, "voice")

        blob = editor_wire.pack_anim_bus(42, {
            "track": track,
            "clip_peaks": {"v1.wav": [0.2, 0.8, 0.5, 1.0]},
            "audition": {"playing": True, "label": "Apollo 02", "pos_s": 0.8, "dur_s": 1.8, "seq": 7},
        })
        self.assertEqual(len(blob), editor_wire.ANIM_BUS_BYTES)
        out = editor_wire.unpack_anim_bus(blob)
        self.assertEqual(out["magic"], b"DLYBUS01")
        self.assertEqual(out["sequence"], 42)
        self.assertEqual(out["abi"], 1)
        self.assertTrue(out["flags"] & editor_wire.ANIM_BUS_FLAG_AUTO_DUCK)
        self.assertTrue(out["flags"] & editor_wire.ANIM_BUS_FLAG_EXPORT_STEMS)
        self.assertTrue(out["flags"] & editor_wire.ANIM_BUS_FLAG_SFX_MUTED)
        self.assertTrue(out["flags"] & editor_wire.ANIM_BUS_FLAG_VOICE_SOLO)
        self.assertTrue(out["audition_playing"])
        self.assertEqual(out["audition_label"], "Apollo 02")
        self.assertAlmostEqual(out["audition_dur_s"], 1.8, places=4)
        self.assertEqual(len(out["clips"]), 2)
        self.assertEqual(out["clips"][0]["bus"], "voice")
        self.assertEqual(out["clips"][0]["label"], "Abrams 01")
        self.assertGreater(out["clips"][0]["peaks"][3], 250)
        self.assertEqual(out["clips"][1]["bus"], "sfx")
        self.assertEqual(out["clips"][1]["label"], "Siphon Life")


class TestAnimBusDispatchAndPublication(unittest.TestCase):
    def _fake_app(self, track):
        from dolly.path import Project
        status = SimpleNamespace(value="", set=lambda v: setattr(status, "value", v))
        app = SimpleNamespace(
            project=Project(anim_audio=track),
            status_text=status,
            _anim_audio_player=None,
            _mark_dirty=lambda *a, **kw: None,
            _record_undo=lambda *a, **kw: None,
        )
        return app

    def test_dispatch_bus_ops_mute_solo_duck_stems_move_remove(self):
        track = anim_audio.add_clip(None, "v1.wav", bus="voice", start_s=1.0, duration_s=2.0, name="Abrams 01")
        app = self._fake_app(track)
        published = []
        publish = lambda: published.append(True)

        def send(op, a1=0.0, a2=0.0, a3=0.0):
            editor_dispatch._scene_anim_audio(
                app, {"value": 0, "pose": [float(op), float(a1), float(a2), float(a3), 0.0, 0.0, 0.0]},
                publish,
            )

        send(editor_dispatch.ANIM_AUDIO_TOGGLE_BUS_MUTE, 2)  # sfx
        self.assertIn("sfx", app.project.anim_audio["bus_muted"])
        send(editor_dispatch.ANIM_AUDIO_TOGGLE_BUS_SOLO, 1)  # voice
        self.assertEqual(app.project.anim_audio["bus_solo"], "voice")
        send(editor_dispatch.ANIM_AUDIO_CYCLE_DUCK, 0)       # toggle on
        self.assertTrue(app.project.anim_audio["auto_duck"])
        send(editor_dispatch.ANIM_AUDIO_CYCLE_DUCK, 1)       # cycle -12 -> -18
        self.assertEqual(app.project.anim_audio["duck_amount_db"], -18.0)
        send(editor_dispatch.ANIM_AUDIO_TOGGLE_STEMS)
        self.assertTrue(app.project.anim_audio["export_stems"])
        cid = app.project.anim_audio["clips"][0]["id"]
        send(editor_dispatch.ANIM_AUDIO_MOVE_CLIP, cid, 3.25)
        self.assertAlmostEqual(app.project.anim_audio["clips"][0]["start_s"], 3.25, places=3)
        send(editor_dispatch.ANIM_AUDIO_REMOVE_CLIP, cid)
        self.assertIsNone(app.project.anim_audio)  # empty track normalizes cleanly to None

    def test_publication_extracts_clip_mini_peaks(self):
        with tempfile.TemporaryDirectory() as td:
            wav = _write_test_wav(Path(td) / "vo_line.wav")
            track = anim_audio.add_clip(None, str(wav), bus="voice", start_s=0.5, duration_s=0.5, name="Abrams 01")
            app = self._fake_app(track)
            vals = editor_publication.anim_audio_values(app)
            peaks = vals["clip_peaks"].get(str(wav))
            self.assertIsNotNone(peaks)
            self.assertEqual(len(peaks), 16)
            self.assertGreater(max(peaks), 0.5)


if __name__ == "__main__":
    unittest.main()
