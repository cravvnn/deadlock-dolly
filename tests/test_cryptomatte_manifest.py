"""Tests for Cryptomatte v1.2.0 wire encoding, AOV profile, and multi-part EXR assembly."""
from __future__ import annotations

import json
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np

from dolly import aov_export, exr_io, media_wire
from dolly.aov_profile import AOV_PROFILE_DEFAULT, AovProfile
from dolly.editor_wire import pack_config
from dolly.path import CINEMA_CRAFT_FORMAT_VERSION, Project


def _murmur3_32(data: bytes, seed: int = 0) -> int:
    c1, c2 = 0xCC9E2D51, 0x1B873593
    h1 = seed & 0xFFFFFFFF
    nblocks = len(data) // 4
    for i in range(nblocks):
        k1 = struct.unpack_from("<I", data, i * 4)[0]
        k1 = (k1 * c1) & 0xFFFFFFFF
        k1 = ((k1 << 15) | (k1 >> 17)) & 0xFFFFFFFF
        k1 = (k1 * c2) & 0xFFFFFFFF
        h1 ^= k1
        h1 = ((h1 << 13) | (h1 >> 19)) & 0xFFFFFFFF
        h1 = (h1 * 5 + 0xE6546B64) & 0xFFFFFFFF
    tail = data[nblocks * 4 :]
    k1 = 0
    if len(tail) == 3:
        k1 ^= tail[2] << 16
    if len(tail) >= 2:
        k1 ^= tail[1] << 8
    if len(tail) >= 1:
        k1 ^= tail[0]
        k1 = (k1 * c1) & 0xFFFFFFFF
        k1 = ((k1 << 15) | (k1 >> 17)) & 0xFFFFFFFF
        k1 = (k1 * c2) & 0xFFFFFFFF
        h1 ^= k1
    h1 ^= len(data)
    h1 ^= h1 >> 16
    h1 = (h1 * 0x85EBCA6B) & 0xFFFFFFFF
    h1 ^= h1 >> 13
    h1 = (h1 * 0xC2B2AE35) & 0xFFFFFFFF
    h1 ^= h1 >> 16
    return h1


def _crypto_hash_u32(name: str) -> int:
    h = _murmur3_32(name.encode("utf-8"), 0)
    exp = (h >> 23) & 0xFF
    if exp in (0x00, 0xFF):
        h ^= 1 << 23
    return h


class CryptomatteManifestTests(unittest.TestCase):
    def test_aov_profile_cryptomatte_default_omitted_and_schema_v30(self):
        p = Project(name="default")
        self.assertLess(p.to_dict()["version"], CINEMA_CRAFT_FORMAT_VERSION)
        self.assertEqual(AOV_PROFILE_DEFAULT.any_crypto(), False)
        self.assertNotIn("crypto_hero", AOV_PROFILE_DEFAULT.to_dict())

        prof = AovProfile(crypto_hero=True, crypto_material=True, multipart=True)
        self.assertTrue(prof.any_crypto())
        self.assertTrue(prof.any_enabled())
        self.assertEqual(
            prof.crypto_mask(),
            media_wire.AOV_CRYPTO_HERO | media_wire.AOV_CRYPTO_MATERIAL,
        )
        d = prof.to_dict()
        self.assertTrue(d["crypto_hero"])
        self.assertNotIn("crypto_object", d)
        self.assertTrue(d["crypto_material"])
        self.assertEqual(AovProfile.from_dict(d), prof)

        p2 = Project(name="crypto", aov_profile=prof)
        saved = p2.to_dict()
        self.assertEqual(saved["version"], CINEMA_CRAFT_FORMAT_VERSION)
        reloaded = Project.from_dict(saved)
        self.assertEqual(reloaded.aov_profile, prof)

    def test_media_wire_and_editor_config_pack_crypto_bits(self):
        pkt = media_wire.pack_aov_command(
            2,
            aov_mask=media_wire.AOV_BEAUTY_HDR | media_wire.AOV_CRYPTO_HERO | media_wire.AOV_CRYPTO_OBJECT,
            flags=media_wire.AOV_FLAG_REQUIRE_HDR_PROOF,
            crypto_ranks=6,
            aov_dir=r"C:\tmp\aov\beauty_hdr",
        )
        self.assertEqual(len(pkt), media_wire.AOV_COMMAND.size)
        unpacked = media_wire.AOV_COMMAND.unpack(pkt)
        self.assertEqual(unpacked[3], media_wire.AOV_BEAUTY_HDR | media_wire.AOV_CRYPTO_HERO | media_wire.AOV_CRYPTO_OBJECT)
        self.assertEqual(unpacked[12], 6)  # reserved[3] = crypto_ranks

        with self.assertRaises(ValueError):
            media_wire.pack_aov_command(2, aov_mask=media_wire.AOV_CRYPTO_HERO, crypto_ranks=4, aov_dir=r"C:\tmp\c")

        # Status reserved[0..1] unpacks crypto_unique_ids & crypto_overflow.
        st_raw = media_wire.AOV_STATUS.pack(
            b"DLYAOS01", 4, media_wire.AOV_STATUS_ABI,
            1, 1920, 1080, 10, 2, 1, 0, 1,
            10, 10, 50, 5, 0,
            4.5, 0.12,
            42, 1, 0, 0, 0, 0, 0, 0,
            b"\0" * 384,
        )
        st = media_wire.unpack_aov_status(st_raw)
        self.assertEqual(st["crypto_unique_ids"], 42)
        self.assertTrue(st["crypto_overflow"])

        # Editor config flags bits 26..28.
        cfg = pack_config(
            2,
            0,
            0,
            {
                "video_aov_crypto_hero": True,
                "video_aov_crypto_object": False,
                "video_aov_crypto_material": True,
            },
        )
        flags = struct.unpack_from("<I", cfg, 40)[0]
        self.assertTrue(bool(flags & (1 << 26)))
        self.assertFalse(bool(flags & (1 << 27)))
        self.assertTrue(bool(flags & (1 << 28)))

    def test_multipart_assembly_preserves_float32_cryptomatte_parts_and_metadata(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            beauty_dir = root / "aov" / "beauty_hdr"
            crypto_dir = root / "aov" / "cryptomatte"
            beauty_dir.mkdir(parents=True)
            crypto_dir.mkdir(parents=True)

            # Frame 1 beauty (HALF RGB)
            rgb16 = np.full((8, 8, 3), 2.5, dtype=np.float16)
            exr_io.write_rgba16f_exr(beauty_dir / "frame_000001.exr", rgb16, include_alpha=False)

            # Frame 1 Cryptomatte (2 parts: CryptoHero + CryptoMaterial, FLOAT32)
            hero_id_u32 = _crypto_hash_u32("Hero/Abrams#1")
            hero_id_f32 = np.frombuffer(struct.pack("<I", hero_id_u32), dtype=np.float32)[0]
            prefix = f"{_murmur3_32(b'CryptoHero'):08x}"[:7]
            manifest = json.dumps({"Hero/Abrams#1": f"{hero_id_u32:08x}"}, separators=(",", ":"))
            hero_channels = {
                "CryptoHero00.R": np.full((8, 8), hero_id_f32, dtype=np.float32),
                "CryptoHero00.G": np.full((8, 8), 0.75, dtype=np.float32),
                "CryptoHero00.B": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero00.A": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero01.R": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero01.G": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero01.B": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero01.A": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero02.R": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero02.G": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero02.B": np.zeros((8, 8), dtype=np.float32),
                "CryptoHero02.A": np.zeros((8, 8), dtype=np.float32),
            }
            mat_prefix = f"{_murmur3_32(b'CryptoMaterial'):08x}"[:7]
            mat_id_u32 = _crypto_hash_u32("Mat/deadbeef")
            mat_id_f32 = np.frombuffer(struct.pack("<I", mat_id_u32), dtype=np.float32)[0]
            mat_manifest = json.dumps({"Mat/deadbeef": f"{mat_id_u32:08x}"}, separators=(",", ":"))
            mat_channels = {
                "CryptoMaterial00.R": np.full((8, 8), mat_id_f32, dtype=np.float32),
                "CryptoMaterial00.G": np.ones((8, 8), dtype=np.float32),
            }
            exr_io.write_multipart_exr(
                crypto_dir / "frame_000001.exr",
                [
                    exr_io.ExrPart(
                        name="CryptoHero",
                        width=8,
                        height=8,
                        channels=hero_channels,
                        compression="zip",
                        string_attrs={
                            f"cryptomatte/{prefix}/name": "CryptoHero",
                            f"cryptomatte/{prefix}/hash": "MurmurHash3_32",
                            f"cryptomatte/{prefix}/conversion": "uint32_to_float32",
                            f"cryptomatte/{prefix}/manifest": manifest,
                        },
                        write_rec709=False,
                    ),
                    exr_io.ExrPart(
                        name="CryptoMaterial",
                        width=8,
                        height=8,
                        channels=mat_channels,
                        compression="zip",
                        string_attrs={
                            f"cryptomatte/{mat_prefix}/name": "CryptoMaterial",
                            f"cryptomatte/{mat_prefix}/hash": "MurmurHash3_32",
                            f"cryptomatte/{mat_prefix}/conversion": "uint32_to_float32",
                            f"cryptomatte/{mat_prefix}/manifest": mat_manifest,
                        },
                        write_rec709=False,
                    ),
                ],
            )

            prof = AovProfile(beauty_hdr=True, crypto_hero=True, crypto_material=True, multipart=True)
            summary = aov_export.finalize_take_aovs(root, prof)
            self.assertIn("multipart", summary["passes"])
            mp_file = root / "aov" / "aov_multipart" / "frame_000001.exr"
            self.assertTrue(mp_file.is_file())

            parts = exr_io.read_exr_parts(mp_file)
            self.assertEqual([p.name for p in parts], ["beauty", "CryptoHero", "CryptoMaterial"])
            ch_hero = parts[1]
            self.assertEqual(ch_hero.channels["CryptoHero00.R"].dtype, np.float32)
            self.assertEqual(
                struct.unpack("<I", struct.pack("<f", float(ch_hero.channels["CryptoHero00.R"][0, 0])))[0],
                hero_id_u32,
            )
            self.assertAlmostEqual(float(ch_hero.channels["CryptoHero00.G"][0, 0]), 0.75, places=6)
            self.assertEqual(ch_hero.string_attrs[f"cryptomatte/{prefix}/manifest"], manifest)
            self.assertEqual(parts[2].channels["CryptoMaterial00.R"].dtype, np.float32)


if __name__ == "__main__":
    unittest.main()
