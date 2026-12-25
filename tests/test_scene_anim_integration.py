"""Scene Anim integration: desktop publication keeps the Anim timeline, project
refresh and selection clamps, the Stage fixed-step lock, atomic auto-key,
pruning, strip trim floor, intermediate key capture, dead-session recovery,
attach signature, model path bytes and retiming the timeline."""
from __future__ import annotations

from dataclasses import replace
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch

from dolly import anim_timeline as anim, object_picker as picks, rig_pose
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project
import test_anim_timeline as anim_cases
import test_rig_pose as rig_cases
import test_scene_sandbox_wire as sandbox_cases


def _anim_with_move(uid, times=(0.0, 2.0)):
    keys = [anim_cases.move_key(uid=uid, time_s=t, position=(10.0 * t, 0, 0)) for t in times]
    return anim.validate(anim_cases.timeline(moves=keys))


class DesktopPublicationTests(unittest.TestCase):
    """A desktop Scene edit republishes the timeline instead of wiping it."""

    def test_push_scene_sandbox_carries_the_timeline_and_playhead(self):
        from dolly.gui import DollyApp
        project = picks.place_light(Project(name="Desktop"), "spot", [0, 0, 0], name="Spot")
        uid = project.objects[0].uid
        project = replace(project, anim_timeline=_anim_with_move(uid))
        calls = []
        stub = SimpleNamespace(
            project=project, _scene_selected=0, _vpk_thumbs_warmed=True, _anim_playhead=1.5,
            scene_mode=SimpleNamespace(get=lambda: "objects"),
            controller=SimpleNamespace(set_native_scene_sandbox=lambda objects, **kw: calls.append(kw)))
        DollyApp._push_scene_sandbox(stub)
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0]["anim"], project.anim_timeline)
        self.assertEqual(calls[0]["anim_playhead"], 1.5)
        # The packed block it produces keeps the move rows (DLYANM01 survives).
        block = anim.unpack(anim.pack(4, calls[0]["anim"], project.objects,
                                      playhead=calls[0]["anim_playhead"]))
        self.assertEqual(len(block["timeline"]["moves"]), 2)

    def test_controller_forwards_the_timeline_to_the_bridge(self):
        from dolly.controller import Controller
        seen = {}
        bridge = SimpleNamespace(configure_scene_sandbox=lambda objects, **kw: seen.update(kw))
        controller = Controller()
        with patch.object(controller, "_native_bridge", return_value=bridge):
            controller.set_native_scene_sandbox([], anim={"x": 1}, anim_playhead=2.0)
        self.assertEqual((seen["anim"], seen["anim_playhead"]), ({"x": 1}, 2.0))


class ProjectRefreshTests(unittest.TestCase):
    """A replaced project refreshes the Scene list before the game hears."""

    def test_refresh_project_refreshes_objects_before_configure(self):
        from dolly import gui
        order = []
        stub = MagicMock()
        stub.project = Project(name="Fresh")
        stub._refresh_objects.side_effect = lambda: order.append("objects")
        with patch.object(gui.editor_session, "configure",
                          side_effect=lambda app: order.append("configure")):
            gui.DollyApp._refresh_project(stub)
        self.assertEqual(order, ["objects", "configure"])

    def test_new_resets_the_scene_selection_and_playhead(self):
        from dolly import gui
        stub = MagicMock()
        stub._allow_discard.return_value = True
        stub.interpolation.get.return_value = "linear"
        stub._scene_selected = 5
        stub._anim_playhead = 7.0
        stub._anim_playhead_epoch = 2
        gui.DollyApp.new(stub)
        self.assertEqual((stub._scene_selected, stub._anim_playhead, stub._anim_playhead_epoch),
                         (-1, 0.0, 3))
        stub._refresh_project.assert_called_once()

    def test_publication_clamps_a_stale_selection(self):
        from dolly import editor_publication
        from dolly.settings import AppSettings
        published = []
        bridge = SimpleNamespace(
            configure_editor=lambda *args, **kwargs: None,
            configure_scene_sandbox=lambda objects, **kw: published.append(kw))
        app = SimpleNamespace(
            project=rig_cases.hero_project(), app_settings=AppSettings(),
            camera_tree=SimpleNamespace(), busy=False, closed=False, native_editor_active=True,
            _selection_index=lambda _tree: 0,
            scene_mode=SimpleNamespace(get=lambda: "objects"),
            _scene_selected=9, _vpk_thumbs_warmed=False,
            controller=SimpleNamespace(
                status=lambda: {"game_running": True, "connected": True,
                                "native_editor_active": True},
                _native_bridge=lambda: bridge, _follow_settings=None, _startup_evidence={}))
        editor_publication.configure(app)
        self.assertEqual(published[-1]["selected"], -1)
        # Re-attaching a prop to another bone republishes.
        project = app.project
        hero_uid = project.objects[0].uid
        objects = list(project.objects) + [PlacedObject(
            library_id="stock_prop", model="models/props_street/citi_crate_01.vmdl_c",
            kind="prop", uid=hero_uid + 1, attach_uid=hero_uid, attach_bone="hand_R")]
        app.project = replace(project, objects=list(objects))
        editor_publication.configure(app)
        count = len(published)
        objects[-1] = replace(objects[-1], attach_bone="hand_L")
        app.project = replace(project, objects=list(objects))
        editor_publication.configure(app)
        self.assertEqual(len(published), count + 1)


class StageFixedStepLockTests(unittest.TestCase):
    """The publication reads one snapshot and suspend/resume order flags
    before the native rate."""

    def make_owner(self):
        from test_reviewed_owners import TimingOwner
        events = []

        class Owner(TimingOwner):
            _stage_map = "dl_midtown"

            def _native_bridge(self):
                owner = self
                return SimpleNamespace(configure_editor=lambda **kw: events.append(
                    (kw["stage_fixed_step_fps"], owner._export_timing["suspended"])))
        owner = Owner()
        owner.values.update(host_framerate=120.0, r_wait_on_present=1.0)
        owner._export_timing["suspended"] = False
        return owner, events

    def test_suspend_and_resume_flag_before_publishing(self):
        from dolly import export_timing
        owner, events = self.make_owner()
        owner.suspend_export_timing()
        self.assertEqual(events[-1], (0, True))
        self.assertEqual(export_timing.stage_fixed_step_rate(owner), 0)
        owner.resume_export_timing()
        self.assertEqual(events[-1], (60, False))
        self.assertEqual(export_timing.stage_fixed_step_rate(owner), 60)

    def test_rate_snapshot_waits_for_the_lock(self):
        from dolly import export_timing
        owner, _events = self.make_owner()
        lock = export_timing.timing_lock(owner)
        self.assertIs(lock, export_timing.timing_lock(owner))
        result = []
        with lock:
            owner._export_timing["suspended"] = True
            reader = threading.Thread(
                target=lambda: result.append(export_timing.stage_fixed_step_rate(owner)))
            reader.start()
            reader.join(0.2)
            self.assertTrue(reader.is_alive())  # blocked mid-update
            owner._export_timing["suspended"] = False
        reader.join(2)
        self.assertEqual(result, [60])
        self.assertEqual(export_timing.stage_fixed_step_rate(SimpleNamespace()), 0)

    def test_set_and_clear_export_timing_gate_stage_rate(self):
        """Pending during set_export_timing and
        restore_pending during/after failed clear_export_timing report 0."""
        from dolly import export_timing
        from test_reviewed_owners import TimingOwner
        rates_seen = []
        published = []

        class Owner(TimingOwner):
            _stage_map = "dl_midtown"

            def _message(self, _text):
                pass

            def _request(self, command):
                rates_seen.append((command, export_timing.stage_fixed_step_rate(self)))
                return super()._request(command)

            def _native_bridge(self):
                return SimpleNamespace(
                    configure_editor=lambda **kw: published.append(kw["stage_fixed_step_fps"]))

        owner = Owner()
        owner._export_timing = None
        owner.values.update(host_framerate=0.0, r_wait_on_present=0.0, snd_mute_losefocus=1.0)
        owner.set_export_timing(60, 1.0)
        # During the console requests inside set_export_timing, stage rate stays 0.
        self.assertTrue(all(rate == 0 for _cmd, rate in rates_seen))
        self.assertEqual(published[-1], 60)
        self.assertEqual(export_timing.stage_fixed_step_rate(owner), 60)

        # Simulate a disconnect during clear_export_timing: restore_pending stays True,
        # stage rate drops to 0 and stays 0 even though _export_timing is not None.
        owner._console = None
        with self.assertRaises(RuntimeError):
            owner.clear_export_timing()
        self.assertEqual(published[-1], 0)
        self.assertEqual(export_timing.stage_fixed_step_rate(owner), 0)


class PlayheadEpochTests(unittest.TestCase):
    """Explicit seek back to 0.0 / prior playhead or
    project switch bumps playhead_epoch so signature & native both adopt."""
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    place_character = anim_cases.DispatchTests.place_character
    event = staticmethod(anim_cases.DispatchTests.event)

    def test_explicit_seek_to_same_time_republishes_with_new_epoch(self):
        from dolly import editor_publication
        from dolly.settings import AppSettings
        app = self.make_app()
        self.place_character(app)
        self.dispatch(app, "scene_anim_pose_key", 0, [0, 0.0, 0, 0, 0, 0, 0])
        calls = []
        bridge = SimpleNamespace(
            configure_editor=lambda *args, **kwargs: None,
            configure_scene_sandbox=lambda objects, **kw: calls.append(kw),
        )
        app.app_settings = AppSettings()
        app.camera_tree = SimpleNamespace()
        app.busy = False
        app.closed = False
        app.native_editor_active = True
        app._selection_index = lambda _tree: 0
        app.scene_mode = SimpleNamespace(get=lambda: "objects")
        app._vpk_thumbs_warmed = False
        app.controller = SimpleNamespace(
            status=lambda: {"game_running": True, "connected": True,
                            "native_editor_active": True},
            _native_bridge=lambda: bridge, _follow_settings=None, _startup_evidence={})
        app._scene_selected = 0
        app._anim_playhead = 0.0
        app._anim_playhead_epoch = 0

        editor_publication.configure(app)
        self.assertEqual(len(calls), 1)
        self.assertEqual((calls[-1]["anim_playhead"], calls[-1]["anim_playhead_epoch"]), (0.0, 0))

        # Explicit seek to 0.0 again (e.g. after Replay moved gAnimTime to 3.1 s):
        self.dispatch(app, "scene_anim_timeline", 0, [1, 0.0, 0, 0, 0, 0, 0])
        editor_publication.configure(app)
        self.assertEqual(len(calls), 2)
        self.assertEqual((calls[-1]["anim_playhead"], calls[-1]["anim_playhead_epoch"]), (0.0, 1))
        # Wire roundtrip carries playhead_epoch.
        unpacked = anim.unpack(anim.pack(2, app.project.anim_timeline, app.project.objects,
                                         playhead=0.0, playhead_epoch=calls[-1]["anim_playhead_epoch"]))
        self.assertEqual(unpacked["playhead_epoch"], 1)

    def test_desktop_scene_edits_autokey_move_tracks(self):
        """Desktop Scene transform/color/intensity/aim
        auto-key objects that already have move tracks."""
        from dolly.gui import DollyApp
        stub = sandbox_cases.DesktopSceneHistoryTests.make_stub(
            sandbox_cases.DesktopSceneHistoryTests())
        uid = stub.project.objects[0].uid
        stub.project = replace(stub.project, anim_timeline=_anim_with_move(uid))
        stub._anim_playhead = 2.0
        stub._scene_camera_pose = lambda: [50.0, 60.0, 70.0, 10.0, 45.0, 0.0]
        DollyApp._scene_aim_from_camera(stub)
        moves = sorted(stub.project.anim_timeline["moves"], key=lambda m: m["time_s"])
        self.assertIn(2.0, [m["time_s"] for m in moves])
        # Transform edit from desktop Scene panel also auto-keys at playhead 3.0.
        stub._anim_playhead = 3.0
        stub.scene_object_vars = {
            "name": SimpleNamespace(get=lambda: stub.project.objects[0].name),
            "pos_x": SimpleNamespace(get=lambda: "123.0"),
            "pos_y": SimpleNamespace(get=lambda: "45.0"),
            "pos_z": SimpleNamespace(get=lambda: "6.0"),
            "ang_pitch": SimpleNamespace(get=lambda: "0.0"),
            "ang_yaw": SimpleNamespace(get=lambda: "90.0"),
            "ang_roll": SimpleNamespace(get=lambda: "0.0"),
            "scale": SimpleNamespace(get=lambda: "1.5"),
        }
        DollyApp._scene_object_changed(stub, "transform")
        moves = sorted(stub.project.anim_timeline["moves"], key=lambda m: m["time_s"])
        at_three = [m for m in moves if m["time_s"] == 3.0]
        self.assertEqual(len(at_three), 1)
        self.assertEqual(at_three[0]["position"], [123.0, 45.0, 6.0])


class AutokeyTests(unittest.TestCase):
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    place_character = anim_cases.DispatchTests.place_character
    event = staticmethod(anim_cases.DispatchTests.event)

    def test_full_timeline_refuses_the_edit_atomically(self):
        """MAX_MOVE_KEYS reached: neither the transform nor a key lands."""
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        light = len(app.project.objects) - 1
        uid = app.project.objects[light].uid
        keys = [anim_cases.move_key(uid=uid, time_s=round(i * 0.01, 4),
                                    position=(10, 20, 30))
                for i in range(anim.MAX_MOVE_KEYS)]
        app.project = replace(app.project, anim_timeline=anim.validate(
            anim_cases.timeline(moves=keys)))
        app._anim_playhead = 5.0
        before = app.project
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_sandbox_transform", light, [99, 20, 30, 0, 0, 0, 1])
        self.assertIs(app.project, before)
        self.assertEqual(app.project.objects[light].position, [10.0, 20.0, 30.0])

    def test_reset_freeze_and_aim_autokey(self):
        """Reset, Freeze and Aim from camera re-key a keyed object."""
        app = self.make_app()
        hero = self.place_character(app)
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, 25, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 2.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_reset", hero, [0, 0, 0, 0, 0, 0, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual([p["time_s"] for p in poses], [0.0, 2.0])
        self.assertNotIn("controls", poses[1]["pose"])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 3.0, 0, 0, 0, 0, 0])
        key = rig_pose.bone_key("head")
        self.dispatch(app, "scene_sandbox_rig_freeze", hero, [1, 0, 1, key, 10, 0, 0])
        poses = app.project.anim_timeline["poses"]
        self.assertEqual([p["time_s"] for p in poses], [0.0, 2.0, 3.0])
        self.assertEqual(poses[2]["pose"]["bones"][rig_pose.key_text(key)], [10.0, 0.0, 0.0])
        # Aim from camera on a move-keyed light.
        self.dispatch(app, "scene_sandbox_place_light", 1, [10, 20, 30, 0, 0, 0, 1])
        light = len(app.project.objects) - 1
        self.dispatch(app, "scene_anim_move_key", light, [0, 0.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 4.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_aim_from_camera", light, [0, 0, 0, 0, 90, 0])
        moves = app.project.anim_timeline["moves"]
        self.assertEqual([m["time_s"] for m in moves], [0.0, 4.0])
        self.assertNotEqual(moves[1]["angles"], moves[0]["angles"])

    def test_intermediate_key_holds_the_shown_frame(self):
        """+ Key between two keys captures the interpolated frame."""
        app = self.make_app()
        self.dispatch(app, "scene_sandbox_place_prop", 1, [0, 0, 0, 0, 0, 0, 1])
        crate = len(app.project.objects) - 1
        self.dispatch(app, "scene_anim_move_key", crate, [0, 0.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 2.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_transform", crate, [100, 0, 0, 0, 0, 0, 1])
        app.project.anim_timeline["moves"][0]["easing"] = "linear"
        self.dispatch(app, "scene_anim_move_key", crate, [0, 1.0, 0, 0, 0, 0, 0])
        moves = sorted(app.project.anim_timeline["moves"], key=lambda m: m["time_s"])
        self.assertEqual([m["time_s"] for m in moves], [0.0, 1.0, 2.0])
        self.assertAlmostEqual(moves[1]["position"][0], 50.0, places=3)
        # Pose keys: halfway between head_yaw 0 and 40 is 20.
        hero = self.place_character(app)
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 0.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [1, 2.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_sandbox_rig_control", hero, [1, 40, 0, 0, 0, 0, 0])
        for key in app.project.anim_timeline["poses"]:
            key["easing"] = "linear"
        self.dispatch(app, "scene_anim_pose_key", hero, [0, 1.0, 0, 0, 0, 0, 0])
        poses = sorted(app.project.anim_timeline["poses"], key=lambda p: p["time_s"])
        self.assertAlmostEqual(poses[1]["pose"]["controls"]["head_yaw"], 20.0, places=3)


class PruneAndPackTests(unittest.TestCase):
    """Desktop Delete / Clear All prune; pack([]) drops every row."""

    def test_pack_with_no_objects_drops_every_row(self):
        full = _anim_with_move(9)
        self.assertEqual(len(anim.unpack(anim.pack(2, full))["timeline"]["moves"]), 2)
        self.assertEqual(anim.unpack(anim.pack(2, full, []))["timeline"], {})

    def test_desktop_delete_and_clear_prune_the_timeline(self):
        from dolly.gui import DollyApp
        for method in ("_scene_delete_object", "_scene_clear_objects"):
            with self.subTest(method=method):
                stub = sandbox_cases.DesktopSceneHistoryTests.make_stub(
                    sandbox_cases.DesktopSceneHistoryTests())
                uid = stub.project.objects[0].uid
                stub.project = replace(stub.project, anim_timeline=_anim_with_move(uid))
                getattr(DollyApp, method)(stub)
                self.assertEqual(stub.project.objects, [])
                self.assertEqual(stub.project.anim_timeline, {})
                state = stub.shot_history.move()
                self.assertEqual(len(state.project.objects), 1)


class StripTrimTests(unittest.TestCase):
    """A float32 left-edge trim at the floor is the minimum length."""

    def test_float32_floor_is_accepted(self):
        value = anim.validate(anim_cases.timeline(clips=[anim_cases.strip(length=0.04999995)]))
        self.assertEqual(value["clips"][0]["duration_s"], anim.STRIP_MIN)
        with self.assertRaises(ValueError):
            anim.validate(anim_cases.timeline(clips=[anim_cases.strip(length=0.0499)]))


class RecoveryAndModelTests(unittest.TestCase):
    def test_dead_session_recovery_forgets_the_stage_map(self):
        """A later replay launch is not treated as the dead Stage."""
        from dolly.controller import Controller
        controller = Controller()
        controller._session = SimpleNamespace(process=SimpleNamespace(poll=lambda: 1),
                                              close=lambda: None)
        controller._stage_map = "dl_midtown"
        self.assertTrue(controller.recover_dead_session())
        self.assertIsNone(controller._stage_map)

    def test_model_path_holds_at_most_255_utf8_bytes(self):
        """The wire row keeps a terminator after the path."""
        base = PlacedObject(library_id="stock_prop", model="models/" + "a" * 241 + ".vmdl_c",
                            kind="prop")
        base.validate()
        self.assertEqual(len(base.model.encode("utf-8")), 255)
        for model in ("models/" + "a" * 242 + ".vmdl_c", "models/" + "é" * 121 + ".vmdl_c"):
            with self.subTest(length=len(model.encode("utf-8"))), self.assertRaises(ValueError):
                replace(base, model=model).validate()


class RetimeTests(unittest.TestCase):
    """Project.retime scales the timeline with the camera keys."""

    def project(self):
        timeline = anim.validate(anim_cases.timeline(
            duration_s=10.0,
            clips=[anim_cases.strip(start=2.0, length=4.0)],
            poses=[anim_cases.pose_key(time_s=3.0)],
            moves=[anim_cases.move_key(time_s=5.0)]))
        return Project(name="Retime", keyframes=[Keyframe(0.0, 0, 0, 0, 0, 0, 0, 1.0),
                                                 Keyframe(8.0, 1, 0, 0, 0, 0, 0, 1.0)],
                       tick_rate=64.0, anim_timeline=timeline)

    def test_retime_scales_every_timeline_time(self):
        project = self.project()
        project.retime(32.0)
        self.assertEqual(project.keyframes[-1].time, 16.0)
        timeline = project.anim_timeline
        self.assertEqual(timeline["duration_s"], 20.0)
        self.assertEqual((timeline["clips"][0]["start_s"], timeline["clips"][0]["duration_s"]),
                         (4.0, 8.0))
        self.assertEqual(timeline["poses"][0]["time_s"], 6.0)
        self.assertEqual(timeline["moves"][0]["time_s"], 10.0)

    def test_out_of_range_retime_changes_nothing(self):
        project = self.project()
        before = project.to_dict()
        with self.assertRaises(ValueError):
            project.retime(64.0 / 40.0)  # duration 10 s -> 400 s
        self.assertEqual(project.to_dict(), before)


class PublicationMutationSensitivityTests(unittest.TestCase):
    """Cached 50 Hz editor publication must never miss in-place state or VPK changes."""

    def test_publication_detects_inplace_rig_anim_playhead_and_vpk_mutations(self):
        import struct
        import tempfile
        from pathlib import Path
        from unittest.mock import patch
        from dolly import editor_publication, fx_filter, object_wire, rig_pose
        from dolly.settings import AppSettings
        from dolly.shot_history import ShotHistory
        from test_bridge_close import make_bridge

        bridge, _, _ = make_bridge()
        bone = rig_pose.key_text(rig_pose.bone_key("bip_jaw"))
        hero = PlacedObject(
            uid=1, library_id="stock_prop", kind="prop", name="Haze",
            model="models/heroes_wip/haze/haze.vmdl_c",
            position=[0.0, 0.0, 0.0], angles=[0.0, 0.0, 0.0], scale=1.0,
            rig_pose={"controls": {"head_yaw": 10.0}, "bones": {bone: [5.0, 0.0, 0.0]}},
        )
        timeline = anim.validate({
            "duration_s": 5.0,
            "poses": [{"uid": 1, "time_s": 0.0, "easing": "linear",
                       "pose": {"controls": {"head_yaw": 15.0}}}],
            "moves": [{"uid": 1, "time_s": 0.0, "easing": "linear",
                       "position": [0.0, 0.0, 0.0], "angles": [0.0, 0.0, 0.0], "scale": 1.0}],
        })
        project = Project(
            name="Sensitivity",
            keyframes=[Keyframe(0.0, 0, 0, 0, 0, 0, 0), Keyframe(2.0, 100, 0, 0, 0, 0, 0)],
            objects=[hero],
            anim_timeline=timeline,
        )
        with tempfile.TemporaryDirectory() as tmp:
            game_dir = Path(tmp)
            app = SimpleNamespace(
                project=project,
                shot_history=ShotHistory(project),
                app_settings=AppSettings(),
                busy=False,
                camera_tree=None,
                _selection_index=lambda _tree: 0,
                controller=SimpleNamespace(
                    _native=bridge,
                    _native_bridge=lambda: bridge,
                    status=lambda: {"connected": True, "native_editor_active": True,
                                    "stage_map": "dl_midtown"},
                    stage_active=True,
                ),
                native_editor_active=True,
                closed=False,
                _editor_closed=False,
                _refreshing_shot_history=False,
                _anim_playhead=0.0,
                _anim_playhead_epoch=0,
                _anim_autokey=True,
                _scene_selected_object=0,
                _vpk_prewarmed=False,
                _last_native_status={},
                game_path=SimpleNamespace(get=lambda: str(game_dir)),
            )

            seq_at = lambda off: struct.unpack_from("<I", bridge._mapping, off + 8)[0]
            editor_publication.configure(app)
            s_rig0 = seq_at(object_wire.SCENE_RIG_OFFSET)
            s_anm0 = seq_at(object_wire.SCENE_ANIM_OFFSET)

            # Idle tick must not republish.
            editor_publication.configure(app)
            self.assertEqual(seq_at(object_wire.SCENE_RIG_OFFSET), s_rig0)
            self.assertEqual(seq_at(object_wire.SCENE_ANIM_OFFSET), s_anm0)

            # In-place rig bone mutation must republish rig block immediately.
            hero.rig_pose["bones"][bone][0] = 30.0
            editor_publication.configure(app)
            self.assertGreater(seq_at(object_wire.SCENE_RIG_OFFSET), s_rig0)

            # In-place anim move mutation must republish anim block immediately.
            s_anm1 = seq_at(object_wire.SCENE_ANIM_OFFSET)
            project.anim_timeline["moves"][0]["position"][0] = 42.0
            editor_publication.configure(app)
            self.assertGreater(seq_at(object_wire.SCENE_ANIM_OFFSET), s_anm1)

            # In-place anim pose mutation must republish anim block immediately.
            s_anm2 = seq_at(object_wire.SCENE_ANIM_OFFSET)
            project.anim_timeline["poses"][0]["pose"]["controls"]["head_yaw"] = -25.0
            editor_publication.configure(app)
            self.assertGreater(seq_at(object_wire.SCENE_ANIM_OFFSET), s_anm2)

            # Playhead scrub must republish anim block immediately.
            s_anm3 = seq_at(object_wire.SCENE_ANIM_OFFSET)
            app._anim_playhead = 1.75
            app._anim_playhead_epoch = 1
            editor_publication.configure(app)
            self.assertGreater(seq_at(object_wire.SCENE_ANIM_OFFSET), s_anm3)

            # VPK appearance on disk is detected on force=True and after probe TTL.
            vpk_file = game_dir / "game" / "citadel" / "pak01_dir.vpk"
            vpk_file.parent.mkdir(parents=True, exist_ok=True)
            vpk_file.write_bytes(b"vpk")
            with patch.object(fx_filter, "load_vpk_ability_slots") as mocked:
                # Immediately after first miss, cached probe avoids re-statting within TTL.
                editor_publication.fx_filter_items(app)
                self.assertEqual(mocked.call_count, 0)
                # force=True re-probes immediately and discovers the new VPK.
                editor_publication.fx_filter_items(app, force=True)
                self.assertEqual(mocked.call_count, 1)
                self.assertEqual(mocked.call_args[0][0], vpk_file)


class MidbossPresetTests(unittest.TestCase):
    """The Midboss idle keeps its tongue in the mouth (the
    head subtree carries it; bind sticks it straight out)."""

    def test_idle_preset_carries_the_tongue_chains(self):
        import json
        from pathlib import Path
        root = Path(__file__).resolve().parents[1]
        doc = json.loads((root / "assets" / "rig_presets" / "idle_poses.json").read_text("utf-8"))
        bones = next(p for p in doc["presets"] if p["slug"] == "midboss")["bones"]
        # Every tongue bone the stand-idle clip drives (the tongue_end tips are
        # not in the clip; they ride tongue_6 from their bind offset).
        for side in "LR":
            for name in (["tongue_end_edge_"] + [f"tongue_{i}_" for i in range(7)]
                         + [f"tongue_{i}_edge_" for i in range(4)]):
                self.assertIn(name + side, bones)
        self.assertIn("jaw_0", bones)
        header = (root / "native" / "src" / "dolly_rig_presets_generated.hpp").read_text("utf-8")
        self.assertIn("// tongue_end_edge_L", header)


if __name__ == "__main__":
    unittest.main()
