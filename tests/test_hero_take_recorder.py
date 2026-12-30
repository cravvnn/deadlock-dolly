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

    def test_deadlock_compass_clips_no_cross_hero_fallback_and_model_path(self):
        clips = (
            "models/abilities/rabbit/clips/run.vnmclip_c",
            "models/heroes_wip/necro/shambler/clips/walk_n.vnmclip_c",
            "models/heroes_staging/archer/clips/ability_charged_shot_walk_n.vnmclip_c",
            "models/heroes_staging/archer/clips/out_of_combat_run_e.vnmclip_c",
            "models/heroes_staging/archer/clips/out_of_combat_run_n.vnmclip_c",
            "models/heroes_staging/archer/clips/out_of_combat_crouch_run_n.vnmclip_c",
            "models/heroes_staging/archer/clips/weapon_stand_idle.vnmclip_c",
            "models/heroes_staging/archer/clips/weapon_crouch_idle.vnmclip_c",
            "models/heroes_staging/archer/clips/jump_ground.vnmclip_c",
            "models/heroes_wip/familiar/clips/out_of_combat_stand_idle.vnmclip_c",
            "models/heroes_wip/familiar/clips/weapon_run_n.vnmclip_c",
            "models/heroes_wip/familiar/clips/weapon_crouch_idle.vnmclip_c",
            "models/heroes_wip/familiar/clips/in_air_loop_apex.vnmclip_c",
        )
        # Grey Talon (orion -> archer): picks forward _n run, never _e strafe, never shambler/rabbit.
        self.assertEqual(
            htr.resolve_locomotion_clip("orion", "run", available_clips=clips),
            "models/heroes_staging/archer/clips/out_of_combat_run_n.vnmclip_c",
        )
        self.assertEqual(
            htr.resolve_locomotion_clip("orion", "walk", available_clips=clips),
            "models/heroes_staging/archer/clips/out_of_combat_run_n.vnmclip_c",
        )
        self.assertEqual(
            htr.resolve_locomotion_clip("orion", "idle", available_clips=clips),
            "models/heroes_staging/archer/clips/weapon_stand_idle.vnmclip_c",
        )
        self.assertEqual(
            htr.resolve_locomotion_clip("orion", "crouch", available_clips=clips),
            "models/heroes_staging/archer/clips/weapon_crouch_idle.vnmclip_c",
        )
        # Rem via model_path resolves exact familiar folder, never rabbit.
        self.assertEqual(
            htr.resolve_locomotion_clip(
                "rem", "run", available_clips=clips,
                model_path="models/heroes_wip/familiar/familiar.vmdl_c",
            ),
            "models/heroes_wip/familiar/clips/weapon_run_n.vnmclip_c",
        )
        # Walk falling back to run clip uses 0.72x cadence speed.
        walk_samples = [
            htr.HeroTakeSample(0.0, 0.0, 0.0, 0.0, 0.0, speed=110.0),
            htr.HeroTakeSample(0.5, 55.0, 0.0, 0.0, 0.0, speed=110.0),
            htr.HeroTakeSample(1.0, 110.0, 0.0, 0.0, 0.0, speed=110.0),
        ]
        segs = htr.classify_locomotion_segments(
            walk_samples, hero_id="orion", available_clips=clips,
        )
        self.assertEqual(len(segs), 1)
        self.assertEqual(segs[0].state, "walk")
        self.assertAlmostEqual(segs[0].speed, 0.72, places=2)

    def test_local_pawn_pose_feet_crouch_air_and_scale_preservation(self):
        from dolly import native_bridge
        # Verify seqlocked LocalPawnPose reader directly on a fake shared-memory mapping.
        mapping = bytearray(native_bridge.MAPPING_BYTES)
        packed = native_bridge.LOCAL_PAWN_POSE.pack(
            native_bridge.LOCAL_PAWN_POSE_MAGIC,
            2,
            native_bridge.LOCAL_PAWN_POSE_ABI,
            native_bridge.LOCAL_PAWN_FLAG_VALID
            | native_bridge.LOCAL_PAWN_FLAG_EYE_Z
            | native_bridge.LOCAL_PAWN_FLAG_ANGLES,
            0x00010042,
            120.5, -45.25, 16.0,
            0.0, 135.0, 0.0,
            64.0,
        )
        bridge = native_bridge.NativeBridge(
            mapping, "0" * 32, 1234, lambda: 0.0, lambda _s: None, start_heartbeat=False,
        )
        try:
            off = native_bridge.LOCAL_PAWN_POSE_OFFSET
            mapping[off:off + len(packed)] = packed
            pose = bridge.local_pawn_pose()
            self.assertIsNotNone(pose)
            self.assertTrue(pose["valid"])
            self.assertEqual(pose["handle"], 0x00010042)
            self.assertEqual(pose["origin"], (120.5, -45.25, 16.0))
            self.assertAlmostEqual(pose["angles"][1], 135.0, places=4)
            self.assertAlmostEqual(pose["eye_z"], 64.0, places=4)
        finally:
            bridge.close()

        # Stage sampler uses local_pawn_pose feet (not floating shoulder camera) + detects crouch/jump.
        stage_ctrl = _FakeStageController(stage_map="dl_midtown")
        pawn_seq = [
            {"valid": True, "origin": (0.0, 0.0, 0.0), "angles": (0.0, 90.0, 0.0), "angles_valid": True, "eye_z": 68.0, "eye_z_valid": True},
            {"valid": True, "origin": (0.0, 0.0, 0.0), "angles": (0.0, 90.0, 0.0), "angles_valid": True, "eye_z": 42.0, "eye_z_valid": True},
            {"valid": True, "origin": (0.0, 0.0, 40.0), "angles": (0.0, 90.0, 0.0), "angles_valid": True, "eye_z": 68.0, "eye_z_valid": True},
        ]
        pawn_i = [0]
        class _FakeBridge:
            def local_pawn_pose(self):
                item = pawn_seq[min(pawn_i[0], len(pawn_seq) - 1)]
                pawn_i[0] += 1
                return item
            def status(self):
                # Deliberately offset shoulder camera to prove feet win.
                return {"original_pose": (999.0, 999.0, 999.0, 0.0, -45.0, 0.0, 1.0)}
        stage_ctrl._native_bridge = lambda: _FakeBridge()
        stage_ctrl._reset_hero_take_kinematics()
        s0 = stage_ctrl._stage_sample_playable_hero()
        time.sleep(0.02)
        s1 = stage_ctrl._stage_sample_playable_hero()
        time.sleep(0.02)
        s2 = stage_ctrl._stage_sample_playable_hero()
        self.assertEqual((s0.x, s0.y, s0.z, s0.yaw), (0.0, 0.0, 0.0, 90.0))
        self.assertTrue(s0.grounded and not s0.crouch)
        self.assertTrue(s1.grounded and s1.crouch)
        self.assertFalse(s2.grounded)

        # Actor scale & visible are preserved on bake, and playhead parks at start_s.
        actor = _FakeObject(uid=9, name="Scaled Abrams", model="models/heroes_wip/abrams/abrams.vmdl_c")
        actor.scale = 1.75
        actor.visible = False
        app = _FakeApp(stage_ctrl, [actor])
        app._anim_playhead = 1.25
        samples = [
            htr.HeroTakeSample(0.0, 10.0, 20.0, 0.0, 0.0, speed=0.0),
            htr.HeroTakeSample(0.5, 160.0, 20.0, 0.0, 0.0, speed=300.0),
            htr.HeroTakeSample(1.0, 310.0, 20.0, 0.0, 0.0, speed=300.0),
        ]
        summary = editor_dispatch._bake_captured_hero_take(
            app, uid=9, start_s=1.25, hero_id="abrams", samples=samples,
            available_clips=("models/heroes_wip/abrams/clips/out_of_combat_run_n.vnmclip_c",),
        )
        self.assertIsNotNone(summary)
        self.assertAlmostEqual(app._anim_playhead, 1.25)
        ev = anim_timeline.evaluate_move(app.project.anim_timeline, 9, 1.25)
        self.assertAlmostEqual(ev["scale"], 1.75, places=3)
        self.assertFalse(ev["visible"])

    def test_start_live_take_auto_enters_play_hero(self):
        stage_ctrl = _FakeStageController(stage_map="dl_midtown")
        stage_ctrl._alive = lambda: True
        stage_ctrl._console = object()
        stage_ctrl._game_ui_visible = False
        toggles = []
        def _fake_toggle(enabled=None, **_kw):
            toggles.append(enabled)
            stage_ctrl._game_ui_visible = bool(enabled)
            return stage_ctrl.status()
        stage_ctrl.toggle_game_ui = _fake_toggle
        stage_ctrl._stage_player_hero = lambda: "hero_atlas"
        stage_ctrl._native_bridge = lambda: None
        stage_ctrl.start_hero_take_recording(actor_uid=7, start_time_s=0.0, sample_hz=30.0)
        try:
            self.assertEqual(toggles, [True])
            self.assertTrue(stage_ctrl.hero_take_recording_active())
        finally:
            stage_ctrl.stop_hero_take_recording(cancel=True)

    def test_panel_key_stops_live_take_before_leaving_play_hero_and_bakes(self):
        stage_ctrl = _FakeStageController(stage_map="dl_midtown")
        actor = _FakeObject(uid=11, name="Grey Talon", model="models/heroes_staging/archer/archer.vmdl_c")
        actor.scale = 1.25
        app = _FakeApp(stage_ctrl, [actor])
        app.busy = False
        app._anim_playhead = 0.75
        order = []

        orig_stop = stage_ctrl.stop_hero_take_recording
        def _tracked_stop(*args, **kwargs):
            order.append("stop_sampler")
            return orig_stop(*args, **kwargs)
        stage_ctrl.stop_hero_take_recording = _tracked_stop

        def _fake_toggle(enabled=None, **_kw):
            order.append(f"toggle_game_ui({enabled})")
            stage_ctrl._game_ui_visible = bool(enabled)
            return stage_ctrl.status()
        stage_ctrl.toggle_game_ui = _fake_toggle

        class _FakeBridge:
            def configure_editor(self, **kw):
                order.append(f"owner({kw.get('owner')})")

        def _submit(_label, fn, complete=None):
            res = fn()
            if callable(complete):
                complete(res)
        app._submit = _submit

        rec = stage_ctrl.stage_hero_take_recorder()
        rec.start(actor_uid=11, hero_id="archer", start_time_s=0.75)
        rec.record_pose(0.0, 0.0, 0.0, 0.0, t=0.0, speed=0.0)
        rec.record_pose(150.0, 0.0, 0.0, 10.0, t=0.5, speed=300.0)
        rec.record_pose(300.0, 0.0, 0.0, 10.0, t=1.0, speed=300.0)

        published = []
        handled = editor_dispatch.dispatch(
            app, {"action": "panel", "value": 1, "pose": (0.0,) * 7}, _FakeBridge(),
            publish=lambda: published.append("pub"),
        )
        self.assertTrue(handled)
        self.assertFalse(stage_ctrl.hero_take_recording_active())
        self.assertEqual(order, ["stop_sampler", "toggle_game_ui(False)", "owner(panel)"])
        self.assertTrue(anim_timeline.has_track(app.project.anim_timeline, "moves", 11))
        self.assertAlmostEqual(
            anim_timeline.evaluate_move(app.project.anim_timeline, 11, 0.75)["scale"],
            1.25,
            places=3,
        )

    def test_hero_takeover_swaps_teleports_grants_perks_and_hides_duplicate(self):
        from dolly.stage_mode import resolve_selecthero_name
        self.assertEqual(resolve_selecthero_name("models/heroes_wip/abrams/abrams.vmdl_c"), "hero_atlas")
        self.assertEqual(resolve_selecthero_name("models/heroes_staging/archer/archer.vmdl_c"), "hero_orion")
        self.assertEqual(resolve_selecthero_name("models/heroes_wip/familiar/familiar.vmdl_c"), "hero_familiar")
        self.assertEqual(resolve_selecthero_name("models/heroes_wip/mcginnis/mcginnis.vmdl_c"), "hero_forge")
        self.assertEqual(resolve_selecthero_name("models/heroes_wip/dynamo/dynamo.vmdl_c"), "hero_dynamo")
        self.assertIsNone(resolve_selecthero_name("models/props_street/citi_crate_01.vmdl_c"))

        stage_ctrl = _FakeStageController(stage_map="dl_midtown")
        stage_ctrl._alive = lambda: True
        stage_ctrl._console = object()
        stage_ctrl._game_ui_visible = False
        sent_cmds = []
        current_hero = ["hero_atlas"]

        def _fake_req(cmd, **_kw):
            sent_cmds.append(cmd)
            if cmd.startswith("selecthero "):
                current_hero[0] = cmd.split()[1]
            if "citadel_ability_cooldown_max" in cmd and "1" not in cmd:
                return "citadel_hero_testing_enabled = 0\ncitadel_ability_cooldown_max = 0\nsv_infinite_ammo = 0\n"
            return ""

        stage_ctrl._request = _fake_req
        stage_ctrl._stage_player_hero = lambda: current_hero[0]
        stage_ctrl.toggle_game_ui = lambda enabled=None, **_kw: setattr(stage_ctrl, "_game_ui_visible", bool(enabled))
        stage_ctrl._start_native_live_take = lambda **_kw: 777
        stage_ctrl._stop_native_live_take = lambda **_kw: None
        stage_ctrl._native_bridge = lambda: None

        stage_ctrl.start_hero_take_recording(
            actor_uid=19,
            start_time_s=0.0,
            model_path="models/heroes_wip/dynamo/dynamo.vmdl_c",
            actor_position=(420.0, -180.0, 64.0),
            actor_angles=(0.0, 135.0, 0.0),
            bake_mode="pose_keys",
            capture_vfx=True,
        )
        try:
            self.assertEqual(stage_ctrl.hero_take_hidden_uid(), 19)
            self.assertEqual(stage_ctrl.hero_take_options()["bake_mode"], "pose_keys")
            self.assertIn("selecthero hero_dynamo", sent_cmds)
            self.assertTrue(any("giveallupgrades" in c for c in sent_cmds))
            self.assertTrue(any("sv_infinite_ammo 1" in c for c in sent_cmds))
            self.assertTrue(any("setpos 420.00 -180.00 64.00; setang 0.00 135.00 0.00" == c for c in sent_cmds))
        finally:
            stage_ctrl.stop_hero_take_recording(cancel=True)

        self.assertEqual(stage_ctrl.hero_take_hidden_uid(), 0)
        self.assertTrue(any("sv_infinite_ammo 0" in c for c in sent_cmds))

        # Verify _start_native_live_take serializes RUNTIME_FIELD_ORDER offsets cleanly.
        from pathlib import Path
        import tempfile
        from dolly import attach_camera
        with tempfile.TemporaryDirectory() as td:
            real_ctrl = _FakeStageController(stage_map="dl_midtown")
            real_ctrl._live_take_cache_dir = lambda: Path(td)
            real_ctrl._attach_offsets = {k: 100 + i * 8 for i, k in enumerate(attach_camera.RUNTIME_FIELD_ORDER)}
            req_id = real_ctrl._start_native_live_take(
                sample_hz=30.0, capture_vfx=True, target_model="models/heroes_wip/dynamo/dynamo.vmdl_c",
            )
            self.assertIsNotNone(req_id)
            start_txt = (Path(td) / "start.txt").read_text(encoding="utf-8")
            self.assertIn("offsets=100,108,116,124,132,140,148,156", start_txt)
            self.assertIn("capture_vfx=1", start_txt)

    def test_bake_native_live_take_dense_pose_keys_and_live_vfx(self):
        # Synthetic native 30 Hz capture containing recoil/ability bone bends + attached & world VFX.
        frames = []
        for i in range(16):
            t = i * (1.0 / 30.0)
            # Arm raises sharply during ability/recoil at mid-take (i=7).
            arm_pitch = 55.0 * max(0.0, 1.0 - abs(i - 7) / 4.0)
            frames.append({
                "t": t,
                "origin": [100.0 + i * 8.0, -50.0, 16.0],
                "angles": [0.0, 90.0 + i * 2.0, 0.0],
                "eye_angles": [0.0, 90.0 + i * 2.0, 0.0],
                "eye_z": 64.0,
                "bones": [
                    ["91223344", round(arm_pitch, 2), 0.0, 0.0],
                    ["d5667788", round(arm_pitch * 0.4, 2), 12.0, 0.0],
                ],
            })
        native_cap = {
            "version": 1,
            "request_id": 500,
            "cancelled": False,
            "sample_hz": 30,
            "frames": frames,
            "vfx": [
                {
                    "path": "particles/weapon_fx/abrams/abrams_muzzle_flash.vpcf",
                    "start_s": 0.15,
                    "end_s": 0.25,
                    "attached": True,
                    "hero_origin": [132.0, -50.0, 16.0],
                    "hero_yaw": 90.0,
                    "cp0": [132.0, -30.0, 66.0],
                },
                {
                    "path": "particles/abilities/dynamo/dynamo_singularity.vpcf",
                    "start_s": 0.23,
                    "end_s": 0.48,
                    "attached": False,
                    "hero_origin": [156.0, -50.0, 16.0],
                    "hero_yaw": 100.0,
                    "cp0": [240.0, -50.0, 20.0],
                    "cp1": [280.0, -50.0, 20.0],
                    "keys": [
                        {"t": 0.23, "cp0": [240.0, -50.0, 20.0], "cp1": [280.0, -50.0, 20.0]},
                        {"t": 0.45, "cp0": [275.0, -50.0, 20.0], "cp1": [315.0, -50.0, 20.0]},
                    ],
                },
            ],
        }

        # 1. Default Dense mode (DLYDNS01 + Move keys + Stage FX).
        tl_dense, sum_dense = htr.bake_native_live_take_to_timeline(
            {}, 7, native_cap, start_time_s=1.0, bake_mode="dense", capture_vfx=True, scale=1.5,
        )
        self.assertEqual(sum_dense.bake_mode, "dense")
        self.assertGreaterEqual(sum_dense.move_keys_written, 2)
        self.assertGreaterEqual(sum_dense.dense_frames_written, 15)
        self.assertEqual(sum_dense.pose_keys_written, 0)
        self.assertEqual(sum_dense.fx_cues_written, 2)
        self.assertEqual(len(tl_dense["dense_streams"]), 1)
        self.assertEqual(tl_dense["dense_streams"][0]["uid"], 7)
        self.assertAlmostEqual(tl_dense["dense_streams"][0]["start_s"], 1.0, places=3)
        self.assertEqual(len(tl_dense["fx"]), 2)
        # Attached muzzle cue rides on actor uid=7 in hero-local coords; world cue has uid=0 + CP tracks.
        attached_cue = next(c for c in tl_dense["fx"] if "muzzle" in c["path"])
        world_cue = next(c for c in tl_dense["fx"] if "singularity" in c["path"])
        self.assertEqual(attached_cue["uid"], 7)
        self.assertAlmostEqual(attached_cue["position"][0], 20.0, delta=0.5)  # +20 world Y at yaw=90 -> +20 local X
        self.assertEqual(world_cue["uid"], 0)
        self.assertIn("0", world_cue.get("cp_tracks", {}))
        self.assertIn("1", world_cue.get("cp_tracks", {}))

        # Verify DLYDNS01 + DLYANM01 wire packing roundtrip cleanly on the dense result.
        from dolly import dense_anim
        packed_dense = dense_anim.pack(2, tl_dense["dense_streams"])
        unpacked_dense = dense_anim.unpack(packed_dense)
        self.assertEqual(len(unpacked_dense["streams"]), 1)
        self.assertEqual(unpacked_dense["streams"][0]["bone_hashes"], [0x91223344, 0xD5667788])
        packed_anim = anim_timeline.pack(2, tl_dense)
        self.assertTrue(packed_anim.startswith(b"DLYANM01"))

        # 2. Optional Editable Pose Keys mode (decimated diamonds on Base, clears dense stream).
        tl_pose, sum_pose = htr.bake_native_live_take_to_timeline(
            tl_dense, 7, native_cap, start_time_s=1.0, bake_mode="pose_keys", capture_vfx=False,
        )
        self.assertEqual(sum_pose.bake_mode, "pose_keys")
        self.assertGreaterEqual(sum_pose.pose_keys_written, 3)  # start, ability peak, end
        self.assertEqual(sum_pose.dense_frames_written, 0)
        self.assertFalse(tl_pose.get("dense_streams"))
        self.assertTrue(anim_timeline.has_track(tl_pose, "poses", 7))
        packed_pose_anim = anim_timeline.pack(4, tl_pose)
        self.assertTrue(packed_pose_anim.startswith(b"DLYANM01"))

        # 3. Baking a full-body native take onto a Stage actor clears any stale clip/bones and forces Posed mode.
        from dolly.object_model import PlacedObject
        stale_pose = {
            "preset": "bind",
            "clip": {
                "path": "models/heroes_wip/abrams/clips/run.vnmclip_c",
                "clip_id": 12345,
                "time": 0.0,
                "speed": 1.0,
                "loop": True,
                "in_place": True,
                "paused": False,
            },
            "controls": {"head_yaw": 20.0},
            "cloth": {"enabled": True, "freeze": False, "stiffness": 0.7, "damping": 0.5, "gravity": 0.55, "wind": 0.5},
        }
        actor = PlacedObject(
            name="Abrams",
            model="models/heroes_wip/abrams/abrams.vmdl_c",
            position=(0.0, 0.0, 0.0),
            angles=(0.0, 0.0, 0.0),
            uid=7,
            rig_pose=stale_pose,
        )
        stage_ctrl = _FakeStageController(stage_map="dl_midtown")
        app = _FakeApp(stage_ctrl, [actor])
        summary = editor_dispatch._bake_captured_hero_take(
            app,
            uid=7,
            start_s=1.0,
            hero_id="abrams",
            samples=[],
            native_capture=native_cap,
            bake_mode="dense",
            capture_vfx=True,
        )
        self.assertGreaterEqual(summary.dense_frames_written, 15)
        baked_pose = app.project.objects[0].rig_pose
        self.assertEqual(baked_pose.get("preset"), "idle")
        self.assertNotIn("clip", baked_pose)
        self.assertNotIn("controls", baked_pose)
        self.assertIn("cloth", baked_pose)

    def test_dense_preserves_root_pos_over_64_bones_and_start_txt_bake_mode(self):
        from pathlib import Path
        import tempfile
        from dolly import dense_anim

        # Build 80 distinct bones (bit 31 set per rig_pose.BONE_KEY_BIT) + pelvis crouch (-16 HU).
        bones_80 = [[f"{0x80000000 + b:08x}", 12.0 + (b % 5), -4.0, 1.5] for b in range(80)]
        frames = [
            {
                "t": 0.0,
                "origin": [0.0, 0.0, 0.0],
                "angles": [0.0, 0.0, 0.0],
                "eye_angles": [0.0, 0.0, 0.0],
                "eye_z": 64.0,
                "root_pos": [0.0, 0.0, 0.0],
                "bones": bones_80,
            },
            {
                "t": 0.5,
                "origin": [50.0, 0.0, 0.0],
                "angles": [0.0, 0.0, 0.0],
                "eye_angles": [0.0, 0.0, 0.0],
                "eye_z": 42.0,
                "root_pos": [2.0, -1.0, -16.0],
                "bones": bones_80,
            },
        ]
        cap = {"version": 1, "request_id": 600, "cancelled": False, "sample_hz": 30, "frames": frames, "vfx": []}

        # Dense mode preserves all 80 bones + pelvis root_pos through DLYDNS01 pack/unpack.
        tl_dense, _ = htr.bake_native_live_take_to_timeline({}, 7, cap, start_time_s=0.0, bake_mode="dense")
        wire = dense_anim.pack(2, tl_dense["dense_streams"])
        unpacked = dense_anim.unpack(wire)
        stream = unpacked["streams"][0]
        self.assertEqual(len(stream["bone_hashes"]), 80)
        end_pose = dense_anim.sample_pose(stream, 0.5)
        self.assertAlmostEqual(end_pose["root_pos"][2], -16.0, delta=0.25)

        # Editable pose_keys mode stays bounded to rig_pose.MAX_BONES_PER_OBJECT (64).
        tl_pose, _ = htr.bake_native_live_take_to_timeline({}, 7, cap, start_time_s=0.0, bake_mode="pose_keys")
        self.assertLessEqual(len(tl_pose["poses"][0]["pose"]["bones"]), rig_pose.MAX_BONES_PER_OBJECT)
        self.assertAlmostEqual(tl_pose["poses"][-1]["pose"]["root_pos"][2], -16.0, delta=0.25)

        # start.txt carries bake_mode=pose_keys vs bake_mode=dense for native base selection.
        with tempfile.TemporaryDirectory() as td:
            ctrl = _FakeStageController(stage_map="dl_midtown")
            ctrl._live_take_cache_dir = lambda: Path(td)
            ctrl._start_native_live_take(
                sample_hz=30.0, capture_vfx=True, target_model="models/heroes_wip/dynamo/dynamo.vmdl_c",
                bake_mode="pose_keys",
            )
            self.assertIn("bake_mode=pose_keys", (Path(td) / "start.txt").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
