"""Stage Collab Phase 3: two live CollabSessions over a real loopback LAN host.

Covers the DLYPER01 wire block, the collab_command (218) dispatch, and an
end-to-end room: hydration, remote edits that never touch the receiver's Undo,
workshop (all Viewer) refusal, soft-locks in DLYPER01, summon and teardown.
"""
from __future__ import annotations

import contextlib
import mmap
import struct
import tempfile
import threading
import time
import unittest
from dataclasses import replace
from pathlib import Path
from unittest import mock

from dolly import anim_timeline, collab_protocol as cp, collab_wire as cw, editor_dispatch, editor_wire
from dolly import native_bridge, object_picker as picks, object_wire
from dolly import settings
from dolly.collab_session import (DELETE, CollabSession, apply_flat_changes, apply_stage_state_to_project,
                                  owned_timeline, project_to_flat, project_to_stage_state, shared_flat,
                                  timeline_fields_from_items, timeline_flat, timeline_to_owner)
from dolly.path import Keyframe, Project
from dolly.shot_history import ShotHistory
from dolly.weather import WEATHER_IDS, preset_settings

ROOT = Path(__file__).resolve().parents[1]
CUSTOM_MODEL = "models/props_street/collab_custom_crate.vmdl_c"


class Var:
    def __init__(self, value=""):
        self.value = value

    def set(self, value):
        self.value = value

    def get(self):
        return self.value


class FakeApp:
    """What CollabSession touches on DollyApp: the shot, its Undo journal, a status line."""

    def __init__(self, project):
        self.project = project
        self.shot_history = ShotHistory(project)
        self.status_text = Var()
        self.dirty = False
        self.changed = []

    def edit(self, project, session):
        """A local edit the way DollyApp._mark_dirty records and syncs it."""
        self.project = project
        self.shot_history.record(project)
        session.sync_local_project(project, force=True)


def stage_project() -> Project:
    project = Project(name="Collab stage")
    project = picks.place(project, "marker", [10.0, 20.0, 30.0])
    project = picks.place_light(project, "spot", [100.0, 0.0, 200.0], color=[1.0, 0.5, 0.25])
    project = picks.place_stock_prop(project, "models/heroes/atlas/atlas.vmdl_c", [0.0, 50.0, 0.0])
    project = picks.set_rig_pose(project, 2, {"controls": {"head_yaw": 20.0}})
    project.weather = replace(preset_settings(WEATHER_IDS[1]), fog_alpha=0.4, sky_tint=(0.5, 0.6, 0.7),
                              fog_color=(0.2, 0.3, 0.4))
    project.keyframes = [Keyframe(0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 0.0), Keyframe(2.0, 9.0, 8.0, 7.0, 6.0, 5.0, 0.0)]
    timeline, _ = anim_timeline.capture_move({}, project.objects[0].uid, 1.0, project.objects[0])
    timeline, _ = anim_timeline.capture_pose(timeline, project.objects[2].uid, 0.5, {"controls": {"head_yaw": 5.0}})
    project.anim_timeline = timeline
    project.warmup_seconds = 3.0
    return project


def without_meta(flat):
    return {k: v for k, v in flat.items() if k != "stage:meta"}


def collab_threads():
    return [t for t in threading.enumerate() if t.name.startswith("dolly-collab") and t.is_alive()]


class CollabWireTests(unittest.TestCase):
    def test_block_layout_is_exact(self):
        self.assertEqual(cw.COLLAB_HEADER_STRUCT.size, 160)
        self.assertEqual(cw.COLLAB_PEER_STRUCT.size, 184)
        self.assertEqual(cw.COLLAB_BLOCK_BYTES, 1632)
        self.assertEqual(cw.COLLAB_HEADER_STRUCT.format, "<8s10I16s96s")
        self.assertEqual(cw.COLLAB_PEER_STRUCT.format, "<7I7d32s48s4fI")
        self.assertEqual(cw.COLLAB_ABI, 2)
        self.assertEqual(len(cw.pack_collab_state()), 1632)
        self.assertLessEqual(cw.COLLAB_BLOCK_BYTES, object_wire.SCENE_COLLAB_PAGE_BYTES)

    def test_pack_unpack_roundtrip(self):
        peers = [
            {"peer_id": 1, "role": "host", "color": 0x8BC1B8FF, "selected_uid": 3, "dragging_uid": 0,
             "follow_peer_id": 0, "pose": [1.5, 2.5, 3.5, 10.0, 20.0, 0.0, 75.0], "name": "Andrew",
             "activity": "Lighting", "flags": cw.PEER_IS_SELF},
            {"peer_id": 2, "role": "editor", "color": "#D8AAA0", "selected_uid": 7, "dragging_uid": 7,
             "follow_peer_id": 1, "pose": None, "name": "Ñandú " * 10, "activity": "x" * 80,
             "flags": cw.PEER_FOLLOWING_ME},
        ]
        block = cw.pack_collab_state(sequence=4, state=cw.STATE_CONNECTED, mode=cw.MODE_LAN, local_peer_id=1,
                                     local_role="host", default_role="viewer",
                                     flags=cw.FLAG_FOLLOW_ACTIVE | cw.FLAG_HAS_WARNING, follow_peer_id=2,
                                     room_code="DOLLY-AB3XYZ", notice="Missing custom model: crate",
                                     peers=peers)
        self.assertEqual(len(block), 1632)
        state = cw.unpack_collab_state(block)
        self.assertEqual((state["state"], state["mode"], state["local_peer_id"], state["local_role"],
                          state["default_role"], state["follow_peer_id"], state["peer_count"]),
                         (2, 1, 1, cw.ROLE_HOST, cw.ROLE_VIEWER, 2, 2))
        self.assertTrue(state["follow_active"] and state["has_warning"] and not state["has_passcode"])
        self.assertEqual(state["room_code"], "DOLLY-AB3XYZ")
        self.assertEqual(state["notice"], "Missing custom model: crate")
        host, guest = state["peers"]
        self.assertEqual(host["pose"], [1.5, 2.5, 3.5, 10.0, 20.0, 0.0, 75.0])
        self.assertTrue(host["camera_valid"] and host["is_self"] and not host["dragging"])
        self.assertEqual(host["color_rgba"], 0x8BC1B8FF)
        self.assertEqual(guest["color_rgba"], 0xD8AAA0FF)
        self.assertTrue(guest["dragging"] and guest["following_me"] and not guest["camera_valid"])
        self.assertEqual(guest["dragging_uid"], 7)
        self.assertLess(len(guest["name"].encode("utf-8")), 32)
        self.assertTrue(guest["name"].startswith("Ñandú"))
        self.assertEqual(guest["activity"], "x" * 47)
        torn = bytearray(block)
        torn[8] = 5
        with self.assertRaises(ValueError):
            cw.unpack_collab_state(bytes(torn))

    def test_room_code_chunks(self):
        self.assertEqual((cw.COLLAB_CODE_CHUNKS, cw.COLLAB_CODE_MAX_BYTES), (4, 24))
        for code in ("", "AB3XYZ", "DOLLY-AB3XYZ", "123456789012345678", "192.168.100.200:47830",
                     "x" * 24):
            chunks = cw.encode_room_code_chunks(code)
            self.assertEqual(len(chunks), 4)
            self.assertTrue(all(0 <= c < 2 ** 48 and c == int(c) for c in chunks))
            self.assertEqual(cw.decode_room_code_chunks(*chunks), code)
            self.assertEqual(cw.decode_room_code_chunks(list(chunks)), code)
        # A three-chunk payload (an older panel) still decodes.
        self.assertEqual(cw.decode_room_code_chunks(*cw.encode_room_code_chunks("DOLLY-AB3XYZ")[:3]), "DOLLY-AB3XYZ")
        # Same little-endian layout as the marker rename (editor_dispatch._decode_marker_label).
        self.assertEqual(cw.encode_room_code_chunks("AB")[0], float(ord("A") | ord("B") << 8))
        self.assertEqual(editor_dispatch._decode_marker_label(
            [0, 0, *cw.encode_room_code_chunks("192.168.100.200:47830")]), "192.168.100.200:47830")
        with self.assertRaises(ValueError):
            cw.encode_room_code_chunks("x" * 25)
        with self.assertRaises(ValueError):
            cw.decode_room_code_chunks(-1.0, 0.0, 0.0)
        with self.assertRaises(ValueError):
            cw.decode_room_code_chunks(0.0, 0.0, 0.0, 0.0, 0.0)

    def test_abi2_header_flags_and_peer_playback(self):
        # Locked with native/include/dolly_collab_wire.hpp (bits 0..2 as in ABI 1).
        self.assertEqual((cw.FLAG_FOLLOW_ACTIVE, cw.FLAG_HAS_PASSCODE, cw.FLAG_HAS_WARNING,
                          cw.FLAG_MIRROR_TIMELINE, cw.FLAG_MIRROR_PREF), (1, 2, 4, 8, 16))
        self.assertEqual((cw.PEER_TL_PLAYING, cw.PEER_TL_LOOP, cw.PEER_TL_HAS_TIMELINE,
                          cw.PEER_TL_CLEAN_VIEW), (1, 2, 4, 8))
        peers = [
            {"peer_id": 1, "role": "host", "name": "Host", "playhead_s": 12.25, "duration_s": 30.0,
             "timeline_flags": cw.PEER_TL_PLAYING | cw.PEER_TL_HAS_TIMELINE},
            {"peer_id": 2, "role": "editor", "name": "Guest", "playhead_s": float("nan"),
             "duration_s": 1e9, "timeline_flags": 0xFF},
            {"peer_id": 3, "name": "Old"},
        ]
        block = cw.pack_collab_state(state=cw.STATE_CONNECTED, local_peer_id=2, follow_peer_id=1,
                                     flags=cw.FLAG_FOLLOW_ACTIVE | cw.FLAG_MIRROR_TIMELINE | cw.FLAG_MIRROR_PREF | 0xE0,
                                     peers=peers)
        self.assertEqual(len(block), 1632)
        self.assertEqual(block[12:16], (2).to_bytes(4, "little"))   # abi
        state = cw.unpack_collab_state(block)
        self.assertEqual(state["abi"], 2)
        self.assertEqual(state["flags"], cw.FLAG_FOLLOW_ACTIVE | cw.FLAG_MIRROR_TIMELINE | cw.FLAG_MIRROR_PREF)
        self.assertTrue(state["mirror_timeline"] and state["mirror_pref"] and state["follow_active"]
                        and not state["has_warning"])
        host, guest, old = state["peers"]
        self.assertEqual((host["playhead_s"], host["duration_s"]), (12.25, 30.0))
        self.assertTrue(host["playing"] and host["has_timeline"] and not host["loop"])
        # Out-of-range playback is clamped (NaN -> 0, > one day -> 86400); unknown bits are dropped.
        self.assertEqual((guest["playhead_s"], guest["duration_s"], guest["timeline_flags"]), (0.0, 86400.0, 15))
        self.assertTrue(guest["clean_view"])
        self.assertEqual((old["playhead_s"], old["duration_s"], old["timeline_flags"]), (0.0, 0.0, 0))
        # The trailing <4fI sits at byte 164 of each 184-byte row; reserved floats stay 0.
        row = block[160:160 + 184]
        self.assertEqual(struct.unpack_from("<4fI", row, 164), (12.25, 30.0, 0.0, 0.0, 5))
        self.assertEqual(block[160 + 184 * 3:], bytes(184 * 5))
        # ABI 1 blocks and unknown header bits are refused.
        old_abi = bytearray(block)
        old_abi[12:16] = (1).to_bytes(4, "little")
        with self.assertRaises(ValueError):
            cw.unpack_collab_state(bytes(old_abi))
        bad = bytearray(block)
        bad[36:40] = (32).to_bytes(4, "little")
        with self.assertRaises(ValueError):
            cw.unpack_collab_state(bytes(bad))

    def test_peer_colours_are_rrggbbaa(self):
        from dolly import collab_ui
        block = cw.pack_collab_state(state=cw.STATE_CONNECTED, peers=[
            {"peer_id": 1, "color": 0x00C8FFFF}, {"peer_id": 2, "color": cp.peer_color(0)},
            {"peer_id": 3, "color": "#8bc1b8"}])
        colours = [p["color_rgba"] for p in cw.unpack_collab_state(block)["peers"]]
        self.assertEqual(colours, [0x00C8FFFF, cp.peer_color(0), 0x8BC1B8FF])
        self.assertEqual(collab_ui._hex_color(0x00C8FFFF), "#00c8ff")
        self.assertEqual(collab_ui._hex_color(0x8BC1B8FF), "#8bc1b8")
        self.assertEqual(collab_ui._hex_color("#8bc1b8"), "#8bc1b8")
        self.assertEqual((collab_ui.role_toggle_label("editor"), collab_ui.role_toggle_target("editor")),
                         ("Make Viewer", "viewer"))
        self.assertEqual((collab_ui.role_toggle_label("viewer"), collab_ui.role_toggle_target("viewer")),
                         ("Make Editor", "editor"))

    def test_mapping_places_the_collab_page_before_the_fx_filter_page(self):
        self.assertEqual(object_wire.SCENE_COLLAB_OFFSET, 2277376)
        self.assertEqual(object_wire.SCENE_COLLAB_OFFSET, object_wire.SCENE_ANIM_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_COLLAB_PAGE_BYTES, 4096)
        self.assertEqual(object_wire.SCENE_COLLAB_MAPPING_BYTES, 2281472)
        # The 16 KiB live FX filter page (DLYFXF01), 16 KiB multi-CP page (DLYFX002),
        # and 16 KiB Stage Constraints page (DLYCON01) follow.
        self.assertEqual(object_wire.SCENE_FX_FILTER_OFFSET, object_wire.SCENE_COLLAB_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_FX_CP_OFFSET, object_wire.SCENE_FX_FILTER_MAPPING_BYTES)
        self.assertEqual(object_wire.SCENE_CONSTRAINTS_OFFSET, object_wire.SCENE_FX_CP_MAPPING_BYTES)
        self.assertEqual(native_bridge.MAPPING_BYTES, object_wire.SCENE_RENDER_QUEUE_MAPPING_BYTES)

    def test_bridge_publishes_a_seqlocked_block(self):
        memory = bytearray(native_bridge.MAPPING_BYTES)
        bridge = native_bridge.NativeBridge.create(mapping_factory=lambda _n, _s: memory, start_heartbeat=False)
        try:
            block = cw.pack_collab_state(state=cw.STATE_CONNECTED, room_code="DOLLY-AB3XYZ",
                                         peers=[{"peer_id": 1, "role": "host", "name": "A"}])
            first = bridge.publish_collab_state(block)
            second = bridge.publish_collab_state(block)
            self.assertEqual((first % 2, second), (0, first + 2))
            offset = object_wire.SCENE_COLLAB_OFFSET
            published = cw.unpack_collab_state(bytes(memory[offset:offset + cw.COLLAB_BLOCK_BYTES]))
            self.assertEqual(published["sequence"], second)
            self.assertEqual(published["room_code"], "DOLLY-AB3XYZ")
            self.assertEqual(published["peers"][0]["name"], "A")
            with self.assertRaises(ValueError):
                bridge.publish_collab_state(b"nope")
        finally:
            bridge.close()

    def test_action_218_is_collab_command(self):
        from dolly.editor_actions import ACTION_ORDER
        names = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.LAST_ACTION, 271)
        self.assertEqual(len(names), 272)
        self.assertEqual(names[218], "collab_command")
        self.assertEqual(names[217], "set_sky_tint")
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-54:-53], editor_wire.COLLAB_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-53:-49], editor_wire.EXPOSURE_AND_PLATE_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-49:-43], editor_wire.POST_FX_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-43:-39], editor_wire.FX_FILTER_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-39:-30], editor_wire.DEMO_WORKSPACE_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-30:-29], editor_wire.SPEED_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-29:-27], editor_wire.SHUTTER_ACTIONS)
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-27:-26], editor_wire.PIP_ACTIONS)
        self.assertEqual(len(editor_wire.COLLAB_OPS), 18)
        self.assertEqual(editor_wire.COLLAB_OPS[11:], (
            "drag_lock", "copy_peer_timeline", "push_timeline_all", "set_display_name", "set_passcode",
            "set_timeline_mirror", "set_local_playback"))


class StageStateTests(unittest.TestCase):
    def test_project_roundtrips_through_stage_state(self):
        project = stage_project()
        state = project_to_stage_state(project, map_name="dl_hideout")
        self.assertEqual(set(state["scene"]), {"1", "2", "3"})
        self.assertIn("3", state["rigs"])
        self.assertNotIn("rig_pose", state["scene"]["3"])
        hydrated = apply_stage_state_to_project(Project(), state)
        self.assertEqual(hydrated.objects, project.objects)
        self.assertEqual(hydrated.weather, project.weather)
        self.assertEqual(hydrated.keyframes, project.keyframes)
        self.assertEqual(hydrated.anim_timeline, anim_timeline.validate(project.anim_timeline))
        self.assertEqual(hydrated.warmup_seconds, 3.0)
        self.assertEqual(without_meta(project_to_flat(hydrated)), without_meta(project_to_flat(project)))

    def test_key_patches_touch_only_their_object(self):
        project = stage_project()
        light = project.objects[1]
        changes = {f"scene:{light.uid}": {**project_to_flat(project)[f"scene:{light.uid}"], "color": [0, 1, 0]},
                   f"scene:{project.objects[0].uid}": DELETE}
        patched = apply_flat_changes(project, changes)
        self.assertEqual([o.uid for o in patched.objects], [2, 3])
        self.assertEqual(patched.objects[0].color, [0.0, 1.0, 0.0])
        self.assertIs(patched.objects[1], project.objects[2])
        self.assertIs(apply_flat_changes(project, {}), project)

    def test_uid_lanes_keep_concurrent_placements_apart(self):
        try:
            picks.set_uid_lane(3)
            a = picks.place(Project(), "marker", [0, 0, 0])
            picks.set_uid_lane(4)
            b = picks.place(Project(), "marker", [0, 0, 0])
            self.assertNotEqual(a.objects[0].uid, b.objects[0].uid)
            self.assertEqual(a.objects[0].uid % 64, 3)
        finally:
            picks.set_uid_lane(None)
        self.assertEqual(picks.place(Project(), "marker", [0, 0, 0]).objects[0].uid, 1)


class StubSession:
    def __init__(self):
        self.calls = []
        self.lan_host = "10.0.0.5:47830"
        self.connected = True

    def __getattr__(self, name):
        def record(*args, **kwargs):
            self.calls.append((name, args, kwargs))
            return "DOLLY-AB3XYZ" if name == "share_text" else None
        return record


class StubRoot:
    def __init__(self):
        self.clipboard = ""
        self.after_calls = []

    def clipboard_clear(self):
        self.clipboard = ""

    def clipboard_append(self, text):
        self.clipboard += text

    def after(self, _delay, fn):
        self.after_calls.append(fn)
        fn()


class CollabCommandDispatchTests(unittest.TestCase):
    def setUp(self):
        self.app = FakeApp(stage_project())
        self.app.collab_session = StubSession()
        self.app.root = StubRoot()
        self.opened = []
        self.app._open_stage_collab = lambda: self.opened.append(True)
        self.published = 0

    def send(self, op, value=0.0, *args):
        pose = [float(op), *[float(a) for a in args]]
        pose += [0.0] * (7 - len(pose))
        self.app.collab_session.calls.clear()
        editor_dispatch._collab_command(self.app, {"action": "collab_command", "value": float(value),
                                                   "pose": pose}, self.publish)
        return self.app.collab_session.calls

    def publish(self):
        self.published += 1

    def test_every_op(self):
        self.send(0)
        self.assertEqual(self.opened, [True])
        name, args, kwargs = self.send(1, 1, 0)[0]
        self.assertEqual((name, kwargs["default_role"]), ("host_lan", "viewer"))
        name, args, kwargs = self.send(1, 0, 1)[0]
        self.assertEqual((name, kwargs["default_role"]), ("host_relay", "editor"))
        self.assertIs(args[0], self.app.project)
        name, args, _ = self.send(2, 0, *cw.encode_room_code_chunks("DOLLY-AB3XYZ"))[0]
        self.assertEqual((name, args[0]), ("join_relay", "DOLLY-AB3XYZ"))
        name, args, _ = self.send(2, 1, *cw.encode_room_code_chunks("AB3XYZ"))[0]
        self.assertEqual((name, args[:2]), ("join_lan", ("10.0.0.5:47830", "AB3XYZ")))
        # A full LAN address (21 bytes) fits the four chunks and is remembered as the host.
        self.assertEqual(self.send(2, 1, *cw.encode_room_code_chunks("192.168.100.200:47830")), [])
        self.assertEqual(self.app.collab_session.lan_host, "192.168.100.200:47830")
        self.app.collab_session.lan_host = "10.0.0.5:47830"
        self.assertEqual(self.send(3)[0][0], "leave")
        self.assertEqual(self.send(4)[0][0], "share_text")
        self.assertEqual(self.app.root.clipboard, "DOLLY-AB3XYZ")
        self.assertEqual(self.send(5, 2)[0][:2], ("jump_to_peer", (2,)))
        self.assertEqual(self.send(6, 2)[0][:2], ("follow", (2,)))
        self.assertEqual(self.send(6, 0)[0][:2], ("follow", (0,)))
        self.assertEqual(self.send(7, 2, 0)[0][:2], ("set_peer_role", (2, "viewer")))
        self.assertEqual(self.send(7, 2, 1)[0][:2], ("set_peer_role", (2, "editor")))
        name, args, kwargs = self.send(8, 0, 1)[0]
        self.assertEqual((name, args, kwargs), ("set_workshop_mode", ("viewer",), {"apply_to_existing": True}))
        self.assertEqual(self.send(9, 2)[0][:2], ("kick_peer", (2,)))
        self.assertEqual(self.send(10)[0][0], "summon_all")
        uid = self.app.project.objects[0].uid
        self.assertEqual(self.send(11, uid, 1)[0][:2], ("acquire_lock", (uid, self.app.project.objects[0].name)))
        self.assertEqual(self.send(11, uid, 0)[0][:2], ("release_lock", (uid,)))
        self.assertGreaterEqual(self.published, 12)
        for bad in ((18,), (5, -1), (5, 1.5), (7, 2, 2)):
            with self.assertRaises(ValueError):
                self.send(*bad)

    def test_timeline_and_profile_ops(self):
        self.app.collab_prefs = settings.CollabPrefs(collab_display_name="Before",
                                                     collab_relay_url="wss://relay.example", collab_lan_port=47830)
        self.assertEqual(self.send(12, 2)[0][:2], ("copy_peer_timeline", (2,)))
        self.assertEqual(self.send(13)[0][0], "push_timeline_to_room")
        with mock.patch.object(settings, "save_collab_prefs") as save, \
                mock.patch.object(settings, "default_collab_display_name", return_value="SteamPersona"):
            self.assertEqual(self.send(14, 0, *cw.encode_room_code_chunks("Kara Cam"))[0][:2],
                             ("set_display_name", ("Kara Cam",)))
            self.assertEqual(self.send(14, 1)[0][:2], ("set_display_name", ("SteamPersona",)))
        self.assertEqual([c.args[0].collab_display_name for c in save.call_args_list], ["Kara Cam", "SteamPersona"])
        self.assertEqual(self.app.collab_prefs.collab_relay_url, "wss://relay.example")
        self.assertEqual(self.send(15, 0, *cw.encode_room_code_chunks("hunter2"))[0][:2], ("set_passcode", ("hunter2",)))
        self.assertEqual(self.send(15, 0)[0][:2], ("set_passcode", ("",)))
        self.assertEqual(self.send(16, 0)[0][:2], ("set_timeline_mirror", (False,)))
        self.assertEqual(self.send(16, 1)[0][:2], ("set_timeline_mirror", (True,)))
        published = self.published
        name, _args, kwargs = self.send(17, 1, 2.5, 1, 8.0, 1)[0]
        self.assertEqual((name, kwargs), ("set_local_playback",
                                          {"playing": True, "playhead_s": 2.5, "loop": True,
                                           "duration_s": 8.0, "clean_view": True}))
        self.assertEqual(self.published, published)   # live clock sync: nothing republished
        for bad in ((12, 0), (14, 2), (16, 2), (17, 2), (17, 1, -1.0), (17, 1, 0.0, 2),
                    (17, 0, 0.0, 0, 90000.0), (17, 0, 0.0, 0, 8.0, 2)):
            with self.assertRaises(ValueError, msg=str(bad)):
                self.send(*bad)

    def test_collab_command_is_never_starved_by_busy(self):
        self.app.busy = True
        self.app.publish_calls = 0
        follow = {"action": "collab_command", "value": 0.0, "pose": [6.0, 0, 0, 0, 0, 0, 0]}
        self.app.collab_session.calls.clear()
        self.assertTrue(editor_dispatch.dispatch(self.app, follow, None, publish=self.publish))
        self.assertEqual(self.app.collab_session.calls[0][:2], ("follow", (0,)))
        # Every other action still waits for desktop work.
        place = {"action": "scene_sandbox_place_light", "value": 1.0, "pose": [0.0] * 7}
        self.assertFalse(editor_dispatch.dispatch(self.app, place, None, publish=self.publish))
        self.app.busy = False

    def test_viewer_stage_edits_are_refused(self):
        class Viewer:
            connected = True
            is_host = False

            def is_read_only_viewer(self):
                return True

        self.app.collab_session = Viewer()
        event = {"action": "scene_sandbox_transform", "value": 0.0, "pose": [0.0] * 7}
        with self.assertRaises(ValueError) as raised:
            editor_dispatch._collab_guard(self.app, "scene_sandbox_transform", event)
        self.assertIn("Read-only", str(raised.exception))
        editor_dispatch._collab_guard(self.app, "scene_sandbox_select", event)   # selecting stays allowed
        self.assertTrue(editor_dispatch.collab_stage_edit("set_fog_color"))
        self.assertTrue(editor_dispatch.collab_stage_edit("set_weather_preset"))
        self.assertFalse(editor_dispatch.collab_stage_edit("scene_anim_audio"))


class GuardStub:
    """A connected room seat for ``_collab_guard`` / ``_collab_after``."""

    connected = True

    def __init__(self, *, viewer=False, host=False, locks=None, peer_id=1):
        self.viewer, self.is_host, self.locks, self.peer_id = viewer, host, dict(locks or {}), peer_id
        self.selected = []

    def is_read_only_viewer(self):
        return self.viewer

    def locked_by_other(self, uid):
        return self.locks.get(uid, self.peer_id) != self.peer_id

    def lock_owner_name(self, uid):
        return "Kara"

    def locked_uids_by_others(self):
        return {uid for uid, owner in self.locks.items() if owner != self.peer_id}

    def set_selected(self, uid):
        self.selected.append(uid)


class CollabGuardTests(unittest.TestCase):
    def setUp(self):
        self.app = FakeApp(stage_project())

    def guard(self, action, value=0.0, pose=(0.0,) * 7):
        editor_dispatch._collab_guard(self.app, action, {"action": action, "value": value, "pose": list(pose)})

    def test_viewer_is_refused_shared_ops_but_keeps_local_ones(self):
        self.app.collab_session = GuardStub(viewer=True)
        # Timeline: playhead (1) and Auto-Key (3) are local; duration (0) and loop (2) are shared.
        for op in (1, 3):
            self.guard("scene_anim_timeline", pose=(op, 1.0, 0, 0, 0, 0, 0))
        for op in (0, 2):
            with self.assertRaises(ValueError):
                self.guard("scene_anim_timeline", pose=(op, 1.0, 0, 0, 0, 0, 0))
        # Cameras: select (0) is local; add, rename and delete change ``cam:*``.
        self.guard("scene_anim_camera", pose=(0, 0, 0, 0, 0, 0, 0))
        for op in (1, 2, 3):
            with self.assertRaises(ValueError):
                self.guard("scene_anim_camera", pose=(op, 0, 0, 0, 0, 0, 0))
        for action in ("scene_anim_cut", "capture", "replace", "delete_camera", "clear_camera_path",
                       "reset_camera_path", "set_camera_time", "set_camera_roll", "set_camera_curve_value",
                       "set_camera_position_tangents", "set_camera_ease", "set_framing", "undo_shot",
                       "redo_shot", "scene_sandbox_rig_control", "scene_sandbox_rename",
                       "start_video", "take_screenshot", "export_blender", "set_video_fps",
                       "set_citadel_dof_enabled", "toggle_citadel_glow", "reshade", "set_framing_guide"):
            with self.assertRaises(ValueError, msg=action):
                self.guard(action)
        for action in ("scene_sandbox_select", "select_camera", "view_camera", "scene_anim_audio",
                       "stop_video", "cancel_blender"):
            self.guard(action)
        self.assertFalse(editor_dispatch.collab_stage_edit("scene_anim_timeline", {"pose": [1.0]}))
        self.assertTrue(editor_dispatch.collab_stage_edit("scene_anim_timeline", {"pose": [0.0]}))
        self.assertTrue(editor_dispatch.collab_stage_edit("scene_anim_cut"))

    def test_locked_objects_refuse_every_per_object_edit(self):
        held = self.app.project.objects[2].uid
        self.app.collab_session = GuardStub(locks={held: 2})
        for action in ("scene_sandbox_transform", "scene_sandbox_delete", "scene_sandbox_rig_control",
                       "scene_sandbox_rig_pose_lib", "scene_sandbox_set_color", "scene_sandbox_rename",
                       "scene_sandbox_aim_from_camera", "object_transform", "object_delete"):
            with self.assertRaises(ValueError, msg=action) as raised:
                self.guard(action, value=2.0)
            self.assertIn("Locked: Kara", str(raised.exception))
            self.guard(action, value=0.0)   # the other objects stay editable
        with self.assertRaises(ValueError):
            self.guard("scene_sandbox_clear_all")
        self.app.collab_session.is_host = True   # the host overrides a lock
        self.guard("scene_sandbox_clear_all")
        self.guard("scene_sandbox_transform", value=2.0)
        self.app.collab_session = GuardStub(locks={held: 1})   # this peer's own lock
        self.guard("scene_sandbox_clear_all")

    def test_deselect_publishes_no_selection(self):
        self.assertEqual(editor_dispatch._scene_uid(self.app, -1), 0)
        self.assertEqual(editor_dispatch._scene_uid(self.app, 0), self.app.project.objects[0].uid)
        session = self.app.collab_session = GuardStub()
        editor_dispatch._collab_after(self.app, "scene_sandbox_select", {"value": 1.0, "pose": [0.0] * 7})
        editor_dispatch._collab_after(self.app, "scene_sandbox_select", {"value": -1.0, "pose": [0.0] * 7})
        self.assertEqual(session.selected, [self.app.project.objects[1].uid, 0])


class MergeSafetyTests(unittest.TestCase):
    def test_remote_cuts_always_validate(self):
        from dolly.path import Project as _Project
        project = stage_project()
        flat = project_to_flat(project)
        cam = flat["cam:0"]
        changes = {
            "cam:1": {"name": "Cam B", "keyframes": cam["keyframes"]},
            "anim_cut:0.0000": {"cam_id": 0, "start_s": 0.0, "duration_s": 2.0},
            "anim_cut:1.0000": {"cam_id": 1, "start_s": 1.0, "duration_s": 2.0},    # overlaps: dropped
            "anim_cut:2.0000": {"cam_id": 1, "start_s": 2.0, "duration_s": 1.0},
            "anim_cut:5.0000": {"cam_id": 6, "start_s": 5.0, "duration_s": 1.0},    # no such camera
            "anim_cut:7.0000": {"cam_id": 0, "start_s": 7.0, "duration_s": 0.0},    # too short
            "anim_cut:9.0000": {"start_s": 9.0},                                    # malformed
        }
        patched = apply_flat_changes(project, changes)
        self.assertEqual([(c.cam_id, c.start_s, c.duration_s) for c in patched.camera_cuts],
                         [(0, 0.0, 2.0), (1, 2.0, 1.0)])
        patched.validate()
        # Every camera removed: no cut can survive.
        gone = apply_flat_changes(patched, {"cam:0": DELETE, "cam:1": DELETE})
        self.assertEqual((gone.camera_cuts, gone.cameras, gone.keyframes), ([], [], []))
        gone.validate()
        self.assertIsInstance(gone, _Project)

    def test_dangling_parents_cycles_and_look_targets_are_cut(self):
        from dolly import rig_pose
        from dolly.object_model import validate_objects
        project = stage_project()
        flat = project_to_flat(project)
        marker, light, hero = (obj.uid for obj in project.objects)
        bone = rig_pose.ATTACH_POINTS[0]
        changes = {
            # A prop parented to the light, and the light to the prop: a cycle.
            f"scene:{marker}": {**flat[f"scene:{marker}"], "attach_uid": light, "attach_bone": bone},
            f"scene:{light}": {**flat[f"scene:{light}"], "attach_uid": marker, "attach_bone": bone},
            f"rig:{hero}": {"controls": {"head_yaw": 20.0}, "look_target": {"mode": "object", "uid": 77}},
        }
        patched = apply_flat_changes(project, changes)
        validate_objects(patched.objects)
        attached = [obj for obj in patched.objects if obj.attach_uid]
        self.assertLessEqual(len(attached), 1)
        self.assertEqual(rig_pose.look_target_uid(patched.objects[2].rig_pose), 0)
        self.assertEqual(patched.objects[2].rig_pose["controls"], {"head_yaw": 20.0})
        # The parent goes away in a later edit: the child detaches instead of dangling.
        child = attached[0] if attached else None
        if child is not None:
            orphaned = apply_flat_changes(patched, {f"scene:{child.attach_uid}": DELETE})
            validate_objects(orphaned.objects)
            self.assertFalse(any(obj.attach_uid for obj in orphaned.objects))

    def test_custom_sky_path_shares_only_the_file_name(self):
        from dolly.collab_session import _resolve_sky_path, sky_share_name
        project = stage_project()
        project.weather = replace(project.weather, sky="custom", sky_path="C:\\Users\\Kara\\Skies\\aurora.hdr")
        flat = project_to_flat(project)
        self.assertEqual(flat["atmo:sky_path"], "aurora.hdr")
        self.assertEqual(sky_share_name("D:/a/b/night.png"), "night.png")
        self.assertEqual(_resolve_sky_path("aurora.hdr", project.weather.sky_path), project.weather.sky_path)
        self.assertEqual(_resolve_sky_path("nowhere.hdr", ""), "")
        self.assertEqual(_resolve_sky_path("Z:\\missing\\dir\\nowhere.hdr", ""), "")
        guest = apply_flat_changes(stage_project(), {"atmo:sky_kind": "custom", "atmo:sky_path": "aurora.hdr"})
        self.assertEqual(guest.weather.sky_path, "")
        guest.weather.validate()


class ShotHistoryRebaseTests(unittest.TestCase):
    def test_reverted_edit_leaves_no_phantom_undo_step(self):
        base = stage_project()
        history = ShotHistory(base)
        edited = picks.set_transform(base, 0, position=[1.0, 1.0, 1.0])
        history.record(edited)
        self.assertTrue(history.can_undo)
        revision = history.revision
        # The room puts the edit back (a Viewer or a locked object).
        history.rebase(lambda project: base if project == edited else project)
        self.assertFalse(history.can_undo)
        self.assertNotEqual(history.revision, revision)

    def test_camera_rebase_advances_the_revision(self):
        history = ShotHistory(stage_project())
        revision = history.revision
        history.rebase(lambda project: project)
        self.assertEqual(history.revision, revision)
        history.rebase(lambda project: project, advance_revision=True)
        self.assertNotEqual(history.revision, revision)

    def test_apply_to_app_detaches_app_project_from_history_and_defers_inflight(self):
        from dolly.collab_crdt import CollabDocument, CrdtOp, HLC, HybridClock

        base = stage_project()
        app = FakeApp(base)
        moved_local = picks.set_transform(base, 0, position=[5.0, 6.0, 7.0])
        app.project = moved_local
        app.shot_history.record(moved_local)
        session = CollabSession(display_name="Guest")
        session.app = app
        session.peer_id = 2
        session.role = cp.ROLE_EDITOR
        flat = shared_flat(project_to_flat(moved_local))
        session._last_flat = dict(flat)

        # Remote edit on scene:2 arrives and rebases both app.project and history.
        remote_light = {**flat["scene:2"], "intensity": 8.5}
        session._apply_to_app({"scene:2": remote_light}, flat)
        self.assertEqual(app.project.objects[1].intensity, 8.5)
        # Mutating app.project's mutable lists must never alias ShotHistory states or _saved.
        app.project.objects[1].position[0] = 9999.0
        undone = app.shot_history.move()
        self.assertEqual(undone.project.objects[1].intensity, 8.5)
        self.assertNotEqual(undone.project.objects[1].position[0], 9999.0)
        self.assertNotEqual(app.shot_history._saved.objects[1].position[0], 9999.0)

        # Deferred remote edit when a key is inflight locally: once the local batch
        # retires without winning, the deferred remote edit must still be applied.
        doc = CollabDocument(HybridClock(2, lambda: 1_000_000))
        doc.local_update(session._last_flat)
        client = type("Client", (), {"document": doc})()
        session._post_doc(client)
        session._apply_remote()
        session._local_batches[1] = {"scene:2"}
        doc.apply_op(CrdtOp("scene:2", HLC(2_000_000, 0, 1), {**remote_light, "intensity": 4.25}))
        session._post_doc(client)
        session._apply_remote()
        self.assertEqual(app.project.objects[1].intensity, 8.5)  # still inflight
        session._loop_applied = 1
        session._post_doc(client)
        session._apply_remote()
        self.assertEqual(app.project.objects[1].intensity, 4.25)  # deferred edit now applied!


class SessionUnitTests(unittest.TestCase):
    def test_block_is_republished_once_a_game_attaches(self):
        attached = []

        def publisher(data):
            if not attached:
                return False
            attached.append(data)
            return True

        clock = [100.0]
        session = CollabSession(publisher=publisher, clock=lambda: clock[0])
        session.poll()
        self.assertIsNone(session._last_block)
        attached.append("game")
        clock[0] += 1.0
        session.poll()
        self.assertEqual(len(attached), 2)
        self.assertEqual(cw.unpack_collab_state(attached[1])["state"], cw.STATE_DISCONNECTED)
        clock[0] += 1.0
        session.poll()
        self.assertEqual(len(attached), 2)   # unchanged: not sent again
        session.republish()
        clock[0] += 1.0
        session.poll()
        self.assertEqual(len(attached), 3)

    def test_forced_moves_bypass_the_teleport_throttle(self):
        forced, plain = [], []

        def setter(pose, force=False):
            (forced if force else plain).append(pose)

        session = CollabSession(camera_setter=setter)
        session._move_camera([1, 2, 3, 0, 0, 0, 90], force=True)
        session._move_camera([4, 5, 6, 0, 0, 0, 90])
        self.assertEqual((len(forced), len(plain)), (1, 1))
        one_arg = []
        session = CollabSession(camera_setter=one_arg.append)
        session._move_camera([1, 2, 3, 0, 0, 0, 90], force=True)
        self.assertEqual(one_arg, [[1, 2, 3, 0, 0, 0, 90]])

    def test_a_still_drag_keeps_renewing_its_lock(self):
        sent = []

        class Client:
            async def presence(self, **kwargs):
                sent.append(kwargs)

        clock = [10.0]
        session = CollabSession(clock=lambda: clock[0])
        session.state, session._client = cw.STATE_CONNECTED, Client()
        session._submit = lambda coro: (coro.close(), sent.append("presence"))
        session.dragging_uid = 3
        session._send_presence(clock[0])
        self.assertEqual(sent, ["presence"])
        clock[0] += 1.0
        session._send_presence(clock[0])
        self.assertEqual(len(sent), 1)   # holding still inside the keepalive
        clock[0] += session.DRAG_KEEPALIVE_S
        session._send_presence(clock[0])
        self.assertEqual(len(sent), 2)
        self.assertLess(session.DRAG_KEEPALIVE_S, cp.LOCK_TTL_S / 2)
        session.dragging_uid = 0
        clock[0] += session.DRAG_KEEPALIVE_S * 2
        session._send_presence(clock[0])
        session._send_presence(clock[0] + session.DRAG_KEEPALIVE_S * 2)
        self.assertEqual(len(sent), 3)   # the release goes out once, then quiet
        session._client = None
        session.state = cw.STATE_DISCONNECTED

    def test_stage_fx_ids_stay_in_the_peer_lane(self):
        from dolly import stage_fx
        try:
            stage_fx.set_id_lane(3)
            first = stage_fx.next_id([])
            second = stage_fx.next_id([{"id": first}])
            stage_fx.set_id_lane(4)
            other = stage_fx.next_id([{"id": first}])
            self.assertEqual((first % 64, second % 64, other % 64), (3, 3, 4))
            self.assertNotEqual(second, other)
        finally:
            stage_fx.set_id_lane(None)
        self.assertEqual(stage_fx.next_id([{"id": 4}]), 5)


class LeaveTeardownTests(unittest.TestCase):
    def test_leave_without_waiting_frees_the_lan_port(self):
        baseline = collab_threads()
        app = FakeApp(stage_project())
        session = CollabSession(display_name="Host", publisher=lambda _d: True,
                                client_options={"ping_interval": None})
        session.app = app
        try:
            session.host_lan("127.0.0.1", 0, app.project).result(5)
            port = session._server.port
            client = session._client
            session.leave(wait=False)
            self.assertIsNone(session._client)
            self.assertEqual(session.state, cw.STATE_DISCONNECTED)
            deadline = time.monotonic() + 5.0
            while collab_threads() != baseline and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertEqual(collab_threads(), baseline)
            self.assertTrue(client.closed)
            self.assertFalse(client.connected)
            # The same port hosts again at once: the old LAN host really stopped.
            session.host_lan("127.0.0.1", port, app.project).result(5)
            self.assertTrue(session.is_host)
            self.assertEqual(session._server.port, port)
        finally:
            session.leave(timeout=3.0)
        self.assertEqual(collab_threads(), baseline)

    def test_leave_during_a_join_closes_the_late_client(self):
        baseline = collab_threads()
        host_app = FakeApp(stage_project())
        host = CollabSession(display_name="Host", client_options={"ping_interval": None})
        guest = CollabSession(display_name="Guest", client_options={"ping_interval": None})
        host.app = host_app
        guest.app = FakeApp(Project())
        try:
            host.host_lan("127.0.0.1", 0, host_app.project).result(5)
            future = guest.join_lan(host.share_text(), project=guest.app.project)
            guest.leave(wait=False)   # cancel while the join is in flight
            with contextlib.suppress(Exception):
                future.result(5)
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline and len(host.peers) != 1:
                host.poll(host_app)
                time.sleep(0.02)
            self.assertEqual(len(host.peers), 1)
            self.assertEqual(guest.state, cw.STATE_DISCONNECTED)
            self.assertIsNone(guest._client)
        finally:
            guest.leave(timeout=3.0)
            host.leave(timeout=3.0)
            picks.set_uid_lane(None)
        deadline = time.monotonic() + 3.0
        while collab_threads() != baseline and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertEqual(collab_threads(), baseline)


class TwoSessionBase(unittest.TestCase):
    """Two CollabSessions, each with its own network thread, over a real loopback LAN host."""

    def setUp(self):
        self.baseline_threads = collab_threads()
        self.host_app = FakeApp(stage_project())
        guest_start = picks.place(Project(name="Guest local"), "marker", [-5.0, -5.0, -5.0])
        self.guest_app = FakeApp(guest_start)
        self.host_blocks, self.guest_blocks, self.guest_moves = [], [], []
        options = {"ping_interval": None}
        self.host = CollabSession(display_name="Host", publisher=self.host_blocks.append,
                                  client_options=options, map_getter=lambda: "dl_hideout")
        self.guest = CollabSession(display_name="Guest", publisher=self.guest_blocks.append,
                                   client_options=options, camera_setter=self.guest_moves.append,
                                   model_checker=lambda model: "collab_custom" not in model)
        self.host.app, self.guest.app = self.host_app, self.guest_app

    def tearDown(self):
        self.guest.leave(timeout=3.0)
        self.host.leave(timeout=3.0)
        picks.set_uid_lane(None)
        deadline = time.monotonic() + 3.0
        while collab_threads() != self.baseline_threads and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertEqual(collab_threads(), self.baseline_threads, "a collab thread leaked")

    def pump(self, condition, timeout=8.0, message="condition never held"):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.host.poll(self.host_app)
            self.guest.poll(self.guest_app)
            if condition():
                return
            time.sleep(0.01)
        self.fail(message)

    def settle(self, seconds=0.3):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.host.poll(self.host_app)
            self.guest.poll(self.guest_app)
            time.sleep(0.01)

    def connect(self):
        self.host.host_lan("127.0.0.1", 0, self.host_app.project, default_role="editor",
                           map_name="dl_hideout").result(5)
        self.assertTrue(self.host.is_host)
        url = self.host.share_text()
        self.assertTrue(url.startswith("ws://127.0.0.1:") and url.endswith("/room/" + self.host.room_code))
        self.guest.join_lan(url, project=self.guest_app.project).result(5)
        self.assertTrue(self.guest.connected)
        self.assertEqual(self.guest.role, cp.ROLE_EDITOR)

    def in_sync(self):
        """The shared set (scene, weather, sky & fog) matches; each timeline stays its owner's."""
        return (without_meta(shared_flat(project_to_flat(self.guest_app.project)))
                == without_meta(shared_flat(project_to_flat(self.host_app.project))))

    def peer_row(self, blocks, peer_id):
        state = cw.unpack_collab_state(blocks[-1]) if blocks else {"peers": []}
        return next((p for p in state["peers"] if p["peer_id"] == peer_id), None)

    def host_timeline_edit(self, time_s):
        """The host keys a pose on its own timeline; returns the validated timeline."""
        project = self.host_app.project
        timeline, _ = anim_timeline.capture_pose(project.anim_timeline, project.objects[2].uid, time_s,
                                                 {"controls": {"head_yaw": 10.0 + time_s}})
        self.host_app.edit(replace(project, anim_timeline=timeline), self.host)
        return anim_timeline.validate(timeline)

    def view_of(self, session, owner, project):
        """``owner``'s timeline as ``session`` sees it in the room."""
        return timeline_fields_from_items(project, owned_timeline(session._last_flat, owner))


class TwoSessionTests(TwoSessionBase):
    def test_end_to_end_room(self):
        self.connect()
        host, guest, host_app, guest_app = self.host, self.guest, self.host_app, self.guest_app

        # Guest hydrates the host's Stage exactly; its own local marker is gone.
        # The timeline is per player: the guest keeps its own (empty) one.
        self.pump(self.in_sync, message="guest never hydrated the host's Stage")
        self.assertEqual(guest_app.project.objects, host_app.project.objects)
        self.assertEqual(guest_app.project.weather, host_app.project.weather)
        self.assertEqual(guest_app.project.keyframes, [])
        self.assertEqual(guest_app.project.objects[2].rig_pose, {"controls": {"head_yaw": 20.0}})
        self.assertEqual(guest_app.project.anim_timeline, {})
        self.assertEqual(guest.room_map, "dl_hideout")
        self.assertFalse(host_app.shot_history.can_undo)

        # Guest edits a prop transform and a light colour; the host follows without an Undo step.
        moved = picks.set_transform(guest_app.project, 0, position=[11.0, 22.0, 33.0])
        lit = replace(moved, objects=[*moved.objects[:1], replace(moved.objects[1], color=[0.1, 0.9, 0.2]),
                                      *moved.objects[2:]])
        guest_app.edit(lit, guest)
        self.pump(lambda: host_app.project.objects[1].color == [0.1, 0.9, 0.2]
                  and host_app.project.objects[0].position == [11.0, 22.0, 33.0],
                  message="the host never saw the guest's edit")
        self.assertFalse(host_app.shot_history.can_undo)
        self.assertTrue(host_app.dirty)
        self.assertTrue(guest_app.shot_history.can_undo)

        # The host's own Undo steps back over only the host's edit, never the guest's.
        host_app.edit(picks.set_transform(host_app.project, 2, position=[0.0, 99.0, 0.0]), host)
        self.pump(lambda: guest_app.project.objects[2].position == [0.0, 99.0, 0.0])
        relit = replace(guest_app.project, objects=[guest_app.project.objects[0],
                                                    replace(guest_app.project.objects[1], intensity=9.0),
                                                    *guest_app.project.objects[2:]])
        guest_app.edit(relit, guest)
        self.pump(lambda: host_app.project.objects[1].intensity == 9.0)
        undone = host_app.shot_history.move()
        host_app.project = undone.project
        self.assertEqual(host_app.project.objects[2].position, [0.0, 50.0, 0.0])
        self.assertEqual(host_app.project.objects[1].intensity, 9.0)
        self.assertEqual(host_app.project.objects[1].color, [0.1, 0.9, 0.2])
        self.pump(lambda: guest_app.project.objects[2].position == [0.0, 50.0, 0.0],
                  message="the host's Undo never reached the guest")
        self.pump(self.in_sync)

        # A remote placement of a model this install lacks raises a warning, not an error.
        host_app.edit(picks.place_stock_prop(host_app.project, CUSTOM_MODEL, [1.0, 1.0, 1.0]), host)
        self.pump(lambda: len(guest_app.project.objects) == 4)
        self.assertTrue(guest.warning.startswith("Missing custom model: collab_custom_crate"))
        self.pump(lambda: cw.unpack_collab_state(self.guest_blocks[-1])["has_warning"])

        # How-to mode: everyone a Viewer. The guest's edit is refused and put back.
        host.set_workshop_mode("viewer", apply_to_existing=True).result(5)
        self.pump(guest.is_read_only_viewer, message="the guest never became a Viewer")
        self.assertEqual(guest.default_role, cp.ROLE_VIEWER)
        before = host_app.project
        guest_app.edit(picks.set_transform(guest_app.project, 0, position=[-1.0, -1.0, -1.0]), guest)
        self.pump(lambda: guest_app.project.objects[0].position == [11.0, 22.0, 33.0],
                  message="the Viewer's edit was not put back")
        self.settle()
        self.assertIs(host_app.project, before)
        self.assertIn("Read-only", guest.notice)
        self.assertEqual(cw.unpack_collab_state(self.guest_blocks[-1])["local_role"], cw.ROLE_VIEWER)
        event = {"action": "scene_sandbox_transform", "value": 0.0, "pose": [0.0] * 7}
        guest_app.collab_session = guest
        with self.assertRaises(ValueError):
            editor_dispatch._collab_guard(guest_app, "scene_sandbox_transform", event)

        # The host promotes the guest back to Editor.
        host.set_peer_role(guest.peer_id, "editor").result(5)
        self.pump(guest.can_edit, message="the guest was never promoted")

        # A soft-lock shows in the host's DLYPER01 as the guest's drag and activity.
        uid = guest_app.project.objects[0].uid
        guest.acquire_lock(uid, "Marker").result(5)
        self.pump(lambda: (self.peer_row(self.host_blocks, guest.peer_id) or {}).get("dragging_uid") == uid
                  and self.peer_row(self.host_blocks, guest.peer_id)["activity"] == "Moving Marker",
                  message="the guest's drag never reached the host's DLYPER01")
        self.pump(lambda: host.locked_by_other(uid))
        self.assertTrue(self.peer_row(self.host_blocks, guest.peer_id)["dragging"])
        guest.release_lock(uid).result(5)
        self.pump(lambda: (self.peer_row(self.host_blocks, guest.peer_id) or {}).get("dragging_uid") == 0
                  and self.peer_row(self.host_blocks, guest.peer_id)["activity"] == "Idle"
                  and not host.locked_by_other(uid))

        # Presence: the guest's camera reaches the host; the host's own row is marked as self.
        guest.set_camera_pose([5.0, 6.0, 7.0, 1.0, 2.0, 0.0, 80.0])
        self.pump(lambda: (self.peer_row(self.host_blocks, guest.peer_id) or {}).get("camera_valid"))
        self.assertEqual(self.peer_row(self.host_blocks, guest.peer_id)["pose"], [5.0, 6.0, 7.0, 1.0, 2.0, 0.0, 80.0])
        self.assertTrue(self.peer_row(self.host_blocks, host.peer_id)["is_self"])
        self.assertEqual(host.jump_to_peer(guest.peer_id), [5.0, 6.0, 7.0, 1.0, 2.0, 0.0, 80.0])

        # Summon: the host's camera pose arrives on the guest.
        summoned = [100.0, 200.0, 300.0, 10.0, 45.0, 0.0, 70.0]
        host.summon_all(summoned).result(5)
        self.pump(lambda: summoned in self.guest_moves, message="the summon never arrived")

        # Follow: the guest's camera eases onto the host's.
        host.set_camera_pose([0.0, 0.0, 0.0, 0.0, 90.0, 0.0, 90.0])
        self.guest_moves.clear()
        guest.follow(host.peer_id)
        self.pump(lambda: self.guest_moves and self.guest_moves[-1] == [0.0, 0.0, 0.0, 0.0, 90.0, 0.0, 90.0],
                  message="following never reached the host's camera")
        self.assertTrue(cw.unpack_collab_state(self.guest_blocks[-1])["follow_active"])
        self.pump(lambda: self.peer_row(self.host_blocks, guest.peer_id)["following_me"])
        guest.follow(0)

        # Kicked: the guest's session ends cleanly and its thread stops.
        host.kick_peer(guest.peer_id).result(5)
        self.pump(lambda: guest.state == cw.STATE_DISCONNECTED, message="the kick never ended the session")
        self.assertIn("removed", guest.notice)
        self.pump(lambda: len(host.peers) == 1)

        # Teardown: nothing left running, DLYPER01 back to Disconnected.
        host.leave(timeout=3.0)
        deadline = time.monotonic() + 3.0
        while collab_threads() != self.baseline_threads and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertEqual(collab_threads(), self.baseline_threads)
        self.assertEqual(cw.unpack_collab_state(self.host_blocks[-1])["state"], cw.STATE_DISCONNECTED)
        self.assertEqual(cw.unpack_collab_state(self.guest_blocks[-1])["state"], cw.STATE_DISCONNECTED)
        self.assertIsNone(picks._UID_LANE)

    def test_wrong_passcode_and_leave_without_a_room(self):
        self.host.host_lan("127.0.0.1", 0, self.host_app.project, passcode="secret").result(5)
        with self.assertRaises(Exception):
            self.guest.join_lan(self.host.share_text(), project=self.guest_app.project, passcode="nope").result(5)
        self.pump(lambda: self.guest.state == cw.STATE_ERROR)
        self.assertIn("passcode", self.guest.notice.lower())
        self.assertTrue(cw.unpack_collab_state(self.host.collab_block())["has_passcode"])
        self.guest.leave()
        self.host.leave()
        self.assertEqual(collab_threads(), self.baseline_threads)
        self.guest.leave()   # leaving twice is harmless

    def test_rapid_reconnect_storm_stops_instead_of_looping(self):
        import asyncio
        from types import SimpleNamespace
        now = [100.0]
        session = CollabSession(display_name="Guest", clock=lambda: now[0])
        session._generation = 1

        class FlappingClient:
            kicked = None
            peer_id = 2
            role = cp.ROLE_EDITOR
            default_role = cp.ROLE_EDITOR
            room_code = "ABC234"
            map_name = ""
            peers = []
            lock_info = {}
            document = SimpleNamespace(flat_map=lambda: {})
            reconnects = 0

            async def recv(self):
                now[0] += 1.0
                return {"t": "closed", "code": 1006, "reason": "drop"}

            async def reconnect(self, attempts=3):
                self.reconnects += 1
                self.peer_id += 1
                return {"t": cp.T_WELCOME}

        client = FlappingClient()
        asyncio.run(session._pump(client, 1))
        self.assertEqual(client.reconnects, CollabSession.RECONNECT_STORM_MAX)
        events = []
        while not session._events.empty():
            events.append(session._events.get_nowait())
        self.assertEqual(events[-1][0], "ended")
        self.assertIn("dropping", events[-1][1].lower())


class PerPlayerTimelineTests(TwoSessionBase):
    def test_timelines_stay_with_their_owner(self):
        self.connect()
        host, guest, host_app, guest_app = self.host, self.guest, self.host_app, self.guest_app
        self.pump(self.in_sync)
        host_view = lambda: self.view_of(guest, host.peer_id, guest_app.project)
        self.pump(lambda: host_view()["keyframes"] == host_app.project.keyframes,
                  message="the host's timeline never reached the room")
        self.assertEqual((guest_app.project.anim_timeline, guest_app.project.keyframes), ({}, []))
        # Only per-player keys: no single-timeline key ever reaches the room.
        room_keys = host._client.document.keys()
        self.assertFalse([k for k in room_keys if k.startswith(("anim_", "cam:"))], room_keys)
        self.assertIn(f"tl:{host.peer_id}:cam:0", room_keys)

        # Peer A (host) edits their timeline: Peer B's own timeline is untouched.
        expected = self.host_timeline_edit(1.5)
        self.pump(lambda: host_view()["anim_timeline"] == expected)
        self.settle(0.2)
        self.assertEqual((guest_app.project.anim_timeline, guest_app.project.keyframes), ({}, []))
        self.assertFalse(guest_app.shot_history.can_undo)

        # Peer B keys their own camera: the host's keys stay the host's.
        host_keys = list(host_app.project.keyframes)
        mine = [Keyframe(0.0, -1.0, -2.0, -3.0, 0.0, 0.0, 0.0), Keyframe(4.0, 5.0, 5.0, 5.0, 0.0, 0.0, 0.0)]
        guest_app.edit(replace(guest_app.project, keyframes=mine), guest)
        self.pump(lambda: self.view_of(host, guest.peer_id, host_app.project)["keyframes"] == mine,
                  message="the guest's timeline never reached the host's view")
        self.settle(0.2)
        self.assertEqual(host_app.project.keyframes, host_keys)
        self.assertEqual(host_app.project.anim_timeline, expected)
        self.assertEqual(guest_app.project.keyframes, mine)

        # DLYPER01: both rows say they hold a timeline.
        self.pump(lambda: (self.peer_row(self.guest_blocks, host.peer_id) or {}).get("has_timeline")
                  and (self.peer_row(self.guest_blocks, guest.peer_id) or {}).get("has_timeline"))

    def test_true_follow_mirrors_live_and_restores(self):
        self.connect()
        host, guest, host_app, guest_app = self.host, self.guest, self.host_app, self.guest_app
        self.pump(self.in_sync)
        mine = [Keyframe(0.0, -1.0, -2.0, -3.0, 0.0, 0.0, 0.0), Keyframe(4.0, 5.0, 5.0, 5.0, 0.0, 0.0, 0.0)]
        guest_app.edit(replace(guest_app.project, keyframes=mine), guest)
        self.pump(lambda: self.view_of(host, guest.peer_id, host_app.project)["keyframes"] == mine)
        self.pump(lambda: self.view_of(guest, host.peer_id, guest_app.project)["keyframes"]
                  == host_app.project.keyframes)
        history_index = guest_app.shot_history._index

        guest.follow(host.peer_id)
        self.assertTrue(guest.mirroring_timeline)
        self.assertIn("viewing their timeline", guest.notice)
        self.assertEqual(guest_app.project.keyframes, host_app.project.keyframes)
        self.assertEqual(guest_app.project.anim_timeline, anim_timeline.validate(host_app.project.anim_timeline))
        self.assertEqual(guest_app.shot_history._index, history_index)   # no Undo step for a mirror
        self.pump(lambda: cw.unpack_collab_state(self.guest_blocks[-1])["mirror_timeline"])

        # The followed peer edits: the mirror follows live.
        expected = self.host_timeline_edit(2.0)
        self.pump(lambda: guest_app.project.anim_timeline == expected, message="the mirror never updated")

        # Timeline / camera edits are refused while mirroring; Stage edits are not.
        guest_app.collab_session = guest
        event = {"action": "scene_anim_cut", "value": 0.0, "pose": [0.0] * 7}
        for action in ("scene_anim_cut", "capture", "undo_shot"):
            with self.assertRaises(ValueError) as raised:
                editor_dispatch._collab_guard(guest_app, action, {**event, "action": action})
            self.assertIn("Viewing Host's timeline", str(raised.exception))
        editor_dispatch._collab_guard(guest_app, "scene_sandbox_transform",
                                      {"action": "scene_sandbox_transform", "value": 0.0, "pose": [0.0] * 7})
        moved = picks.set_transform(guest_app.project, 0, position=[1.0, 2.0, 3.0])
        guest_app.edit(moved, guest)
        self.pump(lambda: host_app.project.objects[0].position == [1.0, 2.0, 3.0])
        self.settle(0.2)
        # The mirror never leaked into the guest's own lane.
        self.assertEqual(self.view_of(host, guest.peer_id, host_app.project)["keyframes"], mine)
        self.assertEqual(self.view_of(host, guest.peer_id, host_app.project)["anim_timeline"], {})

        # Unfollow: the guest's own timeline is back; the Stage edit stays.
        guest.follow(0)
        self.assertFalse(guest.mirroring_timeline)
        self.assertEqual((guest_app.project.keyframes, guest_app.project.anim_timeline), (mine, {}))
        self.assertEqual(guest_app.project.objects[0].position, [1.0, 2.0, 3.0])
        self.pump(lambda: not cw.unpack_collab_state(self.guest_blocks[-1])["mirror_timeline"])
        # The Undo state recorded while mirroring holds the guest's own timeline again.
        self.assertEqual(guest_app.shot_history._states[-1].project.keyframes, mine)

        # Mirroring off: following keeps the guest's own timeline.
        guest.set_timeline_mirror(False)
        guest.follow(host.peer_id)
        self.assertFalse(guest.mirroring_timeline)
        self.assertEqual(guest_app.project.keyframes, mine)
        guest.set_timeline_mirror(True)
        self.assertTrue(guest.mirroring_timeline)
        # Leaving the room while mirroring restores too.
        guest.leave(timeout=3.0)
        self.assertEqual((guest_app.project.keyframes, guest_app.project.anim_timeline), (mine, {}))

    def test_copy_peer_timeline_and_host_push(self):
        self.connect()
        host, guest, host_app, guest_app = self.host, self.guest, self.host_app, self.guest_app
        self.pump(self.in_sync)
        self.pump(lambda: self.view_of(guest, host.peer_id, guest_app.project)["keyframes"]
                  == host_app.project.keyframes)
        guest.follow(host.peer_id)
        self.assertTrue(guest.mirroring_timeline)
        history_index = guest_app.shot_history._index

        guest.copy_peer_timeline(host.peer_id)
        self.assertFalse(guest.mirroring_timeline)      # ends the mirror, the follow goes on
        self.assertEqual(guest.follow_peer_id, host.peer_id)
        self.settle(0.1)
        self.assertFalse(guest.mirroring_timeline)
        self.assertEqual(guest_app.shot_history._index, history_index + 1)   # one Undo step
        self.assertEqual(guest_app.project.keyframes, host_app.project.keyframes)
        self.assertEqual(guest_app.project.anim_timeline, anim_timeline.validate(host_app.project.anim_timeline))
        self.pump(lambda: self.view_of(host, guest.peer_id, host_app.project)["keyframes"]
                  == host_app.project.keyframes, message="the copy never reached the guest's lane")
        undone = guest_app.shot_history.move()
        self.assertEqual((undone.project.keyframes, undone.project.anim_timeline), ([], {}))
        guest_app.project = undone.project
        self.pump(lambda: self.view_of(host, guest.peer_id, host_app.project)["keyframes"] == [])
        guest.follow(0)

        # Only the host pushes; every guest copies the host's timeline into their own.
        with self.assertRaises(PermissionError):
            guest.push_timeline_to_room()
        expected = self.host_timeline_edit(3.0)
        host.push_timeline_to_room()
        self.pump(lambda: guest_app.project.anim_timeline == expected, message="the host push never arrived")
        self.assertEqual(guest_app.project.keyframes, host_app.project.keyframes)
        self.assertIn("Host shared their timeline", guest.notice)
        self.assertEqual(host_app.project.anim_timeline, expected)   # the host's own is unchanged
        with self.assertRaises(ValueError):
            guest.copy_peer_timeline(guest.peer_id)

    def test_presence_playback_live_rename_and_native_follow(self):
        self.guest.native_follow = True
        self.connect()
        host, guest = self.host, self.guest
        guest.set_local_playback(playing=True, playhead_s=2.5, loop=True, duration_s=8.0, clean_view=True)
        self.pump(lambda: (self.peer_row(self.host_blocks, guest.peer_id) or {}).get("playhead_s") == 2.5,
                  message="the guest's playback never reached the host")
        row = self.peer_row(self.host_blocks, guest.peer_id)
        self.assertEqual(row["duration_s"], 8.0)
        self.assertTrue(row["playing"] and row["loop"] and row["clean_view"])

        guest.set_display_name("Guest Two")
        self.assertEqual(self.peer_row([guest.collab_block()], guest.peer_id)["name"], "Guest Two")
        self.pump(lambda: (host.peer(guest.peer_id) or {}).get("name") == "Guest Two",
                  message="the rename never reached the host")
        self.pump(lambda: self.peer_row(self.host_blocks, guest.peer_id)["name"] == "Guest Two")

        # Native follow: the game drives the camera itself and keeps manual_pose where the ride ended.
        pose = [10.0, 20.0, 30.0, 5.0, 45.0, 0.0, 80.0]
        host.set_camera_pose(pose)
        self.pump(lambda: guest.peer_pose(host.peer_id) == pose)
        self.guest_moves.clear()
        guest.follow(host.peer_id)
        self.settle(0.6)
        self.assertEqual(self.guest_moves, [])
        unpacked = cw.unpack_collab_state(guest.collab_block())
        self.assertEqual(unpacked["follow_peer_id"], host.peer_id)
        self.assertTrue(unpacked["mirror_pref"])
        guest.follow(0)
        self.assertEqual(self.guest_moves, [])
        unpacked_after = cw.unpack_collab_state(guest.collab_block())
        self.assertFalse(unpacked_after["mirror_timeline"])
        self.assertTrue(unpacked_after["mirror_pref"])
        guest.set_timeline_mirror(False)
        self.assertFalse(cw.unpack_collab_state(guest.collab_block())["mirror_pref"])

    def test_mutual_follow_rejected_and_concurrent_cycle_broken(self):
        self.connect()
        host, guest = self.host, self.guest
        # Once guest follows host and presence arrives, host cannot follow guest back.
        guest.follow(host.peer_id)
        self.pump(lambda: bool((self.peer_row(self.host_blocks, guest.peer_id) or {}).get("following_me")))
        with self.assertRaisesRegex(ValueError, "already following you"):
            host.follow(guest.peer_id)
        self.assertEqual(host.follow_peer_id, 0)

        # If a concurrent follow cycle arrives (e.g. both followed before presence
        # crossed, or an older client followed back), _follow_tick breaks it so
        # the HUD never shows both "Following X" and "X is following you".
        guest.follow(0)
        self.pump(lambda: (self.peer_row(self.host_blocks, guest.peer_id) or {}).get("following_me") is False)
        host.follow(guest.peer_id)
        self.assertEqual(host.follow_peer_id, guest.peer_id)
        with host._lock:
            host.presence[guest.peer_id] = {**(host.presence.get(guest.peer_id) or {}),
                                            "follow_peer_id": host.peer_id}
        host._follow_tick(time.monotonic())
        self.assertEqual(host.follow_peer_id, 0)
        self.assertIn("following you", host.notice)
        unpacked = cw.unpack_collab_state(host.collab_block())
        self.assertEqual(unpacked["follow_peer_id"], 0)


class TimelineKeyTests(unittest.TestCase):
    def test_timeline_keys_map_both_ways(self):
        project = stage_project()
        flat = timeline_flat(project)
        owned = timeline_to_owner(flat, 7)
        self.assertTrue(owned and all(k.startswith("tl:7:") and cp.is_valid_key(k) for k in owned))
        self.assertIn("tl:7:meta", owned)
        self.assertIn("tl:7:cam:0", owned)
        self.assertEqual(owned_timeline(owned, 7), flat)
        self.assertEqual(owned_timeline(owned, 8), {})
        fields = timeline_fields_from_items(Project(), owned_timeline(owned, 7))
        self.assertEqual(fields["keyframes"], project.keyframes)
        self.assertEqual(fields["anim_timeline"], anim_timeline.validate(project.anim_timeline))
        self.assertEqual(cp.split_timeline_key("tl:7:strip:3@1.0000"), (7, "anim_strip:3@1.0000"))
        self.assertEqual(cp.timeline_key(7, "anim_cut:1.0000"), "tl:7:cut:1.0000")
        for bad in ("tl:0:meta", "tl:7:meta:x", "tl:7:bogus:1", "tl:7:strip:", "tl:x:meta", "tl:7"):
            self.assertFalse(cp.is_valid_key(bad), bad)
        self.assertTrue(cp.is_valid_key("stage:timeline_push"))
        self.assertTrue(cp.may_write_key("stage:timeline_push", 1, "host"))
        self.assertFalse(cp.may_write_key("stage:timeline_push", 2, "editor"))
        self.assertFalse(cp.may_write_key("tl:0:meta", 1, "host"))
        self.assertTrue(cp.may_write_key("tl:7:meta", 7, "editor"))
        self.assertFalse(cp.may_write_key("tl:7:meta", 8, "editor"))
        self.assertTrue(cp.may_write_key("tl:7:meta", 8, "host"))
        self.assertTrue(cp.may_write_key("scene:1", 8, "editor"))
        self.assertEqual(set(shared_flat(project_to_flat(project))),
                         {k for k in project_to_flat(project) if not k.startswith(("anim_", "cam:"))})

    def test_reconnect_moves_this_users_timeline_to_the_new_id(self):
        from dolly.collab_ws import _rekey_timeline
        self.assertEqual(_rekey_timeline("tl:3:cam:0", 3, 9), "tl:9:cam:0")
        self.assertEqual(_rekey_timeline("tl:4:cam:0", 3, 9), "tl:4:cam:0")
        self.assertEqual(_rekey_timeline("scene:3", 3, 9), "scene:3")
        session = CollabSession()
        project = stage_project()
        session.state, session._client, session.role = cw.STATE_CONNECTED, object(), cp.ROLE_EDITOR
        try:
            session.peer_id = 3
            session._last_flat = session._local_flat(project)
            session._last_flat["tl:5:meta"] = {"duration_s": 1.0, "loop": False}
            session.peer_id = 9
            flat = session._local_flat(project)
            self.assertEqual(owned_timeline(flat, 9), owned_timeline(session._last_flat, 3))
            # Another peer's lane and this user's old lane are never deleted (the room refuses that).
            self.assertIn("tl:5:meta", flat)
            self.assertIn("tl:3:meta", flat)
        finally:
            session._client, session.state = None, cw.STATE_DISCONNECTED


class SteamPersonaTests(unittest.TestCase):
    VDF = '''"users"
{
	"76561197960265729"
	{
		"AccountName"		"older_acct"
		"PersonaName"		"Older"
		"MostRecent"		"0"
		"Timestamp"		"1700000000"
	}
	"76561198000000000"
	{
		"AccountName"		"kara_main"
		"PersonaName"		"Kara \\"Cam\\" Main"
		"mostrecent"		"1"
		"Timestamp"		"1600000000"
	}
	"76561198000000001"
	{
		"AccountName"		"alt"
		"PersonaName"		"An Alt With A Very Long Persona Name Indeed"
		"MostRecent"		"0"
		"Timestamp"		"1800000000"
	}
}
'''

    def test_vdf_parsing_and_account_choice(self):
        users = settings.parse_steam_login_users(self.VDF)
        self.assertEqual([u["accountname"] for u in users], ["older_acct", "kara_main", "alt"])
        self.assertEqual(users[1]["personaname"], 'Kara "Cam" Main')
        brace_vdf = '"users"\n{\n\t"76561198000000002"\n\t{\n\t\t"AccountName"\t\t"braces"\n\t\t"PersonaName"\t\t"A}B{C"\n\t\t"MostRecent"\t\t"1"\n\t}\n}\n'
        self.assertEqual(settings.parse_steam_login_users(brace_vdf)[0]["personaname"], "A}B{C")
        active = 76561198000000001 - settings.STEAM_ID64_BASE
        long_name = settings.pick_steam_persona_name(users, active_uid3=active)
        self.assertEqual(long_name, "An Alt With A Very Long Persona Name Indeed"[:32].strip())
        self.assertLessEqual(len(long_name), settings.COLLAB_NAME_MAX)
        self.assertEqual(settings.pick_steam_persona_name(users, auto_login="OLDER_ACCT"), "Older")
        self.assertEqual(settings.pick_steam_persona_name(users), 'Kara "Cam" Main')       # MostRecent
        no_recent = [{**u, "mostrecent": "0"} for u in users]
        self.assertEqual(settings.pick_steam_persona_name(no_recent), long_name)          # newest Timestamp
        self.assertEqual(settings.pick_steam_persona_name([]), "")

    def test_detection_reads_every_steam_root_and_falls_back(self):
        with tempfile.TemporaryDirectory() as folder:
            empty, steam = Path(folder) / "empty", Path(folder) / "steam"
            (steam / "config").mkdir(parents=True)
            (steam / "config" / "loginusers.vdf").write_text(self.VDF, encoding="utf-8")
            self.assertEqual(settings.detect_steam_persona_name([empty, steam], active_uid3=1, auto_login=""),
                             "Older")
            self.assertEqual(settings.detect_steam_persona_name([empty], active_uid3=0, auto_login=""), "")
        with mock.patch.object(settings, "detect_steam_persona_name", return_value="Kara"):
            self.assertEqual(settings.default_collab_display_name(), "Kara")
        with mock.patch.object(settings, "detect_steam_persona_name", return_value=""), \
                mock.patch("getpass.getuser", return_value="andrew"):
            self.assertEqual(settings.default_collab_display_name(), "andrew")
        with mock.patch.object(settings, "detect_steam_persona_name", return_value=""), \
                mock.patch("getpass.getuser", side_effect=OSError("no user")):
            self.assertEqual(settings.default_collab_display_name(), "Player")

    def test_prefs_keep_custom_names_and_follow_steam_otherwise(self):
        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(settings, "detect_steam_persona_name", return_value="Kara"), \
                mock.patch("getpass.getuser", return_value="andrew"):
            path = Path(folder) / "library.json"
            # An older build saved the OS user name: the Steam name takes over.
            settings._save_library_state({"collab_display_name": "andrew"}, path)
            self.assertEqual(settings.load_collab_prefs(path).collab_display_name, "Kara")
            # A custom name is saved and kept.
            settings.save_collab_prefs(settings.CollabPrefs(collab_display_name="Director",
                                                            collab_relay_url="wss://relay.example"), path)
            self.assertEqual(settings.load_collab_prefs(path).collab_display_name, "Director")
            # Back to the Steam name: nothing is saved, so a later Steam rename carries over.
            settings.save_collab_prefs(settings.CollabPrefs(collab_display_name="Kara",
                                                            collab_relay_url="wss://relay.example"), path)
            self.assertNotIn("collab_display_name", settings._read_library_state(path))
            self.assertEqual(settings._read_library_state(path)["collab_relay_url"], "wss://relay.example")
            self.assertEqual(settings.load_collab_prefs(path).collab_display_name, "Kara")


if __name__ == "__main__":
    unittest.main()
