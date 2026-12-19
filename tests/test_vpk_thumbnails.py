"""Lazy offline thumbnails: valid PNGs, stable paths, atomic cache and light tiles."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import binascii
import os
from pathlib import Path, PurePosixPath
import struct
import tempfile
import unittest
from unittest.mock import patch
import zlib

from dolly import vpk_models, vpk_thumbnails


def _synthetic_mbuf() -> bytes:
    """A shaded cube encoded exactly like a stock Format A MBUF block."""
    positions = (
        ((-1, -1, 2), (1, -1, 2), (1, 1, 2), (-1, 1, 2)),
        ((-1, -1, 0), (-1, 1, 0), (1, 1, 0), (1, -1, 0)),
        ((-1, -1, 0), (1, -1, 0), (1, -1, 2), (-1, -1, 2)),
        ((1, -1, 0), (1, 1, 0), (1, 1, 2), (1, -1, 2)),
        ((1, 1, 0), (-1, 1, 0), (-1, 1, 2), (1, 1, 2)),
        ((-1, 1, 0), (-1, -1, 0), (-1, -1, 2), (-1, 1, 2)),
    )
    normals = ((0, 0, 1), (0, 0, -1), (0, -1, 0),
               (1, 0, 0), (0, 1, 0), (-1, 0, 0))
    vertices = []
    indices = []
    for face, corners in enumerate(positions):
        base = len(vertices)
        for corner in corners:
            vertices.append((*corner, *normals[face]))
        indices.extend((base, base + 1, base + 2, base, base + 2, base + 3))
    stride = 24
    vertex_data = b"".join(struct.pack("<6f", *vertex) for vertex in vertices)
    index_data = b"".join(struct.pack("<H", index) for index in indices)
    index_header = 160 + len(vertex_data)
    total = index_header + 24 + len(index_data)
    block = bytearray(total)
    struct.pack_into("<IIII", block, 0, 16, 1, index_header - 8, 1)
    struct.pack_into("<IiIIII", block, 16, len(vertices),
                     stride | 0x04000000, 24, 2, 128, len(vertex_data))
    for offset, name, field in ((48, b"POSITION", 0), (104, b"NORMAL", 12)):
        block[offset:offset + len(name)] = name
        struct.pack_into("<iIi", block, offset + 32, 0, 6, field)
    block[160:160 + len(vertex_data)] = vertex_data
    struct.pack_into("<IiIIII", block, index_header, len(indices),
                     2 | 0x04000000, 24, 0, 8, len(index_data))
    block[index_header + 24:index_header + 24 + len(index_data)] = index_data
    return bytes(block)


def _synthetic_resource() -> bytes:
    payload = _synthetic_mbuf()
    header = 16 + 12
    data = bytearray(header + 8)
    start = (header + 8 + 15) & ~15
    data.extend(bytes(start - len(data)))
    entry = 16
    struct.pack_into("<III", data, entry, 0x4655424D, start - (entry + 4),
                     len(payload))  # "MBUF"
    data.extend(payload)
    struct.pack_into("<IHHII", data, 0, len(data), 12, 1, 8, 1)
    return bytes(data)


def _synthetic_vpk(path: Path, model: str, payload: bytes) -> Path:
    pure = PurePosixPath(model)
    extension = pure.suffix[1:]
    name = pure.name[:-(len(extension) + 1)]
    directory = str(pure.parent)
    tree = bytearray()
    tree += extension.encode() + b"\0" + directory.encode() + b"\0" + name.encode() + b"\0"
    tree += struct.pack("<IHHIIH", binascii.crc32(payload) & 0xFFFFFFFF,
                        0, 0x7FFF, 0, len(payload), 0xFFFF)
    tree += b"\0\0\0"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(struct.pack("<III", 0x55AA1234, 1, len(tree)) + tree + payload)
    return path



def png_size(data: bytes) -> tuple[int, int]:
    if not data.startswith(vpk_thumbnails.PNG_SIGNATURE):
        raise ValueError("not a PNG")
    length = struct.unpack_from(">I", data, 8)[0]
    kind = data[12:16]
    if kind != b"IHDR" or length != 13:
        raise ValueError("missing IHDR")
    width, height = struct.unpack_from(">II", data, 16)
    return width, height


def png_pixels(data: bytes) -> bytes:
    """Decode the single IDAT of our own 8-bit RGBA PNGs."""
    position = 8
    raw = b""
    while position < len(data):
        length = struct.unpack_from(">I", data, position)[0]
        kind = data[position + 4:position + 8]
        body = data[position + 8:position + 8 + length]
        if kind == b"IDAT":
            raw += zlib.decompress(body)
        position += 12 + length
    stride = vpk_thumbnails.THUMB_SIZE * 4 + 1
    rows = [raw[index + 1:index + stride] for index in range(0, len(raw), stride)]
    return b"".join(rows)


class ThumbnailRenderTests(unittest.TestCase):
    def test_model_thumbnail_is_a_96px_rgba_png(self):
        data = vpk_thumbnails.render_model_thumbnail(
            "models/props_street/barrel_01.vmdl_c", "Street")
        self.assertEqual(png_size(data), (96, 96))
        pixels = png_pixels(data)
        self.assertEqual(len(pixels), 96 * 96 * 4)
        self.assertTrue(any(pixel for pixel in pixels[3::4]))

    def test_every_category_renders_a_distinct_deterministic_tile(self):
        seen = set()
        for category in vpk_models.CATEGORIES:
            first = vpk_thumbnails.render_model_thumbnail(
                f"models/props_street/{category.lower()}_01.vmdl_c", category)
            second = vpk_thumbnails.render_model_thumbnail(
                f"models/props_street/{category.lower()}_01.vmdl_c", category)
            self.assertEqual(first, second)
            self.assertEqual(png_size(first), (96, 96))
            seen.add(first)
        self.assertEqual(len(seen), len(vpk_models.CATEGORIES))

    def test_all_five_light_types_render(self):
        seen = set()
        for light_type in vpk_thumbnails.LIGHT_TYPES:
            data = vpk_thumbnails.render_light_thumbnail(light_type)
            self.assertEqual(png_size(data), (96, 96))
            self.assertTrue(any(pixel for pixel in png_pixels(data)[3::4]))
            seen.add(data)
        self.assertEqual(len(seen), len(vpk_thumbnails.LIGHT_TYPES))
        with self.assertRaises(ValueError):
            vpk_thumbnails.render_light_thumbnail("lantern")

    def test_textual_kv3_bounds_are_used_and_bad_data_falls_back(self):
        payload = (b"<!-- kv3 -->\nm_vMinBounds: [ -10.0, -20.0, 0.0 ]\n"
                   b"m_vMaxBounds: [ 30.0, 40.0, 100.0 ]\n")
        self.assertEqual(vpk_thumbnails.model_bounds(payload), (40.0, 60.0, 100.0))
        self.assertIsNone(vpk_thumbnails.model_bounds(b"\x00\x01binary"))
        self.assertIsNone(vpk_thumbnails.model_bounds(
            b"m_vMinBounds: [ 0, 0, 0 ]\nm_vMaxBounds: [ 0, 0, 0 ]"))
        bounded = vpk_thumbnails.render_model_thumbnail(
            "models/props_street/barrel_01.vmdl_c", "Street", payload=payload)
        self.assertEqual(png_size(bounded), (96, 96))
        self.assertNotEqual(bounded, vpk_thumbnails.render_model_thumbnail(
            "models/props_street/barrel_01.vmdl_c", "Street"))

    def test_paths_match_the_catalog_index(self):
        model = "models/props_street/barrel_01.vmdl_c"
        with tempfile.TemporaryDirectory() as temp:
            path = vpk_thumbnails.thumbnail_path(model, temp)
            self.assertEqual(path.relative_to(temp).as_posix(), vpk_models.thumb_relpath(model))
            light = vpk_thumbnails.light_thumbnail_path("spot", temp)
            self.assertEqual(light.name, "spot.png")
            self.assertEqual(light.parent.name, "lights")
            with self.assertRaises(ValueError):
                vpk_thumbnails.light_thumbnail_path("lantern", temp)


class ThumbnailCacheTests(unittest.TestCase):
    def test_ensure_writes_once_and_is_idempotent(self):
        model = "models/props_street/citi_crate_01.vmdl_c"
        with tempfile.TemporaryDirectory() as temp:
            path = vpk_thumbnails.ensure_thumbnail(model, "Street", cache_dir=temp)
            self.assertTrue(path.is_file())
            self.assertEqual(png_size(path.read_bytes()), (96, 96))
            stamp = path.stat().st_mtime_ns
            again = vpk_thumbnails.ensure_thumbnail(model, "Street", cache_dir=temp)
            self.assertEqual(again, path)
            self.assertEqual(again.stat().st_mtime_ns, stamp)
            leftovers = list(path.parent.glob("*.tmp"))
            self.assertEqual(leftovers, [])

    def test_concurrent_ensure_leaves_one_valid_png(self):
        model = "models/props_street/bin.vmdl_c"
        with tempfile.TemporaryDirectory() as temp:
            with ThreadPoolExecutor(max_workers=4) as pool:
                paths = list(pool.map(
                    lambda _index: vpk_thumbnails.ensure_thumbnail(model, "Street", cache_dir=temp),
                    range(4)))
            self.assertEqual(len({str(path) for path in paths}), 1)
            self.assertEqual(png_size(paths[0].read_bytes()), (96, 96))
            self.assertEqual(list(paths[0].parent.glob("*.tmp")), [])

    def test_light_tiles_are_cached(self):
        with tempfile.TemporaryDirectory() as temp:
            for light_type in vpk_thumbnails.LIGHT_TYPES:
                path = vpk_thumbnails.ensure_light_thumbnail(light_type, cache_dir=temp)
                self.assertTrue(path.is_file())
                self.assertEqual(png_size(path.read_bytes()), (96, 96))

    def test_thumbnail_folder_is_bounded_and_keeps_light_tiles(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            folder = root / "thumbs"
            folder.mkdir(parents=True)
            vpk_thumbnails.ensure_model_thumbnail_version(temp)
            for index in range(4):
                stale = folder / f"stale{index}.png"
                stale.write_bytes(b"old")
                os.utime(stale, ns=(1_000_000 + index, 1_000_000 + index))
            light = vpk_thumbnails.ensure_light_thumbnail("spot", cache_dir=temp)
            with patch.object(vpk_thumbnails, "MAX_CACHED_THUMBNAILS", 2):
                fresh = vpk_thumbnails.ensure_thumbnail(
                    "models/props_street/bin.vmdl_c", "Street", cache_dir=temp)
            self.assertTrue(fresh.is_file())
            self.assertTrue(light.is_file())
            remaining = sorted(path.name for path in folder.glob("*.png"))
            self.assertEqual(len(remaining), 2)
            self.assertIn(fresh.name, remaining)

    def test_background_queue_renders_without_blocking(self):
        rows = [vpk_models.ModelRow(0, "Street", False, "Barrel", "models/props_street/barrel_01.vmdl_c",
                                    vpk_models.thumb_relpath("models/props_street/barrel_01.vmdl_c")),
                vpk_models.ModelRow(1, "Foliage", False, "Fir", "models/foliage/fir_tree_01.vmdl_c",
                                    vpk_models.thumb_relpath("models/foliage/fir_tree_01.vmdl_c"))]
        with tempfile.TemporaryDirectory() as temp:
            queue = vpk_thumbnails.ThumbnailQueue(cache_dir=temp)
            try:
                self.assertEqual(queue.request(rows), 2)
                self.assertFalse(queue.submit(rows[0].model, rows[0].category))
                self.assertTrue(queue.submit_light("spot"))
                self.assertTrue(queue.wait_idle(10.0))
                for row in rows:
                    self.assertTrue(vpk_thumbnails.thumbnail_path(row.model, temp).is_file())
                self.assertTrue(vpk_thumbnails.light_thumbnail_path("spot", temp).is_file())
            finally:
                queue.close()

    def test_native_renderer_draws_a_real_mesh(self):
        if vpk_thumbnails._native_renderer() is None:
            self.skipTest("DollyNative.dll is not available in this build")
        model = "models/props_street/citi_crate_01.vmdl_c"
        rendered = vpk_thumbnails.render_model_thumbnail(
            model, "Street", payload=_synthetic_resource())
        fallback = vpk_thumbnails.render_model_thumbnail(model, "Street")
        self.assertEqual(png_size(rendered), (96, 96))
        self.assertNotEqual(rendered, fallback)
        pixels = png_pixels(rendered)
        opaque = [pixels[index:index + 3] for index in range(0, len(pixels), 4)
                  if pixels[index + 3] > 128]
        self.assertGreater(len(opaque), 1000)
        # Flat #17171A card background (1 color) plus shaded synthetic cube faces & AA edges.
        self.assertEqual(pixels[:4], bytes((23, 23, 26, 255)))
        self.assertGreater(len(set(opaque)), 10)

    def test_meshless_payload_uses_the_deterministic_fallback(self):
        model = "models/props_street/bin.vmdl_c"
        self.assertEqual(
            vpk_thumbnails.render_model_thumbnail(model, "Street", payload=b"not a model"),
            vpk_thumbnails.render_model_thumbnail(model, "Street"))

    def test_version_stamp_clears_only_stale_model_tiles(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp) / "thumbs"
            (folder / "lights").mkdir(parents=True)
            stale = folder / "old.png"
            stale.write_bytes(b"old purple cube")
            light = folder / "lights" / "spot.png"
            light.write_bytes(b"light")
            (folder / ".thumb_version").write_text("v1-old", encoding="ascii")
            stamp = vpk_thumbnails.ensure_model_thumbnail_version(temp)
            self.assertFalse(stale.exists())
            self.assertTrue(light.is_file())
            self.assertEqual(stamp.read_text(encoding="ascii").strip(),
                             vpk_thumbnails.THUMB_VERSION)
            # A current stamp leaves a later tile alone.
            fresh = folder / "fresh.png"
            fresh.write_bytes(b"fresh")
            vpk_thumbnails.ensure_model_thumbnail_version(temp)
            self.assertTrue(fresh.is_file())

    def test_queue_reads_the_stock_payload_and_renders_a_mesh(self):
        if vpk_thumbnails._native_renderer() is None:
            self.skipTest("DollyNative.dll is not available in this build")
        model = "models/props_street/citi_crate_01.vmdl_c"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            vpk = _synthetic_vpk(root / "citadel" / "pak01_dir.vpk", model,
                                 _synthetic_resource())
            cache = root / "cache"
            queue = vpk_thumbnails.ThumbnailQueue(cache_dir=cache, vpk_path=vpk)
            try:
                self.assertTrue(queue.submit(model, "Street"))
                self.assertTrue(queue.wait_idle(10.0))
            finally:
                queue.close()
            path = vpk_thumbnails.thumbnail_path(model, cache)
            self.assertTrue(path.is_file())
            self.assertGreater(path.stat().st_size, 1000)
            self.assertNotEqual(path.read_bytes(),
                                vpk_thumbnails.render_model_thumbnail(model, "Street"))

    def test_queue_concurrent_start_and_submit_after_close(self):
        with tempfile.TemporaryDirectory() as temp:
            queue = vpk_thumbnails.ThumbnailQueue(cache_dir=temp)
            try:
                models = [f"models/props_street/prop_{i:02d}.vmdl_c" for i in range(8)]
                with ThreadPoolExecutor(max_workers=4) as pool:
                    results = list(pool.map(
                        lambda m: queue.submit(m, "Street"), models))
                self.assertTrue(all(results))
                self.assertTrue(queue.wait_idle(10.0))
                for m in models:
                    self.assertTrue(vpk_thumbnails.thumbnail_path(m, temp).is_file())
            finally:
                queue.close()
            self.assertFalse(queue.submit("models/props_street/after_close.vmdl_c", "Street"))
            self.assertFalse(queue.submit_light("omni"))

    def test_hero_card_candidates_match_only_hero_character_models(self):
        self.assertEqual(
            vpk_thumbnails._hero_portrait_candidates("models/heroes_wip/abrams/abrams.vmdl_c")[0],
            "panorama/images/heroes/bull_card_psd.vtex_c")
        self.assertEqual(
            vpk_thumbnails._hero_portrait_candidates("models/heroes_wip/ivy/ivy.vmdl_c")[0],
            "panorama/images/heroes/tengu_card_psd.vtex_c")
        self.assertEqual(
            vpk_thumbnails._hero_portrait_candidates(
                "models/heroes_wip/werewolf/transform/werewolf_transform.vmdl_c")[0],
            "panorama/images/heroes/werewolf_wolf_card_psd.vtex_c")
        # Hero weapons, turrets and props must render as textured 3D models, not hero cards.
        for non_hero in (
            "models/heroes_wip/abrams/abrams_gun.vmdl_c",
            "models/heroes_wip/mcginnis/turret/turret.vmdl_c",
            "models/heroes_wip/baba/baba_pigeon.vmdl_c",
            "models/props_street/citi_crate_01.vmdl_c",
        ):
            self.assertEqual(vpk_thumbnails._hero_portrait_candidates(non_hero), ())


if __name__ == "__main__":
    unittest.main()
