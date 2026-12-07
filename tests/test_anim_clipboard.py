"""The Anim dock's After Effects keys on the desktop side: Ctrl+C / Ctrl+V /
Ctrl+D through scene_anim_clipboard (stage, copy, paste at the playhead,
duplicate, one Undo step each), and an empty timeline's session length and
loop (it still scrubs, plays and loops)."""
from __future__ import annotations

from pathlib import Path
import sys
import unittest

_TESTS_DIR = str(Path(__file__).resolve().parent)
if _TESTS_DIR not in sys.path:
    sys.path.insert(0, _TESTS_DIR)

from dolly import anim_timeline as anim, editor_wire
import test_anim_timeline as anim_cases

(BEGIN, STAGE, COPY, PASTE, DUPLICATE,
 BATCH_EASING, REVERSE, SPACE_EVEN, SCALE, PASTE_TO_TARGET) = range(10)


class ClipboardTests(unittest.TestCase):
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    place_character = anim_cases.DispatchTests.place_character
    event = staticmethod(anim_cases.DispatchTests.event)

    def stage(self, app, kind, mask, base=0):
        self.dispatch(app, "scene_anim_clipboard", STAGE, [kind, base, mask, 0, 0, 0, 0])

    def clips(self, app):
        return sorted((c["start_s"], c["duration_s"], c["clip_id"]) for c in app.project.anim_timeline["clips"])

    def setUp(self):
        self.app = self.make_app()
        self.hero = self.place_character(self.app)
        self.dispatch(self.app, "scene_anim_clip", self.hero, [0, 0x1001, 0.0, 1.0, 1.0, 3, 0])
        self.dispatch(self.app, "scene_anim_clip", self.hero, [0, 0x1002, 1.0, 0.5, 1.0, 2, 0])
        self.dispatch(self.app, "scene_anim_pose_key", self.hero, [0, 0.0, 0, 0, 0, 0, 0])

    def test_action_ids(self):
        self.assertEqual(editor_wire.ANIM_CLIPBOARD_ACTIONS, ("scene_anim_clipboard",))
        self.assertEqual(editor_wire.CAMERA_EASE_ACTIONS, ("set_camera_ease",))

    def test_copy_then_paste_at_the_playhead_is_one_undo_step(self):
        app = self.app
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 1, 0b11)
        self.dispatch(app, "scene_anim_clipboard", COPY, [0] * 7)
        self.assertEqual(len(app._anim_clipboard), 2)
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_clipboard", PASTE, [5.0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual(self.clips(app), [(0.0, 1.0, 0x1001), (1.0, 0.5, 0x1002),
                                           (5.0, 1.0, 0x1001), (6.0, 0.5, 0x1002)])
        # Pasting again keeps the clipboard; near the end it is clamped inside.
        self.dispatch(app, "scene_anim_clipboard", PASTE, [9.9, 0, 0, 0, 0, 0, 0])
        ends = [start + length for start, length, _clip in self.clips(app)]
        self.assertLessEqual(max(ends), anim.settings(app.project.anim_timeline)[0] + 1e-9)
        # One Undo removes the last paste only.
        state = app.shot_history.move()
        self.assertEqual(len(state.project.anim_timeline["clips"]), 4)

    def test_duplicate_places_strips_after_the_selection_and_nudges_keys(self):
        app = self.app
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 1, 0b10)
        self.dispatch(app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        self.assertIn((1.5, 0.5, 0x1002), self.clips(app))
        # A key at the playhead: the copy lands a quarter second later.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b1)
        self.dispatch(app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        times = sorted(p["time_s"] for p in app.project.anim_timeline["poses"])
        self.assertEqual(times, [0.0, anim.DUPLICATE_NUDGE])
        # Staging is consumed: a bare duplicate is refused.
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])

    def test_invalid_requests_are_refused(self):
        app = self.app
        for op, pose in ((10, [0] * 7), (-1, [0] * 7), (STAGE, [4, 0, 1, 0, 0, 0, 0]),
                         (STAGE, [1, 7, 1, 0, 0, 0, 0]),
                         (STAGE, [1, 0, 1 << 48, 0, 0, 0, 0]), (PASTE, [-1, 0, 0, 0, 0, 0, 0]),
                         (COPY, [1, 0, 0, 0, 0, 0, 0]), (STAGE, [1, 0, 1 << 20, 0, 0, 0, 0]),
                         (PASTE_TO_TARGET, [0.0, 0, 0, 0, 0, 0, 0])):
            with self.subTest(op=op, pose=pose), self.assertRaises(ValueError):
                self.dispatch(app, "scene_anim_clipboard", op, pose)
        # Copy with nothing staged, paste with an empty clipboard.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", COPY, [0] * 7)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", PASTE, [1.0, 0, 0, 0, 0, 0, 0])
        # Negative tests for new batch ops: invalid easing, scale 1.0 / out of range,
        # <2 keys for reverse, <3 keys for space evenly, and retargeting pose onto a prop.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b1)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", BATCH_EASING, [3, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b1)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", REVERSE, [0] * 7)
        self.dispatch(app, "scene_anim_pose_key", self.hero, [0, 1.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b11)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", SPACE_EVEN, [0] * 7)
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b11)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", SCALE, [1.0, 0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b11)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", SCALE, [5.0, 0, 0, 0, 0, 0, 0])
        # Copy hero pose keys and refuse pasting onto an unknown uid.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b11)
        self.dispatch(app, "scene_anim_clipboard", COPY, [0] * 7)
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", PASTE_TO_TARGET, [1.0, 99999, 0, 0, 0, 0, 0])

    def test_paste_drops_orphaned_targets_and_skips_noop_undo(self):
        app = self.app
        # Copy clip + pose key of hero, then paste pose key right onto itself -> no-op.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b1)
        self.dispatch(app, "scene_anim_clipboard", COPY, [0] * 7)
        before_rev = app.shot_history.revision
        self.dispatch(app, "scene_anim_clipboard", PASTE, [0.0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(app.shot_history.revision, before_rev)
        # Delete the hero: pasting its copied pose key is refused cleanly.
        app.project.objects.clear()
        with self.assertRaises(ValueError):
            self.dispatch(app, "scene_anim_clipboard", PASTE, [2.0, 0, 0, 0, 0, 0, 0])

    def set_cues(self, cues):
        from dataclasses import replace
        self.app.project = replace(self.app.project,
                                   anim_timeline=anim.set_fx(self.app.project.anim_timeline, cues))

    def test_duplicate_fx_stacks_on_a_new_track_at_the_same_time(self):
        from dolly import stage_fx
        app = self.app
        cues, _ = stage_fx.add_cue([], "particles/test.vpcf", start_s=9.0, duration_s=1.0)
        self.set_cues(cues)
        duration = app.project.anim_timeline["duration_s"]
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 5, 0b1)
        self.dispatch(app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        fx = app.project.anim_timeline["fx"]
        self.assertEqual([(c["start_s"], c.get("track", 0)) for c in fx], [(9.0, 0), (9.0, 1)])
        self.assertNotEqual(fx[0]["id"], fx[1]["id"])
        self.assertEqual(app.project.anim_timeline["duration_s"], duration)
        # Duplicating both stacks them above every track in use, order kept.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 5, 0b11)
        self.dispatch(app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        tracks = [c.get("track", 0) for c in app.project.anim_timeline["fx"]]
        self.assertEqual(tracks, [0, 1, 2, 3])
        self.assertTrue(all(c["start_s"] == 9.0 for c in app.project.anim_timeline["fx"]))

    def test_duplicate_fx_tracks_are_per_target(self):
        from dolly import stage_fx
        cues, _ = stage_fx.add_cue([], "particles/a.vpcf", start_s=1.0, duration_s=1.0)
        cues, _ = stage_fx.add_cue(cues, "particles/b.vpcf", start_s=2.0, duration_s=1.0,
                                   uid=self.hero_uid())
        cues = stage_fx.update_cue(cues, 1, track=4)
        stacked = stage_fx.stack_cues(cues, cues)
        self.assertEqual([(c["uid"] != 0, c.get("track", 0), c["start_s"]) for c in stacked],
                         [(False, 0, 1.0), (True, 4, 2.0), (False, 1, 1.0), (True, 5, 2.0)])
        # No free track left: Ctrl+D places the copy after the selection instead.
        full = stage_fx.update_cue(cues, 1, track=stage_fx.TRACK_MAX)
        self.assertIsNone(stage_fx.stack_cues(full, [full[1]]))
        self.set_cues(full)
        self.dispatch(self.app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(self.app, 5, 0b10)
        self.dispatch(self.app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        last = self.app.project.anim_timeline["fx"][-1]
        self.assertEqual((last["start_s"], last["track"]), (3.0, stage_fx.TRACK_MAX))

    def test_duplicate_fx_past_the_end_grows_the_timeline(self):
        from dolly import stage_fx
        app = self.app
        # No free track: the copy goes after the selection, past the 15 s default end.
        cues, _ = stage_fx.add_cue([], "particles/a.vpcf", start_s=14.0, duration_s=1.5)
        cues = stage_fx.update_cue(cues, 0, track=stage_fx.TRACK_MAX)
        self.set_cues(cues)
        duration = app.project.anim_timeline["duration_s"]
        self.assertLessEqual(duration, 16.0)
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 5, 0b1)
        self.dispatch(app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        fx = app.project.anim_timeline["fx"]
        self.assertEqual([c["start_s"] for c in fx], [14.0, 15.5])
        end = stage_fx.content_end(fx)
        self.assertEqual(end, 17.0)
        # The duration grew to the next whole second past the copy's end.
        self.assertEqual(app.project.anim_timeline["duration_s"], 17.0)
        self.assertGreater(app.project.anim_timeline["duration_s"], duration)

    def test_duplicate_fx_at_the_duration_limit_clamps_without_error(self):
        from dolly import stage_fx
        app = self.app
        cues, _ = stage_fx.add_cue([], "particles/a.vpcf", start_s=anim.DURATION_MAX - 2.0,
                                   duration_s=1.5)
        cues = stage_fx.update_cue(cues, 0, track=stage_fx.TRACK_MAX)
        self.set_cues(cues)
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 5, 0b1)
        self.dispatch(app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        timeline = app.project.anim_timeline
        self.assertEqual(len(timeline["fx"]), 2)
        # The copy is kept inside the longest timeline, which stops there.
        self.assertLessEqual(stage_fx.content_end(timeline["fx"]), anim.DURATION_MAX)
        self.assertEqual(timeline["duration_s"], anim.DURATION_MAX)

    def test_duplicate_fx_with_a_strip_stacks_the_fx_and_follows_the_strip(self):
        from dolly import stage_fx
        cues, _ = stage_fx.add_cue([], "particles/test.vpcf", start_s=0.5, duration_s=4.0)
        self.set_cues(cues)
        self.dispatch(self.app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(self.app, 1, 0b10)
        self.stage(self.app, 5, 0b1)
        self.dispatch(self.app, "scene_anim_clipboard", DUPLICATE, [0.0, 0, 0, 0, 0, 0, 0])
        self.assertIn((1.5, 0.5, 0x1002), self.clips(self.app))
        fx = self.app.project.anim_timeline["fx"]
        self.assertEqual([(c["start_s"], c.get("track", 0)) for c in fx], [(0.5, 0), (0.5, 1)])

    def test_duplicate_clip_overlaps_by_blend(self):
        # Duplicating a clip with pose[1] = 0.15 s chains it overlapping by
        # 0.15 s (capped at half the clip length) so an X crossfade forms.
        self.dispatch(self.app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(self.app, 1, 0b10)  # clip 1: start 1.0, duration 0.5 (end 1.5)
        self.dispatch(self.app, "scene_anim_clipboard", DUPLICATE, [0.0, 0.15, 0, 0, 0, 0, 0])
        self.assertIn((1.35, 0.5, 0x1002), self.clips(self.app))
        # A blend larger than half the clip length clamps to half so the copy
        # never lands on top of the original's start.
        self.dispatch(self.app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(self.app, 1, 0b10)
        self.dispatch(self.app, "scene_anim_clipboard", DUPLICATE, [0.0, 0.8, 0, 0, 0, 0, 0])
        self.assertIn((1.25, 0.5, 0x1002), self.clips(self.app))

    def hero_uid(self):
        return int(self.app.project.objects[self.hero].uid)

    def test_batch_easing_applies_to_all_staged_keys_in_one_undo_step(self):
        app = self.app
        self.dispatch(app, "scene_anim_pose_key", self.hero, [0, 1.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_move_key", self.hero, [0, 0.5, 0, 0, 0, 0, 0])
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b11)
        self.stage(app, 3, 0b1)
        self.dispatch(app, "scene_anim_clipboard", BATCH_EASING, [2, 0, 0, 0, 0, 0, 0])  # step
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual([k["easing"] for k in app.project.anim_timeline["poses"]], ["step", "step"])
        self.assertEqual([k["easing"] for k in app.project.anim_timeline["moves"]], ["step"])

    def test_reverse_space_evenly_and_scale_keys_atomically(self):
        app = self.app
        self.dispatch(app, "scene_anim_pose_key", self.hero, [0, 0.5, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_pose_key", self.hero, [0, 3.0, 0, 0, 0, 0, 0])
        # Pose keys are at 0.0, 0.5, 3.0. Reverse flips them to 0.0, 2.5, 3.0 in one undo step.
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b111)
        self.dispatch(app, "scene_anim_clipboard", REVERSE, [0] * 7)
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual([k["time_s"] for k in app.project.anim_timeline["poses"]], [3.0, 2.5, 0.0])
        # Space evenly moves the middle key to 1.5 s.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b111)
        self.dispatch(app, "scene_anim_clipboard", SPACE_EVEN, [0] * 7)
        self.assertEqual(sorted(k["time_s"] for k in app.project.anim_timeline["poses"]), [0.0, 1.5, 3.0])
        # Scale 2.0x stretches them to 0.0, 3.0, 6.0.
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b111)
        self.dispatch(app, "scene_anim_clipboard", SCALE, [2.0, 0, 0, 0, 0, 0, 0])
        self.assertEqual(sorted(k["time_s"] for k in app.project.anim_timeline["poses"]), [0.0, 3.0, 6.0])

    def test_paste_to_target_retargets_single_hero_keys_onto_another_hero(self):
        app = self.app
        hero2 = self.place_character(app)
        uid2 = int(app.project.objects[hero2].uid)
        self.dispatch(app, "scene_anim_pose_key", self.hero, [0, 1.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_clipboard", BEGIN, [0] * 7)
        self.stage(app, 2, 0b11)
        self.dispatch(app, "scene_anim_clipboard", COPY, [0] * 7)
        steps = len(app.history_keys)
        self.dispatch(app, "scene_anim_clipboard", PASTE_TO_TARGET, [2.0, uid2, 0, 0, 0, 0, 0])
        self.assertEqual(len(app.history_keys), steps + 1)
        hero2_poses = [k["time_s"] for k in app.project.anim_timeline["poses"] if k["uid"] == uid2]
        self.assertEqual(hero2_poses, [2.0, 3.0])


class EmptyTimelineTests(unittest.TestCase):
    make_app = anim_cases.DispatchTests.make_app
    dispatch = anim_cases.DispatchTests.dispatch
    place_character = anim_cases.DispatchTests.place_character
    event = staticmethod(anim_cases.DispatchTests.event)

    def test_an_empty_timeline_keeps_its_session_length_and_loop(self):
        from dolly import editor_dispatch
        app = self.make_app()
        self.assertFalse(app.project.anim_timeline)
        self.dispatch(app, "scene_anim_timeline", 0, [0, 20.0, 0, 0, 0, 0, 0])
        self.dispatch(app, "scene_anim_timeline", 0, [2, 0, 0, 0, 0, 0, 0])
        self.assertEqual(editor_dispatch.anim_idle(app), {"duration_s": 20.0, "loop": False})
        self.assertFalse(app.project.anim_timeline)  # never a shot edit
        # The playhead scrubs over the whole length.
        self.dispatch(app, "scene_anim_timeline", 0, [1, 17.5, 0, 0, 0, 0, 0])
        self.assertEqual(app._anim_playhead, 17.5)
        data = anim.pack(4, editor_dispatch.anim_idle(app), [], playhead=17.5)
        header = anim.HEADER.unpack_from(data)
        self.assertEqual((header[9], bool(header[3] & anim.FLAG_LOOP), header[10]), (20.0, False, 17.5))
        self.assertEqual(anim.unpack(data)["playhead"], 17.5)
        # Default (nothing set): the 10 s default, looping.
        self.assertEqual(anim.idle_settings({}), (anim.DURATION_DEFAULT, True))
        # Auto-Key on an empty timeline adopts the session duration & loop.
        hero = self.place_character(app)
        app._anim_autokey_enabled = True
        updated = editor_dispatch._autokeyed(app, app.project, hero, move=True)
        self.assertEqual(anim.settings(updated.anim_timeline), (20.0, False))


if __name__ == "__main__":
    unittest.main()
