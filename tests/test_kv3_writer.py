"""Tests for Pure-Python Binary KV3 v4/v5 serializer, reader, and block splicer."""
from __future__ import annotations

import math
from pathlib import Path
import struct
import unittest

from dolly import kv3_writer, source2_assets
from dolly.kv3_writer import (
    COMPRESSION_FRAME_SIZE,
    COMPRESSION_LZ4,
    COMPRESSION_UNCOMPRESSED,
    COMPRESSION_ZSTD,
    GENERIC_FORMAT_GUID,
    KVDocument,
    KVFlag,
    KVType,
    KVValue,
    MAGIC4,
    MAGIC5,
    build_resource,
    deserialize_kv3,
    kv_array,
    kv_blob,
    kv_bool,
    kv_double,
    kv_float,
    kv_int16,
    kv_int32,
    kv_int64,
    kv_int8,
    kv_null,
    kv_object,
    kv_string,
    kv_uint16,
    kv_uint32,
    kv_uint64,
    kv_uint8,
    parse_resource_blocks,
    read_resource_kv3,
    serialize_kv3,
    splice_resource_block,
    unwrap_kv,
    write_resource_kv3,
)

DEADLOCK_VPK = Path(r"B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk")


def _sample_rich_tree(*, blob_size: int = 40000) -> KVValue:
    # Include every scalar, special zero/one encoding, flags, empty array,
    # nested objects/arrays, empty string, UTF-8 string, deduplicated strings,
    # empty blob, small blob, and multi-frame (> 32 KiB) chained LZ4 blob.
    big_blob = (bytes(range(256)) * ((blob_size // 256) + 1))[:blob_size]
    small_blob = b"\x01\x02\x03\x04\x05\x06\x07\x08"
    return kv_object(
        {
            "null_v": kv_null(),
            "bool_t": kv_bool(True),
            "bool_f": kv_bool(False),
            "i8": kv_int8(-42),
            "u8": kv_uint8(211),
            "i16": kv_int16(-12345),
            "u16": kv_uint16(54321),
            "i32": kv_int32(-123456789),
            "u32": kv_uint32(3123456789),
            "i64_zero": kv_int64(0),
            "i64_one": kv_int64(1),
            "i64_big": kv_int64(-9000000000123),
            "u64_big": kv_uint64(18000000000000000123),
            "f32": kv_float(3.25),
            "f64_zero": kv_double(0.0),
            "f64_neg_zero": kv_double(-0.0),
            "f64_one": kv_double(1.0),
            "f64_pi": kv_double(3.141592653589793),
            "str_empty": kv_string(""),
            "str_ascii": kv_string("models/heroes_staging/haze/haze.vnmskel", KVFlag.RESOURCE),
            "str_dup": kv_string("models/heroes_staging/haze/haze.vnmskel"),
            "str_utf8": kv_string("hero_cafe_test"),
            "str_sound": kv_string("Hero.Footstep", KVFlag.SOUND_EVENT),
            "blob_empty": kv_blob(b""),
            "blob_small": kv_blob(small_blob),
            "blob_large": kv_blob(big_blob),
            "arr_empty": kv_array([]),
            "arr_mixed": kv_array(
                [
                    kv_int32(7),
                    kv_string("nested"),
                    kv_array([]),
                    kv_object({"k": kv_bool(True), "sub": kv_string("item", KVFlag.SUB_CLASS)}),
                ]
            ),
            "nested_obj": kv_object(
                {
                    "a": kv_float(-0.5),
                    "b": kv_array([kv_uint32(10), kv_uint32(20), kv_uint32(30)]),
                },
                KVFlag.SUB_CLASS,
            ),
        }
    )


class TestKv3Writer(unittest.TestCase):
    def test_roundtrip_all_types_v4_and_v5_all_compressions(self) -> None:
        tree = _sample_rich_tree(blob_size=COMPRESSION_FRAME_SIZE * 2 + 5123)
        custom_guid = bytes.fromhex("11223344556677889900aabbccddeeff")
        doc = KVDocument(root=tree, format_guid=custom_guid)

        for ver in (4, 5):
            expected_magic = MAGIC4 if ver == 4 else MAGIC5
            for comp in (COMPRESSION_UNCOMPRESSED, COMPRESSION_LZ4, COMPRESSION_ZSTD):
                with self.subTest(version=ver, compression=comp):
                    raw = serialize_kv3(doc, version=ver, compression=comp)
                    magic = struct.unpack_from("<I", raw, 0)[0]
                    self.assertEqual(magic, expected_magic)
                    decoded = deserialize_kv3(raw)
                    self.assertEqual(decoded.version, ver)
                    self.assertEqual(decoded.format_guid, custom_guid)
                    self.assertEqual(unwrap_kv(decoded.root), unwrap_kv(tree))

                    # Verify flags, special float/double bits, and blob byte equality.
                    self.assertEqual(decoded.root["str_ascii"].flag, KVFlag.RESOURCE)
                    self.assertEqual(decoded.root["str_sound"].flag, KVFlag.SOUND_EVENT)
                    self.assertEqual(decoded.root["nested_obj"].flag, KVFlag.SUB_CLASS)
                    self.assertTrue(math.copysign(1.0, decoded.root["f64_neg_zero"].value) < 0.0)
                    self.assertEqual(decoded.root["blob_empty"].value, b"")
                    self.assertEqual(decoded.root["blob_large"].value, tree["blob_large"].value)

    def test_pure_python_lz4_fallback_chained_frames(self) -> None:
        chunk1 = (b"deadlock_pose_frame_0123456789AB" * 512)[:COMPRESSION_FRAME_SIZE]
        chunk2 = (b"deadlock_pose_frame_0123456789AB" * 400 + b"TAIL_DIFF_" * 100)
        c1 = kv3_writer._pure_lz4_compress_block(chunk1)
        c2 = kv3_writer._pure_lz4_compress_block(chunk2, dict_bytes=chunk1)
        d1 = kv3_writer._pure_lz4_decompress_block(c1, len(chunk1))
        d2 = kv3_writer._pure_lz4_decompress_block(c2, len(chunk2), dict_bytes=d1)
        self.assertEqual(d1, chunk1)
        self.assertEqual(d2, chunk2)

        # Cross-check pure-Python LZ4 output against C lz4.block when present.
        if kv3_writer._lz4_block is not None:
            d1_c = kv3_writer._lz4_block.decompress(c1, uncompressed_size=len(chunk1))
            d2_c = kv3_writer._lz4_block.decompress(c2, uncompressed_size=len(chunk2), dict=d1_c)
            self.assertEqual(d1_c, chunk1)
            self.assertEqual(d2_c, chunk2)

    def test_v5_allocation_hints_empty_array_counts_as_one(self) -> None:
        root = kv_object({"empty": kv_array([]), "two": kv_array([kv_int32(1), kv_int32(2)])})
        raw = serialize_kv3(root, version=5, compression=COMPRESSION_UNCOMPRESSED)
        # In v5 header, the final 4 int32s before Buffer 1 are:
        # countNodes, countObjects, countArrays, countArrayElements.
        # Header length: 28 (common) + 12*4 (48) + 12*4 (48) = 124 bytes.
        # Wait: common=28, v2/v4 section = 4*4 + 2*2 + 6*4 = 44 (total 72), v5 = 12*4 = 48 (total 120).
        count_nodes, count_objects, count_arrays, count_array_elems = struct.unpack_from("<4i", raw, 104)
        self.assertEqual(count_objects, 1)
        self.assertEqual(count_arrays, 2)
        self.assertEqual(count_array_elems, 3)  # empty array (1) + two-element array (2)
        self.assertEqual(count_nodes, 5)        # root + empty + two + 1 + 2

    def test_resource_container_splice_preserves_other_blocks_byte_for_byte(self) -> None:
        rerl = b"RERL_BYTES_EXACT_12345"
        red2 = b"RED2_METADATA_BLOCK_ABCDEF"
        ntro = b"NTRO_SCHEMA_BLOCK"
        data_orig = serialize_kv3(kv_object({"m_nNumFrames": kv_uint32(10)}), version=5, compression=COMPRESSION_LZ4)
        donor = build_resource([(b"RERL", rerl), (b"RED2", red2), (b"NTRO", ntro), (b"DATA", data_orig)], resource_version=3)

        new_doc = KVDocument(
            root=kv_object({"m_nNumFrames": kv_uint32(10), "m_tag": kv_string("updated")}),
            format_guid=GENERIC_FORMAT_GUID,
        )
        spliced = write_resource_kv3(donor, new_doc, version=5, compression=COMPRESSION_LZ4)

        hv, rv, blocks, trailing = parse_resource_blocks(spliced)
        self.assertEqual(hv, 12)
        self.assertEqual(rv, 3)
        self.assertEqual(trailing, b"")
        self.assertEqual([tag for tag, _ in blocks], [b"RERL", b"RED2", b"NTRO", b"DATA"])
        self.assertEqual(blocks[0][1], rerl)
        self.assertEqual(blocks[1][1], red2)
        self.assertEqual(blocks[2][1], ntro)

        # Verify source2_assets.resource_blocks parses the spliced container cleanly.
        s2_blocks = source2_assets.resource_blocks(spliced)
        self.assertEqual([b[0] for b in s2_blocks], ["RERL", "RED2", "NTRO", "DATA"])

        decoded = read_resource_kv3(spliced, "DATA")
        self.assertEqual(decoded.root["m_nNumFrames"].value, 10)
        self.assertEqual(decoded.root["m_tag"].value, "updated")

    @unittest.skipUnless(DEADLOCK_VPK.is_file(), "Deadlock pak01_dir.vpk not installed")
    def test_real_stock_deadlock_clips_kv3_roundtrip_and_splice(self) -> None:
        archive = source2_assets.StockArchive.open(DEADLOCK_VPK)
        clips = (
            "models/heroes_staging/haze/clips/hideout_stand_idle.vnmclip_c",
            "models/heroes_staging/haze/clips/ability_bullet_flurry.vnmclip_c",
            "models/heroes_staging/haze/clips/ui_hero_emote_01.vnmclip_c",
        )
        for clip_path in clips:
            with self.subTest(clip=clip_path):
                raw = archive.read(clip_path)
                _hv, _rv, orig_blocks, _tr = parse_resource_blocks(raw)
                doc = read_resource_kv3(raw, "DATA")
                rebuilt = write_resource_kv3(raw, doc, version=5, compression=COMPRESSION_LZ4)
                _hv2, _rv2, new_blocks, _tr2 = parse_resource_blocks(rebuilt)
                self.assertEqual(
                    [(t, b) for t, b in orig_blocks if t != b"DATA"],
                    [(t, b) for t, b in new_blocks if t != b"DATA"],
                )
                doc2 = read_resource_kv3(rebuilt, "DATA")
                self.assertEqual(unwrap_kv(doc2), unwrap_kv(doc))


if __name__ == "__main__":
    unittest.main()
