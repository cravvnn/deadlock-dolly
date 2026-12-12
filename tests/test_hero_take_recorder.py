"""Unit and integration tests for Live Hero Take Recorder (L2-13)."""
from __future__ import annotations

from dataclasses import dataclass, field, replace
import math
import time
import unittest

from dolly import anim_timeline, editor_dispatch, hero_take_recorder as htr, rig_pose
from dolly.stage_mode import StageModeMixin


class _StatusVar:
    def __init__(self):
        self.value = ""

    def set(self, text: str) -> None:
        self.value = str(text)

    def get(self) -> str:
        return self.value


@dataclass
class _FakeObject:
    uid: int
    name: str = "Abrams"
    model: str = "models/heroes_staging/abrams/abrams.vmdl_c"
    is_character: bool = True
    position: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    angles: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    scale: float = 1.0
    visible: bool = True


@dataclass
class _FakeProject:
    objects: list[_FakeObject] = field(default_factory=list)
    anim_timeline: dict = field(default_factory=dict)


class _FakeStageController(StageModeMixin):
    def __init__(self, stage_map: str | None = "dl_midtown"):
        self._stage_map = stage_map
        self._console = None
        self.messages: list[str] = []

    def _alive(self) -> bool:
        return True

    def _message(self, text: str, **_kwargs) -> None:
        self.messages.append(text)

    def status(self) -> dict:
        return {"stage": self._stage_map, "recording_hero_take": self.hero_take_recording_active()}


class _FakeApp:
    def __init__(self, controller: _FakeStageController, objects: list[_FakeObject]):
        self.controller = controller
        self.project = _FakeProject(objects=objects)
        self._scene_selected = 0
        self._anim_playhead = 0.0
        self.status_text = _StatusVar()
        self.dirty_calls = 0

    def _mark_dirty(self) -> None:
        self.dirty_calls += 1


class TestYawUnwrapping(unittest.TestCase):
    def test_unwrap_positive_crossing(self):
        raw = [170.0, 175.0, -179.0, -172.0, -165.0]
        unwrapped = htr.unwrap_yaw_degrees(raw)
        self.assertAlmostEqual(unwrapped[0], 170.0, places=5)
        self.assertAlmostEqual(unwrapped[2], 181.0, places=5)
        self.assertAlmostEqual(unwrapped[4], 195.0, places=5)
        # Strictly increasing across the +/-180 seam.
        for a, b in zip(unwrapped, unwrapped[1:]):
            self.assertGreater(b, a)

    def test_unwrap_negative_crossing(self):
        raw = [-170.0, -176.0, 178.0, 170.0]
        unwrapped = htr.unwrap_yaw_degrees(raw)
        self.assertAlmostEqual(unwrapped[0], -170.0, places=5)
        self.assertAlmostEqual(unwrapped[2], -182.0, places=5)
        self.assertAlmostEqual(unwrapped[3], -190.0, places=5)

    def test_unwrap_multi_revolution(self):
        raw = [htr.normalize_angle_deg(i * 30.0) for i in range(19)]  # 0 .. 540 deg
        unwrapped = htr.unwrap_yaw_degrees(raw)
        self.assertAlmostEqual(unwrapped[0], 0.0, places=5)
        self.assertAlmostEqual(unwrapped[-1], 540.0, places=5)


class TestRdpDecimation(unittest.TestCase):
    def test_straight_line_collapses_to_endpoints(self):
        samples = [
            htr.HeroTakeSample(t=i * 0.05, x=i * 10.0, y=50.0, z=0.0, yaw=45.0, speed=200.0)
            for i in range(61)
        ]
        decimated = htr.decimate_hero_path(samples, pos_epsilon=2.0, yaw_epsilon_deg=2.0)
        self.assertEqual(len(decimated), 2)
        self.assertAlmostEqual(decimated[0].t, 0.0)
        self.assertAlmostEqual(decimated[-1].t, 3.0)
        self.assertAlmostEqual(decimated[-1].x, 600.0)

    def test_sharp_turn_preserves_corner_and_endpoints(self):
        # Walk +X for 1.5 s (0..300), then turn 90 deg and walk +Y for 1.5 s (0..300).
        samples = []
        for i in range(31):
            t = i * 0.05
            samples.append(htr.HeroTakeSample(t=t, x=t * 200.0, y=0.0, z=0.0, yaw=0.0, speed=200.0))
        for i in range(1, 31):
            t = 1.5 + i * 0.05
            samples.append(htr.HeroTakeSample(t=t, x=300.0, y=(t - 1.5) * 200.0, z=0.0, yaw=90.0, speed=200.0))

        decimated = htr.decimate_hero_path(samples, pos_epsilon=5.0, yaw_epsilon_deg=4.0)
        self.assertGreaterEqual(len(decimated), 3)
        self.assertLessEqual(len(decimated), 6)
        self.assertAlmostEqual(decimated[0].t, 0.0)
        self.assertAlmostEqual(decimated[-1].t, 3.0)
        # Corner near (300, 0) at t=1.5 must be preserved.
        corner = min(decimated, key=lambda s: abs(s.t - 1.5))
        self.assertAlmostEqual(corner.x, 300.0, delta=10.0)
        self.assertAlmostEqual(corner.y, 0.0, delta=10.0)

    def test_sudden_stop_preserves_stop_instant(self):
        samples = []
        for i in range(21):
            t = i * 0.05
            samples.append(htr.HeroTakeSample(t=t, x=t * 250.0, y=0.0, z=0.0, yaw=0.0, speed=250.0))
        for i in range(1, 21):
            t = 1.0 + i * 0.05
            samples.append(htr.HeroTakeSample(t=t, x=250.0, y=0.0, z=0.0, yaw=0.0, speed=0.0))

        decimated = htr.decimate_hero_path(samples, pos_epsilon=4.0, yaw_epsilon_deg=3.0)
        self.assertEqual(len(decimated), 3)
        self.assertAlmostEqual(decimated[1].t, 1.0, places=3)
        self.assertAlmostEqual(decimated[1].x, 250.0, places=3)

    def test_yaw_seam_crossing_does_not_spam_keys(self):
        # Linear turn from 160 deg -> -160 deg (+40 deg total across +/-180 seam).
        samples = [
            htr.HeroTakeSample(
                t=i * 0.05,
                x=0.0,
                y=0.0,
                z=0.0,
                yaw=htr.normalize_angle_deg(160.0 + i * 1.0),
            )
            for i in range(41)
        ]
        decimated = htr.decimate_hero_path(samples, pos_epsilon=4.0, yaw_epsilon_deg=3.0)
        self.assertEqual(len(decimated), 2)
        self.assertAlmostEqual(decimated[0].yaw, 160.0, places=3)
        self.assertAlmostEqual(decimated[-1].yaw, -160.0, places=3)

    def test_full_360_spin_splits_for_lerp_angle(self):
        # Constant-rate 360-deg spin over 2 s: must split into segments <= 120 deg
        # so anim_timeline.lerp_angle never collapses 0 -> 360 to delta 0.
        samples = [
            htr.HeroTakeSample(
                t=i * 0.05,
                x=0.0,
                y=0.0,
                z=0.0,
                yaw=htr.normalize_angle_deg(i * 9.0),
            )
            for i in range(41)
        ]
        decimated = htr.decimate_hero_path(samples, max_yaw_step_deg=120.0)
        self.assertGreaterEqual(len(decimated), 4)
        for a, b in zip(decimated, decimated[1:]):
            self.assertLessEqual(abs(htr.shortest_angle_delta(a.yaw, b.yaw)), 125.0)


class TestLocomotionClassifierAndDebounce(unittest.TestCase):
    def test_single_sample_states(self):
        self.assertEqual(htr.classify_sample_locomotion(htr.HeroTakeSample(0, 0, 0, 0, 0, speed=0.0)), "idle")
        self.assertEqual(htr.classify_sample_locomotion(htr.HeroTakeSample(0, 0, 0, 0, 0, speed=110.0)), "walk")
        self.assertEqual(htr.classify_sample_locomotion(htr.HeroTakeSample(0, 0, 0, 0, 0, speed=260.0)), "run")
        self.assertEqual(htr.classify_sample_locomotion(htr.HeroTakeSample(0, 0, 0, 0, 0, speed=450.0)), "sprint")
        self.assertEqual(htr.classify_sample_locomotion(htr.HeroTakeSample(0, 0, 0, 0, 0, speed=260.0, grounded=False)), "air")
        self.assertEqual(htr.classify_sample_locomotion(htr.HeroTakeSample(0, 0, 0, 0, 0, speed=80.0, crouch=True)), "crouch")

    def test_debouncer_eliminates_one_frame_flickers(self):
        # 60 Hz stream: 1.0 s run with a 1-frame idle glitch at 0.50 s and a 2-frame air glitch at 0.75 s.
        samples = []
        for i in range(61):
            t = i / 60.0
            speed = 280.0
            grounded = True
            if i == 30:
                speed = 0.0  # 1-frame idle flicker
            if i in (45, 46):
                grounded = False  # 2-frame air flicker
            samples.append(htr.HeroTakeSample(t=t, x=t * 280.0, y=0.0, z=0.0, yaw=0.0,
                                              speed=speed, grounded=grounded, hero_id="hero_atlas"))
        segments = htr.classify_locomotion_segments(samples, min_segment_s=0.18)
        self.assertEqual(len(segments), 1)
        self.assertEqual(segments[0].state, "run")
        self.assertAlmostEqual(segments[0].start_s, 0.0, places=3)
        self.assertAlmostEqual(segments[0].end_s, 1.0, places=3)

    def test_multi_phase_locomotion_and_vpk_clip_lookup(self):
        # 0.0..0.6 idle, 0.6..1.6 run, 1.6..2.1 air, 2.1..2.8 crouch
        samples = []
        for i in range(57):
            t = i * 0.05
            if t < 0.6:
                s = htr.HeroTakeSample(t, 0, 0, 0, 0, speed=0.0, hero_id="hero_atlas")
            elif t < 1.6:
                s = htr.HeroTakeSample(t, (t - 0.6) * 280.0, 0, 0, 0, speed=280.0, hero_id="hero_atlas")
            elif t < 2.1:
                s = htr.HeroTakeSample(t, 280.0, 0, 40.0, 0, speed=200.0, grounded=False, hero_id="hero_atlas")
            else:
                s = htr.HeroTakeSample(t, 280.0, 0, 0, 0, speed=60.0, crouch=True, hero_id="hero_atlas")
            samples.append(s)

        vpk_clips = [
            "models/heroes_staging/abrams/clips/stand_idle.vnmclip_c",
            "models/heroes_staging/abrams/clips/run_f.vnmclip_c",
            "models/heroes_staging/abrams/clips/jump_loop.vnmclip_c",
            "models/heroes_staging/abrams/clips/crouch_idle.vnmclip_c",
            "models/heroes_staging/haze/clips/run_f.vnmclip_c",
        ]
        segments = htr.classify_locomotion_segments(samples, available_clips=vpk_clips, min_segment_s=0.18)
        self.assertEqual([seg.state for seg in segments], ["idle", "run", "air", "crouch"])
        self.assertEqual(segments[0].clip_path, "models/heroes_staging/abrams/clips/stand_idle.vnmclip_c")
        self.assertEqual(segments[1].clip_path, "models/heroes_staging/abrams/clips/run_f.vnmclip_c")
        self.assertEqual(segments[2].clip_path, "models/heroes_staging/abrams/clips/jump_loop.vnmclip_c")
        self.assertFalse(segments[2].loop)
        self.assertEqual(segments[3].clip_path, "models/heroes_staging/abrams/clips/crouch_idle.vnmclip_c")
        self.assertTrue(segments[1].loop)

    def test_clip_hint_override_and_placeholder_fallback(self):
        custom = "models/heroes_staging/haze/clips/custom_dash.vnmclip_c"
        samples = [
            htr.HeroTakeSample(t=i * 0.1, x=i * 25.0, y=0, z=0, yaw=0, speed=250.0,
                               hero_id="haze", clip_hint=custom)
            for i in range(11)
        ]
        segs = htr.classify_locomotion_segments(samples)
        self.assertEqual(len(segs), 1)
        self.assertEqual(segs[0].clip_path, custom)
        self.assertEqual(segs[0].clip_id, rig_pose.clip_id(custom))

        # Placeholder fallback without VPK still validates under rig_pose.clip_path.
        fallback = htr.resolve_locomotion_clip("hero_atlas", "sprint")
        self.assertEqual(fallback, rig_pose.clip_path(fallback))
        self.assertIn("/abrams/", fallback)


class TestBakeHeroTakeToTimeline(unittest.TestCase):
    def test_bake_evaluates_accurately_and_packs_wire(self):
        # Smooth curved path with +/-180 yaw wrap and idle -> run transition.
        samples = []
        for i in range(61):
            t = i * 0.05  # 0..3.0 s
            if t < 1.0:
                x, y, z = 0.0, 0.0, 0.0
                yaw = htr.normalize_angle_deg(170.0 + t * 20.0)  # 170 -> -170
                speed = 0.0
            else:
                dt = t - 1.0
                x = dt * 250.0
                y = 40.0 * math.sin(dt * math.pi)
                z = 0.0
                yaw = htr.normalize_angle_deg(-170.0 + dt * 30.0)  # -170 -> -110
                speed = 250.0
            samples.append(htr.HeroTakeSample(t=t, x=x, y=y, z=z, yaw=yaw, speed=speed, hero_id="hero_atlas"))

        updated, summary = htr.bake_hero_take_to_timeline(
            {},
            actor_uid=7,
            samples=samples,
            start_time_s=1.0,
            pos_epsilon=5.0,
            yaw_epsilon_deg=3.0,
        )
        self.assertEqual(summary.actor_uid, 7)
        self.assertEqual(summary.sample_count, 61)
        self.assertGreaterEqual(summary.move_keys_written, 3)
        self.assertLess(summary.move_keys_written, 30)
        self.assertEqual(summary.clip_strips_written, 2)
        self.assertAlmostEqual(summary.t_start_s, 1.0)
        self.assertAlmostEqual(summary.t_end_s, 4.0)

        # Timeline validates and survives DLYANM01 binary pack/unpack round-trip.
        validated = anim_timeline.validate(updated)
        packed = anim_timeline.pack(2, validated)
        unpacked = anim_timeline.unpack(packed)
        self.assertIsNotNone(unpacked)
        self.assertEqual(len(unpacked["timeline"]["moves"]), summary.move_keys_written)
        self.assertEqual(len(unpacked["timeline"]["clips"]), summary.clip_strips_written)

        # Evaluate Move track at every original sample timestamp and verify error bounds.
        for s in samples:
            ev = anim_timeline.evaluate_move(validated, 7, 1.0 + s.t)
            self.assertIsNotNone(ev)
            pos_err = math.sqrt(
                (ev["position"][0] - s.x) ** 2
                + (ev["position"][1] - s.y) ** 2
                + (ev["position"][2] - s.z) ** 2
            )
            yaw_err = abs(htr.shortest_angle_delta(ev["angles"][1], s.yaw))
            self.assertLessEqual(pos_err, 6.0)
            self.assertLessEqual(yaw_err, 4.0)

        # Verify Clip strips are active and in_place=True.
        layers_idle = anim_timeline.clip_layers(validated, 7, 1.5)
        self.assertEqual(len(layers_idle), 1)
        self.assertTrue(layers_idle[0][0]["in_place"])
        self.assertIn("loco_idle", layers_idle[0][0]["path"])

        layers_run = anim_timeline.clip_layers(validated, 7, 3.0)
        self.assertEqual(len(layers_run), 1)
        self.assertIn("loco_run", layers_run[0][0]["path"])

    def test_non_destructive_range_replacement_and_duration_growth(self):
        # Seed timeline with:
        # - actor 7 Move keys at t=0.0, t=2.0 (inside take), t=8.0
        # - actor 7 Pose key at t=2.0 (must survive!)
        # - actor 7 Clip strip spanning 0.0..3.0 (should trim left remnant 0.0..1.0)
        # - actor 99 Move key at t=2.0 (other actor must survive!)
        tl = {}
        tl, _ = anim_timeline.capture_move(tl, 7, 0.0, {"position": [1, 2, 3], "angles": [0, 0, 0], "scale": 1.0})
        tl, _ = anim_timeline.capture_move(tl, 7, 2.0, {"position": [99, 99, 99], "angles": [0, 0, 0], "scale": 1.0})
        tl, _ = anim_timeline.capture_move(tl, 7, 8.0, {"position": [500, 0, 0], "angles": [0, 0, 0], "scale": 1.0})
        tl, _ = anim_timeline.capture_move(tl, 99, 2.0, {"position": [10, 20, 30], "angles": [0, 45, 0], "scale": 1.0})
        tl, _ = anim_timeline.capture_pose(tl, 7, 2.0, {"controls": {"head_yaw": 15.0}})
        idle_path = htr.placeholder_clip_path("abrams", "idle")
        tl, _ = anim_timeline.add_strip(tl, 7, rig_pose.clip_id(idle_path), 0.0, 3.0, path=idle_path)
        tl = anim_timeline.set_duration(tl, 10.0)

        # Record a take from t=1.0 to t=12.0 (grows duration from 10 -> 12).
        samples = [
            htr.HeroTakeSample(t=i * 0.5, x=i * 20.0, y=0.0, z=0.0, yaw=0.0, speed=200.0, hero_id="abrams")
            for i in range(23)  # 0..11.0 s -> placed at 1.0..12.0 s
        ]
        updated, summary = htr.bake_hero_take_to_timeline(tl, 7, samples, start_time_s=1.0)
        self.assertAlmostEqual(anim_timeline.settings(updated)[0], 12.0)
        self.assertGreaterEqual(summary.move_keys_written, 2)

        # Actor 99 key at t=2.0 untouched.
        other_ev = anim_timeline.evaluate_move(updated, 99, 2.0)
        self.assertAlmostEqual(other_ev["position"][0], 10.0)

        # Actor 7 Pose key at t=2.0 untouched.
        self.assertEqual(len(updated.get("poses", [])), 1)
        self.assertEqual(updated["poses"][0]["uid"], 7)

        # Actor 7 Move key at t=0.0 untouched; stale t=2.0 (x=99) replaced.
        start_ev = anim_timeline.evaluate_move(updated, 7, 0.0)
        self.assertAlmostEqual(start_ev["position"][0], 1.0)
        mid_ev = anim_timeline.evaluate_move(updated, 7, 2.0)
        self.assertAlmostEqual(mid_ev["position"][0], 40.0, delta=5.0)

        # Left remnant of the original 0..3 strip survives as 0..1.
        actor7_strips = [c for c in updated["clips"] if c["uid"] == 7]
        self.assertGreaterEqual(len(actor7_strips), 2)
        self.assertAlmostEqual(actor7_strips[0]["start_s"], 0.0)
        self.assertAlmostEqual(actor7_strips[0]["duration_s"], 1.0)

    def test_empty_and_short_takes(self):
        tl, _ = anim_timeline.capture_move({}, 5, 0.0, {"position": [1, 2, 3], "angles": [0, 0, 0], "scale": 1.0})
        updated, summary = htr.bake_hero_take_to_timeline(tl, 5, [])
        self.assertEqual(updated, tl)
        self.assertEqual(summary.move_keys_written, 0)
        self.assertEqual(summary.clip_strips_written, 0)

        # Single sample -> 1 Move key, 0 Clip strips.
        updated1, summary1 = htr.bake_hero_take_to_timeline({}, 5, [htr.HeroTakeSample(0.0, 10, 20, 30, 90)])
        self.assertEqual(summary1.move_keys_written, 1)
        self.assertEqual(summary1.clip_strips_written, 0)
        self.assertEqual(len(updated1["moves"]), 1)

        # Very short 0.02 s take (< STRIP_MIN) -> Move keys ok, 0 invalid strips.
        short = [
            htr.HeroTakeSample(0.0, 0, 0, 0, 0, speed=200.0),
            htr.HeroTakeSample(0.02, 4, 0, 0, 0, speed=200.0),
        ]
        updated_short, summary_short = htr.bake_hero_take_to_timeline({}, 5, short)
        self.assertGreaterEqual(summary_short.move_keys_written, 1)
        self.assertEqual(summary_short.clip_strips_written, 0)
        anim_timeline.validate(updated_short)


class TestRecorderSessionAndStageHooks(unittest.TestCase):
    def test_recorder_push_derives_speed_and_handles_cancel(self):
        now = [10.0]
        rec = htr.HeroTakeRecorder(clock=lambda: now[0])
        rec.start(actor_uid=4, hero_id="hero_atlas", start_time_s=2.0)
        self.assertTrue(rec.is_recording)
        self.assertTrue(rec.record_pose(0.0, 0.0, 0.0, 0.0))
        now[0] = 10.5
        self.assertTrue(rec.record_pose(150.0, 0.0, 0.0, 10.0))
        # Non-finite sample rejected cleanly.
        self.assertFalse(rec.record_pose(float("nan"), 0.0, 0.0, 0.0))
        samples = rec.stop()
        self.assertFalse(rec.is_recording)
        self.assertEqual(len(samples), 2)
        self.assertAlmostEqual(samples[1].speed, 300.0, places=3)

        # Cancel discards samples.
        rec.start(actor_uid=4, hero_id="hero_atlas")
        rec.record_pose(0.0, 0.0, 0.0, 0.0)
        rec.cancel()
        self.assertFalse(rec.is_recording)
        self.assertEqual(rec.sample_count, 0)

    def test_stage_and_editor_dispatch_hooks(self):
        # Replay controller refuses live hero take recording.
        replay_ctrl = _FakeStageController(stage_map=None)
        with self.assertRaises(RuntimeError):
            replay_ctrl.start_hero_take_recording(actor_uid=7)

        # Stage controller captures from sampler and editor_dispatch bakes cleanly.
        stage_ctrl = _FakeStageController(stage_map="dl_midtown")
        actor = _FakeObject(uid=7, name="Abrams", model="models/heroes_staging/abrams/abrams.vmdl_c")
        app = _FakeApp(stage_ctrl, [actor])
        app._anim_playhead = 0.5

        idx = [0]
        def _sampler():
            i = idx[0]
            idx[0] += 1
            return htr.HeroTakeSample(
                t=i * 0.05,
                x=i * 15.0,
                y=0.0,
                z=0.0,
                yaw=0.0,
                speed=300.0,
                hero_id="abrams",
            )

        published = []
        uid = editor_dispatch.start_hero_take(app, publish=lambda: published.append("start"),
                                              sample_hz=60.0, sampler=_sampler)
        self.assertEqual(uid, 7)
        self.assertTrue(stage_ctrl.hero_take_recording_active())

        deadline = time.monotonic() + 1.0
        while stage_ctrl.stage_hero_take_recorder().sample_count < 6 and time.monotonic() < deadline:
            time.sleep(0.01)

        summary = editor_dispatch.stop_and_bake_hero_take(app, publish=lambda: published.append("bake"))
        self.assertFalse(stage_ctrl.hero_take_recording_active())
        self.assertIsNotNone(summary)
        self.assertGreaterEqual(summary.move_keys_written, 2)
        self.assertGreaterEqual(summary.clip_strips_written, 1)
        self.assertEqual(app.dirty_calls, 1)
        self.assertTrue(anim_timeline.has_track(app.project.anim_timeline, "moves", 7))
        self.assertTrue(anim_timeline.has_track(app.project.anim_timeline, "clips", 7))

        # Cancelled take does not mutate project or increment dirty_calls.
        before_tl = dict(app.project.anim_timeline)
        editor_dispatch.start_hero_take(app, sample_hz=60.0, sampler=_sampler)
        time.sleep(0.03)
        cancelled = editor_dispatch.stop_and_bake_hero_take(app, cancel=True)
        self.assertIsNone(cancelled)
        self.assertEqual(app.project.anim_timeline, before_tl)
        self.assertEqual(app.dirty_calls, 1)


if __name__ == "__main__":
    unittest.main()
