"""Pure-Python Binary KV3 (v4/v5) serializer, reader, and Source 2 block splicer.

Ported from ValveResourceFormat (MIT License, Copyright (c) 2015
ValveResourceFormat Contributors):
  - Resource/ResourceTypes/BinaryKV3.Serialization.cs
  - Resource/ResourceTypes/BinaryKV3.cs
  - Resource/ResourceTypes/BinaryKV3.NodeType.cs

Supports:
  - Binary KV3 v4 (MAGIC4 = 0x4B563304) and v5 (MAGIC5 = 0x4B563305) writing.
  - Binary KV3 v1..v5 reading (including typed and auxiliary-buffer arrays).
  - Uncompressed (0), LZ4 (1, with 16 KiB chained blob frames), and Zstd (2,
    when ``zstandard`` is installed, cleanly falling back to LZ4/Uncompressed).
  - Source 2 v12 compiled resource (``*_c``) DATA block splicing preserving
    RERL/RED2/REDI/NTRO and all other blocks byte-for-byte.
"""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
import math
import struct
from typing import Any

try:
    import lz4.block as _lz4_block
except ImportError:  # pragma: no cover - pure-Python fallback exercised in tests
    _lz4_block = None

try:
    import zstandard as _zstd
except ImportError:  # pragma: no cover
    _zstd = None


MAGIC0 = 0x03564B56  # VKV3
MAGIC1 = 0x4B563301  # KV3\x01
MAGIC2 = 0x4B563302  # KV3\x02
MAGIC3 = 0x4B563303  # KV3\x03
MAGIC4 = 0x4B563304  # KV3\x04
MAGIC5 = 0x4B563305  # KV3\x05

KV3_TRAILER = 0xFFEEDD00
COMPRESSION_FRAME_SIZE = 16384
COMPRESSION_UNCOMPRESSED = 0
COMPRESSION_LZ4 = 1
COMPRESSION_ZSTD = 2

# Generic Source 2 KV3 format GUID {7412167c-06e9-4698-aff2-e63eb59037e7}
GENERIC_FORMAT_GUID = bytes.fromhex("7c161274e9069846aff2e63eb59037e7")

_RES_HEADER = struct.Struct("<IHHII")
_RES_BLOCK = struct.Struct("<4sII")
_ZERO_DOUBLE_BITS = b"\x00\x00\x00\x00\x00\x00\x00\x00"


class KVFlag(IntEnum):
    NONE = 0
    RESOURCE = 1
    RESOURCE_NAME = 2
    PANORAMA = 3
    SOUND_EVENT = 4
    SUB_CLASS = 5
    ENTITY_NAME = 6


class KV3BinaryNodeType(IntEnum):
    NULL = 1
    BOOLEAN = 2
    INT64 = 3
    UINT64 = 4
    DOUBLE = 5
    STRING = 6
    BINARY_BLOB = 7
    ARRAY = 8
    OBJECT = 9
    ARRAY_TYPED = 10
    INT32 = 11
    UINT32 = 12
    BOOLEAN_TRUE = 13
    BOOLEAN_FALSE = 14
    INT64_ZERO = 15
    INT64_ONE = 16
    DOUBLE_ZERO = 17
    DOUBLE_ONE = 18
    FLOAT = 19
    INT16 = 20
    UINT16 = 21
    INT8 = 22
    UINT8 = 23
    ARRAY_TYPE_BYTE_LENGTH = 24
    ARRAY_TYPE_AUXILIARY_BUFFER = 25
    UINT32_ZERO = 26
    UINT32_ONE = 27


class KVType(IntEnum):
    NULL = 0
    BOOL = 1
    INT8 = 2
    UINT8 = 3
    INT16 = 4
    UINT16 = 5
    INT32 = 6
    UINT32 = 7
    INT64 = 8
    UINT64 = 9
    FLOAT = 10
    DOUBLE = 11
    STRING = 12
    BLOB = 13
    ARRAY = 14
    OBJECT = 15


@dataclass
class KVValue:
    """Typed KV3 node preserving exact Source 2 schema types and KVFlags."""

    kind: KVType
    value: Any = None
    flag: KVFlag = KVFlag.NONE

    def copy(self) -> "KVValue":
        if self.kind == KVType.OBJECT:
            return KVValue(
                KVType.OBJECT,
                {k: v.copy() for k, v in self.value.items()},
                self.flag,
            )
        if self.kind == KVType.ARRAY:
            return KVValue(
                KVType.ARRAY,
                [item.copy() for item in self.value],
                self.flag,
            )
        if self.kind == KVType.BLOB:
            return KVValue(KVType.BLOB, bytes(self.value), self.flag)
        return KVValue(self.kind, self.value, self.flag)

    def __getitem__(self, key: Any) -> "KVValue":
        return self.value[key]

    def __setitem__(self, key: Any, val: Any) -> None:
        self.value[key] = val if isinstance(val, KVValue) else wrap_kv(val)

    def get(self, key: str, default: Any = None) -> Any:
        if self.kind != KVType.OBJECT:
            return default
        return self.value.get(key, default)

    def __contains__(self, key: Any) -> bool:
        return key in self.value

    def __bool__(self) -> bool:
        return self.kind != KVType.NULL

    def __len__(self) -> int:
        return len(self.value)


@dataclass
class KVDocument:
    """Decoded or constructible Binary KV3 block with header metadata."""

    root: KVValue
    format_guid: bytes = GENERIC_FORMAT_GUID
    version: int = 5
    compression: int = COMPRESSION_LZ4

    def copy(self) -> "KVDocument":
        return KVDocument(
            root=self.root.copy(),
            format_guid=bytes(self.format_guid),
            version=int(self.version),
            compression=int(self.compression),
        )


def kv_null(flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.NULL, None, flag)


def kv_bool(val: bool, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.BOOL, bool(val), flag)


def kv_int8(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.INT8, int(val), flag)


def kv_uint8(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.UINT8, int(val), flag)


def kv_int16(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.INT16, int(val), flag)


def kv_uint16(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.UINT16, int(val), flag)


def kv_int32(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.INT32, int(val), flag)


def kv_uint32(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.UINT32, int(val), flag)


def kv_int64(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.INT64, int(val), flag)


def kv_uint64(val: int, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.UINT64, int(val), flag)


def kv_float(val: float, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.FLOAT, float(val), flag)


def kv_double(val: float, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.DOUBLE, float(val), flag)


def kv_string(val: str, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.STRING, str(val), flag)


def kv_blob(val: bytes | bytearray | memoryview, flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(KVType.BLOB, bytes(val), flag)


def kv_array(items: list[Any] | tuple[Any, ...], flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(
        KVType.ARRAY,
        [item if isinstance(item, KVValue) else wrap_kv(item) for item in items],
        flag,
    )


def kv_object(mapping: dict[str, Any], flag: KVFlag = KVFlag.NONE) -> KVValue:
    return KVValue(
        KVType.OBJECT,
        {str(k): (v if isinstance(v, KVValue) else wrap_kv(v)) for k, v in mapping.items()},
        flag,
    )


def wrap_kv(obj: Any) -> KVValue:
    """Wrap plain Python values into typed KVValue nodes."""
    if isinstance(obj, KVValue):
        return obj
    if obj is None:
        return kv_null()
    if isinstance(obj, bool):
        return kv_bool(obj)
    if isinstance(obj, int):
        if -0x80000000 <= obj <= 0x7FFFFFFF:
            return kv_int32(obj)
        if 0 <= obj <= 0xFFFFFFFF:
            return kv_uint32(obj)
        if -0x8000000000000000 <= obj <= 0x7FFFFFFFFFFFFFFF:
            return kv_int64(obj)
        return kv_uint64(obj)
    if isinstance(obj, float):
        return kv_double(obj)
    if isinstance(obj, str):
        return kv_string(obj)
    if isinstance(obj, (bytes, bytearray, memoryview)):
        return kv_blob(obj)
    if isinstance(obj, (list, tuple)):
        return kv_array(obj)
    if isinstance(obj, dict):
        return kv_object(obj)
    raise TypeError(f"Unsupported KV3 value type: {type(obj)!r}")


def unwrap_kv(val: KVValue | KVDocument) -> Any:
    """Convert a KVDocument or KVValue tree into plain Python values."""
    if isinstance(val, KVDocument):
        val = val.root
    if not isinstance(val, KVValue):
        return val
    if val.kind == KVType.OBJECT:
        return {k: unwrap_kv(v) for k, v in val.value.items()}
    if val.kind == KVType.ARRAY:
        return [unwrap_kv(item) for item in val.value]
    return val.value


# ---------------------------------------------------------------------------
# Compression primitives (LZ4 + pure-Python fallback, Zstd + fallback)


def _pure_lz4_compress_block(src: bytes, dict_bytes: bytes = b"") -> bytes:
    """Minimal spec-compliant pure-Python LZ4 block encoder (literals + matches)."""
    n = len(src)
    if n == 0:
        return b""
    window = dict_bytes[-65535:] if dict_bytes else b""
    wlen = len(window)
    combined = window + src
    out = bytearray()
    table: dict[bytes, int] = {}
    if wlen >= 4:
        # Seed hash table with sparse positions from dictionary tail for cross-frame matches.
        step = 1 if wlen <= 4096 else 4
        for idx in range(0, wlen - 3, step):
            table[combined[idx : idx + 4]] = idx

    anchor = wlen
    ip = wlen
    end = wlen + n
    mflimit = end - 12
    match_limit = end - 5

    while ip <= mflimit:
        key = combined[ip : ip + 4]
        ref = table.get(key)
        table[key] = ip
        if ref is None or ip - ref > 65535 or combined[ref : ref + 4] != key:
            ip += 1
            continue

        # Extend match forward
        ml = 4
        while ip + ml < match_limit and combined[ref + ml] == combined[ip + ml]:
            ml += 1

        lit_len = ip - anchor
        offset = ip - ref
        ml_code = ml - 4
        token = ((15 if lit_len >= 15 else lit_len) << 4) | (15 if ml_code >= 15 else ml_code)
        out.append(token)
        if lit_len >= 15:
            rem = lit_len - 15
            while rem >= 255:
                out.append(255)
                rem -= 255
            out.append(rem)
        if lit_len:
            out.extend(combined[anchor:ip])
        out.extend(struct.pack("<H", offset))
        if ml_code >= 15:
            rem = ml_code - 15
            while rem >= 255:
                out.append(255)
                rem -= 255
            out.append(rem)

        ip += ml
        anchor = ip
        if ip <= mflimit:
            table[combined[ip - 2 : ip + 2]] = ip - 2

    # Emit trailing literals (LZ4 requires the last sequence to end in literals)
    lit_len = end - anchor
    token = (15 if lit_len >= 15 else lit_len) << 4
    out.append(token)
    if lit_len >= 15:
        rem = lit_len - 15
        while rem >= 255:
            out.append(255)
            rem -= 255
        out.append(rem)
    if lit_len:
        out.extend(combined[anchor:end])
    return bytes(out)


def _pure_lz4_decompress_block(src: bytes | memoryview, uncompressed_size: int, dict_bytes: bytes = b"") -> bytes:
    """Spec-compliant pure-Python LZ4 block decoder matching dolly_zstd_lz4.hpp."""
    src_b = bytes(src)
    n = len(src_b)
    if uncompressed_size == 0:
        return b""
    base = bytearray(dict_bytes)
    dict_len = len(base)
    target_len = dict_len + uncompressed_size
    ip = 0

    while ip < n:
        token = src_b[ip]
        ip += 1
        lit_len = token >> 4
        if lit_len == 15:
            s = 255
            while s == 255:
                if ip >= n:
                    raise ValueError("Truncated LZ4 literal length")
                s = src_b[ip]
                ip += 1
                lit_len += s
        if ip + lit_len > n or len(base) + lit_len > target_len:
            raise ValueError("LZ4 literal out of range")
        if lit_len:
            base.extend(src_b[ip : ip + lit_len])
            ip += lit_len
        if ip >= n:
            break
        if ip + 2 > n:
            raise ValueError("Truncated LZ4 match offset")
        offset = src_b[ip] | (src_b[ip + 1] << 8)
        ip += 2
        if offset == 0 or offset > len(base):
            raise ValueError("Invalid LZ4 match offset")
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            s = 255
            while s == 255:
                if ip >= n:
                    raise ValueError("Truncated LZ4 match length")
                s = src_b[ip]
                ip += 1
                match_len += s
        if len(base) + match_len > target_len:
            raise ValueError("LZ4 match exceeds uncompressed size")
        ref = len(base) - offset
        if offset >= match_len:
            base.extend(base[ref : ref + match_len])
        else:
            for k in range(match_len):
                base.append(base[ref + k])

    out = bytes(base[dict_len:])
    if len(out) != uncompressed_size:
        raise ValueError(f"LZ4 decompressed size mismatch: expected {uncompressed_size}, got {len(out)}")
    return out


def _lz4_compress_block(data: bytes, dict_bytes: bytes = b"") -> bytes:
    if not data:
        return b""
    if _lz4_block is not None:
        if dict_bytes:
            return _lz4_block.compress(data, store_size=False, dict=dict_bytes)
        return _lz4_block.compress(data, store_size=False)
    return _pure_lz4_compress_block(data, dict_bytes)


def _lz4_decompress_block(data: bytes | memoryview, uncompressed_size: int, dict_bytes: bytes = b"") -> bytes:
    if uncompressed_size == 0:
        return b""
    if _lz4_block is not None:
        if dict_bytes:
            return _lz4_block.decompress(bytes(data), uncompressed_size=uncompressed_size, dict=dict_bytes)
        return _lz4_block.decompress(bytes(data), uncompressed_size=uncompressed_size)
    return _pure_lz4_decompress_block(data, uncompressed_size, dict_bytes)


def _zstd_compress_block(data: bytes) -> bytes:
    if _zstd is None:
        raise RuntimeError("zstandard package is not available")
    cctx = _zstd.ZstdCompressor(write_content_size=True)
    return cctx.compress(data)


def _zstd_decompress_block(data: bytes | memoryview, uncompressed_size: int) -> bytes:
    if uncompressed_size == 0:
        return b""
    if _zstd is None:
        raise RuntimeError("zstandard package is required to decompress ZSTD KV3 blocks")
    raw = bytes(data)
    dctx = _zstd.ZstdDecompressor()
    # Use stream reader so concatenated Zstd frames (e.g. KV3 v4 buffer + blobs) decode seamlessly.
    chunks: list[bytes] = []
    total = 0
    with dctx.stream_reader(raw, read_across_frames=True) as reader:
        while total <= uncompressed_size:
            piece = reader.read(uncompressed_size + 1 - total)
            if not piece:
                break
            chunks.append(piece)
            total += len(piece)
    out = b"".join(chunks)
    if len(out) != uncompressed_size:
        raise ValueError(f"ZSTD decompressed size mismatch: expected {uncompressed_size}, got {len(out)}")
    return out


# ---------------------------------------------------------------------------
# Binary KV3 Serializer (MIT port of BinaryKV3.Serialization.cs)


def _align_up(offset: int, alignment: int) -> int:
    return (offset + alignment - 1) & ~(alignment - 1)


def _align_buf(buf: bytearray, alignment: int) -> None:
    target = _align_up(len(buf), alignment)
    if target > len(buf):
        buf.extend(b"\x00" * (target - len(buf)))


class _SerializationContext:
    def __init__(self, version: int) -> None:
        self.version = version
        self.string_map: dict[str, int] = {}
        self.bytes1 = bytearray()
        self.bytes2 = bytearray()
        self.bytes4 = bytearray()
        self.bytes8 = bytearray()
        self.types = bytearray()
        self.object_lengths = bytearray()
        self.binary_blobs: list[bytes] = []
        self.binary_blob_lengths: list[int] = []
        self.count_objects = 0
        self.count_arrays = 0
        self.count_array_elements = 0
        self.count_nodes = 0

    def get_string_id(self, text: str) -> int:
        if not text:
            return -1
        existing = self.string_map.get(text)
        if existing is not None:
            return existing
        sid = len(self.string_map)
        self.string_map[text] = sid
        return sid

    def write_type(self, node_type: KV3BinaryNodeType, flag: KVFlag = KVFlag.NONE) -> None:
        if flag != KVFlag.NONE:
            self.types.append(int(node_type) | 0x80)
            self.types.append(int(flag))
        else:
            self.types.append(int(node_type))

    def write_object_length(self, length: int) -> None:
        packed = struct.pack("<i", length)
        if self.version >= 5:
            self.object_lengths.extend(packed)
        else:
            self.bytes4.extend(packed)

    def write_property(self, name: str, value: KVValue) -> None:
        self.bytes4.extend(struct.pack("<i", self.get_string_id(name)))
        self.write_value_recursive(value)

    def write_value_recursive(self, val: KVValue) -> None:
        self.count_nodes += 1
        kind = val.kind
        flag = val.flag

        if kind == KVType.BOOL:
            self.write_type(
                KV3BinaryNodeType.BOOLEAN_TRUE if val.value else KV3BinaryNodeType.BOOLEAN_FALSE,
                flag,
            )
            return

        if kind == KVType.INT64:
            v = int(val.value)
            if v == 0:
                self.write_type(KV3BinaryNodeType.INT64_ZERO, flag)
                return
            if v == 1:
                self.write_type(KV3BinaryNodeType.INT64_ONE, flag)
                return
            self.write_type(KV3BinaryNodeType.INT64, flag)
            self.bytes8.extend(struct.pack("<q", v))
            return

        if kind == KVType.DOUBLE:
            v = float(val.value)
            bits = struct.pack("<d", v)
            if bits == _ZERO_DOUBLE_BITS:
                self.write_type(KV3BinaryNodeType.DOUBLE_ZERO, flag)
                return
            if v == 1.0:
                self.write_type(KV3BinaryNodeType.DOUBLE_ONE, flag)
                return
            self.write_type(KV3BinaryNodeType.DOUBLE, flag)
            self.bytes8.extend(bits)
            return

        if kind == KVType.NULL:
            self.write_type(KV3BinaryNodeType.NULL, flag)
            return

        if kind == KVType.INT8:
            self.write_type(KV3BinaryNodeType.INT8, flag)
            self.bytes1.extend(struct.pack("<b", int(val.value)))
            return

        if kind == KVType.UINT8:
            self.write_type(KV3BinaryNodeType.UINT8, flag)
            self.bytes1.extend(struct.pack("<B", int(val.value)))
            return

        if kind == KVType.INT16:
            self.write_type(KV3BinaryNodeType.INT16, flag)
            self.bytes2.extend(struct.pack("<h", int(val.value)))
            return

        if kind == KVType.UINT16:
            self.write_type(KV3BinaryNodeType.UINT16, flag)
            self.bytes2.extend(struct.pack("<H", int(val.value)))
            return

        if kind == KVType.INT32:
            self.write_type(KV3BinaryNodeType.INT32, flag)
            self.bytes4.extend(struct.pack("<i", int(val.value)))
            return

        if kind == KVType.UINT32:
            self.write_type(KV3BinaryNodeType.UINT32, flag)
            self.bytes4.extend(struct.pack("<I", int(val.value)))
            return

        if kind == KVType.UINT64:
            self.write_type(KV3BinaryNodeType.UINT64, flag)
            self.bytes8.extend(struct.pack("<Q", int(val.value)))
            return

        if kind == KVType.FLOAT:
            self.write_type(KV3BinaryNodeType.FLOAT, flag)
            self.bytes4.extend(struct.pack("<f", float(val.value)))
            return

        if kind == KVType.STRING:
            self.write_type(KV3BinaryNodeType.STRING, flag)
            self.bytes4.extend(struct.pack("<i", self.get_string_id(str(val.value))))
            return

        if kind == KVType.BLOB:
            self.write_type(KV3BinaryNodeType.BINARY_BLOB, flag)
            blob = bytes(val.value)
            self.binary_blob_lengths.append(len(blob))
            self.binary_blobs.append(blob)
            return

        if kind == KVType.OBJECT:
            self.write_type(KV3BinaryNodeType.OBJECT, flag)
            self.count_objects += 1
            items = val.value
            self.write_object_length(len(items))
            for k, v in items.items():
                self.write_property(k, v if isinstance(v, KVValue) else wrap_kv(v))
            return

        if kind == KVType.ARRAY:
            self.write_type(KV3BinaryNodeType.ARRAY, flag)
            self.count_arrays += 1
            items = val.value
            # Empty array counts as 1 element in Source 2 allocation hints.
            self.count_array_elements += max(len(items), 1)
            self.bytes4.extend(struct.pack("<i", len(items)))
            for item in items:
                self.write_value_recursive(item if isinstance(item, KVValue) else wrap_kv(item))
            return

        raise ValueError(f"Unsupported KVType: {kind!r}")


def _write_lane(out: bytearray, lane: bytes | bytearray, alignment: int, start: int = 0) -> None:
    remaining = len(lane) - start
    if remaining <= 0:
        return
    _align_buf(out, alignment)
    out.extend(lane[start:])


def _compress_main_buffer(data: bytes, method: int) -> bytes:
    if method == COMPRESSION_UNCOMPRESSED:
        return data
    if method == COMPRESSION_LZ4:
        return _lz4_compress_block(data)
    if method == COMPRESSION_ZSTD:
        return _zstd_compress_block(data)
    raise ValueError(f"Unsupported KV3 compression method: {method}")


def _compress_binary_blobs(
    blobs: list[bytes],
    method: int,
) -> tuple[bytes, list[int]]:
    raw_all = b"".join(blobs)
    if method == COMPRESSION_UNCOMPRESSED:
        return raw_all, []
    if method == COMPRESSION_ZSTD:
        return _zstd_compress_block(raw_all), []
    if method == COMPRESSION_LZ4:
        # Chained 16 KiB LZ4 frames: each frame never spans two blobs, while
        # retaining up to 65535 bytes of prior decoded blob history as dictionary.
        out = bytearray()
        block_sizes: list[int] = []
        history = bytearray()
        for blob in blobs:
            seg_len = len(blob)
            for off in range(0, seg_len, COMPRESSION_FRAME_SIZE):
                chunk = blob[off : off + COMPRESSION_FRAME_SIZE]
                dict_slice = bytes(history[-65535:]) if history else b""
                encoded = _lz4_compress_block(chunk, dict_bytes=dict_slice)
                if len(encoded) == 0 or len(encoded) > 0xFFFF:
                    raise ValueError("Chained LZ4 blob frame exceeded uint16 size limit")
                block_sizes.append(len(encoded))
                out.extend(encoded)
                history.extend(chunk)
                if len(history) > 131072:
                    del history[:-65535]
        return bytes(out), block_sizes
    raise ValueError(f"Unsupported KV3 compression method: {method}")


def _write_header(out: bytearray, magic: int, format_guid: bytes, method: int) -> None:
    if len(format_guid) != 16:
        raise ValueError("KV3 format GUID must be 16 bytes")
    frame_size = COMPRESSION_FRAME_SIZE if method == COMPRESSION_LZ4 else 0
    out.extend(struct.pack("<I16sIHH", magic, format_guid, method, 0, frame_size))


def _build_v4_buffer(ctx: _SerializationContext, block_compressed_sizes: list[int]) -> tuple[bytes, int]:
    buf = bytearray()
    _write_lane(buf, ctx.bytes1, 1)
    _write_lane(buf, ctx.bytes2, 2)
    _write_lane(buf, ctx.bytes4, 4)
    if len(ctx.bytes8) > 0:
        _write_lane(buf, ctx.bytes8, 8)
    else:
        # Before v5, align to 8 even when the 8-byte lane is empty.
        _align_buf(buf, 8)

    strings_start = len(buf)
    for text in ctx.string_map:
        buf.extend(text.encode("utf-8"))
        buf.append(0)

    buf.extend(ctx.types)
    count_types = len(buf) - strings_start

    if len(ctx.binary_blob_lengths) == 0:
        buf.extend(struct.pack("<I", KV3_TRAILER))
    else:
        for length in ctx.binary_blob_lengths:
            buf.extend(struct.pack("<i", length))
        buf.extend(struct.pack("<I", KV3_TRAILER))
        for comp_size in block_compressed_sizes:
            buf.extend(struct.pack("<H", comp_size))

    return bytes(buf), count_types


def _serialize_v4(
    ctx: _SerializationContext,
    format_guid: bytes,
    method: int,
) -> bytes:
    has_blobs = len(ctx.binary_blob_lengths) > 0
    total_blob_bytes = sum(ctx.binary_blob_lengths)
    if has_blobs:
        compressed_blobs, block_sizes = _compress_binary_blobs(ctx.binary_blobs, method)
    else:
        compressed_blobs, block_sizes = b"", []

    main_buf, count_types = _build_v4_buffer(ctx, block_sizes)
    compressed_buf = _compress_main_buffer(main_buf, method)
    size_compressed_total = (
        len(compressed_buf) + len(compressed_blobs)
        if method == COMPRESSION_ZSTD
        else len(compressed_buf)
    )

    out = bytearray()
    _write_header(out, MAGIC4, format_guid, method)
    out.extend(
        struct.pack(
            "<iiiiHHiiiiii",
            len(ctx.bytes1),
            len(ctx.bytes4) // 4,
            len(ctx.bytes8) // 8,
            count_types,
            min(ctx.count_objects, 0xFFFF),
            min(ctx.count_arrays, 0xFFFF),
            len(main_buf),
            size_compressed_total,
            len(ctx.binary_blob_lengths),
            total_blob_bytes,
            len(ctx.bytes2) // 2,
            0,  # sizeBlockCompressedSizesBytes is 0 in v4
        )
    )
    out.extend(compressed_buf)
    if has_blobs:
        out.extend(compressed_blobs)
        out.extend(struct.pack("<I", KV3_TRAILER))
    return bytes(out)


def _build_v5_buffer1(ctx: _SerializationContext) -> tuple[bytes, int]:
    buf = bytearray()
    for text in ctx.string_map:
        buf.extend(text.encode("utf-8"))
        buf.append(0)
    string_bytes_len = len(buf)
    _align_buf(buf, 4)
    buf.extend(struct.pack("<i", len(ctx.string_map)))
    return bytes(buf), string_bytes_len


def _build_v5_buffer2(ctx: _SerializationContext, block_compressed_sizes: list[int]) -> bytes:
    buf = bytearray()
    buf.extend(ctx.object_lengths)
    _write_lane(buf, ctx.bytes1, 1)
    _write_lane(buf, ctx.bytes2, 2)
    _write_lane(buf, ctx.bytes4, 4, start=4)  # skip string count (lives in buffer 1)
    _write_lane(buf, ctx.bytes8, 8)
    buf.extend(ctx.types)
    for length in ctx.binary_blob_lengths:
        buf.extend(struct.pack("<i", length))
    buf.extend(struct.pack("<I", KV3_TRAILER))
    for comp_size in block_compressed_sizes:
        buf.extend(struct.pack("<H", comp_size))
    return bytes(buf)


def _serialize_v5(
    ctx: _SerializationContext,
    format_guid: bytes,
    method: int,
) -> bytes:
    buffer1, string_bytes_len = _build_v5_buffer1(ctx)
    has_blobs = len(ctx.binary_blob_lengths) > 0
    total_blob_bytes = sum(ctx.binary_blob_lengths)
    if has_blobs:
        compressed_blobs, block_sizes = _compress_binary_blobs(ctx.binary_blobs, method)
    else:
        compressed_blobs, block_sizes = b"", []

    buffer2 = _build_v5_buffer2(ctx, block_sizes)
    comp_b1 = _compress_main_buffer(buffer1, method)
    comp_b2 = _compress_main_buffer(buffer2, method)
    compressed = method != COMPRESSION_UNCOMPRESSED
    count_objects = len(ctx.object_lengths) // 4

    size_compressed_total = len(comp_b1) + len(comp_b2)
    if method == COMPRESSION_ZSTD:
        size_compressed_total += len(compressed_blobs)

    out = bytearray()
    _write_header(out, MAGIC5, format_guid, method)
    out.extend(
        struct.pack(
            "<iiiiHHiiiiiiiiiiiiiiiiii",
            string_bytes_len,
            1,  # countBytes4 in buffer 1 (string count)
            0,  # countBytes8 in buffer 1
            len(ctx.types),
            min(count_objects, 0xFFFF),
            min(ctx.count_arrays, 0xFFFF),
            len(buffer1) + len(buffer2),
            size_compressed_total,
            len(ctx.binary_blob_lengths),
            total_blob_bytes,
            0,  # countBytes2 in buffer 1
            len(block_sizes) * 2,
            len(buffer1),
            len(comp_b1) if compressed else 0,
            len(buffer2),
            len(comp_b2) if compressed else 0,
            len(ctx.bytes1),
            len(ctx.bytes2) // 2,
            len(ctx.bytes4) // 4 - 1,
            len(ctx.bytes8) // 8,
            ctx.count_nodes,
            count_objects,
            ctx.count_arrays,
            ctx.count_array_elements,
        )
    )
    out.extend(comp_b1)
    out.extend(comp_b2)
    if has_blobs:
        out.extend(compressed_blobs)
        out.extend(struct.pack("<I", KV3_TRAILER))
    return bytes(out)


def resolve_compression(method: int) -> int:
    """Resolve requested compression with clean Zstd fallback when unavailable."""
    if method == COMPRESSION_ZSTD and _zstd is None:
        return COMPRESSION_LZ4
    if method not in (COMPRESSION_UNCOMPRESSED, COMPRESSION_LZ4, COMPRESSION_ZSTD):
        raise ValueError(f"Unsupported KV3 compression method: {method}")
    return method


def serialize_kv3(
    data: KVDocument | KVValue | dict[str, Any],
    *,
    version: int | None = None,
    compression: int | None = None,
    format_guid: bytes | None = None,
) -> bytes:
    """Serialize a KVDocument, KVValue, or plain dict into Binary KV3 v4 or v5 bytes."""
    if isinstance(data, KVDocument):
        root = data.root
        eff_version = data.version if version is None else int(version)
        eff_comp = data.compression if compression is None else int(compression)
        eff_guid = data.format_guid if format_guid is None else bytes(format_guid)
    else:
        root = data if isinstance(data, KVValue) else wrap_kv(data)
        eff_version = 5 if version is None else int(version)
        eff_comp = COMPRESSION_LZ4 if compression is None else int(compression)
        eff_guid = GENERIC_FORMAT_GUID if format_guid is None else bytes(format_guid)

    if eff_version not in (4, 5):
        raise ValueError(f"Unsupported binary KV3 serialization version: {eff_version}")
    eff_comp = resolve_compression(eff_comp)

    ctx = _SerializationContext(eff_version)
    ctx.bytes4.extend(struct.pack("<I", 0xDEADBEEF))  # placeholder string count
    ctx.write_value_recursive(root)
    ctx.bytes4[0:4] = struct.pack("<i", len(ctx.string_map))

    if eff_version == 5:
        return _serialize_v5(ctx, eff_guid, eff_comp)
    return _serialize_v4(ctx, eff_guid, eff_comp)


# ---------------------------------------------------------------------------
# Binary KV3 Deserializer (v1..v5, Uncompressed / LZ4 / Zstd)


class _Cursor:
    __slots__ = ("data", "pos", "end")

    def __init__(self, data: memoryview, start: int = 0, end: int | None = None) -> None:
        self.data = data
        self.pos = start
        self.end = len(data) if end is None else end

    @property
    def remaining(self) -> int:
        return self.end - self.pos

    def take(self, n: int) -> memoryview:
        if n < 0 or self.pos + n > self.end:
            raise ValueError("KV3 buffer underrun")
        view = self.data[self.pos : self.pos + n]
        self.pos += n
        return view

    def unpack(self, fmt: str) -> tuple[Any, ...]:
        sz = struct.calcsize(fmt)
        return struct.unpack_from(fmt, self.data, self._advance(sz))

    def _advance(self, sz: int) -> int:
        if self.pos + sz > self.end:
            raise ValueError("KV3 buffer underrun")
        at = self.pos
        self.pos += sz
        return at

    def u8(self) -> int:
        return self.data[self._advance(1)]

    def i8(self) -> int:
        return struct.unpack_from("<b", self.data, self._advance(1))[0]

    def u16(self) -> int:
        return struct.unpack_from("<H", self.data, self._advance(2))[0]

    def i16(self) -> int:
        return struct.unpack_from("<h", self.data, self._advance(2))[0]

    def u32(self) -> int:
        return struct.unpack_from("<I", self.data, self._advance(4))[0]

    def i32(self) -> int:
        return struct.unpack_from("<i", self.data, self._advance(4))[0]

    def u64(self) -> int:
        return struct.unpack_from("<Q", self.data, self._advance(8))[0]

    def i64(self) -> int:
        return struct.unpack_from("<q", self.data, self._advance(8))[0]

    def f32(self) -> float:
        return struct.unpack_from("<f", self.data, self._advance(4))[0]

    def f64(self) -> float:
        return struct.unpack_from("<d", self.data, self._advance(8))[0]


class _LaneBuffers:
    __slots__ = ("b1", "b2", "b4", "b8")

    def __init__(self, b1: _Cursor, b2: _Cursor, b4: _Cursor, b8: _Cursor) -> None:
        self.b1 = b1
        self.b2 = b2
        self.b4 = b4
        self.b8 = b8


class _DecodeContext:
    def __init__(self, version: int) -> None:
        self.version = version
        self.types = _Cursor(memoryview(b""))
        self.object_lengths = _Cursor(memoryview(b""))
        self.strings: list[str] = []
        self.blobs: list[bytes] = []
        self.next_blob = 0
        self.buf = _LaneBuffers(
            _Cursor(memoryview(b"")),
            _Cursor(memoryview(b"")),
            _Cursor(memoryview(b"")),
            _Cursor(memoryview(b"")),
        )
        self.aux = self.buf


def _normalize_flag(raw: int, version: int) -> KVFlag:
    if version >= 3:
        if raw > 6:
            raise ValueError(f"Unexpected KV3 flag {raw}")
        return KVFlag(raw)
    if raw & 4:
        raw ^= 4
    mapping = {
        0: KVFlag.NONE,
        1: KVFlag.RESOURCE,
        2: KVFlag.RESOURCE_NAME,
        8: KVFlag.PANORAMA,
        16: KVFlag.SOUND_EVENT,
        32: KVFlag.SUB_CLASS,
    }
    if raw not in mapping:
        raise ValueError(f"Unexpected legacy KV3 flag {raw}")
    return mapping[raw]


def _read_type(ctx: _DecodeContext) -> tuple[KV3BinaryNodeType, KVFlag]:
    raw = ctx.types.u8()
    flag = KVFlag.NONE
    if ctx.version >= 3:
        if raw & 0x80:
            flag = _normalize_flag(ctx.types.u8(), ctx.version)
        if raw & 0x40:
            ctx.types.u8()
        raw &= 0x3F
    elif raw & 0x80:
        raw &= 0x7F
        flag = _normalize_flag(ctx.types.u8(), ctx.version)
    return KV3BinaryNodeType(raw), flag


def _read_strings_from_cursor(cur: _Cursor, count: int) -> list[str]:
    raw = cur.data[cur.pos : cur.end].tobytes()
    pos = 0
    out: list[str] = []
    for _ in range(count):
        nul = raw.find(b"\x00", pos)
        if nul < 0:
            raise ValueError("Unterminated KV3 string")
        out.append(raw[pos:nul].decode("utf-8", errors="replace"))
        pos = nul + 1
    cur.pos += pos
    return out


def _get_string(ctx: _DecodeContext, sid: int) -> str:
    if 0 <= sid < len(ctx.strings):
        return ctx.strings[sid]
    return ""


def _read_value(
    ctx: _DecodeContext,
    node_type: KV3BinaryNodeType,
    flag: KVFlag,
    lane: _LaneBuffers,
) -> KVValue:
    buf = ctx.buf
    if node_type == KV3BinaryNodeType.NULL:
        return KVValue(KVType.NULL, None, flag)
    if node_type == KV3BinaryNodeType.BOOLEAN_TRUE:
        return KVValue(KVType.BOOL, True, flag)
    if node_type == KV3BinaryNodeType.BOOLEAN_FALSE:
        return KVValue(KVType.BOOL, False, flag)
    if node_type == KV3BinaryNodeType.INT64_ZERO:
        return KVValue(KVType.INT64, 0, flag)
    if node_type == KV3BinaryNodeType.INT64_ONE:
        return KVValue(KVType.INT64, 1, flag)
    if node_type == KV3BinaryNodeType.DOUBLE_ZERO:
        return KVValue(KVType.DOUBLE, 0.0, flag)
    if node_type == KV3BinaryNodeType.DOUBLE_ONE:
        return KVValue(KVType.DOUBLE, 1.0, flag)
    if node_type == KV3BinaryNodeType.UINT32_ZERO:
        return KVValue(KVType.UINT32, 0, flag)
    if node_type == KV3BinaryNodeType.UINT32_ONE:
        return KVValue(KVType.UINT32, 1, flag)

    if node_type == KV3BinaryNodeType.BOOLEAN:
        return KVValue(KVType.BOOL, lane.b1.u8() != 0, flag)
    if node_type == KV3BinaryNodeType.INT8:
        return KVValue(KVType.INT8, lane.b1.i8(), flag)
    if node_type == KV3BinaryNodeType.UINT8:
        return KVValue(KVType.UINT8, lane.b1.u8(), flag)
    if node_type == KV3BinaryNodeType.INT16:
        return KVValue(KVType.INT16, lane.b2.i16(), flag)
    if node_type == KV3BinaryNodeType.UINT16:
        return KVValue(KVType.UINT16, lane.b2.u16(), flag)
    if node_type == KV3BinaryNodeType.INT32:
        return KVValue(KVType.INT32, lane.b4.i32(), flag)
    if node_type == KV3BinaryNodeType.UINT32:
        return KVValue(KVType.UINT32, lane.b4.u32(), flag)
    if node_type == KV3BinaryNodeType.FLOAT:
        return KVValue(KVType.FLOAT, lane.b4.f32(), flag)
    if node_type == KV3BinaryNodeType.INT64:
        return KVValue(KVType.INT64, lane.b8.i64(), flag)
    if node_type == KV3BinaryNodeType.UINT64:
        return KVValue(KVType.UINT64, lane.b8.u64(), flag)
    if node_type == KV3BinaryNodeType.DOUBLE:
        return KVValue(KVType.DOUBLE, lane.b8.f64(), flag)

    if node_type == KV3BinaryNodeType.STRING:
        return KVValue(KVType.STRING, _get_string(ctx, buf.b4.i32()), flag)

    if node_type == KV3BinaryNodeType.BINARY_BLOB:
        if ctx.version < 2:
            length = buf.b4.i32()
            raw = buf.b1.take(length).tobytes() if length > 0 else b""
            return KVValue(KVType.BLOB, raw, flag)
        if ctx.next_blob >= len(ctx.blobs):
            raise ValueError("KV3 blob index out of range")
        blob = ctx.blobs[ctx.next_blob]
        ctx.next_blob += 1
        return KVValue(KVType.BLOB, blob, flag)

    if node_type == KV3BinaryNodeType.ARRAY:
        length = buf.b4.i32()
        if length < 0:
            raise ValueError("Negative KV3 array length")
        items: list[KVValue] = []
        for _ in range(length):
            sub_t, sub_f = _read_type(ctx)
            items.append(_read_value(ctx, sub_t, sub_f, ctx.buf))
        return KVValue(KVType.ARRAY, items, flag)

    if node_type in (
        KV3BinaryNodeType.ARRAY_TYPED,
        KV3BinaryNodeType.ARRAY_TYPE_BYTE_LENGTH,
        KV3BinaryNodeType.ARRAY_TYPE_AUXILIARY_BUFFER,
    ):
        length = buf.b4.i32() if node_type == KV3BinaryNodeType.ARRAY_TYPED else buf.b1.u8()
        if length < 0:
            raise ValueError("Negative KV3 typed array length")
        sub_t, sub_f = _read_type(ctx)
        if node_type == KV3BinaryNodeType.ARRAY_TYPE_AUXILIARY_BUFFER:
            prev_buf = ctx.buf
            ctx.buf = ctx.aux
            try:
                items = [_read_value(ctx, sub_t, sub_f, ctx.aux) for _ in range(length)]
            finally:
                ctx.buf = prev_buf
        else:
            items = [_read_value(ctx, sub_t, sub_f, ctx.buf) for _ in range(length)]
        return KVValue(KVType.ARRAY, items, flag)

    if node_type == KV3BinaryNodeType.OBJECT:
        length = ctx.object_lengths.i32() if ctx.version >= 5 else buf.b4.i32()
        if length < 0:
            raise ValueError("Negative KV3 object length")
        obj: dict[str, KVValue] = {}
        for _ in range(length):
            sub_t, sub_f = _read_type(ctx)
            name = _get_string(ctx, ctx.buf.b4.i32())
            obj[name] = _read_value(ctx, sub_t, sub_f, ctx.buf)
        return KVValue(KVType.OBJECT, obj, flag)

    raise ValueError(f"Unknown KV3 node type: {node_type}")


def _slice_lanes(raw: memoryview, c1: int, c2: int, c4: int, c8: int, *, align8_empty: bool) -> tuple[_LaneBuffers, int]:
    off = 0
    empty = _Cursor(memoryview(b""))
    b1 = b2 = b4 = b8 = empty
    if c1 > 0:
        b1 = _Cursor(raw, off, off + c1)
        off += c1
    if c2 > 0:
        off = _align_up(off, 2)
        b2 = _Cursor(raw, off, off + c2 * 2)
        off += c2 * 2
    if c4 > 0:
        off = _align_up(off, 4)
        b4 = _Cursor(raw, off, off + c4 * 4)
        off += c4 * 4
    if c8 > 0:
        off = _align_up(off, 8)
        b8 = _Cursor(raw, off, off + c8 * 8)
        off += c8 * 8
    elif align8_empty:
        off = _align_up(off, 8)
    return _LaneBuffers(b1, b2, b4, b8), off


def deserialize_kv3(data: bytes | bytearray | memoryview) -> KVDocument:
    """Decode a Source 2 Binary KV3 block (v1..v5) into a typed KVDocument."""
    mv = memoryview(data)
    cur = _Cursor(mv)
    magic = cur.u32()
    version = magic & 0xFF
    if (magic & 0xFFFFFF00) != 0x4B563300 or not (1 <= version <= 5):
        raise ValueError(f"Unsupported binary KV3 magic: {magic:#010x}")

    format_guid = cur.take(16).tobytes()
    compression = cur.u32()
    if compression not in (COMPRESSION_UNCOMPRESSED, COMPRESSION_LZ4, COMPRESSION_ZSTD):
        raise ValueError(f"Unsupported KV3 compression method: {compression}")

    frame_size = 0
    count_b2 = 0
    count_types = 0
    count_blocks = 0
    size_blobs = 0

    if version == 1:
        count_b1, count_b4, count_b8, size_u_total = cur.unpack("<iiii")
        size_c_total = cur.remaining
    else:
        dict_id, frame_size = cur.unpack("<HH")
        if dict_id != 0:
            raise ValueError(f"Unsupported KV3 compression dictionary id: {dict_id}")
        (
            count_b1,
            count_b4,
            count_b8,
            count_types,
            _count_obj_u16,
            _count_arr_u16,
            size_u_total,
            size_c_total,
            count_blocks,
            size_blobs,
        ) = cur.unpack("<iiiiHHiiii")

    if version >= 4:
        count_b2, _size_block_comp_sizes = cur.unpack("<ii")

    size_u1 = size_u_total
    size_c1 = size_c_total
    size_u2 = 0
    size_c2 = 0
    b2c1 = b2c2 = b2c4 = b2c8 = b2objects = 0
    if version >= 5:
        (
            size_u1,
            size_c1,
            size_u2,
            size_c2,
            b2c1,
            b2c2,
            b2c4,
            b2c8,
            _count_nodes,
            b2objects,
            _count_arrays,
            _count_array_elems,
        ) = cur.unpack("<iiiiiiiiiiii")

    zstd_with_blobs = version < 5 and compression == COMPRESSION_ZSTD
    b1_src_len = size_u1 if compression == COMPRESSION_UNCOMPRESSED else size_c1
    b1_src = cur.take(b1_src_len)
    b1_decomp_len = size_u1 + (size_blobs if zstd_with_blobs else 0)
    if compression == COMPRESSION_UNCOMPRESSED:
        b1_raw = b1_src.tobytes()
    elif compression == COMPRESSION_LZ4:
        b1_raw = _lz4_decompress_block(b1_src, size_u1)
    else:
        b1_raw = _zstd_decompress_block(b1_src, b1_decomp_len)

    b1_mv = memoryview(b1_raw)[:size_u1]
    ctx = _DecodeContext(version)
    b1_lanes, offset = _slice_lanes(
        b1_mv, count_b1, count_b2, count_b4, count_b8, align8_empty=(version < 5)
    )
    count_strings = b1_lanes.b4.i32()
    if count_strings < 0:
        raise ValueError("Negative KV3 string count")

    blob_sizes_cur = _Cursor(memoryview(b""))
    if version >= 5:
        ctx.aux = b1_lanes
        ctx.strings = _read_strings_from_cursor(ctx.aux.b1, count_strings)
    else:
        ctx.buf = b1_lanes
        ctx.aux = b1_lanes
        str_cur = _Cursor(b1_mv, offset, size_u1)
        strings_start = offset
        ctx.strings = _read_strings_from_cursor(str_cur, count_strings)
        offset = str_cur.pos
        if version == 1:
            types_len = size_u_total - offset - 4
        else:
            types_len = count_types - offset + strings_start
        ctx.types = _Cursor(b1_mv, offset, offset + types_len)
        offset += types_len
        if count_blocks == 0:
            trailer = _Cursor(b1_mv, offset, size_u1).u32()
            if trailer != KV3_TRAILER:
                raise ValueError(f"Bad KV3 v1..4 trailer: {trailer:#010x}")
        else:
            blob_sizes_cur = _Cursor(b1_mv, offset, size_u1)

    if version >= 5:
        b2_src_len = size_u2 if compression == COMPRESSION_UNCOMPRESSED else size_c2
        b2_src = cur.take(b2_src_len)
        if compression == COMPRESSION_UNCOMPRESSED:
            b2_raw = b2_src.tobytes()
        elif compression == COMPRESSION_LZ4:
            b2_raw = _lz4_decompress_block(b2_src, size_u2)
        else:
            b2_raw = _zstd_decompress_block(b2_src, size_u2)
        b2_mv = memoryview(b2_raw)
        obj_end = b2objects * 4
        ctx.object_lengths = _Cursor(b2_mv, 0, obj_end)
        # Slice Buffer 2 lanes using absolute offsets from start of Buffer 2
        # so alignment matches BuildVersion5Buffer2 (object_lengths is 4-aligned).
        o = obj_end
        empty = _Cursor(memoryview(b""))
        lb1 = lb2 = lb4 = lb8 = empty
        if b2c1 > 0:
            lb1 = _Cursor(b2_mv, o, o + b2c1)
            o += b2c1
        if b2c2 > 0:
            o = _align_up(o, 2)
            lb2 = _Cursor(b2_mv, o, o + b2c2 * 2)
            o += b2c2 * 2
        if b2c4 > 0:
            o = _align_up(o, 4)
            lb4 = _Cursor(b2_mv, o, o + b2c4 * 4)
            o += b2c4 * 4
        if b2c8 > 0:
            o = _align_up(o, 8)
            lb8 = _Cursor(b2_mv, o, o + b2c8 * 8)
            o += b2c8 * 8
        ctx.buf = _LaneBuffers(lb1, lb2, lb4, lb8)
        ctx.types = _Cursor(b2_mv, o, o + count_types)
        o += count_types
        if count_blocks == 0:
            trailer = _Cursor(b2_mv, o, size_u2).u32()
            if trailer != KV3_TRAILER:
                raise ValueError(f"Bad KV3 v5 trailer: {trailer:#010x}")
        else:
            blob_sizes_cur = _Cursor(b2_mv, o, size_u2)

    if count_blocks > 0:
        blob_lengths = [blob_sizes_cur.i32() for _ in range(count_blocks)]
        trailer = blob_sizes_cur.u32()
        if trailer != KV3_TRAILER:
            raise ValueError(f"Bad KV3 blob-length trailer: {trailer:#010x}")
        if sum(blob_lengths) != size_blobs:
            raise ValueError("KV3 blob lengths do not sum to size_blobs")

        if compression == COMPRESSION_UNCOMPRESSED:
            raw_blobs = cur.take(size_blobs).tobytes()
        elif compression == COMPRESSION_LZ4:
            decoded_all = bytearray()
            for blen in blob_lengths:
                if blen < 0:
                    raise ValueError("Negative KV3 blob length")
                done = 0
                while done < blen:
                    comp_len = blob_sizes_cur.u16()
                    frame_len = min(frame_size, blen - done)
                    comp_slice = cur.take(comp_len)
                    dict_slice = bytes(decoded_all[-65535:]) if decoded_all else b""
                    chunk = _lz4_decompress_block(comp_slice, frame_len, dict_bytes=dict_slice)
                    decoded_all.extend(chunk)
                    done += len(chunk)
            raw_blobs = bytes(decoded_all)
        elif version >= 5:
            comp_blobs_len = size_c_total - size_c1 - size_c2
            if comp_blobs_len < 0:
                raise ValueError("Invalid KV3 v5 compressed blob size")
            raw_blobs = _zstd_decompress_block(cur.take(comp_blobs_len), size_blobs)
        else:
            raw_blobs = b1_raw[size_u1 : size_u1 + size_blobs]

        final_trailer = cur.u32()
        if final_trailer != KV3_TRAILER:
            raise ValueError(f"Bad KV3 final blob trailer: {final_trailer:#010x}")

        pos = 0
        for blen in blob_lengths:
            ctx.blobs.append(raw_blobs[pos : pos + blen])
            pos += blen

    root_t, root_f = _read_type(ctx)
    root = _read_value(ctx, root_t, root_f, ctx.buf)
    return KVDocument(
        root=root,
        format_guid=format_guid,
        version=version,
        compression=compression,
    )


# ---------------------------------------------------------------------------
# Source 2 v12 Compiled Resource Container Splicing


def parse_resource_blocks(payload: bytes | bytearray | memoryview) -> tuple[int, int, list[tuple[bytes, bytes]], bytes]:
    """Parse a Source 2 v12 resource into ``(header_ver, res_ver, [(fourcc, bytes), ...], trailing)``."""
    data = bytes(payload)
    if len(data) < _RES_HEADER.size:
        raise ValueError("Not a compiled Source 2 resource")
    _file_size, header_version, resource_version, block_offset, count = _RES_HEADER.unpack_from(data, 0)
    if header_version != 12 or count > 4096:
        raise ValueError(f"Unsupported Source 2 resource header version {header_version}")
    table = 8 + block_offset
    blocks: list[tuple[bytes, bytes]] = []
    max_end = table + count * _RES_BLOCK.size
    for idx in range(count):
        at = table + idx * _RES_BLOCK.size
        if at + _RES_BLOCK.size > len(data):
            raise ValueError("Resource block table out of range")
        tag, relative, size = _RES_BLOCK.unpack_from(data, at)
        offset = at + 4 + relative
        if size > 0 and (offset > len(data) or size > len(data) - offset):
            raise ValueError("Resource block payload out of range")
        block_bytes = data[offset : offset + size] if size > 0 else b""
        blocks.append((tag, block_bytes))
        if size > 0:
            max_end = max(max_end, offset + size)
    trailing = data[max_end:]
    return header_version, resource_version, blocks, trailing


def build_resource(
    blocks: list[tuple[bytes, bytes]],
    *,
    header_version: int = 12,
    resource_version: int = 0,
    trailing: bytes = b"",
) -> bytes:
    """Assemble a Source 2 v12 compiled resource preserving block order and 16-byte alignment."""
    count = len(blocks)
    if count > 4096:
        raise ValueError("Too many Source 2 resource blocks")
    table_start = _RES_HEADER.size  # 16
    table_end = table_start + count * _RES_BLOCK.size
    offsets: list[int] = []
    payload = bytearray()
    cur = table_end
    for idx, (tag, content) in enumerate(blocks):
        if len(tag) != 4:
            raise ValueError("Resource block FourCC must be 4 bytes")
        if idx > 0 and len(content) > 0:
            aligned = _align_up(cur, 16)
            if aligned > cur:
                payload.extend(b"\x00" * (aligned - cur))
                cur = aligned
        offsets.append(cur)
        payload.extend(content)
        cur += len(content)

    total_size = table_end + len(payload) + len(trailing)
    out = bytearray()
    out.extend(_RES_HEADER.pack(total_size, header_version, resource_version, 8, count))
    for idx, (tag, content) in enumerate(blocks):
        entry_pos = table_start + idx * _RES_BLOCK.size
        rel_offset = (offsets[idx] - (entry_pos + 4)) if len(content) > 0 else 0
        out.extend(_RES_BLOCK.pack(tag, rel_offset, len(content)))
    out.extend(payload)
    out.extend(trailing)
    return bytes(out)


def splice_resource_block(
    donor_payload: bytes | bytearray | memoryview,
    block_tag: str | bytes,
    new_block_bytes: bytes,
    *,
    block_index: int = 0,
) -> bytes:
    """Replace one named block (e.g. DATA) in a compiled resource, preserving all other blocks byte-for-byte."""
    tag_bytes = block_tag.encode("ascii") if isinstance(block_tag, str) else bytes(block_tag)
    if len(tag_bytes) != 4:
        raise ValueError("block_tag must be 4 ASCII bytes")
    header_version, resource_version, blocks, trailing = parse_resource_blocks(donor_payload)
    replaced = False
    seen = 0
    updated: list[tuple[bytes, bytes]] = []
    for tag, content in blocks:
        if tag == tag_bytes:
            if seen == block_index:
                updated.append((tag, bytes(new_block_bytes)))
                replaced = True
            else:
                updated.append((tag, content))
            seen += 1
        else:
            updated.append((tag, content))
    if not replaced:
        raise ValueError(f"Resource block {tag_bytes!r} (index {block_index}) not found")
    return build_resource(
        updated,
        header_version=header_version,
        resource_version=resource_version,
        trailing=trailing,
    )


def read_resource_kv3(
    payload: bytes | bytearray | memoryview,
    block_tag: str = "DATA",
    block_index: int = 0,
) -> KVDocument:
    """Read and decode a Binary KV3 block from a Source 2 v12 compiled resource."""
    tag_bytes = block_tag.encode("ascii")
    _hv, _rv, blocks, _trailing = parse_resource_blocks(payload)
    seen = 0
    for tag, content in blocks:
        if tag == tag_bytes:
            if seen == block_index:
                return deserialize_kv3(content)
            seen += 1
    raise ValueError(f"Resource block {block_tag!r} (index {block_index}) not found")


def write_resource_kv3(
    donor_payload: bytes | bytearray | memoryview,
    doc: KVDocument | KVValue | dict[str, Any],
    *,
    block_tag: str = "DATA",
    block_index: int = 0,
    version: int | None = None,
    compression: int | None = None,
) -> bytes:
    """Serialize a KV3 document and splice it into a donor compiled resource."""
    kv3_bytes = serialize_kv3(doc, version=version, compression=compression)
    return splice_resource_block(donor_payload, block_tag, kv3_bytes, block_index=block_index)


__all__ = [
    "COMPRESSION_FRAME_SIZE",
    "COMPRESSION_LZ4",
    "COMPRESSION_UNCOMPRESSED",
    "COMPRESSION_ZSTD",
    "GENERIC_FORMAT_GUID",
    "KV3BinaryNodeType",
    "KV3_TRAILER",
    "KVDocument",
    "KVFlag",
    "KVType",
    "KVValue",
    "MAGIC0",
    "MAGIC1",
    "MAGIC2",
    "MAGIC3",
    "MAGIC4",
    "MAGIC5",
    "build_resource",
    "deserialize_kv3",
    "kv_array",
    "kv_blob",
    "kv_bool",
    "kv_double",
    "kv_float",
    "kv_int16",
    "kv_int32",
    "kv_int64",
    "kv_int8",
    "kv_null",
    "kv_object",
    "kv_string",
    "kv_uint16",
    "kv_uint32",
    "kv_uint64",
    "kv_uint8",
    "parse_resource_blocks",
    "read_resource_kv3",
    "resolve_compression",
    "serialize_kv3",
    "splice_resource_block",
    "unwrap_kv",
    "wrap_kv",
    "write_resource_kv3",
]
