"""Unit tests for W3-2: Pre-Tonemap 5-Stage 'True Lens Fill' Optical DOF (DLYODOF1)."""
from __future__ import annotations

import unittest
from unittest import mock


class OpticalDofTests(unittest.TestCase):
    def test_wire_roundtrip_offset_and_magic_distinct(self):
        from dolly import editor_wire, optical_dof

        self.assertEqual(optical_dof.WIRE_MAGIC, b"DLYODOF1")
        self.assertNotEqual(optical_dof.WIRE_MAGIC, b"DLYDOF01")
        self.assertEqual(optical_dof.WIRE_OFFSET, 2327456)
        self.assertEqual(optical_dof.WIRE_STRUCT.size, 96)

        cfg = optical_dof.OpticalDof(
            enabled=True,
            rack_link=False,
            catseye_enabled=True,
            autofocus_lock=True,
            blades=6,
            aperture_fstop=1.8,
            focal_length_mm=85.0,
            focus_distance=240.0,
            sensor_width_mm=36.0,
            max_coc_px=36.0,
            blade_rotation=30.0,
            anamorphic_squeeze=2.0,
            catseye_strength=0.75,
            bokeh_highlight_boost=2.5,
            bokeh_threshold=1.2,
            near_bias=1.3,
            far_bias=0.9,
            pull_push_strength=0.95,
            quality="cinema",
        )
        raw = cfg.pack_wire(4)
        self.assertEqual(len(raw), 96)
        unpacked = optical_dof.OpticalDof.unpack_wire(raw)
        self.assertEqual(unpacked.enabled, True)
        self.assertEqual(unpacked.rack_link, False)
        self.assertEqual(unpacked.blades, 6)
        self.assertAlmostEqual(unpacked.aperture_fstop, 1.8, places=4)
        self.assertAlmostEqual(unpacked.anamorphic_squeeze, 2.0, places=4)
        self.assertEqual(unpacked.quality, "cinema")

        # Out-of-bounds values clamp cleanly
        clamped = optical_dof.OpticalDof(blades=3, aperture_fstop=0.1, max_coc_px=999.0).normalized()
        self.assertEqual(clamped.blades, 5)
        self.assertAlmostEqual(clamped.aperture_fstop, 1.2)
        self.assertAlmostEqual(clamped.max_coc_px, 64.0)

    def test_schema_v30_default_omission_and_roundtrip(self):
        from dolly import optical_dof, path

        p_def = path.Project()
        d_def = p_def.to_dict()
        self.assertNotIn("optical_dof", d_def)

        cfg = optical_dof.OpticalDof(enabled=True, aperture_fstop=1.4, anamorphic_squeeze=1.8, blades=8)
        p_odof = path.Project(optical_dof=cfg)
        d_odof = p_odof.to_dict()
        self.assertEqual(d_odof["version"], path.CINEMA_CRAFT_FORMAT_VERSION)
        self.assertIn("optical_dof", d_odof)
        reloaded = path.Project.from_dict(d_odof)
        self.assertEqual(reloaded.optical_dof, cfg.normalized())

    def test_controller_dof_convar_journaling_and_restore(self):
        from dolly import controller as ctrl_mod

        c = object.__new__(ctrl_mod.Controller)
        c._dof_shader_restore = {}
        c._console = object()
        c._alive = lambda: True

        cvars = {"r_depth_of_field": 1.0, "r_citadel_depthoffield_enable": 1.0}
        commands: list[str] = []

        def fake_request(cmd, **_kwargs):
            commands.append(cmd)
            parts = cmd.strip().split()
            if len(parts) == 1:
                name = parts[0]
                return f'"{name}" = "{cvars[name]}"'
            name, val = parts[0], float(parts[1])
            cvars[name] = val
            return f'"{name}" = "{val}"'

        c._request = fake_request
        with mock.patch.object(ctrl_mod, "console_connected", return_value=True):
            self.assertTrue(c.sync_optical_dof_suppression(True))
            self.assertEqual(cvars["r_depth_of_field"], 0.0)
            self.assertEqual(cvars["r_citadel_depthoffield_enable"], 0.0)
            self.assertEqual(c._dof_shader_restore["r_depth_of_field"], 1.0)
            self.assertEqual(c._dof_shader_restore["r_citadel_depthoffield_enable"], 1.0)

            # Disabling restores exact originals and clears journal
            self.assertTrue(c.sync_optical_dof_suppression(False))
            self.assertEqual(cvars["r_depth_of_field"], 1.0)
            self.assertEqual(cvars["r_citadel_depthoffield_enable"], 1.0)
            self.assertEqual(c._dof_shader_restore, {})

            # Also verify _restore_dof_shader_settings() restores on Stop/disconnect
            self.assertTrue(c.sync_optical_dof_suppression(True))
            self.assertEqual(cvars["r_depth_of_field"], 0.0)
            self.assertIsNone(c._restore_dof_shader_settings())
            self.assertEqual(cvars["r_depth_of_field"], 1.0)
            self.assertEqual(cvars["r_citadel_depthoffield_enable"], 1.0)
            self.assertEqual(c._dof_shader_restore, {})

    def test_editor_dispatch_ops_8_to_11(self):
        from dolly import editor_dispatch, optical_dof, path

        published: list[optical_dof.OpticalDof] = []
        suppressed: list[bool] = []
        pub_calls = []

        class DummyBridge:
            def configure_optical_dof(self, cfg):
                published.append(cfg)

        class DummyController:
            def sync_optical_dof_suppression(self, enabled):
                suppressed.append(enabled)

        class DummyApp:
            project = path.Project()
            controller = DummyController()
            camera_tree = None
            key_tree = None
            busy = False

            def _selection_index(self, *_):
                return None

        app = DummyApp()
        bridge = DummyBridge()
        # Op 8: enable + 6 blades + cinema
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 8.0, "pose": [8.0, 7.0, 6.0, 2.0, 0.0, 0.0, 0.0]},
            bridge,
            publish=lambda: pub_calls.append(1),
        )
        self.assertTrue(app.project.optical_dof.enabled)
        self.assertEqual(app.project.optical_dof.blades, 6)
        self.assertEqual(app.project.optical_dof.quality, "cinema")
        self.assertEqual(suppressed, [True])

        # Op 9: f/1.4, 85mm, 400 in, 36mm
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 9.0, "pose": [9.0, 1.4, 85.0, 400.0, 36.0, 0.0, 0.0]},
            bridge,
            publish=lambda: pub_calls.append(1),
        )
        self.assertAlmostEqual(app.project.optical_dof.aperture_fstop, 1.4, places=4)
        self.assertAlmostEqual(app.project.optical_dof.focus_distance, 400.0, places=4)

        # Op 10: max_coc 32, rot 20, anamorphic 1.8, catseye 0.6
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 10.0, "pose": [10.0, 32.0, 20.0, 1.8, 0.6, 0.0, 0.0]},
            bridge,
            publish=lambda: pub_calls.append(1),
        )
        self.assertAlmostEqual(app.project.optical_dof.anamorphic_squeeze, 1.8, places=4)

        # Op 11: boost 2.5, thresh 1.2, near 1.2, far 0.8, pull_push 0.9
        editor_dispatch.dispatch(
            app,
            {"action": "set_wave2_post_fx", "value": 11.0, "pose": [11.0, 2.5, 1.2, 1.2, 0.8, 0.9, 0.0]},
            bridge,
            publish=lambda: pub_calls.append(1),
        )
        self.assertAlmostEqual(app.project.optical_dof.pull_push_strength, 0.9, places=4)
        self.assertEqual(len(published), 4)
        self.assertEqual(len(pub_calls), 4)


if __name__ == "__main__":
    unittest.main()
