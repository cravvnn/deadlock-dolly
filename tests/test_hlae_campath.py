"""Unit tests for HLAE mirv_campath XML (.xml) export and import (D0-5C)."""
from __future__ import annotations

import math
from pathlib import Path
import tempfile
import unittest
import xml.etree.ElementTree as ET

from dolly import camera_export
from dolly.path import CameraCut, Keyframe, Project, STANDARD_ASPECT, ShotCamera


def _quat_mul(
    a: tuple[float, float, float, float], b: tuple[float, float, float, float]
) -> tuple[float, float, float, float]:
    aw, ax, ay, az = a
    bw, bx, by, bz = b
    return (
        aw * bw - ax * bx - ay * by - az * bz,
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
    )


def _quat_from_source_angles(pitch: float, yaw: float, roll: float) -> tuple[float, float, float, float]:
    ph = math.radians(pitch) * 0.5
    yh = math.radians(yaw) * 0.5
    rh = math.radians(roll) * 0.5
    qy = (math.cos(yh), 0.0, 0.0, math.sin(yh))
    qp = (math.cos(ph), 0.0, math.sin(ph), 0.0)
    qr = (math.cos(rh), math.sin(rh), 0.0, 0.0)
    return _quat_mul(_quat_mul(qy, qp), qr)


def _lens_for_hfov(hfov_deg: float, aspect: float = STANDARD_ASPECT) -> float:
    return math.tan(math.radians(hfov_deg) / 2.0) / aspect


class HlaeCampathTests(unittest.TestCase):
    def test_authored_export_and_import_roundtrip(self):
        project = Project(
            name="Midtown Pan",
            interpolation="smooth",
            lens_interpolation="linear",
            keyframes=[
                Keyframe(
                    0.0, 100.0, -250.5, 64.0,
                    pitch=12.5, yaw=-45.0, roll=3.25,
                    fov=90.0, aspect_ratio=STANDARD_ASPECT,
                    lens_scale=_lens_for_hfov(95.0),
                ),
                Keyframe(
                    1.5, 220.0, -100.0, 88.0,
                    pitch=-5.0, yaw=30.0, roll=-7.5,
                    fov=90.0, aspect_ratio=STANDARD_ASPECT,
                    lens_scale=_lens_for_hfov(72.0),
                ),
                Keyframe(
                    3.0, 410.25, 40.0, 112.0,
                    pitch=2.0, yaw=120.0, roll=0.0,
                    fov=90.0, aspect_ratio=STANDARD_ASPECT,
                    lens_scale=_lens_for_hfov(110.0),
                ),
            ],
        )

        xml_text, warnings = camera_export.build_hlae_xml(project, fps=60.0)
        self.assertEqual(warnings, [])
        root = ET.fromstring(xml_text)
        self.assertEqual(root.tag, "campath")
        self.assertEqual(root.attrib["positionInterp"], "cubic")
        self.assertEqual(root.attrib["rotationInterp"], "cubic")
        self.assertEqual(root.attrib["fovInterp"], "linear")
        pts = root.find("points")
        assert pts is not None
        p_elems = pts.findall("p")
        self.assertEqual(len(p_elems), 3)
        # Verify rx=roll, ry=pitch, rz=yaw convention on point 0.
        self.assertAlmostEqual(float(p_elems[0].attrib["rx"]), 3.25, places=4)
        self.assertAlmostEqual(float(p_elems[0].attrib["ry"]), 12.5, places=4)
        self.assertAlmostEqual(float(p_elems[0].attrib["rz"]), -45.0, places=4)
        self.assertAlmostEqual(float(p_elems[0].attrib["fov"]), 95.0, places=4)

        imported = camera_export.import_hlae_xml(xml_text, name="Imported Pan")
        self.assertEqual(imported.name, "Imported Pan")
        self.assertEqual(imported.interpolation, "smooth")
        self.assertEqual(imported.lens_interpolation, "linear")
        self.assertEqual(len(imported.keyframes), 3)

        for orig, got in zip(project.keyframes, imported.keyframes):
            self.assertAlmostEqual(got.time, orig.time, places=5)
            self.assertAlmostEqual(got.x, orig.x, places=4)
            self.assertAlmostEqual(got.y, orig.y, places=4)
            self.assertAlmostEqual(got.z, orig.z, places=4)
            self.assertAlmostEqual(got.pitch, orig.pitch, places=4)
            self.assertAlmostEqual(got.yaw, orig.yaw, places=4)
            self.assertAlmostEqual(got.roll, orig.roll, places=4)
            assert orig.lens_scale is not None and got.lens_scale is not None
            self.assertAlmostEqual(got.lens_scale, orig.lens_scale, places=5)

    def test_baked_and_cuts_export_and_file_roundtrip(self):
        project = Project(
            name="Baked Test",
            interpolation="linear",
            keyframes=[
                Keyframe(0.0, 0.0, 0.0, 50.0, 0.0, 0.0, 0.0, lens_scale=_lens_for_hfov(90.0)),
                Keyframe(1.0, 100.0, 50.0, 70.0, 10.0, 45.0, -5.0, lens_scale=_lens_for_hfov(60.0)),
            ],
        )
        with tempfile.TemporaryDirectory() as td:
            out_path = Path(td) / "shot_camera.xml"
            warnings = camera_export.export_hlae_xml(project, out_path, fps=10.0, baked=True)
            self.assertTrue(out_path.is_file())
            self.assertTrue(any("authored keys" in w for w in warnings))
            # Atomic publish_new must refuse to overwrite an existing file.
            with self.assertRaises(FileExistsError):
                camera_export.export_hlae_xml(project, out_path, fps=10.0, baked=True)

            loaded = camera_export.import_hlae_xml(out_path)
            self.assertEqual(loaded.name, "shot_camera")
            self.assertEqual(loaded.interpolation, "linear")
            self.assertEqual(len(loaded.keyframes), 11)
            self.assertAlmostEqual(loaded.keyframes[0].time, 0.0, places=5)
            self.assertAlmostEqual(loaded.keyframes[-1].time, 1.0, places=5)
            self.assertAlmostEqual(loaded.keyframes[5].x, 50.0, places=3)

        # Multi-camera cuts automatically bake frames even when baked=False.
        cut_project = Project(
            name="Cut Shot",
            keyframes=[
                Keyframe(0.0, 0.0, 0.0, 10.0, 0.0, 0.0, 0.0, lens_scale=_lens_for_hfov(90.0)),
                Keyframe(1.0, 50.0, 0.0, 10.0, 0.0, 10.0, 0.0, lens_scale=_lens_for_hfov(90.0)),
            ],
            cameras=[
                ShotCamera(0, "Cam A"),
                ShotCamera(1, "Cam B", [
                    Keyframe(0.0, 500.0, 100.0, 20.0, 5.0, 180.0, 0.0, lens_scale=_lens_for_hfov(80.0)),
                    Keyframe(1.0, 550.0, 100.0, 20.0, 5.0, 170.0, 0.0, lens_scale=_lens_for_hfov(80.0)),
                ]),
            ],
            camera_cuts=[
                CameraCut(0, 0.0, 0.5),
                CameraCut(1, 0.5, 0.5),
            ],
        )
        cut_xml, _ = camera_export.build_hlae_xml(cut_project, fps=10.0, baked=False)
        cut_imported = camera_export.import_hlae_xml(cut_xml)
        self.assertEqual(len(cut_imported.keyframes), 11)
        self.assertLess(cut_imported.keyframes[0].x, 100.0)
        self.assertGreater(cut_imported.keyframes[-1].x, 450.0)

    def test_quaternion_import_matches_angle_vectors_including_gimbal_lock(self):
        cases = [
            (0.0, 0.0, 0.0),
            (15.0, 60.0, -12.0),
            (-35.0, -135.0, 25.0),
            (89.9999, 40.0, 15.0),
            (-89.9999, -20.0, 30.0),
            (90.0, 35.0, 10.0),
            (-90.0, -50.0, 20.0),
        ]
        point_lines = []
        for idx, (pitch, yaw, roll) in enumerate(cases):
            qw, qx, qy, qz = _quat_from_source_angles(pitch, yaw, roll)
            # Supply misleading rx/ry/rz too to confirm quaternion takes precedence.
            point_lines.append(
                f'    <p t="{10.0 + idx * 0.5}" x="{idx * 10}" y="0" z="0" '
                f'rx="99" ry="99" rz="99" qw="{qw:.12f}" qx="{qx:.12f}" qy="{qy:.12f}" qz="{qz:.12f}" fov="100" />'
            )
        xml_text = (
            '<?xml version="1.0" encoding="utf-8"?>\n'
            '<campath positionInterp="linear">\n'
            '  <points>\n'
            + "\n".join(point_lines)
            + '\n  </points>\n</campath>\n'
        )
        project = camera_export.import_hlae_xml(xml_text)
        self.assertEqual(len(project.keyframes), len(cases))
        # Verify timestamps rebased cleanly to start at 0.0.
        self.assertAlmostEqual(project.keyframes[0].time, 0.0, places=6)
        self.assertAlmostEqual(project.keyframes[1].time, 0.5, places=6)

        for (pitch, yaw, roll), kf in zip(cases, project.keyframes):
            exp_f, exp_r, exp_u = camera_export.angle_vectors(pitch, yaw, roll)
            got_f, got_r, got_u = camera_export.angle_vectors(kf.pitch, kf.yaw, kf.roll)
            for exp_vec, got_vec in ((exp_f, got_f), (exp_r, got_r), (exp_u, got_u)):
                for a, b in zip(exp_vec, got_vec):
                    self.assertAlmostEqual(a, b, places=3, msg=f"mismatch for {(pitch, yaw, roll)}")

    def test_fov_lens_scale_accuracy_and_duplicate_timestamp_dedup(self):
        xml_text = """<?xml version="1.0" encoding="utf-8"?>
<campath>
  <points>
    <p t="5.0" x="1" y="2" z="3" rx="0" ry="0" rz="0" fov="90" />
    <p t="5.0" x="10" y="20" z="30" rx="0" ry="0" rz="0" fov="106.260205" />
    <p t="7.5" x="40" y="50" z="60" rx="1" ry="2" rz="3" fov="60" />
  </points>
</campath>
"""
        aspect = 16.0 / 9.0
        project = camera_export.import_hlae_xml(xml_text, aspect_ratio=aspect)
        self.assertEqual(len(project.keyframes), 2)
        self.assertAlmostEqual(project.keyframes[0].time, 0.0, places=6)
        self.assertAlmostEqual(project.keyframes[0].x, 10.0, places=5)
        assert project.keyframes[0].lens_scale is not None
        self.assertAlmostEqual(project.keyframes[0].lens_scale, 0.75, places=5)
        self.assertAlmostEqual(project.keyframes[1].time, 2.5, places=6)
        assert project.keyframes[1].lens_scale is not None
        self.assertAlmostEqual(
            project.keyframes[1].lens_scale,
            math.tan(math.radians(60.0) / 2.0) / aspect,
            places=6,
        )

    def test_rejects_xxe_oversize_and_malformed_xml(self):
        xxe_doctype = '<?xml version="1.0"?><!DOCTYPE campath [<!ENTITY xxe SYSTEM "file:///etc/passwd">]><campath><points><p t="0" /></points></campath>'
        with self.assertRaisesRegex(ValueError, "DOCTYPE|ENTITY"):
            camera_export.import_hlae_xml(xxe_doctype)

        xxe_entity = '<campath><!ENTITY bad "x"><points><p t="0" /></points></campath>'
        with self.assertRaisesRegex(ValueError, "DOCTYPE|ENTITY"):
            camera_export.import_hlae_xml(xxe_entity)

        valid = '<campath><points><p t="0" x="0" y="0" z="0" rx="0" ry="0" rz="0" fov="90" /></points></campath>'
        with self.assertRaisesRegex(ValueError, "byte limit"):
            camera_export.import_hlae_xml(valid, max_bytes=16)

        bad_cases = [
            "not xml at all",
            "<notcampath><points><p t='0' /></points></campath>",
            "<campath></campath>",
            "<campath><points></points></campath>",
            "<campath><points><p x='1' /></points></campath>",
            "<campath><points><p t='nan' x='0' /></points></campath>",
            "<campath><points><p t='0' x='inf' /></points></campath>",
            "<campath><points><p t='0' fov='180' /></points></campath>",
            "<campath><points><p t='0' fov='0.5' /></points></campath>",
            "<campath><points><p t='0' qw='0' qx='0' qy='0' qz='0' /></points></campath>",
            "<campath><points><p t='0' qw='1' qx='0' /></points></campath>",
        ]
        for bad in bad_cases:
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    camera_export.import_hlae_xml(bad)


if __name__ == "__main__":
    unittest.main()
