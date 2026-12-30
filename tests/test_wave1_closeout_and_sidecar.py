"""Unit tests for Wave 1 closeout (B-02, B-03, B-07) and B-12 per-demo sidecar."""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from dolly import (cinema, controller, demo_sidecar, demo_workspace, editor_dispatch, editor_wire, layer_modes,
                   media_wire, video_export)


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


class _Var:
    def __init__(self, value):
        self.value = value

    def get(self):
        return self.value

    def set(self, value):
        self.value = value


class PovDurationTests(unittest.TestCase):
    """Avis Dea: the in-game Replay duration dropdown snapped back to 10 seconds."""

    def _app(self):
        return SimpleNamespace(busy=False, video_pov_duration=_Var("10"),
                               video_source=_Var("Player POV"))

    def test_in_game_choice_is_whole_seconds_and_publishes_at_once(self):
        from dolly import editor_publication
        app = self._app()
        published = []

        def publish():
            published.append(editor_publication._pov_duration(app))

        self.assertTrue(editor_dispatch._dispatch(
            app, {"action": "set_pov_duration", "value": 30.0}, Mock(), publish=publish) is not False)
        self.assertEqual(app.video_pov_duration.get(), "30")
        self.assertEqual(published, [30.0])
        from dolly.ui.export_page import POV_SECONDS
        for value in (1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0):
            editor_dispatch._dispatch(app, {"action": "set_pov_duration", "value": value}, Mock(),
                                      publish=lambda: None)
            self.assertIn(app.video_pov_duration.get(), POV_SECONDS)
        with self.assertRaises(ValueError):
            editor_dispatch._dispatch(app, {"action": "set_pov_duration", "value": 500.0}, Mock(),
                                      publish=lambda: None)

    def test_in_game_source_change_publishes_at_once(self):
        app = self._app()
        app._video_source_changed = Mock()
        publish = Mock()
        editor_dispatch._dispatch(app, {"action": "set_video_source", "value": 0}, Mock(), publish=publish)
        self.assertEqual(app.video_source.get(), "Camera path")
        app._video_source_changed.assert_called_once_with()
        publish.assert_called_once_with()

    def test_desktop_replay_seconds_dropdown_republishes(self):
        from dolly import gui, gui_layout
        app = Mock()
        view = Mock()
        with patch("dolly.ui.export_page.ExportPage", return_value=view), \
                patch("dolly.screenshot_ui.build"):
            gui_layout.build_export(app)
        view.video_pov_duration_combo.bind.assert_any_call("<<ComboboxSelected>>",
                                                           app._pov_duration_changed)
        stub = SimpleNamespace(closed=False, _editor_closed=False)
        stub._publish_native_editor_state = lambda: gui.DollyApp._publish_native_editor_state(stub)
        with patch.object(gui.editor_session, "configure") as configure:
            gui.DollyApp._pov_duration_changed(stub)
        configure.assert_called_once_with(stub)
        # A failed publication waits for the next poll instead of raising into Tk.
        with patch.object(gui.editor_session, "configure", side_effect=RuntimeError("no game")):
            gui.DollyApp._pov_duration_changed(stub)

    def test_player_pov_reads_as_the_creator_f9_path(self):
        from dolly.ui import export_page
        self.assertEqual(export_page.SOURCES, ("Camera path", "Player POV"))
        self.assertIn("Player POV (Follow)", export_page.POV_HINT)
        self.assertIn("without a camera path", export_page.POV_HINT)


class _WorkspaceDir:
    """Keep replay workspaces in a temporary folder (never the user's APPDATA)."""

    def setUp(self):
        self._ws_tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._ws_tmp.cleanup)
        patcher = patch.object(demo_workspace, "workspace_dir", lambda: Path(self._ws_tmp.name))
        patcher.start()
        self.addCleanup(patcher.stop)
        demo_workspace._INDEX_CACHE.clear()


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


class DemoSidecarTests(_WorkspaceDir, unittest.TestCase):
    """The pre-B-12 ``<demo>.dolly-demo.json`` is only read, then imported."""

    LEGACY = {"format": "deadlock-dolly-demo-workspace", "version": 1, "loop_enabled": True,
              "loop_in": 1200, "loop_out": 2400, "hide_mask": 2,
              "markers": [{"tick": 1800, "label": "Teamfight ult"}, {"tick": 900, "label": "Intro pan"}],
              "notes": "Midtown mid-boss push", "hero_renames": {},
              "linked_shots": [r"C:\shots\midboss.json"]}

    def test_legacy_reader_is_lenient_and_read_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "match_123.dem"
            demo.write_bytes(b"PBDEMS2\x00original-replay-data")
            demo_sidecar.sidecar_path(demo).write_text(json.dumps(self.LEGACY), encoding="utf-8")
            loaded = demo_sidecar.load(demo)
            self.assertIsInstance(loaded, demo_sidecar.LegacyWorkspace)
            self.assertEqual((loaded.loop_in, loaded.loop_out, loaded.loop_enabled), (1200, 2400, True))
            self.assertEqual([m.tick for m in loaded.markers], [900, 1800])
            self.assertFalse(hasattr(demo_sidecar, "save"))
            self.assertFalse(hasattr(demo_sidecar, "with_marker"))

    def test_corrupt_or_missing_sidecar_returns_empty(self):
        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "broken.dem"
            demo.write_bytes(b"PBDEMS2")
            self.assertTrue(demo_sidecar.load(demo).is_empty())
            demo_sidecar.sidecar_path(demo).write_text("{not json", encoding="utf-8")
            self.assertTrue(demo_sidecar.load(demo).is_empty())

    def test_legacy_sidecar_is_imported_then_removed(self):
        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "match_123.dem"
            original = b"PBDEMS2\x00original-replay-data"
            demo.write_bytes(original)
            demo_sidecar.sidecar_path(demo).write_text(json.dumps(self.LEGACY), encoding="utf-8")
            loaded = demo_workspace.load(demo)
            ws = loaded.workspace
            self.assertEqual(loaded.state, "ok")
            self.assertEqual((ws.loop_in, ws.loop_out, ws.loop_enabled), (1200, 2400, True))
            self.assertEqual([(m.tick, m.label, m.color) for m in ws.markers],
                             [(900, "Intro pan", 0), (1800, "Teamfight ult", 0)])
            self.assertEqual(ws.recent_shots, (r"C:\shots\midboss.json",))
            self.assertEqual(demo.read_bytes(), original)
            self.assertEqual([p.name for p in Path(tmp).iterdir()], ["match_123.dem"])
            self.assertTrue(demo_workspace.workspace_path(loaded.key).is_file())

    def test_set_demo_notes_persists_cleanly_after_fast_replay_closes(self):
        from dolly.demo_loop import DemoWorkspaceMixin
        from dolly.fast_replay_control import FastReplayMixin

        class StubCtrl(DemoWorkspaceMixin, FastReplayMixin):
            def __init__(self, demo_path):
                self._demo = demo_path
                self._fast = None
                self._startup_evidence = {}
                self._stage_map = None

        with tempfile.TemporaryDirectory() as tmp:
            demo = Path(tmp) / "match_456.dem"
            demo.write_bytes(b"PBDEMS2")
            ctrl = StubCtrl(demo)
            ctrl._load_demo_workspace(SimpleNamespace(set_filter=lambda _m: None, set_loop=lambda *_a: None,
                                                      attached=True, loop=(False, 0, 0), info={}))
            # Stream teardown keeps the workspace: the panel's notes flush still lands.
            ctrl._close_fast_replay()
            ctrl._demo = None
            status = ctrl.set_demo_notes("Saved right on game exit")
            self.assertFalse(status["active"])
            self.assertEqual(demo_workspace.load(demo).workspace.notes, "Saved right on game exit")
            self.assertEqual([p.name for p in Path(tmp).iterdir()], ["match_456.dem"])


class Drop1CraftPolishTests(unittest.TestCase):
    def test_snow_suppression_and_world_shadow_hide_restore_exact_values(self):
        cvars = {
            "r_effects_bloom": 1.0,
            "r_post_bloom": 1.0,
            "r_post_bloom_strength": 0.5,
            "mat_tonemap_force_rate": 1.0,
            "r_citadel_snow": -1.0,
            "citadel_snow_footstep_material_enable": 1.0,
            "r_shadows": 1.0,
            "sv_cheats": 0.0,
        }
        classes = list(layer_modes.LayerModesMixin.LAYER_MODES["world"]["keep"]) + ["SkinnedObject", "ParticleSystem"]

        class Stub(layer_modes.LayerModesMixin):
            def __init__(self):
                self._session = object()
                self._layer_hidden = None
                self._layer_modes_clean_session = None

            def _request(self, cmd):
                out = []
                for part in cmd.split(";"):
                    part = part.strip()
                    if not part:
                        continue
                    if part == "sc_showclasses":
                        return "\n".join(classes)
                    if part.startswith("sc_setclassflags "):
                        continue
                    toks = part.split()
                    if len(toks) == 1 and toks[0] in cvars:
                        out.append(f"{toks[0]} = {cvars[toks[0]]}")
                    elif len(toks) == 2 and toks[0] in cvars:
                        if toks[0] == "r_shadows" and cvars["sv_cheats"] < 0.5:
                            raise RuntimeError("Can't change r_shadows unless sv_cheats is 1")
                        cvars[toks[0]] = float(toks[1])
                return "\n".join(out)

        stub = Stub()
        # Matte layer zeroes bloom AND winter snow (-1 -> 0) and restores exact -1 afterward.
        stub.begin_matte_layer()
        self.assertEqual(cvars["r_citadel_snow"], 0.0)
        self.assertEqual(cvars["citadel_snow_footstep_material_enable"], 0.0)
        stub.end_matte_layer()
        self.assertEqual(cvars["r_citadel_snow"], -1.0)
        self.assertEqual(cvars["citadel_snow_footstep_material_enable"], 1.0)
        # World with hide_shadows=True temporarily enables sv_cheats 1, zeroes r_shadows, and restores both.
        applied = stub.apply_layer_mode("world", hide_shadows=True)
        self.assertTrue(applied["hide_shadows"])
        self.assertEqual(cvars["sv_cheats"], 1.0)
        self.assertEqual(cvars["r_shadows"], 0.0)
        stub.reset_layer_modes()
        self.assertEqual(cvars["r_shadows"], 1.0)
        self.assertEqual(cvars["sv_cheats"], 0.0)
        # Even when _layer_modes_clean_session matches _session, reset_layer_modes must still restore snow.
        stub.begin_snow_suppression()
        self.assertEqual(cvars["r_citadel_snow"], 0.0)
        stub.reset_layer_modes()
        self.assertEqual(cvars["r_citadel_snow"], -1.0)

    def test_morphological_edge_aa_preserves_hdr_and_1px_holes(self):
        import numpy as np
        from dolly.player_pixels import apply_edge_aa_bytes, edge_aa_rgba16f

        img = np.zeros((32, 32, 4), dtype=np.float32)
        yy, xx = np.mgrid[0:32, 0:32]
        diag = (xx + yy) >= 24
        img[diag, :3] = [6.5, 2.5, 0.5]
        img[diag, 3] = 1.0
        # Carve a 1-px perforated hole inside the opaque region (trigger-guard test).
        img[26, 26, :] = 0.0
        out = edge_aa_rgba16f(img)
        frac = int(np.count_nonzero((out[:, :, 3] > 0.05) & (out[:, :, 3] < 0.95)))
        self.assertGreater(frac, 30)
        self.assertEqual(float(out[26, 26, 3]), 0.0)
        self.assertGreater(float(np.max(out[:, :, 0])), 6.0)
        # Round-trip raw RGBA16F bytes.
        raw = img.astype("<f2").tobytes()
        aa_bytes = apply_edge_aa_bytes(32, 32, raw)
        self.assertEqual(len(aa_bytes), len(raw))

    def test_npcs_layer_marker_and_video_options(self):
        from dolly import player_layer
        text = player_layer.marker_text(64, 12, 816, fps=60, request_id="a" * 32, target="npcs")
        self.assertIn(" npcs 64 816", text)
        with tempfile.TemporaryDirectory() as tmp:
            fake_ff = Path(tmp) / "ffmpeg.exe"
            fake_ff.write_bytes(b"")
            opts = video_export.VideoOptions(
                Path(tmp) / "shot.mp4",
                fixed_step=True,
                ffmpeg_path=fake_ff,
                layers=("world", "npcs"),
                world_hide_shadows=True,
                players_edge_aa=True,
            ).validated()
            self.assertEqual(opts.layers, ("world", "npcs"))
            self.assertTrue(opts.world_hide_shadows)
            self.assertTrue(opts.players_edge_aa)
            from dolly import export_audit
            self.assertIn("npcs", export_audit._LAYERS)
            entries = [p.name for p, _ in video_export.take_folder_entries(Path(tmp) / "shot", "shot.mp4", opts)]
            self.assertIn("npcs." + "0" * 32 + ".partial.mov", entries)


if __name__ == "__main__":
    unittest.main()
