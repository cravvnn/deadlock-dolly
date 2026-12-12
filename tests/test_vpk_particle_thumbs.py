"""Build-keyed 96x96 PNG particle thumbnail cache, metadata parser, and queue tests."""
from __future__ import annotations

import binascii
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path, PurePosixPath
import struct
import tempfile
import unittest
import zlib

from dolly import vpk_particle_thumbs, vpk_particles

DYNAMO = "particles/abilities/dynamo/dynamo_singularity.vpcf"
FIRE = "particles/environment/creep_campfire.vpcf"
LIGHTNING = "particles/abilities/gigawatt/gigawatt_lightning_ball.vpcf"
SMOKE = "particles/abilities/haze/haze_invis_smoke_bomb.vpcf"
MUZZLE = "particles/weapon_fx/default_muzzle_flash.vpcf"


def _png_size(data: bytes) -> tuple[int, int]:
    if not data.startswith(vpk_particle_thumbs.PNG_SIGNATURE):
        raise ValueError("not a PNG")
    length = struct.unpack_from(">I", data, 8)[0]
    kind = data[12:16]
    if kind != b"IHDR" or length != 13:
        raise ValueError("missing IHDR")
    width, height = struct.unpack_from(">II", data, 16)
    return width, height


def _png_pixels(data: bytes) -> bytes:
    pos = 8
    raw = b""
    while pos < len(data):
        length = struct.unpack_from(">I", data, pos)[0]
        kind = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IDAT":
            raw += chunk
    decompressed = zlib.decompress(raw)
    stride = vpk_particle_thumbs.THUMB_SIZE * 4
    out = bytearray()
    for y in range(vpk_particle_thumbs.THUMB_SIZE):
        row = decompressed[y * (stride + 1):(y + 1) * (stride + 1)]
        out.extend(row[1:])
    return bytes(out)


def _synthetic_vpk(path: Path, entry_path: str, payload: bytes) -> Path:
    pure = PurePosixPath(entry_path)
    ext = pure.suffix[1:]
    name = pure.name[:-(len(ext) + 1)]
    directory = str(pure.parent)
    tree = bytearray()
    tree += ext.encode() + b"\0" + directory.encode() + b"\0" + name.encode() + b"\0"
    tree += struct.pack("<IHHIIH", binascii.crc32(payload) & 0xFFFFFFFF,
                        0, 0x7FFF, 0, len(payload), 0xFFFF)
    tree += b"\0\0\0"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(struct.pack("<III", 0x55AA1234, 1, len(tree)) + tree + payload)
    return path


class ParticleThumbnailTests(unittest.TestCase):
    def test_thumb_naming_matches_native_sha1(self):
        self.assertEqual(
            vpk_particle_thumbs.thumb_relpath(DYNAMO),
            "thumbs/particles/67dc966d7a288b58.png",
        )
        self.assertEqual(
            vpk_particle_thumbs.thumb_relpath(DYNAMO.upper() + "_c"),
            "thumbs/particles/67dc966d7a288b58.png",
        )
        self.assertEqual(
            vpk_particle_thumbs.thumb_relpath(DYNAMO.replace("/", "\\")),
            "thumbs/particles/67dc966d7a288b58.png",
        )
        with self.assertRaises(ValueError):
            vpk_particle_thumbs.thumb_relpath("models/props/crate.vmdl")

    def test_metadata_extraction_from_vpcf_payload(self):
        payload = (
            b"C_OP_RenderTrails\x00"
            b"m_ConstantColor = [ 255, 64, 128, 255 ]\n"
            b"m_ColorMax = [ 64, 220, 255, 255 ]\n"
        )
        meta = vpk_particle_thumbs.parse_vpcf_metadata(payload, DYNAMO, "Abilities")
        self.assertTrue(meta.has_payload_colors)
        self.assertEqual(meta.primary_rgb, (255, 64, 128))
        self.assertEqual(meta.secondary_rgb, (64, 220, 255))
        self.assertEqual(meta.shape, "trail")
        self.assertIn("trails", meta.emitter_hints)

        float_payload = b"C_OP_LightningSnapshotGenerator m_vColor = [0.2, 0.8, 1.0]"
        fmeta = vpk_particle_thumbs.parse_vpcf_metadata(float_payload, LIGHTNING, "Abilities")
        self.assertTrue(fmeta.has_payload_colors)
        self.assertEqual(fmeta.primary_rgb, (51, 204, 255))
        self.assertEqual(fmeta.shape, "beam")

        fallback = vpk_particle_thumbs.parse_vpcf_metadata(None, FIRE, "Environment")
        self.assertFalse(fallback.has_payload_colors)
        self.assertEqual(fallback.shape, "flame")

    def test_render_produces_valid_deterministic_96x96_png(self):
        png_a1 = vpk_particle_thumbs.render_particle_thumbnail(DYNAMO, "Abilities")
        png_a2 = vpk_particle_thumbs.render_particle_thumbnail(DYNAMO, "Abilities")
        png_b = vpk_particle_thumbs.render_particle_thumbnail(FIRE, "Environment")
        self.assertEqual(png_a1, png_a2)
        self.assertNotEqual(png_a1, png_b)
        for png in (png_a1, png_b):
            self.assertEqual(_png_size(png), (96, 96))
            pixels = _png_pixels(png)
            self.assertEqual(len(pixels), 96 * 96 * 4)
            # Non-trivial luminance variation (not a flat solid color).
            self.assertGreater(len(set(pixels[::4])), 10)

        for path, cat in ((LIGHTNING, "Abilities"), (SMOKE, "Abilities"), (MUZZLE, "Weapons")):
            png = vpk_particle_thumbs.render_particle_thumbnail(path, cat)
            self.assertEqual(_png_size(png), (96, 96))

    def test_build_keyed_cache_hit_miss_and_invalidation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Seed sibling model, light, and portrait tiles that must survive invalidation.
            model_tile = root / "thumbs" / "deadbeef01234567.png"
            light_tile = root / "thumbs" / "lights" / "omni.png"
            portrait_tile = root / "thumbs" / "portraits" / "deadbeef01234567.png"
            for sibling in (model_tile, light_tile, portrait_tile):
                sibling.parent.mkdir(parents=True, exist_ok=True)
                sibling.write_bytes(b"\x89PNG\r\n\x1a\nkeep")

            build_1 = vpk_particle_thumbs.build_hash(1000, 111)
            build_2 = vpk_particle_thumbs.build_hash(2000, 222)
            self.assertNotEqual(build_1, build_2)

            p1 = vpk_particle_thumbs.ensure_particle_thumbnail(
                DYNAMO, "Abilities", cache_dir=root, build_key=build_1)
            self.assertTrue(p1.is_file())
            self.assertEqual(_png_size(p1.read_bytes()), (96, 96))
            mtime_first = p1.stat().st_mtime_ns

            # Cache hit: same build key reuses existing PNG without rewriting.
            p1_again = vpk_particle_thumbs.ensure_particle_thumbnail(
                DYNAMO, "Abilities", cache_dir=root, build_key=build_1)
            self.assertEqual(p1, p1_again)
            self.assertEqual(p1_again.stat().st_mtime_ns, mtime_first)

            # Build change invalidates particle tiles only; siblings stay intact.
            active_key, removed = vpk_particle_thumbs.ensure_particle_thumbnail_build(
                root, build_key=build_2)
            self.assertEqual(active_key, build_2)
            self.assertEqual(removed, 1)
            self.assertFalse(p1.exists())
            self.assertTrue(model_tile.is_file())
            self.assertTrue(light_tile.is_file())
            self.assertTrue(portrait_tile.is_file())

            # Calling again with same build_2 removes 0.
            active_key2, removed2 = vpk_particle_thumbs.ensure_particle_thumbnail_build(
                root, build_key=build_2)
            self.assertEqual(active_key2, build_2)
            self.assertEqual(removed2, 0)

    def test_vpk_payload_read_and_build_fingerprint(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vpk = _synthetic_vpk(
                root / "game" / "citadel" / "pak01_dir.vpk",
                DYNAMO + "_c",
                b"C_INIT_RingWave m_ConstantColor = [ 32, 240, 180, 255 ]",
            )
            cache = root / "cache"
            tile = vpk_particle_thumbs.ensure_particle_thumbnail(
                DYNAMO, "Abilities", cache_dir=cache, vpk_path=vpk)
            self.assertTrue(tile.is_file())
            self.assertEqual(_png_size(tile.read_bytes()), (96, 96))

    def test_background_queue_and_concurrent_safety(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rows = (
                vpk_particles.ParticleRow(0, "Abilities", True, "Dynamo Singularity", DYNAMO),
                vpk_particles.ParticleRow(1, "Environment", False, "Campfire", FIRE),
                vpk_particles.ParticleRow(2, "Weapons", False, "Muzzle Flash", MUZZLE),
            )
            q = vpk_particle_thumbs.ParticleThumbnailQueue(cache_dir=root, build_key="b1")
            try:
                queued = q.request(rows)
                self.assertEqual(queued, 3)
                self.assertTrue(q.wait_idle(timeout=5.0))
                # Second submit skips already-cached files.
                self.assertEqual(q.request(rows), 0)
                for row in rows:
                    path = vpk_particle_thumbs.thumbnail_path(row.path, root)
                    self.assertTrue(path.is_file())
                    self.assertEqual(_png_size(path.read_bytes()), (96, 96))
            finally:
                q.close()

            # Concurrent ensure_particle_thumbnail on one uncached effect.
            with ThreadPoolExecutor(max_workers=4) as pool:
                futures = [
                    pool.submit(vpk_particle_thumbs.ensure_particle_thumbnail,
                                SMOKE, "Abilities", cache_dir=root, build_key="b1")
                    for _ in range(8)
                ]
                paths = {f.result() for f in futures}
            self.assertEqual(len(paths), 1)
            self.assertEqual(_png_size(next(iter(paths)).read_bytes()), (96, 96))


if __name__ == "__main__":
    unittest.main()
