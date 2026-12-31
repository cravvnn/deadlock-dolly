"""Regression tests for save resilience, v35 scene context, rolling autosave,
Replay timeline chip retiming, and P0 launch/provenance fixes."""
from __future__ import annotations

from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest import mock

from dolly import autosave, editor_dispatch, file_ops, lite_mode, path, stock_provenance
from dolly.controller import Controller
from dolly.fx_filter import FX_FILTER_DEFAULT
from dolly.map_edits import MapEditsState
from dolly.path import CameraCut, CvarTrack, Keyframe, Project, SpeedKey, TrackKey
from dolly.weather import WeatherSettings


class SaveAndSceneContextTests(unittest.TestCase):
    def test_project_save_creates_missing_parent_folders_and_strips_transient_solo(self):
        with tempfile.TemporaryDirectory(prefix="dolly-save-mkdir-") as tmp:
            nested = Path(tmp) / "missing" / "nested" / "scene.dolly.json"
            proj = Project(
                name="Midtown Night",
                weather=WeatherSettings(fog_alpha=0.45, sky="sunset_dusk"),
                map_edits=MapEditsState(all_lights_off=True, map_name="dl_midtown"),
                fx_filter=FX_FILTER_DEFAULT.with_solo("particles/test.vpcf"),
                stage_map="dl_midtown",
                session_mode="stage",
                exposure_pin=1.35,
                stage_map_events_paused=True,
            )
            proj.save(nested)
            self.assertTrue(nested.is_file())
            loaded, ver = Project.load_versioned(nested)
            self.assertEqual(ver, path.SCENE_CONTEXT_FORMAT_VERSION)
            self.assertEqual(loaded.stage_map, "dl_midtown")
            self.assertEqual(loaded.session_mode, "stage")
            self.assertAlmostEqual(loaded.exposure_pin, 1.35, places=4)
            self.assertTrue(loaded.stage_map_events_paused)
            self.assertEqual(loaded.fx_filter.solo, "")
            self.assertTrue(loaded.map_edits.all_lights_off)
            self.assertEqual(loaded.weather.sky, "sunset_dusk")

    def test_default_scene_context_omitted_for_legacy_format_compatibility(self):
        proj = Project(name="Plain")
        raw = proj.to_dict()
        self.assertLess(raw["version"], path.SCENE_CONTEXT_FORMAT_VERSION)
        for key in ("stage_map", "session_mode", "exposure_pin",
                    "stage_map_events_paused", "replay_hud_visible"):
            self.assertNotIn(key, raw)

    def test_categorized_save_dir_falls_back_to_localappdata_when_documents_blocked(self):
        with tempfile.TemporaryDirectory(prefix="dolly-cfa-") as tmp:
            fallback_root = Path(tmp) / "LocalAppData" / "DeadlockDolly"
            real_mkdir = Path.mkdir

            def blocked_docs_mkdir(self_path, *args, **kwargs):
                if "BlockedDocs" in str(self_path):
                    raise PermissionError("Controlled Folder Access blocked mkdir")
                return real_mkdir(self_path, *args, **kwargs)

            with (
                mock.patch.object(file_ops, "categorized_save_root",
                                  return_value=Path(tmp) / "BlockedDocs" / "DeadlockDolly"),
                mock.patch.object(file_ops, "_fallback_local_save_root",
                                  return_value=fallback_root),
                mock.patch.object(Path, "mkdir", blocked_docs_mkdir),
            ):
                resolved = file_ops.categorized_save_dir("replay", create=True)
            self.assertEqual(resolved, fallback_root / "Shots" / "Replay")
            self.assertTrue(resolved.is_dir())

    def test_rolling_autosave_round_trip_and_clear(self):
        with tempfile.TemporaryDirectory(prefix="dolly-autosave-") as tmp:
            proj = Project(
                name="Env Work",
                stage_map="dl_hideout",
                session_mode="stage",
                weather=WeatherSettings(fog_alpha=0.25),
            )
            saved = autosave.write_autosave(
                proj, file_path=Path(tmp) / "orig.dolly.json",
                session_mode="stage", stage_map="dl_hideout", root=tmp,
            )
            self.assertTrue(saved.is_file())
            meta = autosave.read_autosave_meta(root=tmp)
            self.assertIsNotNone(meta)
            self.assertEqual(meta["project_name"], "Env Work")
            self.assertEqual(meta["stage_map"], "dl_hideout")
            loaded, loaded_meta = autosave.load_autosave(root=tmp)
            self.assertEqual(loaded.name, "Env Work")
            self.assertEqual(loaded.stage_map, "dl_hideout")
            self.assertEqual(loaded_meta["session_mode"], "stage")
            autosave.clear_autosave(root=tmp)
            self.assertIsNone(autosave.read_autosave_meta(root=tmp))


class ReplayTimelineDragAndWireTests(unittest.TestCase):
    def test_set_camera_time_drag_before_start_tick_shifts_shot_forward(self):
        proj = Project(
            name="Replay Drag",
            start_tick=1000,
            tick_rate=64.0,
            keyframes=[
                Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, fov=90),
                Keyframe(time=2.0, x=100, y=0, z=0, pitch=0, yaw=0, roll=0, fov=90),
            ],
            tracks=[CvarTrack(name="r_citadel_depthoffield_focus_distance", keys=[TrackKey(time=0.5, value=350.0)])],
            camera_cuts=[CameraCut(cam_id=0, start_s=0.0, duration_s=2.0)],
            speed_keys=[SpeedKey(time_s=1.0, speed=0.5)],
        )
        committed = {}

        class _FakeVar:
            def __init__(self):
                self.value = ""

            def set(self, v):
                self.value = v

        app = SimpleNamespace(
            project=proj,
            controller=SimpleNamespace(status=lambda: {"total_ticks": 20000}),
            status_text=_FakeVar(),
            _commit_project=lambda cand, sel=None: committed.update(project=cand, sel=sel),
            _commit_camera=lambda keys, sel=None: committed.update(keys=keys, sel=sel),
        )
        # Drag Camera 01 left by 1.0 s (64 ticks) to tick 936.
        editor_dispatch._edit_camera_value(app, "set_camera_time", 0, -1.0, snap_to_tick=True)
        updated = committed["project"]
        self.assertEqual(updated.start_tick, 936)
        self.assertAlmostEqual(updated.keyframes[0].time, 0.0, places=6)
        self.assertAlmostEqual(updated.keyframes[1].time, 3.0, places=6)
        self.assertAlmostEqual(updated.tracks[0].keys[0].time, 1.5, places=6)
        self.assertAlmostEqual(updated.camera_cuts[0].start_s, 1.0, places=6)
        self.assertAlmostEqual(updated.speed_keys[0].time_s, 2.0, places=6)

    def test_lite_replay_info_packs_timed_shot_flag(self):
        proj = Project(name="Timed", start_tick=500, tick_rate=64.0)
        raw = lite_mode.pack_replay_info(1, proj, 2, timed_shot=True)
        unpacked = lite_mode.REPLAY_INFO.unpack(raw)
        self.assertTrue(bool(unpacked[6] & lite_mode.LITE_FLAG_TIMED_SHOT))
        raw_replay = lite_mode.pack_replay_info(1, proj, 2, timed_shot=False)
        unpacked_replay = lite_mode.REPLAY_INFO.unpack(raw_replay)
        self.assertFalse(bool(unpacked_replay[6] & lite_mode.LITE_FLAG_TIMED_SHOT))


class P0HardeningRegressionTests(unittest.TestCase):
    def test_controller_launch_forwards_custom_map_to_internal_launch(self):
        ctrl = Controller()
        captured = {}

        def fake_internal(*args, **kwargs):
            captured["args"] = args
            captured["kwargs"] = kwargs
            return {"pid": 1234, "session_dir": "C:/tmp/session"}

        spec = SimpleNamespace(map_name="custom_arena")
        with mock.patch.object(ctrl, "_launch", side_effect=fake_internal):
            res = ctrl.launch("deadlock.exe", None, native=True, stage="custom_arena", custom_map=spec)
        self.assertEqual(res["pid"], 1234)
        self.assertIs(captured["kwargs"].get("custom_map"), spec)

    def test_controller_apply_project_environment_restores_setup_and_toggles(self):
        ctrl = Controller()
        ctrl._console = object()
        ctrl._stage_map = "dl_midtown"
        applied = {}
        proj = Project(
            name="Env",
            setup_values={"r_citadel_depthoffield_focus_distance": 350.0},
            exposure_pin=1.5,
            stage_map_events_paused=True,
        )
        with (
            mock.patch.object(ctrl, "_alive", return_value=True),
            mock.patch.object(ctrl, "_write_look_values", side_effect=lambda d: applied.setdefault("setup", d)),
            mock.patch.object(ctrl, "set_exposure_pin", side_effect=lambda v: applied.setdefault("pin", v)),
            mock.patch.object(ctrl, "set_stage_map_events", side_effect=lambda v: applied.setdefault("events", v)),
        ):
            ctrl.apply_project_environment(proj)
        self.assertEqual(applied["setup"], {"r_citadel_depthoffield_focus_distance": 350.0})
        self.assertEqual(applied["pin"], 1.5)
        self.assertTrue(applied["events"])

    def test_stock_provenance_depot_limit_has_headroom(self):
        self.assertGreaterEqual(stock_provenance._MAX_REVIEWED_DEPOTS, 256)


if __name__ == "__main__":
    unittest.main()
