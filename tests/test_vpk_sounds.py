"""Tests for L2-03 VPK Hero Voiceline & Conversation Browser + Multi-Bus Stage Audio UI."""
from __future__ import annotations

from pathlib import Path
import tempfile
import tkinter as tk
import unittest

from dolly import anim_audio as aa
from dolly import gui_theme
from dolly import sound_browser_ui
from dolly import vpk_sounds as vs
from dolly.path import Keyframe, Project


def _sample_catalog() -> vs.SoundCatalog:
    entries = [
        "sounds/vo/atlas/atlas_match_start_atlas_bebop_convo01_01.vsnd_c",
        "sounds/vo/bebop/bebop_match_start_atlas_bebop_convo01_02.vsnd_c",
        "sounds/vo/atlas/atlas_match_start_atlas_bebop_convo01_03.vsnd_c",
        "sounds/vo/bebop/bebop_match_start_atlas_bebop_convo01_04.vsnd_c",
        "sounds/vo/atlas/atlas_kill_streak_01.vsnd_c",
        "sounds/vo/gigawatt/gigawatt_ult_ready_01.vsnd_c",
        "sounds/vo/announcer/female_patron/patron_female_match_start_01.vsnd_c",
        "sounds/abilities/atlas/atlas_charge_impact_01.vsnd_c",
        "sounds/weapons/haze/haze_wpn_fire_01.vsnd_c",
    ]
    rows = []
    for entry in sorted(entries):
        cat, hkey, cid, label, turn = vs._classify_entry(entry)
        rows.append(vs.SoundRow(
            id=len(rows), category=cat, hero_key=hkey, hero_name=vs.hero_label(hkey),
            convo_id=cid, convo_turn=turn, name=label, path=entry,
        ))
    return vs._finalize_catalog("C:/Deadlock/game/citadel/pak01_dir.vpk", 123456, 789012, rows)


class VpkSoundCatalogTests(unittest.TestCase):
    def test_conversation_stitching_across_hero_folders(self):
        cat = _sample_catalog()
        self.assertEqual(len(cat.conversations), 1)
        chain = cat.conversations[0]
        self.assertIn("Abrams", chain.heroes)
        self.assertIn("Bebop", chain.heroes)
        self.assertEqual([t.convo_turn for t in chain.turns], [1, 2, 3, 4])
        self.assertEqual([t.hero_name for t in chain.turns], ["Abrams", "Bebop", "Abrams", "Bebop"])

    def test_index_write_read_roundtrip_and_corruption_guard(self):
        cat = _sample_catalog()
        with tempfile.TemporaryDirectory() as td:
            idx = vs.write_index(cat, cache_dir=td)
            self.assertTrue(idx.is_file())
            reloaded = vs.read_index(cache_dir=td)
            self.assertIsNotNone(reloaded)
            self.assertEqual(reloaded.fingerprint, cat.fingerprint)
            self.assertEqual(len(reloaded.rows), len(cat.rows))
            self.assertEqual(len(reloaded.conversations), 1)

            idx.write_text("CORRUPT\n", encoding="utf-8")
            self.assertIsNone(vs.read_index(cache_dir=td))

    def test_search_filters_and_conversations(self):
        cat = _sample_catalog()
        self.assertEqual(len(vs.search(cat, category="Abilities")), 1)
        self.assertEqual(len(vs.search(cat, category="Weapons")), 1)
        self.assertEqual(len(vs.search(cat, category="Conversations")), 4)
        self.assertEqual(len(vs.search(cat, "seven", category="Voicelines")), 1)
        self.assertEqual(len(vs.search_conversations(cat, hero_key="atlas")), 1)
        self.assertEqual(len(vs.search_conversations(cat, hero_key="haze")), 0)

    def test_drop_voiceline_and_conversation_keep_music_track_separate(self):
        cat = _sample_catalog()
        music_track = aa.validate({
            "path": "C:/music/bgm.wav",
            "name": "Cyberpunk_Bed.wav",
            "duration_s": 24.0,
            "include_in_export": True,
            "auto_duck": True,
        })
        chain = cat.conversations[0]
        extracted = [(turn, Path(f"C:/cache/turn_{i}.wav"), 1.8) for i, turn in enumerate(chain.turns)]
        updated = vs.drop_conversation_to_track(music_track, chain, extracted, start_s=2.0, turn_gap_s=0.25)

        # Primary music track stays intact on music bus; 4 conversation turns land sequentially on voice bus!
        self.assertEqual(updated["path"], "C:/music/bgm.wav")
        self.assertEqual(updated.get("bus", aa.DEFAULT_BUS), "music")
        self.assertEqual(len(updated["clips"]), 4)
        self.assertTrue(all(c["bus"] == "voice" for c in updated["clips"]))
        starts = [c["start_s"] for c in updated["clips"]]
        self.assertAlmostEqual(starts[0], 2.0, places=2)
        self.assertAlmostEqual(starts[1], 4.05, places=2)
        self.assertAlmostEqual(starts[2], 6.10, places=2)
        self.assertAlmostEqual(starts[3], 8.15, places=2)

        # Dropping an ability sound lands cleanly on sfx bus!
        ability_row = vs.search(cat, category="Abilities")[0]
        updated2 = vs.drop_sound_to_track(updated, ability_row, Path("C:/cache/charge.wav"),
                                          start_s=1.0, duration_s=0.9)
        sfx_clips = [c for c in updated2["clips"] if c["bus"] == "sfx"]
        self.assertEqual(len(sfx_clips), 1)

    def test_offline_vo_transcripts_roundtrip_and_quote_search(self):
        with tempfile.TemporaryDirectory() as td:
            citadel = Path(td) / "citadel"
            loc = citadel / "resource" / "localization" / "citadel_generated_vo"
            loc.mkdir(parents=True)
            (loc / "citadel_generated_vo_english.txt").write_text(
                '\ufeff"lang"\n{\n  "Language" "English"\n  "Tokens"\n  {\n'
                '    "atlas_match_start_atlas_bebop_convo01_01_hero_zipline_3d" "You\'re Mikhail\'s son, right?"\n'
                '    "atlas_ally_astro_bounce_pad_01_hero_3d" "Let\'s go!"\n'
                '    "patron_female_ally_atlas_start_01_announcer" "Detective Abrams..."\n'
                '  }\n}\n',
                encoding="utf-8",
            )
            fake_vpk = citadel / "pak01_dir.vpk"
            fake_vpk.write_bytes(b"")
            transcripts = vs.load_vo_transcripts(fake_vpk)
            self.assertEqual(
                vs._lookup_transcript(transcripts, "atlas_match_start_atlas_bebop_convo01_01"),
                "You're Mikhail's son, right?",
            )
            self.assertEqual(
                vs._lookup_transcript(transcripts, "atlas_match_start_atlas_bebop_convo01_01_hero_zipline_3d"),
                "You're Mikhail's son, right?",
            )
            self.assertEqual(
                vs._lookup_transcript(transcripts, "atlas_ally_astro_bounce_pad_01"),
                "Let's go!",
            )
            self.assertEqual(
                vs._lookup_transcript(transcripts, "patron_female_ally_atlas_start_01"),
                "Detective Abrams...",
            )
            self.assertEqual(vs.hero_label("mokrill"), "Mo & Krill")
            row = vs.SoundRow(
                id=0, category="Voicelines", hero_key="atlas", hero_name="Abrams",
                convo_id="match_start_atlas_bebop_convo01", convo_turn=1,
                name="Match Start Atlas Bebop Convo01 01",
                path="sounds/vo/atlas/atlas_match_start_atlas_bebop_convo01_01.vsnd_c",
                transcript="You're Mikhail's son, right?",
            )
            cat = vs._finalize_catalog(str(fake_vpk), 12, 34, [row])
            vs.write_index(cat, cache_dir=td)
            reloaded = vs.read_index(cache_dir=td)
            self.assertIsNotNone(reloaded)
            self.assertEqual(reloaded.rows[0].transcript, "You're Mikhail's son, right?")
            self.assertEqual(len(vs.search(reloaded, "mikhail", category="Voicelines")), 1)
            self.assertEqual(len(vs.search_conversations(reloaded, "mikhail")), 1)


class SoundBrowserUiTests(unittest.TestCase):
    def test_window_and_multibus_canvas_build_in_kara_kit(self):
        root = tk.Tk()
        root.withdraw()
        try:
            gui_theme.apply(root)
            cat = _sample_catalog()

            class FakeApp:
                def __init__(self, r):
                    self.root = r
                    self._anim_playhead = 3.2
                    self.project = Project(
                        name="Hideout Dialogue",
                        keyframes=[Keyframe(0.0, 0, 0, 0, 0, 0, 90), Keyframe(12.0, 10, 0, 0, 0, 0, 90)],
                        anim_audio=aa.validate({
                            "path": "C:/music/bgm.wav",
                            "name": "Noir_Theme_120bpm.wav",
                            "duration_s": 14.0,
                            "waveform_peaks": [0.25, 0.7, 0.5, 0.9, 0.4, 0.8] * 8,
                            "include_in_export": True,
                            "export_stems": True,
                            "auto_duck": True,
                            "duck_amount_db": -12.0,
                            "clips": [
                                {"id": 1, "path": "C:/vo/t1.wav", "name": "Abrams (01): Match Start",
                                 "bus": "voice", "start_s": 1.5, "duration_s": 2.2, "gain_db": 0.0, "muted": False},
                                {"id": 2, "path": "C:/vo/t2.wav", "name": "Bebop (02): Match Start",
                                 "bus": "voice", "start_s": 4.0, "duration_s": 2.4, "gain_db": 0.0, "muted": False},
                                {"id": 3, "path": "C:/sfx/charge.wav", "name": "Abrams: Charge Impact",
                                 "bus": "sfx", "start_s": 0.8, "duration_s": 1.1, "gain_db": -2.0, "muted": False},
                            ],
                        }),
                    )

            app = FakeApp(root)
            win = sound_browser_ui.SoundBrowserWindow(app, auto_load=False)
            win._on_catalog_loaded(cat)
            win.window.update_idletasks()

            self.assertEqual(len(win._visible_chains), 1)
            self.assertEqual(win._active_category, "Conversations")

            # Select a clip on the canvas & verify live inspector populates cleanly.
            win._on_clip_selected(1)
            self.assertIn("Abrams", win._clip_label_var.get())
            self.assertEqual(win._clip_start_var.get(), "1.50")

            # Switch category via segmented switch & confirm Voicelines render.
            win._set_category("Voicelines")
            self.assertGreaterEqual(len(win._visible_rows), 1)

            # Typing schedules a debounced refresh and flushes cleanly when processed.
            win._query_var.set("seven")
            self.assertIsNotNone(win._search_after_id)
            win._run_scheduled_search()
            self.assertEqual(len(win._visible_rows), 1)
            self.assertEqual(win._visible_rows[0].hero_name, "Seven")
            win.close()
        finally:
            root.destroy()


if __name__ == "__main__":
    unittest.main()
