"""Bone Picker completion needs the existing detach transition before edits."""
from copy import deepcopy
from types import SimpleNamespace as NS
import unittest
from unittest.mock import Mock

from dolly import bone_picker, editor_dispatch
from dolly.gui import DollyApp
from dolly.native_effects import model_token
from dolly.path import Project, Keyframe, AttachKey


class BonePickerRecovery(unittest.TestCase):
    def test_finish_detach_then_delete(self):
        bridge = NS()
        target = AttachKey(handle=4097, entity_id=1, model="models/heroes/hornet/hornet.vmdl")
        key = Keyframe(0, 1, 2, 3, 4, 5, 6, 90, source="attach", attach=target)
        project = Project(keyframes=[key, Keyframe(1, 2, 2, 3, 4, 5, 6, 90)])
        enter = Mock()
        app = NS(project=project, preview_attach=False, busy=False, playing=False,
                 controller=NS(_native_bridge=lambda: bridge, enter_native_flight=enter),
                 camera_tree=NS(), status_text=NS(set=Mock()), _selection_index=lambda _: 0,
                 start_tick=NS(set=Mock()), _refresh_tracks=Mock(), _history_edit_group=None)
        app._commit_project = lambda candidate, *args: setattr(app, "project", candidate)
        app._commit_camera = lambda keys, time: DollyApp._commit_camera(app, keys, time)
        app._guard = lambda _, operation: operation()
        app._shot_edit_ready = lambda: DollyApp._shot_edit_ready(app)
        app._submit = lambda _, worker: worker()
        app._bone_picker_context = dict(index=0, key=deepcopy(key), bridge=bridge,
                                        preview=False, resume=False, request=2)
        result = dict(request=2, finishing=True, ready=True, name="clavicle_R",
                      handle=target.handle, entity_id=1, model=model_token(target.model))
        published = Mock()
        bone_picker.close_picker(app, result=result, publish=published)
        self.assertTrue(app.preview_attach)
        self.assertIsNone(app._bone_picker_context)
        self.assertEqual(app.project.keyframes[0].attach.bone, "clavicle_R")
        before = deepcopy(app.project)
        DollyApp._delete_key(app)
        self.assertEqual(app.project, before)
        self.assertFalse(app._shot_edit_ready())
        editor_dispatch.dispatch(app, dict(action="attach_preview", value=0), bridge,
                                 publish=published)
        enter.assert_called_once_with(owner="panel")
        self.assertFalse(app.preview_attach)
        self.assertTrue(app._shot_edit_ready())
        self.assertEqual(app.project, before)
        DollyApp._delete_key(app)
        self.assertEqual(len(app.project.keyframes), 1)
        self.assertEqual(len(project.keyframes), 2)


class BonePickerBusyReads(unittest.TestCase):
    def test_busy_picker_result_waits_by_type_not_by_message(self):
        from dolly.native_bridge import NativeStatusBusy

        def busy():
            raise NativeStatusBusy("Native block is mid-publication")

        context = dict(index=0, key=None, bridge=None, preview=False, resume=False, request=2)
        app = NS(_bone_picker_context=context)
        accepted = bone_picker.dispatch(app, {"action": "finish_bone_picker", "value": 0, "pose": (2,)},
                                        NS(editor_bone_picker=busy), publish=Mock())
        self.assertFalse(accepted)
        self.assertIs(app._bone_picker_context, context)

    def test_busy_bone_list_is_kept_until_the_next_refresh(self):
        from unittest.mock import patch
        from dolly import editor_session
        from dolly.native_bridge import NativeStatusBusy

        def busy():
            raise NativeStatusBusy("The native bone picker is busy; retry in a moment.")

        bridge = NS(editor_bones=busy, editor_status=lambda: {"enabled": True, "events": []})
        changed = Mock()
        app = NS(closed=False, busy=False, native_editor_active=True, _attach_roster_at=0.0,
                 _attach_snap_pending=False, attach_bones={"names": ["head"]}, _attach_bones_changed=changed,
                 status_text=NS(set=Mock()), controller=NS(status=lambda: {"connected": True},
                                                          _native_bridge=lambda: bridge))
        with patch.object(editor_session, "configure"):
            editor_session.poll(app)
        self.assertEqual(app.attach_bones, {"names": ["head"]})
        changed.assert_not_called()


class BonePickerCarryoverSelection(unittest.TestCase):
    def test_attach_target_and_open_picker_fall_back_to_camera_zero(self):
        """Loaded or carried-over shots with no highlighted Tk camera row still
        attach a chosen player and open Bone Picker on camera 0."""
        key0 = Keyframe(0, 1, 2, 3, 4, 5, 6, 90)
        key1 = Keyframe(2, 5, 6, 7, 8, 9, 10, 90)
        project = Project(keyframes=[key0, key1])
        selected_rows = []
        tree = NS(get_children=lambda: ("0", "1"),
                  selection_set=lambda iid: selected_rows.append(iid))
        bridge = NS(editor_status=lambda: {"ready": True, "flight_active": True, "paused": True},
                    configure_editor=Mock())
        player = {"handle": 4097, "entity_index": 3, "model_path": "models/heroes/hornet/hornet.vmdl"}
        app = NS(
            project=project,
            attach_roster={"players": [player]},
            attach_fields={"origin": 16},
            preview_attach=False,
            busy=False,
            playing=False,
            controller=NS(_native_bridge=lambda: bridge, _follow_active=False,
                          _recorder_active=lambda: False),
            camera_tree=tree,
            status_text=NS(set=Mock()),
            _selection_index=lambda _tree: None if not selected_rows else int(selected_rows[-1]),
            _history_edit_group=None,
        )
        app._commit_project = lambda candidate, *args: setattr(app, "project", candidate)
        app._commit_camera = lambda keys, time: DollyApp._commit_camera(app, keys, time)
        app._submit = lambda _label, fn, cb=None: (cb(fn()) if cb else fn())
        published = Mock()
        editor_dispatch.dispatch(app, {"action": "set_attach_target", "value": 0}, bridge,
                                 publish=published)
        self.assertEqual(app.project.keyframes[0].source, "attach")
        self.assertEqual(app.project.keyframes[0].attach.handle, 4097)
        # Even if Tk tree selection is still empty, open_picker falls back to camera 0.
        selected_rows.clear()
        bone_picker.open_picker(app, publish=published)
        self.assertIsNotNone(getattr(app, "_bone_picker_context", None))
        self.assertEqual(app._bone_picker_context["index"], 0)
        self.assertEqual(selected_rows, ["0"])
        self.assertTrue(bone_picker.still_current(app, app._bone_picker_context))


if __name__ == "__main__":
    unittest.main()
