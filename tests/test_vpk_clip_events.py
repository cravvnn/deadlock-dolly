"""Stock clip events for Stage FX (dolly/vpk_clip_events.py): particle and
tagged-sound events of a clip, their timeline times inside a strip, the
cues Add clip FX makes and the muzzle-flash table."""
import unittest

from dolly import stage_fx, vpk_clip_events as events_mod

from stage_asset_fixtures import MemoryArchive, json_decoder, kv3

CLIP = "models/heroes_staging/haze/clips/reload_mid.vnmclip_c"
SMOKE = "particles/weapon_fx/haze/haze_reload_smoke.vpcf"
SPARK = "particles/abilities/haze/haze_dagger_spark.vpcf"


def event(kind, start, length=0.0, **fields):
    value = {"_class": kind, "m_flStartTime": {"m_flValue": start},
             "m_flDuration": {"m_flValue": length}}
    value.update(fields)
    return value


def clip_root(duration=2.0, events=()):
    return {"m_flDuration": duration, "m_events": list(events)}


class ParseTests(unittest.TestCase):
    def test_particle_and_sound_events(self):
        root = clip_root(2.0, [
            event("CNmParticleEvent", 0.5, 0.25, m_hParticleSystem=SMOKE + "_c", m_type="Create",
                  m_attachmentPoint0="muzzle_fx"),
            event("CNmParticleEvent", 0.25, m_hParticleSystem=SPARK, m_type="Create_CFG"),
            event("CNmParticleEvent", 0.1, m_hParticleSystem=SPARK, m_type="Destroy"),
            event("CNmParticleEvent", 0.1, m_hParticleSystem="particles/ui/hud_ring.vpcf",
                  m_type="Create"),
            event("CNmTaggedSoundEvent", 0.75, m_name=" reload_mid "),
            event("CNmTaggedSoundEvent", 0.1, m_name=""),
            event("CNmFootEvent", 0.3),
            {"_class": "CNmParticleEvent", "m_flStartTime": "x"},
            "junk",
        ])
        parsed = events_mod.parse_clip_events(root)
        self.assertEqual(parsed.duration_s, 2.0)
        self.assertEqual(parsed.particles, (
            events_mod.ParticleEvent(0.5, 0.0, SPARK, ""),
            events_mod.ParticleEvent(1.0, 0.5, SMOKE, "muzzle_fx")))
        self.assertEqual(parsed.sounds, (events_mod.SoundEvent(1.5, "reload_mid", ""),))

    def test_unusable_roots(self):
        for root in (None, [], {}, {"m_flDuration": 0}, {"m_flDuration": float("nan")},
                     {"m_flDuration": True}):
            with self.subTest(root=root):
                self.assertIsNone(events_mod.parse_clip_events(root))
        self.assertEqual(events_mod.parse_clip_events({"m_flDuration": 1.0, "m_events": None}).particles, ())

    def test_read_clip_events_through_the_archive(self):
        archive = MemoryArchive({CLIP: kv3("DATA", clip_root(2.0, [
            event("CNmParticleEvent", 0.5, m_hParticleSystem=SMOKE, m_type="Create")]))})
        parsed = events_mod.read_clip_events(archive, CLIP, json_decoder)
        self.assertEqual([p.path for p in parsed.particles], [SMOKE])
        self.assertIsNone(events_mod.read_clip_events(archive, "models/x/missing.vnmclip_c",
                                                      json_decoder))
        self.assertIsNone(events_mod.read_clip_events(archive, "models/x/clip.vmdl_c",
                                                      json_decoder))


class TimingTests(unittest.TestCase):
    def strip(self, **fields):
        value = {"uid": 3, "clip_id": 1, "start_s": 1.0, "duration_s": 4.0, "trim_in_s": 0.0,
                 "speed": 1.0, "loop": True}
        value.update(fields)
        return value

    def test_looping_strip_repeats_the_event(self):
        self.assertEqual(events_mod.strip_times(self.strip(), 2.0, 0.5), [1.5, 3.5])
        # Trim skips the clip's first second: the event at 0.5 comes back at 2.5.
        self.assertEqual(events_mod.strip_times(self.strip(trim_in_s=1.0), 2.0, 0.5), [2.5, 4.5])
        # Double speed plays the clip twice as often in the same span.
        self.assertEqual(events_mod.strip_times(self.strip(speed=2.0), 2.0, 0.5),
                         [1.25, 2.25, 3.25, 4.25])

    def test_one_shot_strip_plays_the_event_once_inside_its_span(self):
        self.assertEqual(events_mod.strip_times(self.strip(loop=False), 2.0, 0.5), [1.5])
        self.assertEqual(events_mod.strip_times(self.strip(loop=False, trim_in_s=1.0), 2.0, 0.5),
                         [])
        self.assertEqual(events_mod.strip_times(self.strip(loop=False, duration_s=0.25), 2.0, 0.5),
                         [])
        self.assertEqual(events_mod.strip_times(self.strip(loop=False, speed=0.5), 2.0, 1.0),
                         [3.0])

    def test_degenerate_inputs(self):
        self.assertEqual(events_mod.strip_times(self.strip(), 0.0, 0.5), [])
        self.assertEqual(events_mod.strip_times(self.strip(), 2.0, float("nan")), [])
        self.assertEqual(events_mod.strip_times(self.strip(speed=0.0), 2.0, 0.5), [])
        self.assertEqual(events_mod.strip_times(self.strip(start_s=299.9), 2.0, 0.5), [])

    def test_clip_fx_cues(self):
        clip = events_mod.ClipEvents(2.0, (
            events_mod.ParticleEvent(0.5, 0.0, SPARK, "muzzle_flash_l"),
            events_mod.ParticleEvent(1.0, 0.5, SMOKE, "weapon_hand_R")))
        cues = events_mod.clip_fx_cues(self.strip(duration_s=4.0, speed=0.5), clip)
        self.assertEqual(cues, [
            {"path": SPARK, "start_s": 2.0, "duration_s": events_mod.INSTANT_FX_SECONDS,
             "anchor": "muzzle_l"},
            {"path": SMOKE, "start_s": 3.0, "duration_s": 1.0, "anchor": "hand_r"}])
        self.assertEqual(len(events_mod.clip_fx_cues(self.strip(duration_s=200), clip, limit=5)), 5)
        # Each row is a valid add_cue argument set.
        added, _index = stage_fx.add_cue([], **{**cues[0], "uid": 3})
        self.assertEqual(added[0]["anchor"], "muzzle_l")


class NamingTests(unittest.TestCase):
    def test_anchor_for(self):
        for name, anchor in (("", "origin"), ("muzzle_fx", "muzzle"), ("muzzle_flash_l", "muzzle_l"),
                             ("muzzle_flash_r", "muzzle"), ("hand_L", "hand_l"),
                             ("weapon_hand_R", "hand_r"), ("sword_tip", "hand_r"),
                             ("head_fx", "head"), ("jetpack_port", "chest"),
                             ("foot_l", "pelvis"), ("something", "origin")):
            with self.subTest(name=name):
                self.assertEqual(events_mod.anchor_for(name), anchor)
                self.assertIn(events_mod.anchor_for(name), stage_fx.ANCHORS)

    def test_labels_and_hero_names(self):
        self.assertEqual(events_mod.clip_label(CLIP), "Haze Reload Mid")
        self.assertEqual(events_mod.clip_label(
            "models/heroes_staging/hornet_v3/clips/shoot.vnmclip_c"), "Hornet Shoot")
        self.assertEqual(events_mod.clip_label(""), "Clip")
        self.assertEqual(events_mod.model_source("Models\\heroes_staging\\Haze\\haze.vmdl_c"),
                         "models/heroes_staging/haze/haze.vmdl")
        self.assertEqual(events_mod.hero_names("models/heroes_staging/kelvin_v2/kelvin.vmdl"),
                         ["kelvin"])
        self.assertEqual(events_mod.hero_names("models/heroes_wip/x_v3/y.vmdl"), ["x", "y"])

    def test_muzzle_flash_table_and_fallbacks(self):
        haze = "models/heroes_staging/haze/haze.vmdl"
        flash = events_mod.MUZZLE_FLASHES[haze]
        self.assertEqual(events_mod.muzzle_flash_for(haze + "_c"), flash)
        self.assertEqual(events_mod.muzzle_flash_for(haze, lambda p: p == flash + "_c"), flash)
        # A listed flash missing from the archive falls back by hero name, then generic.
        guessed = "particles/weapon_fx/haze/haze_muzzle_flash.vpcf"
        self.assertEqual(events_mod.muzzle_flash_for("models/heroes_staging/haze/other.vmdl",
                                                     lambda p: p == guessed + "_c"), guessed)
        self.assertEqual(events_mod.muzzle_flash_for(haze, lambda p: False),
                         events_mod.GENERIC_MUZZLE_FLASH)
        self.assertEqual(events_mod.muzzle_flash_for("models/props/crate.vmdl"),
                         events_mod.GENERIC_MUZZLE_FLASH)
        for model, path in events_mod.MUZZLE_FLASHES.items():
            with self.subTest(model=model):
                self.assertTrue(model.endswith(".vmdl") and model == model.casefold())
                self.assertTrue(stage_fx.valid_path(path))
        self.assertTrue(stage_fx.valid_path(events_mod.GENERIC_MUZZLE_FLASH))

    def test_muzzle_fx_predicate(self):
        for path in (events_mod.GENERIC_MUZZLE_FLASH, events_mod.GENERIC_MUZZLE_FLASH + "_c",
                     "particles\\weapon_fx\\haze\\haze_muzzle_flash.vpcf",
                     "particles/abilities/haze/haze_shoot_glow.vpcf",
                     *events_mod.MUZZLE_FLASHES.values()):
            with self.subTest(path=path):
                self.assertTrue(events_mod.is_muzzle_fx(path))
        for path in ("particles/weapon_fx/haze/haze_bullet_impact.vpcf",
                     "particles/weapon_fx/generic_blood_splat.vpcf",
                     "particles/weapon_fx/haze/haze_tracer.vpcf",
                     "particles/abilities/haze/haze_dagger_spark.vpcf",
                     "particles/explosions/grenade_explosion.vpcf",
                     SMOKE, "", None, 3):
            with self.subTest(path=path):
                self.assertFalse(events_mod.is_muzzle_fx(path))


if __name__ == "__main__":
    unittest.main()
