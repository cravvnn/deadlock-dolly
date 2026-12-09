"""Unit tests for Wave 1 closeout (B-02, B-03, B-07) and B-12 per-demo sidecar."""
from __future__ import annotations

from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest

from dolly import cinema, controller, demo_sidecar, editor_dispatch, editor_wire, layer_modes, media_wire, video_export


class ExposureControlTests(unittest.TestCase):
    def _make_controller(self, cvars: dict[str, float]):
        ctrl = controller.Controller()
        written = {}
        ctrl._require_quiet_session = lambda _verb: None
        ctrl._console_cvar = lambda name: cvars.get(name)

        def write_look(values):
            written.update(values)
            cvars.update(values)

        ctrl._write_look_values = write_look
        ctrl._restore_cvar_journal = lambda journal, _msg: (cvars.update(journal), journal.clear())
        ctrl._alive = lambda: True
        ctrl._session = SimpleNamespace(pid=1234)
        return ctrl, written

    def test_auto_exposure_lock_journals_and_restores(self):
        cvars = {"mat_tonemap_force_rate": 1.0}
        ctrl, _ = self._make_controller(cvars)
        self.assertEqual(ctrl.status()["scene_appearance_flags"] & 32, 0)
        ctrl.toggle_auto_exposure_lock()
        self.assertEqual(cvars["mat_tonemap_force_rate"], 0.0)
        self.assertEqual(ctrl.status()["scene_appearance_flags"] & 32, 32)
        ctrl.toggle_auto_exposure_lock()
        self.assertEqual(cvars["mat_tonemap_force_rate"], 1.0)
        self.assertEqual(ctrl.status()["scene_appearance_flags"] & 32, 0)

    def test_exposure_pin_journals_updates_and_clears(self):
        cvars = {"mat_tonemap_force_scale": 0.0}
        ctrl, _ = self._make_controller(cvars)
        ctrl.set_exposure_pin(1.75)
        self.assertEqual(cvars["mat_tonemap_force_scale"], 1.75)
        self.assertEqual(ctrl.status()["scene_appearance_flags"] & 64, 64)
        self.assertAlmostEqual(ctrl.status()["exposure_pin"], 1.75)
        # Second update keeps the original baseline (0.0), not 1.75.
        ctrl.set_exposure_pin(2.5)
        self.assertEqual(cvars["mat_tonemap_force_scale"], 2.5)
        ctrl.set_exposure_pin(0.0)
        self.assertEqual(cvars["mat_tonemap_force_scale"], 0.0)
        self.assertEqual(ctrl.status()["scene_appearance_flags"] & 64, 0)
        self.assertEqual(ctrl.status()["exposure_pin"], 0.0)

    def test_exposure_pin_write_failure_leaves_no_journal(self):
        cvars = {"mat_tonemap_force_scale": 0.0}
        ctrl, _ = self._make_controller(cvars)

        def failing_write(_values):
            raise RuntimeError("console write failed")

        ctrl._write_look_values = failing_write
        with self.assertRaises(RuntimeError):
            ctrl.set_exposure_pin(1.5)
        self.assertFalse(ctrl._exposure_pin_restore)
        self.assertEqual(ctrl.status()["scene_appearance_flags"] & 64, 0)
        self.assertEqual(cvars["mat_tonemap_force_scale"], 0.0)

    def test_missing_exposure_cvars_refuse_cleanly(self):
        ctrl, _ = self._make_controller({})
        with self.assertRaises(RuntimeError):
            ctrl.toggle_auto_exposure_lock()
        with self.assertRaises(RuntimeError):
            ctrl.set_exposure_pin(1.2)
        with self.assertRaises(ValueError):
            ctrl.set_exposure_pin(0.05)

    def test_debug_view_wire_packs_exposure_pin_centis(self):
        raw = editor_wire.pack_debug_view(2, 0, available=True, exposure_pin=1.85)
        _magic, seq, abi, view, flags = editor_wire.DEBUG_VIEW_CONFIG.unpack(raw)
        self.assertEqual((seq, abi, view), (2, editor_wire.DEBUG_VIEW_ABI, 0))
        self.assertEqual(flags & 1, 1)
        self.assertEqual((flags >> 8) & 0xFFF, 185)


class CleanWorldAndSkyLayerTests(unittest.TestCase):
    def test_media_wire_clean_world_plate_bit(self):
        raw = media_wire.pack_command(
            2, "start_video", path=r"C:\out\world.mp4", fixed_step=True,
            plate="world", clean_world_plate=True)
        fields = media_wire.COMMAND.unpack(raw)
        reserved = fields[6]
        self.assertEqual((reserved >> 7) & 7, media_wire.PLATES.index("world"))
        self.assertTrue(bool(reserved & 1024))

    def test_sky_layer_and_clean_world_options_validate(self):
        self.assertIn("sky", layer_modes.LayerModesMixin.LAYER_MODES)
        self.assertIn("Skybox", layer_modes.LayerModesMixin.LAYER_MODES["sky"]["keep"])
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "shot.mp4"
            fake_ffmpeg = Path(tmp) / "ffmpeg.exe"
            fake_ffmpeg.write_bytes(b"")
            opts = video_export.VideoOptions(
                out, fixed_step=True, ffmpeg_path=fake_ffmpeg,
                layers=("world", "sky"), clean_world_plate=True).validated()
            self.assertEqual(opts.layers, ("world", "sky"))
            self.assertTrue(opts.clean_world_plate)


class ExportFlagValidationTests(unittest.TestCase):
    def test_pack_config_rejects_non_bool_clean_world_and_sky(self):
        baseline = editor_wire.pack_config(2, 0, 0, {"video_clean_world_plate": True,
                                                     "video_layer_sky": True})
        self.assertIsInstance(baseline, bytes)
        for key in ("video_clean_world_plate", "video_layer_sky"):
            for bad in (1, 0, "yes", 1.0, None):
                with self.subTest(key=key, value=bad), self.assertRaises(ValueError):
                    editor_wire.pack_config(2, 0, 0, {key: bad})


class FastReplayPanelTests(unittest.TestCase):
    def setUp(self):
        import tkinter as tk
        try:
            self.root = tk.Tk()
        except tk.TclError:
            self.skipTest("Tk display unavailable")
        self.root.withdraw()
        from dolly.ui.fast_replay_panel import FastReplayActions, FastReplayPanel
        self.saved = []
        self.tick = 0
        actions = FastReplayActions(
            set_filter=lambda _mask: None, set_loop=lambda *_args: None,
            step=lambda _n: None, play_pause=lambda: None,
            current_tick=lambda: self.tick, save_notes=self.saved.append)
        self.panel = FastReplayPanel(self.root, actions)

    def tearDown(self):
        root = getattr(self, "root", None)
        if root is not None:
            try:
                root.destroy()
            except Exception:  # noqa: BLE001
                pass

    def _active(self, **extra):
        status = {"active": True, "tick": 10, "total_ticks": 100, "hide_mask": 0,
                  "loop_enabled": False, "loop_in": 0, "loop_out": 0,
                  "markers": [{"tick": 50, "label": "Fight"}], "notes": ""}
        status.update(extra)
        self.panel.refresh(status)

    def _type_notes(self, text):
        self.panel.notes_text.delete("1.0", "end")
        self.panel.notes_text.insert("1.0", text)

    def test_close_flushes_unsaved_notes(self):
        self._active()
        self._type_notes("angle on Abram")
        self.panel._on_close()
        self.assertEqual(self.saved, ["angle on Abram"])
        self.assertFalse(self.panel.exists())

    def test_deactivation_flushes_notes_and_clears_stale_workspace(self):
        self._active()
        self.assertEqual(self.panel.marker_list.size(), 1)
        self._type_notes("check the push")
        self.panel.refresh({"active": False})
        self.assertEqual(self.saved, ["check the push"])
        self.assertEqual(self.panel._markers, [])
        self.assertEqual(self.panel.marker_list.size(), 0)
        self.assertEqual(self.panel.notes_text.get("1.0", "end-1c"), "")
        self.assertEqual(self.panel._last_notes, "")

    def test_loop_focus_guard_checks_only_loop_entries(self):
        self._active()
        self.assertEqual(len(self.panel._loop_entries), 2)
        self.assertTrue(set(self.panel._loop_entries) <= set(self.panel._controls))
        # Focus on a non-loop control (a transport button) never holds the sync off.
        self.panel._focused = lambda: self.panel._controls[-1]
        self._active(loop_enabled=True, loop_in=200, loop_out=400)
        self.assertEqual((self.panel.loop_in.get(), self.panel.loop_out.get()), ("200", "400"))
        # A focused loop entry keeps the user's typing.
        self.panel._focused = lambda: self.panel._loop_entries[0]
        self.panel.loop_in.set("250")
        self._active(loop_enabled=True, loop_in=200, loop_out=400)
        self.assertEqual(self.panel.loop_in.get(), "250")

    def test_set_mark_with_loop_off_survives_refresh(self):
        self._active()
        self.tick = 1234
        self.panel._set_mark("in")
        self._active()  # loop still off, status In / Out unchanged
        self.assertEqual(self.panel.loop_in.get(), "1234")


class SocialSafeGuideTests(unittest.TestCase):
    def test_framing_guide_social_safe_roundtrip(self):
        for preset in range(len(cinema.SOCIAL_SAFE_PRESETS)):
            guide = cinema.FramingGuide(cinema.GUIDE_THIRDS, 5, 80, preset)
            flags = cinema.framing_flags(True, guide)
            self.assertTrue(cinema.valid_framing_flags(flags))
            decoded = cinema.decode_framing_flags(flags)
            self.assertEqual(decoded, guide)

    def test_set_framing_guide_dispatch_accepts_social_safe(self):
        published = []
        app = SimpleNamespace(
            app_settings=SimpleNamespace(framing_grid_enabled=True),
            framing_guide=cinema.FramingGuide(),
            status_text=SimpleNamespace(set=lambda _msg: None),
        )
        editor_dispatch._set_framing_guide(
            app, {"value": 0, "pose": [5, 75, cinema.GUIDE_THIRDS, 2, 0, 0, 0]},
            lambda: published.append(True))
        self.assertEqual(app.framing_guide, cinema.FramingGuide(cinema.GUIDE_THIRDS, 5, 75, 2))
        self.assertEqual(published, [True])


class DemoSidecarTests(unittest.TestCase):
    def test_atomic_save_load_without_touching_demo(self):
        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "match_123.dem"
            original_bytes = b"PBDEMS2\x00original-replay-data"
            demo.write_bytes(original_bytes)

            from dolly.fast_replay import FILTER_MASK
            mask = FILTER_MASK
            ws = demo_sidecar.DemoWorkspace(loop_enabled=True, loop_in=1200, loop_out=2400, hide_mask=mask)
            ws = demo_sidecar.with_marker(ws, 1800, "Teamfight ult")
            ws = demo_sidecar.with_marker(ws, 900, "Intro pan")
            ws = demo_sidecar.with_notes(ws, "Midtown mid-boss push\nCheck Abram angle")
            ws = demo_sidecar.with_linked_shot(ws, r"C:\shots\midboss.json")

            saved_path = demo_sidecar.save(demo, ws)
            self.assertEqual(saved_path, demo_sidecar.sidecar_path(demo))
            self.assertEqual(demo.read_bytes(), original_bytes)

            loaded = demo_sidecar.load(demo)
            self.assertEqual(loaded.loop_enabled, True)
            self.assertEqual((loaded.loop_in, loaded.loop_out), (1200, 2400))
            self.assertEqual(loaded.hide_mask, mask)
            self.assertEqual([m.tick for m in loaded.markers], [900, 1800])
            self.assertEqual([m.label for m in loaded.markers], ["Intro pan", "Teamfight ult"])
            self.assertIn("Midtown mid-boss push", loaded.notes)
            self.assertEqual(loaded.linked_shots, (r"C:\shots\midboss.json",))

            ws2 = demo_sidecar.without_marker(loaded, 900)
            self.assertEqual([m.tick for m in ws2.markers], [1800])

    def test_corrupt_or_missing_sidecar_returns_empty(self):
        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "broken.dem"
            demo.write_bytes(b"PBDEMS2")
            self.assertTrue(demo_sidecar.load(demo).is_empty())
            demo_sidecar.sidecar_path(demo).write_text("{not json", encoding="utf-8")
            self.assertTrue(demo_sidecar.load(demo).is_empty())

    def test_set_demo_notes_persists_cleanly_after_fast_replay_closes(self):
        from dolly.fast_replay_control import FastReplayMixin

        class StubCtrl(FastReplayMixin):
            def __init__(self, demo_path):
                self._demo = demo_path
                self._fast = None
                self._demo_workspace = None
                self._startup_evidence = {}
                self.fast_replay_enabled = True
                self._stage_map = None

        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "match_456.dem"
            demo.write_bytes(b"PBDEMS2")
            ctrl = StubCtrl(demo)
            ctrl._load_demo_workspace(SimpleNamespace(set_filter=lambda _m: None, set_loop=lambda *_a: None))
            # Simulate stream teardown before the panel's deactivation notes flush runs.
            ctrl._close_fast_replay()
            ctrl._demo = None
            status = ctrl.set_demo_notes("Saved right on game exit")
            self.assertFalse(status["active"])
            reloaded = demo_sidecar.load(demo)
            self.assertEqual(reloaded.notes, "Saved right on game exit")


if __name__ == "__main__":
    unittest.main()
