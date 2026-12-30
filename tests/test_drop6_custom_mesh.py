"""Drop 6 Track A tests: C6-2 Custom .glb/.obj Mesh Loader & Wire + C6-3 3D Text & UI."""
from __future__ import annotations

import json
from pathlib import Path
import struct
import tempfile
import unittest

from dolly import (
    custom_mesh,
    custom_mesh_wire,
    editor_dispatch,
    editor_wire,
    native_bridge,
    object_library,
    object_model,
    object_picker,
    object_wire,
    path,
)


def _make_valid_glb_bytes() -> bytes:
    positions = struct.pack(
        "<12f",
        -10.0, 0.0, -10.0,
        10.0, 0.0, -10.0,
        10.0, 20.0, 10.0,
        -10.0, 20.0, 10.0,
    )
    indices = struct.pack("<6H", 0, 1, 2, 0, 2, 3)
    bin_chunk = positions + indices
    while len(bin_chunk) % 4:
        bin_chunk += b"\x00"
    doc = {
        "asset": {"version": "2.0"},
        "buffers": [{"byteLength": len(bin_chunk)}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": 0, "byteLength": len(positions)},
            {"buffer": 0, "byteOffset": len(positions), "byteLength": len(indices)},
        ],
        "accessors": [
            {
                "bufferView": 0,
                "componentType": 5126,
                "count": 4,
                "type": "VEC3",
                "min": [-10.0, 0.0, -10.0],
                "max": [10.0, 20.0, 10.0],
            },
            {
                "bufferView": 1,
                "componentType": 5123,
                "count": 6,
                "type": "SCALAR",
            },
        ],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
    }
    json_chunk = json.dumps(doc).encode("utf-8")
    while len(json_chunk) % 4:
        json_chunk += b" "
    total_len = 12 + 8 + len(json_chunk) + 8 + len(bin_chunk)
    return (
        struct.pack("<4sII", b"glTF", 2, total_len)
        + struct.pack("<II", len(json_chunk), 0x4E4F534A)
        + json_chunk
        + struct.pack("<II", len(bin_chunk), 0x004E4942)
        + bin_chunk
    )


class _RecordingMapping:
    """In-memory mapping that records the order of slice writes for publish-order proofs."""

    def __init__(self, size: int):
        self.buf = bytearray(size)
        self.write_offsets: list[int] = []

    def __len__(self) -> int:
        return len(self.buf)

    def __getitem__(self, key):
        return bytes(self.buf[key])

    def __setitem__(self, key, value):
        if isinstance(key, slice):
            self.write_offsets.append(int(key.start or 0))
        self.buf[key] = value

    def close(self) -> None:
        pass


class _StubVar:
    def __init__(self, val=""):
        self.val = val

    def set(self, v):
        self.val = v

    def get(self):
        return self.val


class _FakeDispatchApp:
    def __init__(self):
        self.project = path.Project(name="Drop6Test")
        self.status_text = _StubVar()
        self._scene_selected = -1
        self.busy = False
        self.imported_calls = []

    def _mark_dirty(self):
        pass

    def _refresh_objects(self):
        pass

    def _scene_import_custom_mesh(self, *, place_after=False, position=None, angles=None):
        self.imported_calls.append((place_after, position, angles))


class TestDrop6CustomMesh(unittest.TestCase):
    def test_wire_constants_and_cpp_parity(self):
        self.assertEqual(custom_mesh_wire.HEADER.size, 32)
        self.assertEqual(custom_mesh_wire.ROW.size, 320)
        self.assertEqual(custom_mesh_wire.BLOCK_BYTES, 20512)
        self.assertEqual(custom_mesh_wire.OFFSET, 2342912)
        self.assertEqual(object_wire.SCENE_CUSTOM_MESH_OFFSET, 2342912)
        self.assertEqual(object_wire.SCENE_CUSTOM_MESH_MAPPING_BYTES, 2375680)
        self.assertEqual(native_bridge.MAPPING_BYTES, 2531328)
        self.assertEqual(editor_wire.LAST_ACTION, 284)
        self.assertEqual(object_library.OBJECT_IDS[17], "custom_mesh")
        self.assertEqual(object_library.OBJECT_IDS[18], "text3d")
        self.assertEqual(len(object_library.OBJECTS), 19)

        root = Path(__file__).resolve().parents[1]
        proto = (root / "native" / "include" / "dolly_protocol.hpp").read_text(encoding="utf-8")
        editor = (root / "native" / "include" / "dolly_editor.hpp").read_text(encoding="utf-8")
        sandbox = (root / "native" / "include" / "dolly_scene_sandbox.hpp").read_text(encoding="utf-8")
        self.assertIn("kMappingBytes == 2531328", proto)
        self.assertIn("kEditorActionLast) == 284", editor)
        self.assertIn("kLibraryCount = 19", sandbox)
        self.assertIn("kRowCustomMesh = 1u << 26", sandbox)

    def test_dlymsh01_pack_unpack_roundtrip(self):
        proj = path.Project(name="MeshWire")
        proj = object_picker.place_custom_mesh(
            proj, "C:/meshes/trophy.glb", [10.0, 20.0, 30.0], name="Trophy",
            shader="lit_pbr", unlit=False,
        )
        proj = object_picker.set_properties(
            proj, 0, color=[0.9, 0.7, 0.2], mesh_emissive_color=[1.0, 0.5, 0.1],
            mesh_emissive=2.5, mesh_roughness=0.25, mesh_metallic=0.8, mesh_outline=1.2,
        )
        proj = object_picker.place_text3d(
            proj, "DEADLOCK", [50.0, 0.0, 40.0], font="Impact", size=48.0,
            extrude=8.0, bevel=1.2, shader="unlit", unlit=True,
        )

        raw = custom_mesh_wire.pack_custom_meshes(proj.objects, sequence=4)
        self.assertEqual(len(raw), 20512)
        parsed = custom_mesh_wire.unpack_custom_meshes(raw)
        self.assertIsNotNone(parsed)
        self.assertEqual(parsed["sequence"], 4)
        self.assertEqual(parsed["count"], 2)

        r0, r1 = parsed["rows"]
        self.assertEqual(r0["mesh_kind"], custom_mesh_wire.MESH_KIND_FILE)
        self.assertEqual(r0["shader_mode"], "lit_pbr")
        self.assertFalse(r0["unlit_override"])
        self.assertTrue(r0["cast_fog_occlusion"])
        self.assertAlmostEqual(r0["roughness"], 0.25, places=4)
        self.assertAlmostEqual(r0["metallic"], 0.8, places=4)
        self.assertAlmostEqual(r0["emissive_intensity"], 2.5, places=4)
        self.assertEqual(r0["source_text_or_path"], "C:/meshes/trophy.glb")

        self.assertEqual(r1["mesh_kind"], custom_mesh_wire.MESH_KIND_TEXT3D)
        self.assertEqual(r1["shader_mode"], "unlit")
        self.assertTrue(r1["unlit_override"])
        self.assertEqual(r1["font_name"], "Impact")
        self.assertEqual(r1["source_text_or_path"], "DEADLOCK")
        self.assertAlmostEqual(r1["text_size"], 48.0, places=3)
        self.assertAlmostEqual(r1["text_extrude"], 8.0, places=3)
        self.assertAlmostEqual(r1["text_bevel"], 1.2, places=3)

        # Sandbox row flags carry bit 26 for custom meshes
        sandbox_raw = object_wire.pack_sandbox(4, proj.objects, active=True)
        sandbox_dec = object_wire.unpack_sandbox(sandbox_raw)
        for row in sandbox_dec["objects"]:
            self.assertTrue(row["flags"] & object_wire.SCENE_SANDBOX_ROW_FLAG_CUSTOM_MESH)

    def test_schema_v32_gating_and_default_omission(self):
        # Plain project stays <= v31
        plain = path.Project(name="Legacy")
        plain_dict = plain.to_dict()
        self.assertLessEqual(plain_dict["version"], path.TIER1_CRAFT_FORMAT_VERSION)

        # Adding a custom mesh bumps to v32 and omits untouched defaults
        cm_proj = object_picker.place_text3d(plain, "HELLO", [0.0, 0.0, 10.0])
        cm_dict = cm_proj.to_dict()
        self.assertEqual(cm_dict["version"], path.CUSTOM_MESH_FORMAT_VERSION)
        self.assertEqual(cm_dict["version"], 32)
        obj_dict = cm_dict["objects"][0]
        self.assertEqual(obj_dict["text3d_content"], "HELLO")
        self.assertNotIn("mesh_shader", obj_dict)
        self.assertNotIn("mesh_unlit", obj_dict)
        self.assertNotIn("mesh_emissive", obj_dict)
        self.assertNotIn("mesh_roughness", obj_dict)
        self.assertNotIn("text3d_font", obj_dict)

        reloaded = path.Project.from_dict(cm_dict)
        self.assertEqual(len(reloaded.objects), 1)
        self.assertTrue(reloaded.objects[0].is_text3d)
        self.assertEqual(reloaded.objects[0].text3d_content, "HELLO")

    def test_glb_obj_inspector_security_and_thumbnail_catalog(self):
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            glb_path = tdir / "cube.glb"
            glb_path.write_bytes(_make_valid_glb_bytes())

            obj_path = tdir / "quad.obj"
            obj_path.write_text(
                "v 0 0 0\nv 10 0 0\nv 10 10 0\nv 0 10 0\nf 1 2 3 4\n",
                encoding="utf-8",
            )

            glb_info = custom_mesh.inspect_mesh(glb_path)
            self.assertEqual(glb_info.fmt, "glb")
            self.assertEqual(glb_info.vertex_count, 4)
            self.assertEqual(glb_info.triangle_count, 2)

            obj_info = custom_mesh.inspect_mesh(obj_path)
            self.assertEqual(obj_info.fmt, "obj")
            self.assertEqual(obj_info.vertex_count, 4)
            self.assertEqual(obj_info.triangle_count, 2)

            # Security rejections (traversal, bad ext, UNC, Windows device/extended paths)
            with self.assertRaises(ValueError):
                custom_mesh.inspect_mesh(str(tdir / ".." / "cube.glb"))
            for unsafe_path in (
                r"\\server\share\x.glb",
                "//server/share/x.glb",
                r"\\?\C:\x.glb",
                r"\\.\pipe\x.glb",
                r"\\.\C:\x.obj",
                r"\/server/share/x.glb",
                "C:/meshes/bad\0name.glb",
            ):
                with self.assertRaises(ValueError, msg=f"validate_mesh_path allowed {unsafe_path!r}"):
                    custom_mesh.validate_mesh_path(unsafe_path)
                obj = object_model.PlacedObject(
                    library_id=object_library.CUSTOM_MESH_ID,
                    kind="custom_mesh",
                    mesh_path=unsafe_path,
                )
                with self.assertRaises(ValueError, msg=f"PlacedObject.validate allowed {unsafe_path!r}"):
                    obj.validate()
            bad_ext = tdir / "bad.exe"
            bad_ext.write_bytes(b"MZ1234")
            with self.assertRaises(ValueError):
                custom_mesh.inspect_mesh(bad_ext)
            bad_glb = tdir / "corrupt.glb"
            bad_glb.write_bytes(b"NOPE" + b"\x00" * 32)
            with self.assertRaises(ValueError):
                custom_mesh.inspect_mesh(bad_glb)
            bad_obj = tdir / "binary.obj"
            bad_obj.write_bytes(b"\x00\x01\x02\x03")
            with self.assertRaises(ValueError):
                custom_mesh.inspect_mesh(bad_obj)

            # Thumbnail + catalog + .idx persistence
            cache_dir = tdir / "cache"
            entry = custom_mesh.import_mesh(glb_path, cache_dir=cache_dir, name="My Cube")
            self.assertEqual(entry.name, "My Cube")
            thumb = custom_mesh.thumbnail_abs_path(entry, cache_dir=cache_dir)
            self.assertIsNotNone(thumb)
            png = thumb.read_bytes()
            self.assertTrue(png.startswith(b"\x89PNG\r\n\x1a\n"))
            self.assertIn(b"IHDR", png)
            self.assertIn(b"IDAT", png)
            self.assertIn(b"IEND", png)

            listed = custom_mesh.list_catalog(cache_dir=cache_dir)
            self.assertEqual(len(listed), 1)
            self.assertEqual(listed[0].id, entry.id)
            idx_text = custom_mesh.catalog_idx_path(cache_dir).read_text(encoding="utf-8")
            self.assertIn("# DLYCMIDX1", idx_text)
            self.assertIn("My Cube", idx_text)

            self.assertTrue(custom_mesh.remove_entry(entry.id, cache_dir=cache_dir))
            self.assertEqual(custom_mesh.list_catalog(cache_dir=cache_dir), [])

    def test_editor_dispatch_actions_272_and_273(self):
        app = _FakeDispatchApp()
        published = []
        publish = lambda: published.append(True)

        # Action 272 value=0 invokes desktop importer callback
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_place_mesh", "value": 0, "pose": [10, 20, 30, 0, 0, 0, 0]},
            None,
            publish=publish,
        )
        self.assertEqual(len(app.imported_calls), 1)

        # Action 272 value=1 places default 3D Text
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_place_mesh", "value": 1, "pose": [100, 200, 50, 0, 90, 0, 0]},
            None,
            publish=publish,
        )
        self.assertEqual(len(app.project.objects), 1)
        self.assertTrue(app.project.objects[0].is_text3d)
        self.assertEqual(app.project.objects[0].text3d_content, "DOLLY")

        # Action 273 op=0 shader mode & unlit
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_mesh_look", "value": 0, "pose": [0, 2, 1, 0, 0, 0, 0]},
            None,
            publish=publish,
        )
        self.assertEqual(app.project.objects[0].mesh_shader, "unlit")
        self.assertTrue(app.project.objects[0].mesh_unlit)

        # Action 273 op=1 emissive color & intensity
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_mesh_look", "value": 0, "pose": [1, 0.2, 0.8, 1.0, 3.5, 0, 0]},
            None,
            publish=publish,
        )
        self.assertAlmostEqual(app.project.objects[0].mesh_emissive, 3.5, places=3)
        self.assertAlmostEqual(app.project.objects[0].mesh_emissive_color[1], 0.8, places=3)

        # Action 273 op=2 roughness/metallic/outline
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_mesh_look", "value": 0, "pose": [2, 0.3, 0.9, 1.5, 0, 0, 0]},
            None,
            publish=publish,
        )
        self.assertAlmostEqual(app.project.objects[0].mesh_roughness, 0.3, places=3)
        self.assertAlmostEqual(app.project.objects[0].mesh_metallic, 0.9, places=3)
        self.assertAlmostEqual(app.project.objects[0].mesh_outline, 1.5, places=3)

        # Action 273 op=3 text3d size/extrude/bevel/font
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_mesh_look", "value": 0, "pose": [3, 64.0, 10.0, 1.5, 2, 0, 0]},
            None,
            publish=publish,
        )
        self.assertAlmostEqual(app.project.objects[0].text3d_size, 64.0, places=3)
        self.assertEqual(app.project.objects[0].text3d_font, "Impact")

        # Action 273 op=4 text3d content replace chunks
        raw = b"DROP SIX!\x00".ljust(24, b"\x00")
        words = [float(int.from_bytes(raw[i:i + 4], "little")) for i in range(0, 24, 4)]
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_mesh_look", "value": 0, "pose": [4.0, *words]},
            None,
            publish=publish,
        )
        self.assertEqual(app.project.objects[0].text3d_content, "DROP SIX!")

    def test_native_bridge_publishes_dlymsh01_before_dlyscn01(self):
        backing = bytearray(native_bridge.MAPPING_BYTES)
        bridge = native_bridge.NativeBridge.create(
            mapping_factory=lambda _name, _size: backing,
            start_heartbeat=False,
        )
        try:
            proj = path.Project(name="OrderProof")
            proj = object_picker.place_text3d(proj, "FIRST", [1.0, 2.0, 3.0])
            published_offsets: list[int] = []
            orig_publish = bridge._publish_block

            def _tracked(offset, seq_attr, builder):
                published_offsets.append(offset)
                return orig_publish(offset, seq_attr, builder)

            bridge._publish_block = _tracked
            bridge.configure_scene_sandbox(proj.objects, active=True)

            msh_idx = published_offsets.index(custom_mesh_wire.OFFSET)
            scn_idx = published_offsets.index(object_wire.SCENE_SANDBOX_OFFSET)
            self.assertLess(msh_idx, scn_idx, "DLYMSH01 must publish BEFORE DLYSCN01")

            decoded = custom_mesh_wire.unpack_custom_meshes(
                bytes(backing[custom_mesh_wire.OFFSET:custom_mesh_wire.OFFSET + custom_mesh_wire.BLOCK_BYTES])
            )
            self.assertIsNotNone(decoded)
            self.assertEqual(decoded["count"], 1)
            self.assertEqual(decoded["rows"][0]["source_text_or_path"], "FIRST")
        finally:
            bridge.close()

    def test_deep_path_staging_and_draco_rejection(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            deep = root / ("nested_export_folder_" * 8)
            deep.mkdir(parents=True, exist_ok=True)
            glb = deep / "deep_cube.glb"
            glb.write_bytes(_make_valid_glb_bytes())
            self.assertGreater(len(str(glb).encode("utf-8")), custom_mesh.MAX_PATH_UTF8)

            cache_dir = root / "cache"
            entry = custom_mesh.import_mesh(glb, cache_dir=cache_dir)
            self.assertLessEqual(len(entry.path.encode("utf-8")), custom_mesh.MAX_PATH_UTF8)
            self.assertTrue(Path(entry.path).is_file())

            # Draco-compressed GLB returns a clear actionable error
            doc = {
                "asset": {"version": "2.0"},
                "extensionsRequired": ["KHR_draco_mesh_compression"],
                "meshes": [],
            }
            jraw = json.dumps(doc).encode("utf-8")
            jraw += b" " * ((4 - len(jraw) % 4) % 4)
            draco_glb = (
                struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(jraw))
                + struct.pack("<II", len(jraw), 0x4E4F534A)
                + jraw
            )
            draco_path = root / "draco.glb"
            draco_path.write_bytes(draco_glb)
            with self.assertRaisesRegex(ValueError, "Draco"):
                custom_mesh.inspect_mesh(draco_path)


if __name__ == "__main__":
    unittest.main()
