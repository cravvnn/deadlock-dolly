"""Unit tests for parametric physical camera rigs (L3-19)."""
from __future__ import annotations

import json
import math
from pathlib import Path
import tempfile
import unittest

from dolly import camera_rigs, cinema, editor_dispatch
from dolly.camera_rigs import (
    CameraRig,
    add_rig,
    aim_angles,
    apply_rig_to_project,
    compile_project_rig,
    compile_rig_to_keys,
    remove_rig,
    rig_ease_progress,
    rig_from_dict,
    rig_gizmo_points,
    rig_to_dict,
    validate_rig,
)
from dolly.object_model import PlacedObject
from dolly.path import (
    CAMERA_RIG_FORMAT_VERSION,
    LATEST_FORMAT_VERSION,
    Keyframe,
    Project,
)


class _DummyVar:
    def __init__(self, value=""):
        self._value = value

    def set(self, value):
        self._value = value

    def get(self):
        return self._value


class _DummyApp:
    def __init__(self, project: Project):
        self.project = project
        self.status_text = _DummyVar()
        self.commits: list[tuple[Project, float | None]] = []

    def _commit_project(self, candidate: Project, select_time=None):
        self.project = candidate
        self.commits.append((candidate, select_time))


class RigMathAndCompilationTests(unittest.TestCase):
    def test_ease_progress_endpoints_and_monotonicity(self):
        for ease in camera_rigs.RIG_EASES:
            self.assertAlmostEqual(rig_ease_progress(ease, 0.0), 0.0, places=9)
            self.assertAlmostEqual(rig_ease_progress(ease, 1.0), 1.0, places=9)
            vals = [rig_ease_progress(ease, i / 20.0) for i in range(21)]
            self.assertEqual(vals, sorted(vals))
        # ease_in starts slower than linear; ease_out starts faster than linear
        self.assertLess(rig_ease_progress("ease_in", 0.25), 0.25)
        self.assertGreater(rig_ease_progress("ease_out", 0.25), 0.25)
        self.assertAlmostEqual(rig_ease_progress("ease_in_out", 0.5), 0.5, places=9)

    def test_aim_angles_matches_cinema_look_at(self):
        cam = (10.0, 20.0, 100.0)
        targets = (
            (110.0, 20.0, 100.0),    # +X -> yaw 0, pitch 0
            (10.0, 120.0, 100.0),    # +Y -> yaw 90, pitch 0
            (110.0, 20.0, 0.0),      # +X, -Z -> yaw 0, pitch +45 (positive pitch looks down)
            (-90.0, -80.0, 200.0),   # diagonal up
        )
        for target in targets:
            pitch, yaw = aim_angles(cam, target)
            c_pitch, c_yaw, _ = cinema.apply_look_at(cam, (0.0, 0.0, 0.0), target, 1.0)
            self.assertAlmostEqual(pitch, c_pitch, places=6)
            self.assertAlmostEqual(cinema.wrap180(yaw - c_yaw), 0.0, places=6)

    def test_rail_polyline_arc_look_at_and_bank_limit(self):
        rail = CameraRig(
            rig_id="rail-1",
            name="Midtown Track",
            rig_type="rail",
            start_time=1.0,
            duration=4.0,
            samples=25,
            ease="ease_in_out",
            fov=75.0,
            aspect_ratio=2.0,
            lens_scale=0.6125,
            points=((0.0, 0.0, 64.0), (200.0, 0.0, 64.0), (200.0, 200.0, 96.0)),
            track_mode="arc",
            aim_mode="tangent",
            bank_limit=12.0,
            bank_gain=2.5,
        )
        keys = compile_rig_to_keys(rail)
        self.assertEqual(len(keys), 25)
        # Determinism
        self.assertEqual(keys, compile_rig_to_keys(rail))
        # Exact timing and lens preservation
        self.assertAlmostEqual(keys[0].time, 1.0, places=6)
        self.assertAlmostEqual(keys[-1].time, 5.0, places=6)
        for key in keys:
            self.assertEqual(key.fov, 75.0)
            self.assertEqual(key.aspect_ratio, 2.0)
            self.assertEqual(key.lens_scale, 0.6125)
            self.assertLessEqual(abs(key.roll), 12.0 + 1e-9)
        # Endpoints match control points
        self.assertAlmostEqual(keys[0].x, 0.0, places=4)
        self.assertAlmostEqual(keys[-1].x, 200.0, places=4)
        self.assertAlmostEqual(keys[-1].y, 200.0, places=4)
        self.assertAlmostEqual(keys[-1].z, 96.0, places=4)

        # Look-at override aims every key at target
        target = (100.0, 100.0, 64.0)
        aimed = CameraRig(
            rig_id="rail-aim",
            rig_type="rail",
            start_time=0.0,
            duration=2.0,
            samples=11,
            ease="linear",
            points=((0.0, 0.0, 64.0), (200.0, 0.0, 64.0)),
            look_at_pos=target,
        )
        aimed_keys = compile_rig_to_keys(aimed)
        # At midpoint (100, 0, 64) looking at (100, 100, 64) -> yaw 90, pitch 0
        mid = aimed_keys[5]
        self.assertAlmostEqual(mid.x, 100.0, places=4)
        self.assertAlmostEqual(mid.pitch, 0.0, places=4)
        self.assertAlmostEqual(cinema.wrap180(mid.yaw - 90.0), 0.0, places=4)

    def test_crane_boom_geometry_stabilization_and_target(self):
        pivot = (50.0, -30.0, 10.0)
        boom = 250.0
        crane = CameraRig(
            rig_id="crane-1",
            rig_type="crane",
            start_time=0.5,
            duration=3.0,
            samples=17,
            ease="linear",
            lens_scale=0.75,
            pivot=pivot,
            boom_length=boom,
            start_yaw=0.0,
            end_yaw=270.0,
            start_pitch=0.0,
            end_pitch=60.0,
            stabilize_head=True,
        )
        keys = compile_rig_to_keys(crane)
        self.assertEqual(keys, compile_rig_to_keys(crane))
        for k in keys:
            dist = math.sqrt((k.x - pivot[0]) ** 2 + (k.y - pivot[1]) ** 2 + (k.z - pivot[2]) ** 2)
            self.assertAlmostEqual(dist, boom, places=4)
            self.assertEqual(k.roll, 0.0)
            self.assertEqual(k.lens_scale, 0.75)
        # Start at yaw 0, elev 0 -> (pivot.x + boom, pivot.y, pivot.z)
        self.assertAlmostEqual(keys[0].x, pivot[0] + boom, places=4)
        self.assertAlmostEqual(keys[0].y, pivot[1], places=4)
        self.assertAlmostEqual(keys[0].z, pivot[2], places=4)
        # Continuous >180 deg yaw sweep (0 -> 270)
        self.assertAlmostEqual(keys[0].yaw, 0.0, places=4)
        self.assertAlmostEqual(keys[-1].yaw, 270.0, places=4)
        yaws = [k.yaw for k in keys]
        self.assertEqual(yaws, sorted(yaws))

        # Unstabilized crane couples pitch to -elevation
        coupled = CameraRig(
            rig_id="crane-2",
            rig_type="crane",
            duration=2.0,
            samples=5,
            ease="linear",
            pivot=pivot,
            boom_length=100.0,
            start_yaw=0.0,
            end_yaw=90.0,
            start_pitch=10.0,
            end_pitch=40.0,
            stabilize_head=False,
        )
        ckeys = compile_rig_to_keys(coupled)
        self.assertAlmostEqual(ckeys[0].pitch, -10.0, places=4)
        self.assertAlmostEqual(ckeys[-1].pitch, -40.0, places=4)

    def test_orbit_continuous_unwrapped_over_180_and_helix_lift(self):
        center = (100.0, 200.0, 50.0)
        orbit = CameraRig(
            rig_id="orbit-540",
            rig_type="orbit",
            start_time=0.0,
            duration=6.0,
            samples=8,  # intentionally small; compiler auto-subdivides for >180 deg safety
            ease="linear",
            fov=80.0,
            aspect_ratio=1.7777777777777777,
            lens_scale=0.5,
            center=center,
            radius=150.0,
            height_offset=20.0,
            start_angle=0.0,
            end_angle=540.0,
            helix_lift=120.0,
        )
        keys = compile_rig_to_keys(orbit)
        # 540 deg / 30 deg + 1 = 19 keys minimum
        self.assertGreaterEqual(len(keys), 19)
        self.assertEqual(keys, compile_rig_to_keys(orbit))
        # Verify radius, helix Z lift, and strictly monotonic unwrapped yaw (180 -> 720)
        for i, k in enumerate(keys):
            r = math.hypot(k.x - center[0], k.y - center[1])
            self.assertAlmostEqual(r, 150.0, places=4)
            self.assertEqual(k.lens_scale, 0.5)
            if i > 0:
                step = k.yaw - keys[i - 1].yaw
                self.assertGreater(step, 0.0)
                self.assertLessEqual(step, 30.0 + 1e-6)
        self.assertAlmostEqual(keys[0].z, 70.0, places=4)
        self.assertAlmostEqual(keys[-1].z, 190.0, places=4)
        self.assertAlmostEqual(keys[-1].yaw - keys[0].yaw, 540.0, places=4)

        # Evaluate through Project.evaluate() in both unwrapped and shortest modes
        project = apply_rig_to_project(Project(interpolation="smooth"), orbit)
        self.assertEqual(project.rotation_mode, "unwrapped")
        prev_yaw = None
        for step in range(61):
            pose = project.evaluate(step * 0.1)
            if prev_yaw is not None:
                self.assertGreaterEqual(pose["yaw"], prev_yaw - 1e-3)
            prev_yaw = pose["yaw"]
        self.assertAlmostEqual(prev_yaw - project.evaluate(0.0)["yaw"], 540.0, places=2)

    def test_orbit_tracks_animated_look_at_uid(self):
        hero = PlacedObject(uid=42, name="Abrams", model="models/heroes_staging/atlas/atlas.vmdl",
                            position=[0.0, 0.0, 0.0], scale=1.0, kind="character")
        project = Project(
            objects=[hero],
            anim_timeline={
                "duration_s": 4.0,
                "moves": [
                    {"uid": 42, "time_s": 0.0, "position": [0.0, 0.0, 0.0],
                     "angles": [0.0, 0.0, 0.0], "scale": 1.0, "easing": "linear"},
                    {"uid": 42, "time_s": 4.0, "position": [400.0, 0.0, 0.0],
                     "angles": [0.0, 0.0, 0.0], "scale": 1.0, "easing": "linear"},
                ],
            },
        )
        orbit = CameraRig(
            rig_id="orbit-hero",
            rig_type="orbit",
            start_time=0.0,
            duration=4.0,
            samples=17,
            ease="linear",
            look_at_uid=42,
            look_at_anchor="chest",
            radius=100.0,
            height_offset=0.0,
            start_angle=0.0,
            end_angle=360.0,
        )
        keys = compile_rig_to_keys(orbit, project=project)
        # At t=0 hero chest is at (0, 0, 52), angle 0 -> camera at (100, 0, 52)
        self.assertAlmostEqual(keys[0].x, 100.0, places=3)
        self.assertAlmostEqual(keys[0].z, 52.0, places=3)
        # At t=4 hero chest is at (400, 0, 52), angle 360 -> camera at (500, 0, 52)
        self.assertAlmostEqual(keys[-1].x, 500.0, places=3)
        self.assertAlmostEqual(keys[-1].z, 52.0, places=3)

    def test_tripod_locked_pivot_damping_and_focus_sync(self):
        undamped = CameraRig(
            rig_id="tripod-raw",
            rig_type="tripod",
            start_time=0.0,
            duration=2.0,
            samples=21,
            ease="linear",
            position=(10.0, 20.0, 64.0),
            base_angles=(0.0, 0.0, 0.0),
            end_angles=(15.0, 90.0, -5.0),
            pan_damping=0.0,
            tilt_damping=0.0,
            roll_damping=0.0,
        )
        damped = CameraRig(
            rig_id="tripod-damp",
            rig_type="tripod",
            start_time=0.0,
            duration=2.0,
            samples=21,
            ease="linear",
            position=(10.0, 20.0, 64.0),
            base_angles=(0.0, 0.0, 0.0),
            end_angles=(15.0, 90.0, -5.0),
            pan_damping=0.5,
            tilt_damping=0.5,
            roll_damping=0.5,
            focus_uid=7,
            focus_anchor="head",
        )
        k_raw = compile_rig_to_keys(undamped)
        k_damp = compile_rig_to_keys(damped)
        # Locked pivot on every key
        for k in k_damp:
            self.assertEqual((k.x, k.y, k.z), (10.0, 20.0, 64.0))
        # Midpoint damped angles lag strictly behind undamped angles
        self.assertLess(k_damp[10].yaw, k_raw[10].yaw)
        self.assertLess(k_damp[10].pitch, k_raw[10].pitch)
        self.assertGreater(k_damp[10].roll, k_raw[10].roll)
        # Monotonic progression toward end_angles
        self.assertGreater(k_damp[-1].yaw, k_damp[10].yaw)

        # sync_cinema carries tripod focus_uid into Project.cinema
        project = apply_rig_to_project(Project(), damped, sync_cinema=True)
        self.assertEqual(project.cinema.focus_uid, 7)
        self.assertEqual(project.cinema.focus_anchor, "head")

    def test_gizmo_points_for_all_four_rig_types(self):
        rigs = (
            CameraRig(rig_id="r", rig_type="rail", points=((0, 0, 0), (100, 0, 0))),
            CameraRig(rig_id="c", rig_type="crane", pivot=(0, 0, 0), boom_length=100.0),
            CameraRig(rig_id="o", rig_type="orbit", center=(0, 0, 0), radius=100.0),
            CameraRig(rig_id="t", rig_type="tripod", position=(0, 0, 64), look_at_pos=(100, 0, 64)),
        )
        for rig in rigs:
            gizmo = rig_gizmo_points(rig, segments=12)
            self.assertEqual(gizmo["rig_type"], rig.rig_type)
            self.assertGreaterEqual(len(gizmo["path"]), 13)


class SerializationAndProjectIntegrationTests(unittest.TestCase):
    def test_all_four_rig_types_json_roundtrip(self):
        rigs = (
            CameraRig(
                rig_id="rail-rt", name="Track A", rig_type="rail",
                start_time=0.5, duration=3.5, samples=20, ease="ease_out",
                fov=85.0, aspect_ratio=1.85, lens_scale=0.68,
                points=((0.0, 0.0, 64.0), (120.0, 40.0, 80.0), (240.0, 0.0, 64.0)),
                track_mode="arc", arc_height=12.0, aim_mode="tangent",
                bank_limit=10.0, bank_gain=1.5,
            ),
            CameraRig(
                rig_id="crane-rt", name="Jib Sweep", rig_type="crane",
                start_time=0.0, duration=5.0, samples=30, ease="ease_in_out",
                pivot=(10.0, 20.0, 30.0), boom_length=180.0,
                start_yaw=-45.0, end_yaw=180.0, start_pitch=5.0, end_pitch=55.0,
                stabilize_head=False, look_at_pos=(0.0, 0.0, 64.0),
            ),
            CameraRig(
                rig_id="orbit-rt", name="Hero 360", rig_type="orbit",
                start_time=1.0, duration=6.0, samples=24, ease="linear",
                center=(50.0, 60.0, 70.0), radius=220.0, height_offset=40.0,
                start_angle=0.0, end_angle=450.0, helix_lift=60.0,
                pitch_offset=-5.0, yaw_offset=10.0, roll=2.5,
            ),
            CameraRig(
                rig_id="tripod-rt", name="Locked Pivot", rig_type="tripod",
                start_time=0.0, duration=4.0, samples=16, ease="ease_in",
                position=(100.0, -50.0, 80.0), base_angles=(5.0, 45.0, 0.0),
                end_angles=(-5.0, 120.0, 0.0), pan_damping=0.4, tilt_damping=0.3,
                roll_damping=0.2, look_at_uid=99, look_at_anchor="head",
                focus_uid=99, focus_anchor="chest",
            ),
        )
        for rig in rigs:
            raw = json.loads(json.dumps(rig_to_dict(rig)))
            restored = rig_from_dict(raw)
            self.assertEqual(restored, rig)
            self.assertEqual(rig_to_dict(restored), raw)

    def test_project_save_load_versioning_and_legacy_compatibility(self):
        self.assertEqual(CAMERA_RIG_FORMAT_VERSION, 27)
        self.assertGreaterEqual(LATEST_FORMAT_VERSION, CAMERA_RIG_FORMAT_VERSION)

        # Plain shot without rigs stays below version 27 and omits camera_rigs
        plain = Project(name="Plain", keyframes=[
            Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
            Keyframe(2.0, 100.0, 0.0, 64.0, 0.0, 0.0, 0.0),
        ])
        plain_dict = plain.to_dict()
        self.assertNotIn("camera_rigs", plain_dict)
        self.assertLess(plain_dict["version"], CAMERA_RIG_FORMAT_VERSION)

        # Shot with a rig saves at version 27 and round-trips via disk save/load
        orbit = CameraRig(rig_id="orb-1", name="Orbit", rig_type="orbit",
                          center=(0.0, 0.0, 64.0), radius=150.0, start_angle=0.0, end_angle=360.0)
        rigged = apply_rig_to_project(Project(name="Rigged"), orbit)
        saved = rigged.to_dict()
        self.assertEqual(saved["version"], CAMERA_RIG_FORMAT_VERSION)
        self.assertEqual(len(saved["camera_rigs"]), 1)

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "rig_shot.dolly.json"
            rigged.save(path)
            loaded, version = Project.load_versioned(path)
            self.assertEqual(version, CAMERA_RIG_FORMAT_VERSION)
            self.assertEqual(loaded.camera_rigs, [orbit])
            self.assertEqual(len(loaded.keyframes), len(rigged.keyframes))
            # Evaluated poses match after reload
            self.assertEqual(loaded.evaluate(1.5), rigged.evaluate(1.5))

        # Older version carrying camera_rigs must be rejected
        bad = json.loads(json.dumps(saved))
        bad["version"] = CAMERA_RIG_FORMAT_VERSION - 1
        with self.assertRaises(ValueError):
            Project.from_dict(bad)

    def test_validation_rejects_invalid_rigs(self):
        with self.assertRaises(ValueError):
            validate_rig(CameraRig(rig_id="", rig_type="tripod"))
        with self.assertRaises(ValueError):
            validate_rig(CameraRig(rig_id="x", rig_type="drone"))
        with self.assertRaises(ValueError):
            validate_rig(CameraRig(rig_id="r", rig_type="rail", points=((0.0, 0.0, 0.0),)))
        with self.assertRaises(ValueError):
            validate_rig(CameraRig(rig_id="c", rig_type="crane", boom_length=0.0))
        with self.assertRaises(ValueError):
            validate_rig(CameraRig(rig_id="o", rig_type="orbit", radius=-5.0))
        with self.assertRaises(ValueError):
            validate_rig(CameraRig(rig_id="t", rig_type="tripod", pan_damping=-0.1))
        with self.assertRaises(ValueError):
            validate_rig(CameraRig(rig_id="r", rig_type="rail",
                                   points=((0.0, 0.0, 0.0), (10.0, 0.0, 0.0)),
                                   bank_limit=95.0))
        with self.assertRaises(ValueError):
            rig_from_dict({"rig_id": "x", "rig_type": "orbit", "unknown_field": 1})
        with self.assertRaises(ValueError):
            rig_from_dict({"rig_id": "x", "rig_type": "orbit", "radius": math.nan})

    def test_project_retime_and_crud_and_dispatch(self):
        rig = CameraRig(rig_id="rail-1", rig_type="rail", start_time=1.0, duration=4.0,
                        points=((0.0, 0.0, 64.0), (200.0, 0.0, 64.0)))
        project = add_rig(Project(tick_rate=64.0), rig, compile_keys=True)
        self.assertEqual(len(project.camera_rigs), 1)
        project.retime(32.0)  # factor = 2.0
        self.assertAlmostEqual(project.camera_rigs[0].start_time, 2.0, places=4)
        self.assertAlmostEqual(project.camera_rigs[0].duration, 8.0, places=4)

        recompiled = compile_project_rig(project, "rail-1")
        self.assertAlmostEqual(recompiled.keyframes[0].time, 2.0, places=4)
        self.assertAlmostEqual(recompiled.keyframes[-1].time, 10.0, places=4)

        # Editor dispatch helper commits atomically and updates status
        app = _DummyApp(Project())
        published = []
        editor_dispatch.apply_camera_rig(app, rig, publish=lambda: published.append(True))
        self.assertEqual(len(app.commits), 1)
        self.assertEqual(len(published), 1)
        self.assertEqual(len(app.project.camera_rigs), 1)
        self.assertIn("Compiled", app.status_text.get())

        editor_dispatch.remove_camera_rig(app, "rail-1", publish=lambda: published.append(True))
        self.assertEqual(len(app.commits), 2)
        self.assertEqual(app.project.camera_rigs, [])
        self.assertGreater(len(app.project.keyframes), 0)  # baked keyframes preserved

        # remove_rig pure helper
        removed = remove_rig(recompiled, "rail-1")
        self.assertEqual(removed.camera_rigs, [])


if __name__ == "__main__":
    unittest.main()
