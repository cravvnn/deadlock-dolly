"""Pure-Python + NumPy OpenEXR single-part and multi-part scanline I/O.

Supports uncompressed (NONE), single-scanline zlib (ZIPS), and 16-scanline
zlib (ZIP / ZIP16) with OpenEXR byte-interleave and delta predictor, HALF
(float16) and FLOAT (float32) channels, Rec.709 chromaticities, custom string
and float metadata attributes, zero-copy raw chunk passthrough for multi-part
assembly, and atomic temporary-file publication.

Interoperates directly with the native OpenEXRCore + libdeflate writer in
``native/src/dolly_exr_writer.cpp`` so Python AOV post-processing (Players HDR
EXR, 0-pass depth normals, Shadows-only multiply, and multi-part EXR assembly)
reads and writes standard OpenEXR files accepted by Nuke, Blender, After
Effects, and DaVinci Resolve.
"""
from __future__ import annotations

from collections.abc import Callable, Mapping, Sequence
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from dataclasses import dataclass, field
import atexit
import mmap
import os
from pathlib import Path
import secrets
import struct
import sys
import threading
from typing import BinaryIO
import zlib

import numpy as np

EXR_MAGIC = 20000630
EXR_VERSION = 2
EXR_FLAG_TILED = 0x00000200
EXR_FLAG_LONG_NAMES = 0x00000400
EXR_FLAG_DEEP = 0x00000800
EXR_FLAG_MULTIPART = 0x00001000

RESERVED_ATTR_NAMES = frozenset((
    "channels",
    "compression",
    "dataWindow",
    "displayWindow",
    "lineOrder",
    "pixelAspectRatio",
    "screenWindowCenter",
    "screenWindowWidth",
    "chromaticities",
    "name",
    "type",
    "chunkCount",
))

COMPRESSION_NONE = 0
COMPRESSION_ZIPS = 2
COMPRESSION_ZIP = 3

COMPRESSION_NAME_TO_CODE = {
    "none": COMPRESSION_NONE,
    "zips": COMPRESSION_ZIPS,
    "zip": COMPRESSION_ZIP,
    "zip16": COMPRESSION_ZIP,
}
COMPRESSION_CODE_TO_NAME = {
    COMPRESSION_NONE: "none",
    COMPRESSION_ZIPS: "zips",
    COMPRESSION_ZIP: "zip",
}

PIXEL_HALF = 1
PIXEL_FLOAT = 2

REC709_CHROMATICITIES = (0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290)
MAX_EXR_PIXELS = 256 * 1024 * 1024  # 16K x 16K safety ceiling
_MAX_DEPTH_EXR_PIXELS = 64 * 1024 * 1024

_XOR_BIAS_U8 = np.uint8(0x80)
_XOR_ODD_U64 = np.uint64(0x8000800080008000)
_PARALLEL_MIN_BYTES = 2 * 1024 * 1024
_PARALLEL_MIN_CHUNKS = 4
_MAX_CODEC_WORKERS = 12
_STREAM_BUFFER_BYTES = 4 * 1024 * 1024
_IS_LITTLE_ENDIAN = sys.byteorder == "little"
_PACK_SINGLE_CHUNK_HDR = struct.Struct("<ii").pack
_PACK_MULTI_CHUNK_HDR = struct.Struct("<iii").pack

_CODEC_POOL_LOCK = threading.Lock()
_CODEC_POOL: ThreadPoolExecutor | None = None


def _shutdown_codec_pool() -> None:
    global _CODEC_POOL
    with _CODEC_POOL_LOCK:
        pool = _CODEC_POOL
        _CODEC_POOL = None
    if pool is not None:
        pool.shutdown(wait=False)


def _get_codec_pool() -> ThreadPoolExecutor:
    """Return a persistent bounded thread pool shared across EXR chunk codecs."""
    global _CODEC_POOL
    pool = _CODEC_POOL
    if pool is not None:
        return pool
    with _CODEC_POOL_LOCK:
        if _CODEC_POOL is None:
            cpus = os.cpu_count() or 1
            max_w = min(_MAX_CODEC_WORKERS, max(2, (cpus * 3) // 4))
            _CODEC_POOL = ThreadPoolExecutor(max_workers=max_w, thread_name_prefix="dolly-exr")
            atexit.register(_shutdown_codec_pool)
        return _CODEC_POOL


class ExrError(ValueError):
    """Raised when an OpenEXR file or part cannot be read or written."""


@dataclass
class ExrPart:
    """In-memory scanline OpenEXR part backed by 2D NumPy channel arrays."""

    name: str
    width: int
    height: int
    channels: dict[str, np.ndarray]
    compression: str = "zip"
    string_attrs: dict[str, str] = field(default_factory=dict)
    float_attrs: dict[str, float] = field(default_factory=dict)
    write_rec709: bool = True
    chromaticities: tuple[float, ...] | None = None


@dataclass
class RawExrPart:
    """Validated scanline OpenEXR part whose compressed chunks pass through without re-encoding."""

    name: str
    width: int
    height: int
    compression: str
    # channels lists (channel_name, pixel_type) in ascending ASCII order.
    channels: list[tuple[str, int]]
    # source_data holds the backing EXR bytes referenced by chunk_spans.
    source_data: bytes
    # chunk_spans stores (y_coord, payload_offset, packed_size) per scanline chunk.
    chunk_spans: list[tuple[int, int, int]]
    string_attrs: dict[str, str] = field(default_factory=dict)
    float_attrs: dict[str, float] = field(default_factory=dict)
    write_rec709: bool = True
    chromaticities: tuple[float, ...] | None = None


def _pack_attr(name: str, kind: str, payload: bytes) -> bytes:
    """Encode a single OpenEXR header attribute."""
    return name.encode("ascii") + b"\0" + kind.encode("ascii") + b"\0" + struct.pack("<i", len(payload)) + payload


def _parse_compression_code(compression: str | None) -> int:
    """Resolve a compression name to its OpenEXR compression code."""
    comp_key = str(compression or "zip").lower()
    if comp_key not in COMPRESSION_NAME_TO_CODE:
        raise ExrError(f"Unsupported Python EXR compression: {compression!r}")
    return COMPRESSION_NAME_TO_CODE[comp_key]


def _validate_part(part: ExrPart) -> tuple[int, int, int, list[tuple[str, int, np.ndarray]]]:
    """Validate an in-memory ExrPart and normalize its channels to little-endian contiguous arrays."""
    if not isinstance(part.width, int) or not isinstance(part.height, int):
        raise ExrError("EXR width and height must be integers")
    if part.width <= 0 or part.height <= 0 or part.width * part.height > MAX_EXR_PIXELS:
        raise ExrError(f"Unsupported EXR dimensions: {part.width}x{part.height}")
    comp_code = _parse_compression_code(part.compression)
    if not part.channels:
        raise ExrError("EXR part must have at least one channel")

    ordered: list[tuple[str, int, np.ndarray]] = []
    for ch_name in sorted(part.channels.keys()):
        if not ch_name or not ch_name.isascii():
            raise ExrError(f"Invalid EXR channel name: {ch_name!r}")
        arr = np.asarray(part.channels[ch_name])
        if arr.shape != (part.height, part.width):
            raise ExrError(f"Channel {ch_name!r} shape {arr.shape} != {(part.height, part.width)}")
        if arr.dtype == np.float16:
            ptype = PIXEL_HALF
            buf = np.ascontiguousarray(arr, dtype="<f2")
        else:
            ptype = PIXEL_FLOAT
            buf = np.ascontiguousarray(arr, dtype="<f4")
        ordered.append((ch_name, ptype, buf))
    return part.width, part.height, comp_code, ordered


def _validate_raw_part(part: RawExrPart) -> tuple[int, int, int, list[tuple[str, int]]]:
    """Validate a RawExrPart's dimensions, compression, channels, and chunk count."""
    if not isinstance(part.width, int) or not isinstance(part.height, int):
        raise ExrError("EXR width and height must be integers")
    if part.width <= 0 or part.height <= 0 or part.width * part.height > MAX_EXR_PIXELS:
        raise ExrError(f"Unsupported EXR dimensions: {part.width}x{part.height}")
    comp_code = _parse_compression_code(part.compression)
    if not part.channels:
        raise ExrError("EXR part must have at least one channel")
    expected_chunks = (part.height + _lines_per_chunk(comp_code) - 1) // _lines_per_chunk(comp_code)
    if len(part.chunk_spans) != expected_chunks:
        raise ExrError(f"Raw EXR chunk count {len(part.chunk_spans)} != expected {expected_chunks}")
    src_len = len(part.source_data)
    for _y0, payload_off, packed_size in part.chunk_spans:
        if payload_off < 0 or packed_size < 0 or payload_off + packed_size > src_len:
            raise ExrError("Raw EXR chunk span exceeds source buffer bounds")
    return part.width, part.height, comp_code, part.channels


def _zip_compress_array(
    src: np.ndarray,
    reordered_buf: np.ndarray | None = None,
    pred_buf: np.ndarray | None = None,
) -> bytes:
    """Apply OpenEXR byte-interleave, mod-256 delta predictor, and zlib compression."""
    n = src.size
    if n == 0:
        return b""

    # Split even and odd byte lanes into the first and second halves.
    half = (n + 1) >> 1
    reordered = np.empty(n, dtype=np.uint8) if reordered_buf is None else reordered_buf[:n]
    reordered[:half] = src[0::2]
    reordered[half:] = src[1::2]

    # Exact mod-256 OpenEXR horizontal predictor: (r[i] - r[i-1] + 128) mod 256 == (r[i] - r[i-1]) ^ 0x80.
    pred = np.empty(n, dtype=np.uint8) if pred_buf is None else pred_buf[:n]
    pred[0] = reordered[0]
    if n > 1:
        np.subtract(reordered[1:], reordered[:-1], out=pred[1:])
        pred[1:] ^= _XOR_BIAS_U8

    # Compress directly from the contiguous uint8 buffer without an extra tobytes() copy.
    packed = zlib.compress(pred, level=4)
    return packed if len(packed) < n else src.tobytes()


def _zip_compress_block(raw: bytes) -> bytes:
    """Compress an OpenEXR ZIP/ZIPS scanline block from raw bytes."""
    if not raw:
        return raw
    return _zip_compress_array(np.frombuffer(raw, dtype=np.uint8))


def _zip_decompress_to_array(
    packed: bytes | memoryview,
    expected_len: int,
    reordered_buf: np.ndarray | None = None,
    out_buf: np.ndarray | None = None,
) -> np.ndarray:
    """Decompress an OpenEXR ZIP/ZIPS block into a 1D uint8 NumPy array."""
    if expected_len == 0:
        return np.empty(0, dtype=np.uint8)
    packed_len = len(packed)
    if packed_len == expected_len:
        return np.frombuffer(packed, dtype=np.uint8)
    if packed_len > expected_len:
        raise ExrError("ZIP chunk larger than uncompressed scanline block")
    try:
        dec = zlib.decompress(packed)
    except zlib.error as exc:
        raise ExrError(f"Corrupt EXR ZIP chunk: {exc}") from exc
    if len(dec) != expected_len:
        raise ExrError(f"Decoded EXR ZIP chunk size {len(dec)} != expected {expected_len}")

    # Undo the OpenEXR predictor in exact mod-256 uint8 arithmetic:
    # sum_{i=0..k} (p[i] - 128*[i>0]) == (sum_{i=0..k} p[i]) ^ (0x80 if k is odd else 0) (mod 256).
    buf = np.frombuffer(dec, dtype=np.uint8)
    reordered = np.empty(expected_len, dtype=np.uint8) if reordered_buf is None else reordered_buf[:expected_len]
    np.cumsum(buf, dtype=np.uint8, out=reordered)
    aligned = expected_len & ~7
    if aligned:
        reordered[:aligned].view("<u8")[:] ^= _XOR_ODD_U64
    if aligned < expected_len:
        reordered[aligned + 1::2] ^= _XOR_BIAS_U8

    # Interleave the low and high byte halves back to original scanline order.
    half = (expected_len + 1) >> 1
    out = np.empty(expected_len, dtype=np.uint8) if out_buf is None else out_buf[:expected_len]
    out[0::2] = reordered[:half]
    out[1::2] = reordered[half:]
    return out


def _zip_decompress_block(packed: bytes, expected_len: int) -> bytes:
    """Decompress an OpenEXR ZIP/ZIPS scanline block and undo predictor and byte-interleave."""
    if expected_len == 0:
        return b""
    if len(packed) == expected_len:
        return packed
    return _zip_decompress_to_array(packed, expected_len).tobytes()


def _lines_per_chunk(comp_code: int) -> int:
    """Return the scanline count stored in each OpenEXR chunk for comp_code."""
    if comp_code == COMPRESSION_ZIP:
        return 16
    return 1


def _codec_worker_count(chunk_count: int, total_bytes: int) -> int:
    """Choose a bounded worker count for parallel chunk compression or decompression."""
    if chunk_count < _PARALLEL_MIN_CHUNKS or total_bytes < _PARALLEL_MIN_BYTES:
        return 1
    cpus = os.cpu_count() or 1
    if cpus <= 1:
        return 1
    target = min(_MAX_CODEC_WORKERS, max(1, (cpus * 3) // 4))
    return min(chunk_count, target)


def _has_valid_zlib_header(data: bytes, offset: int, size: int) -> bool:
    """Validate the RFC 1950 2-byte zlib header and minimum 6-byte stream length."""
    if size < 6:
        return False
    cmf = data[offset]
    flg = data[offset + 1]
    return (cmf & 0x0F) == 8 and (cmf >> 4) <= 7 and (((cmf << 8) | flg) % 31) == 0


def _build_header(
    width: int,
    height: int,
    comp_code: int,
    channel_specs: Sequence[tuple[str, int]],
    *,
    string_attrs: Mapping[str, str] | None,
    float_attrs: Mapping[str, float] | None,
    write_rec709: bool,
    chromaticities: tuple[float, ...] | None,
    multipart: bool,
    part_name: str,
) -> tuple[bytes, int, bool]:
    """Serialize one OpenEXR scanline part header and return (header_bytes, chunk_count, long_names)."""
    lines_per = _lines_per_chunk(comp_code)
    chunk_count = (height + lines_per - 1) // lines_per
    long_names = False

    # Encode the alphabetically ordered channel list attribute.
    chlist = bytearray()
    for ch_name, ptype in channel_specs:
        if len(ch_name) > 31:
            long_names = True
        chlist += ch_name.encode("ascii") + b"\0"
        chlist += struct.pack("<iB3Bii", ptype, 0, 0, 0, 0, 1, 1)
    chlist += b"\0"

    # Write required scanline attributes and optional chromaticities.
    hdr = bytearray()
    hdr += _pack_attr("channels", "chlist", bytes(chlist))
    hdr += _pack_attr("compression", "compression", struct.pack("<B", comp_code))
    box = struct.pack("<4i", 0, 0, width - 1, height - 1)
    hdr += _pack_attr("dataWindow", "box2i", box)
    hdr += _pack_attr("displayWindow", "box2i", box)
    hdr += _pack_attr("lineOrder", "lineOrder", struct.pack("<B", 0))
    hdr += _pack_attr("pixelAspectRatio", "float", struct.pack("<f", 1.0))
    hdr += _pack_attr("screenWindowCenter", "v2f", struct.pack("<2f", 0.0, 0.0))
    hdr += _pack_attr("screenWindowWidth", "float", struct.pack("<f", 1.0))

    if write_rec709 or chromaticities is not None:
        chroma = chromaticities if chromaticities is not None else REC709_CHROMATICITIES
        hdr += _pack_attr("chromaticities", "chromaticities", struct.pack("<8f", *(float(v) for v in chroma)))

    if multipart:
        resolved_name = (part_name or "part").encode("utf-8")
        hdr += _pack_attr("name", "string", resolved_name)
        hdr += _pack_attr("type", "string", b"scanlineimage")
        hdr += _pack_attr("chunkCount", "int", struct.pack("<i", chunk_count))

    # Append custom string and float attributes while rejecting reserved header keys.
    for key, val in sorted((string_attrs or {}).items()):
        skey = str(key)
        if not skey or not skey.isascii() or "\0" in skey:
            raise ExrError(f"Invalid EXR attribute name: {skey!r}")
        if skey in RESERVED_ATTR_NAMES:
            raise ExrError(f"Custom EXR attribute cannot overwrite reserved header field: {skey!r}")
        if len(skey) > 31:
            long_names = True
        hdr += _pack_attr(skey, "string", str(val).encode("utf-8"))
    for key, val in sorted((float_attrs or {}).items()):
        skey = str(key)
        if not skey or not skey.isascii() or "\0" in skey:
            raise ExrError(f"Invalid EXR attribute name: {skey!r}")
        if skey in RESERVED_ATTR_NAMES:
            raise ExrError(f"Custom EXR attribute cannot overwrite reserved header field: {skey!r}")
        if len(skey) > 31:
            long_names = True
        hdr += _pack_attr(skey, "float", struct.pack("<f", float(val)))

    hdr += b"\0"
    return bytes(hdr), chunk_count, long_names


def _encode_part_chunks(
    height: int,
    comp_code: int,
    ordered_channels: Sequence[tuple[str, int, np.ndarray]],
) -> list[tuple[int, bytes]]:
    """Pack and compress all scanline chunks for one part in deterministic y-order."""
    lines_per = _lines_per_chunk(comp_code)
    chunk_ys = list(range(0, height, lines_per))

    # View each contiguous little-endian channel as a 2D (H, W * elem_bytes) byte matrix.
    col_spans: list[tuple[np.ndarray, int, int]] = []
    col = 0
    for _ch_name, _ptype, arr in ordered_channels:
        byte_view = arr.view(np.uint8).reshape(height, arr.shape[1] * arr.dtype.itemsize)
        row_width = byte_view.shape[1]
        col_spans.append((byte_view, col, col + row_width))
        col += row_width
    bytes_per_line = col
    single_view = col_spans[0][0] if len(col_spans) == 1 else None

    # Uncompressed parts pack directly without predictor buffers or thread dispatch.
    if comp_code == COMPRESSION_NONE:
        if single_view is not None:
            return [(y0, single_view[y0:min(height, y0 + lines_per)].tobytes()) for y0 in chunk_ys]
        block_buf = np.empty((lines_per, bytes_per_line), dtype=np.uint8)
        chunks_none: list[tuple[int, bytes]] = []
        for y0 in chunk_ys:
            y1 = min(height, y0 + lines_per)
            block = block_buf[:y1 - y0]
            for view, c0, c1 in col_spans:
                block[:, c0:c1] = view[y0:y1]
            chunks_none.append((y0, block.tobytes()))
        return chunks_none

    def _encode_batch(batch_ys: Sequence[int]) -> list[tuple[int, bytes]]:
        # Reuse per-worker scratch buffers across chunks to avoid repeated large allocations.
        max_sz = lines_per * bytes_per_line
        chunk_buf = None if single_view is not None else np.empty((lines_per, bytes_per_line), dtype=np.uint8)
        reordered_full = np.empty(max_sz, dtype=np.uint8)
        pred_full = np.empty(max_sz, dtype=np.uint8)
        batch_out: list[tuple[int, bytes]] = []
        for y0 in batch_ys:
            y1 = min(height, y0 + lines_per)
            if single_view is not None:
                raw_u8 = single_view[y0:y1].ravel()
            else:
                assert chunk_buf is not None
                block = chunk_buf[:y1 - y0]
                for view, c0, c1 in col_spans:
                    block[:, c0:c1] = view[y0:y1]
                raw_u8 = block.ravel()
            payload = _zip_compress_array(raw_u8, reordered_full, pred_full)
            batch_out.append((y0, payload))
        return batch_out

    # Use the persistent bounded codec pool on large frames since zlib and NumPy release the GIL.
    workers = _codec_worker_count(len(chunk_ys), height * bytes_per_line)
    if workers == 1:
        return _encode_batch(chunk_ys)
    num_batches = min(len(chunk_ys), workers * 2)
    batch_size = (len(chunk_ys) + num_batches - 1) // num_batches
    batches = [chunk_ys[i:i + batch_size] for i in range(0, len(chunk_ys), batch_size)]
    pool = _get_codec_pool()
    return [chunk for batch_result in pool.map(_encode_batch, batches) for chunk in batch_result]


def _atomic_write_stream(
    path: Path,
    writer: Callable[[BinaryIO], None],
    *,
    fsync: bool = False,
) -> Path:
    """Publish a file atomically via a unique sibling temp file and os.replace."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(f".{path.name}.{secrets.token_hex(6)}.dolly_tmp")
    try:
        with tmp.open("wb", buffering=_STREAM_BUFFER_BYTES) as handle:
            writer(handle)
            if fsync:
                handle.flush()
                os.fsync(handle.fileno())
        os.replace(tmp, path)
    except BaseException:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    return path


def write_multipart_exr(
    path: str | Path,
    parts: Sequence[ExrPart | RawExrPart],
    *,
    fsync: bool = False,
) -> Path:
    """Write a single-part (if len == 1) or OpenEXR 2.0 multi-part scanline EXR.

    Accepts any mix of in-memory ``ExrPart`` objects (encoded via NumPy/zlib)
    and validated ``RawExrPart`` objects (whose compressed chunk payloads are
    copied directly without decompression or recompression). Publishes the
    output atomically via a sibling temporary file and ``os.replace``.
    """
    if not parts:
        raise ExrError("At least one EXR part is required")
    multipart = len(parts) > 1
    seen_names: set[str] = set()

    # Validate every part, build headers, and encode any non-passthrough parts up front.
    headers: list[bytes] = []
    chunk_counts: list[int] = []
    long_names = False
    prepared_parts: list[tuple[RawExrPart, None] | tuple[None, list[tuple[int, bytes]]]] = []

    for idx, part in enumerate(parts):
        pname = part.name or f"part_{idx}"
        if multipart:
            if pname in seen_names:
                raise ExrError(f"Duplicate multi-part EXR part name: {pname!r}")
            seen_names.add(pname)

        if isinstance(part, RawExrPart):
            w, h, comp_code, ch_specs = _validate_raw_part(part)
            hdr, count, is_long = _build_header(
                w,
                h,
                comp_code,
                ch_specs,
                string_attrs=part.string_attrs,
                float_attrs=part.float_attrs,
                write_rec709=part.write_rec709,
                chromaticities=part.chromaticities,
                multipart=multipart,
                part_name=pname,
            )
            prepared_parts.append((part, None))
        else:
            w, h, comp_code, ordered = _validate_part(part)
            hdr, count, is_long = _build_header(
                w,
                h,
                comp_code,
                [(ch_name, ptype) for ch_name, ptype, _ in ordered],
                string_attrs=part.string_attrs,
                float_attrs=part.float_attrs,
                write_rec709=part.write_rec709,
                chromaticities=part.chromaticities,
                multipart=multipart,
                part_name=pname,
            )
            encoded = _encode_part_chunks(h, comp_code, ordered)
            prepared_parts.append((None, encoded))

        headers.append(hdr)
        chunk_counts.append(count)
        long_names = long_names or is_long

    # Assemble the file header, part headers, and exact precomputed chunk offset tables.
    version_word = (
        EXR_VERSION
        | (EXR_FLAG_LONG_NAMES if long_names else 0)
        | (EXR_FLAG_MULTIPART if multipart else 0)
    )
    prefix = bytearray()
    prefix += struct.pack("<ii", EXR_MAGIC, version_word)
    for hdr in headers:
        prefix += hdr
    if multipart:
        prefix += b"\0"

    chunk_hdr_size = 12 if multipart else 8
    data_cursor = len(prefix) + sum(8 * count for count in chunk_counts)
    for raw_part, encoded_chunks in prepared_parts:
        offsets: list[int] = []
        if raw_part is not None:
            for _y0, _off, packed_size in raw_part.chunk_spans:
                offsets.append(data_cursor)
                data_cursor += chunk_hdr_size + packed_size
        else:
            assert encoded_chunks is not None
            for _y0, payload in encoded_chunks:
                offsets.append(data_cursor)
                data_cursor += chunk_hdr_size + len(payload)
        prefix += struct.pack(f"<{len(offsets)}Q", *offsets)

    # Stream headers, offset tables, and chunks sequentially without building a monolithic buffer.
    def _stream_to(handle: BinaryIO) -> None:
        handle.write(prefix)
        for part_idx, (raw_part, encoded_chunks) in enumerate(prepared_parts):
            if raw_part is not None:
                mv = memoryview(raw_part.source_data)
                try:
                    if multipart:
                        for y0, payload_off, packed_size in raw_part.chunk_spans:
                            handle.write(_PACK_MULTI_CHUNK_HDR(part_idx, y0, packed_size))
                            handle.write(mv[payload_off:payload_off + packed_size])
                    else:
                        for y0, payload_off, packed_size in raw_part.chunk_spans:
                            handle.write(_PACK_SINGLE_CHUNK_HDR(y0, packed_size))
                            handle.write(mv[payload_off:payload_off + packed_size])
                finally:
                    mv.release()
            else:
                assert encoded_chunks is not None
                if multipart:
                    for y0, payload in encoded_chunks:
                        handle.write(_PACK_MULTI_CHUNK_HDR(part_idx, y0, len(payload)))
                        handle.write(payload)
                else:
                    for y0, payload in encoded_chunks:
                        handle.write(_PACK_SINGLE_CHUNK_HDR(y0, len(payload)))
                        handle.write(payload)

    return _atomic_write_stream(Path(path), _stream_to, fsync=fsync)


def write_exr(
    path: str | Path,
    channels: Mapping[str, np.ndarray],
    *,
    compression: str = "zip",
    string_attrs: Mapping[str, str] | None = None,
    float_attrs: Mapping[str, float] | None = None,
    write_rec709: bool = True,
    fsync: bool = False,
) -> Path:
    """Write a standard single-part scanline OpenEXR from channel arrays."""
    if not channels:
        raise ExrError("channels mapping must not be empty")
    first = np.asarray(next(iter(channels.values())))
    if first.ndim != 2:
        raise ExrError(f"EXR channel arrays must be 2D (H, W), got shape {first.shape}")
    height, width = int(first.shape[0]), int(first.shape[1])
    part = ExrPart(
        name="main",
        width=width,
        height=height,
        channels=dict(channels),
        compression=compression,
        string_attrs=dict(string_attrs or {}),
        float_attrs=dict(float_attrs or {}),
        write_rec709=write_rec709,
    )
    return write_multipart_exr(path, [part], fsync=fsync)


def write_rgba16f_exr(
    path: str | Path,
    rgba16f: np.ndarray,
    *,
    include_alpha: bool = True,
    compression: str = "zip",
    string_attrs: Mapping[str, str] | None = None,
    float_attrs: Mapping[str, float] | None = None,
    write_rec709: bool = True,
    fsync: bool = False,
) -> Path:
    """Write a scene-linear float16 (H, W, 4) or (H, W, 3) image directly as HALF EXR."""
    arr = np.asarray(rgba16f)
    if arr.ndim != 3 or arr.shape[2] not in (3, 4):
        raise ExrError(f"Expected (H, W, 3|4) image array, got shape {arr.shape}")
    if arr.dtype != np.float16:
        arr = arr.astype(np.float16)
    channels: dict[str, np.ndarray] = {
        "R": np.ascontiguousarray(arr[:, :, 0]),
        "G": np.ascontiguousarray(arr[:, :, 1]),
        "B": np.ascontiguousarray(arr[:, :, 2]),
    }
    if include_alpha and arr.shape[2] == 4:
        channels["A"] = np.ascontiguousarray(arr[:, :, 3])
    return write_exr(
        path,
        channels,
        compression=compression,
        string_attrs=string_attrs,
        float_attrs=float_attrs,
        write_rec709=write_rec709,
        fsync=fsync,
    )


def _read_attr(data: bytes, offset: int) -> tuple[str, str, bytes, int]:
    """Read one OpenEXR header attribute starting at offset."""
    end = data.find(b"\0", offset)
    if end < 0:
        raise ExrError("Truncated EXR attribute name")
    name = data[offset:end].decode("ascii", "replace")
    offset = end + 1
    end = data.find(b"\0", offset)
    if end < 0:
        raise ExrError("Truncated EXR attribute type")
    kind = data[offset:end].decode("ascii", "replace")
    offset = end + 1
    if offset + 4 > len(data):
        raise ExrError("Truncated EXR attribute size")
    size = struct.unpack_from("<i", data, offset)[0]
    offset += 4
    if size < 0 or offset + size > len(data):
        raise ExrError("Truncated EXR attribute payload")
    return name, kind, data[offset:offset + size], offset + size


def _parse_chlist(payload: bytes) -> list[tuple[str, int]]:
    """Parse an OpenEXR chlist payload into (name, pixel_type) pairs."""
    out: list[tuple[str, int]] = []
    pos = 0
    while pos < len(payload):
        if payload[pos] == 0:
            return out
        end = payload.find(b"\0", pos)
        if end < 0 or end + 1 + 16 > len(payload):
            raise ExrError("Truncated chlist entry")
        name = payload[pos:end].decode("ascii", "replace")
        ptype, _plinear, _r0, _r1, _r2, xsamp, ysamp = struct.unpack_from("<iB3Bii", payload, end + 1)
        if xsamp != 1 or ysamp != 1:
            raise ExrError(f"Subsampled channel {name!r} is not supported")
        if ptype not in (PIXEL_HALF, PIXEL_FLOAT):
            raise ExrError(f"Unsupported pixel type {ptype} for channel {name!r}")
        out.append((name, ptype))
        pos = end + 1 + 16
    raise ExrError("Unterminated chlist")


def _parse_header(data: bytes, offset: int) -> tuple[dict, int]:
    """Parse one OpenEXR part header starting at offset."""
    meta: dict = {
        "name": "main",
        "type": None,
        "channels": None,
        "data_window": None,
        "display_window": None,
        "compression": None,
        "line_order": 0,
        "chunk_count": None,
        "string_attrs": {},
        "float_attrs": {},
        "chromaticities": None,
    }
    while True:
        if offset >= len(data):
            raise ExrError("Truncated EXR header")
        if data[offset] == 0:
            offset += 1
            break
        name, kind, payload, offset = _read_attr(data, offset)
        if name == "channels" and kind == "chlist":
            meta["channels"] = _parse_chlist(payload)
        elif name == "dataWindow" and kind == "box2i" and len(payload) == 16:
            meta["data_window"] = struct.unpack("<4i", payload)
        elif name == "displayWindow" and kind == "box2i" and len(payload) == 16:
            meta["display_window"] = struct.unpack("<4i", payload)
        elif name == "compression" and len(payload) == 1:
            meta["compression"] = payload[0]
        elif name == "lineOrder" and len(payload) == 1:
            meta["line_order"] = payload[0]
        elif name == "chunkCount" and kind == "int" and len(payload) == 4:
            meta["chunk_count"] = struct.unpack("<i", payload)[0]
        elif name == "name" and kind == "string":
            meta["name"] = payload.decode("utf-8", "replace")
        elif name == "type" and kind == "string":
            meta["type"] = payload.decode("ascii", "replace")
        elif name == "chromaticities" and kind == "chromaticities" and len(payload) == 32:
            meta["chromaticities"] = struct.unpack("<8f", payload)
        elif kind == "string":
            if name not in RESERVED_ATTR_NAMES:
                meta["string_attrs"][name] = payload.decode("utf-8", "replace")
        elif kind == "float" and len(payload) == 4:
            if name not in RESERVED_ATTR_NAMES:
                meta["float_attrs"][name] = struct.unpack("<f", payload)[0]
    if meta["channels"] is None or meta["data_window"] is None or meta["compression"] is None:
        raise ExrError("EXR header missing required channels, dataWindow, or compression")
    return meta, offset


def _parse_exr_container(data: bytes) -> tuple[bool, int, list[dict], list[np.ndarray], int]:
    """Validate an OpenEXR container and return (multipart, version_word, headers, offset_tables, tables_end)."""
    if len(data) < 12 or struct.unpack_from("<i", data, 0)[0] != EXR_MAGIC:
        raise ExrError("Not an OpenEXR file")
    version_word = struct.unpack_from("<i", data, 4)[0]
    if (version_word & 0xFF) != EXR_VERSION:
        raise ExrError(f"Unsupported EXR version {version_word & 0xFF}")
    if version_word & EXR_FLAG_TILED:
        raise ExrError("Tiled EXR reading is not supported by pure-Python scanline reader")
    if version_word & EXR_FLAG_DEEP:
        raise ExrError("Deep EXR reading is not supported by pure-Python scanline reader")
    multipart = bool(version_word & EXR_FLAG_MULTIPART)

    # Parse one header for single-part EXR or null-terminated sequence of headers for multi-part EXR.
    offset = 8
    headers: list[dict] = []
    if multipart:
        while True:
            if offset >= len(data):
                raise ExrError("Truncated multi-part EXR headers")
            if data[offset] == 0:
                offset += 1
                break
            meta, offset = _parse_header(data, offset)
            headers.append(meta)
        if not headers:
            raise ExrError("Multi-part EXR contains zero parts")
    else:
        meta, offset = _parse_header(data, offset)
        headers.append(meta)

    # Validate each part's scanline metadata and slice its 64-bit chunk offset table.
    offset_tables: list[np.ndarray] = []
    for meta in headers:
        part_type = meta.get("type")
        if part_type not in (None, "scanlineimage"):
            raise ExrError(f"Unsupported EXR part type {part_type!r} in pure-Python scanline reader")
        x0, y0, x1, y1 = meta["data_window"]
        width, height = x1 - x0 + 1, y1 - y0 + 1
        if width <= 0 or height <= 0 or width * height > MAX_EXR_PIXELS:
            raise ExrError(f"Unsupported EXR dimensions: {width}x{height}")
        comp = meta["compression"]
        if comp not in COMPRESSION_CODE_TO_NAME:
            raise ExrError(f"Unsupported EXR compression code {comp} in pure-Python reader")
        lines_per = _lines_per_chunk(comp)
        expected_chunks = (height + lines_per - 1) // lines_per
        count = meta["chunk_count"] if meta["chunk_count"] is not None else expected_chunks
        if count != expected_chunks:
            raise ExrError(f"EXR chunkCount {count} != expected {expected_chunks}")
        if offset + 8 * count > len(data):
            raise ExrError("Truncated EXR offset table")
        table = np.frombuffer(data, dtype="<u8", count=count, offset=offset).copy()
        offset += 8 * count
        offset_tables.append(table)

    return multipart, version_word, headers, offset_tables, offset


def _decode_part_chunks(
    data: bytes,
    multipart: bool,
    part_idx: int,
    meta: dict,
    table: np.ndarray,
) -> ExrPart:
    """Decode all scanline chunks of one parsed EXR part into NumPy channel arrays."""
    x0, y0, x1, y1 = meta["data_window"]
    width, height = x1 - x0 + 1, y1 - y0 + 1
    comp = meta["compression"]
    lines_per = _lines_per_chunk(comp)
    ch_spec: list[tuple[str, int]] = meta["channels"]
    arrays: dict[str, np.ndarray] = {
        name: np.empty((height, width), dtype=np.float16 if ptype == PIXEL_HALF else np.float32)
        for name, ptype in ch_spec
    }

    # Precompute per-channel byte spans within each unpacked scanline row.
    dst_views: list[tuple[str, int, np.ndarray, int, int]] = []
    col = 0
    for ch_name, ptype in ch_spec:
        nbytes = width * (2 if ptype == PIXEL_HALF else 4)
        byte_view = arrays[ch_name].view(np.uint8).reshape(height, nbytes)
        dst_views.append((ch_name, ptype, byte_view, col, col + nbytes))
        col += nbytes
    bytes_per_line = col

    # Validate every chunk descriptor up front and detect any overlapping row writes.
    chunk_jobs: list[tuple[int, int, int, int, int]] = []
    covered_rows = bytearray(height)
    row_overlap = False
    data_len = len(data)
    for chunk_off_u64 in table:
        pos = int(chunk_off_u64)
        if multipart:
            if pos + 12 > data_len:
                raise ExrError("Truncated multi-part chunk header")
            pnum, y_coord, packed_size = struct.unpack_from("<iii", data, pos)
            pos += 12
            if pnum != part_idx:
                raise ExrError(f"Multi-part chunk part index {pnum} != {part_idx}")
        else:
            if pos + 8 > data_len:
                raise ExrError("Truncated scanline chunk header")
            y_coord, packed_size = struct.unpack_from("<ii", data, pos)
            pos += 8
        if packed_size < 0 or pos + packed_size > data_len:
            raise ExrError("Truncated scanline chunk payload")
        local_y = y_coord - y0
        if not 0 <= local_y < height:
            raise ExrError(f"Scanline y={y_coord} out of dataWindow [{y0}..{y1}]")
        nlines = min(lines_per, height - local_y)
        expected_bytes = nlines * bytes_per_line
        if comp == COMPRESSION_NONE and packed_size != expected_bytes:
            raise ExrError(f"Uncompressed chunk size {packed_size} != {expected_bytes}")
        if not row_overlap:
            if any(covered_rows[local_y:local_y + nlines]):
                row_overlap = True
            else:
                covered_rows[local_y:local_y + nlines] = b"\x01" * nlines
        chunk_jobs.append((local_y, nlines, pos, packed_size, expected_bytes))

    # Decompress chunks and scatter into channel arrays, using threads when chunks are disjoint.
    mv = memoryview(data)
    try:
        def _decode_batch(batch_jobs: Sequence[tuple[int, int, int, int, int]]) -> None:
            is_zip = comp in (COMPRESSION_ZIP, COMPRESSION_ZIPS)
            max_sz = lines_per * bytes_per_line
            reordered_full = np.empty(max_sz, dtype=np.uint8) if is_zip else None
            out_full = np.empty(max_sz, dtype=np.uint8) if is_zip else None
            for local_y, nlines, pos, packed_size, expected_bytes in batch_jobs:
                packed = mv[pos:pos + packed_size]
                if is_zip:
                    raw_u8 = _zip_decompress_to_array(packed, expected_bytes, reordered_full, out_full)
                else:
                    raw_u8 = np.frombuffer(packed, dtype=np.uint8)
                block = raw_u8.reshape(nlines, bytes_per_line)
                if _IS_LITTLE_ENDIAN:
                    for _ch_name, _ptype, dst_u8, c0, c1 in dst_views:
                        dst_u8[local_y:local_y + nlines] = block[:, c0:c1]
                else:
                    for ch_name, ptype, _dst_u8, c0, c1 in dst_views:
                        dt = "<f2" if ptype == PIXEL_HALF else "<f4"
                        arrays[ch_name][local_y:local_y + nlines] = np.ascontiguousarray(
                            block[:, c0:c1]
                        ).view(dt)

        workers = (
            1
            if (row_overlap or comp == COMPRESSION_NONE)
            else _codec_worker_count(len(chunk_jobs), height * bytes_per_line)
        )
        if workers == 1:
            _decode_batch(chunk_jobs)
        else:
            num_batches = min(len(chunk_jobs), workers * 2)
            batch_size = (len(chunk_jobs) + num_batches - 1) // num_batches
            batches = [chunk_jobs[i:i + batch_size] for i in range(0, len(chunk_jobs), batch_size)]
            pool = _get_codec_pool()
            list(pool.map(_decode_batch, batches))
    finally:
        mv.release()

    return ExrPart(
        name=meta["name"],
        width=width,
        height=height,
        channels=arrays,
        compression=COMPRESSION_CODE_TO_NAME[comp],
        string_attrs=meta["string_attrs"],
        float_attrs=meta["float_attrs"],
        write_rec709=meta["chromaticities"] is not None,
        chromaticities=meta["chromaticities"],
    )


def _validate_raw_chunk_spans(
    data: bytes,
    table: np.ndarray,
    tables_end: int,
    *,
    multipart: bool,
    part_idx: int,
    height: int,
    comp: int,
    bytes_per_line: int,
) -> list[tuple[int, int, int]] | None:
    """Validate raw chunk headers and payload spans for zero-copy passthrough.

    Returns ``None`` when chunk y-coordinates are valid but not in canonical
    increasing order (signaling decode fallback). Raises ``ExrError`` on
    truncated headers, out-of-range offsets, bad part indices, invalid sizes,
    or corrupt zlib chunk headers.
    """
    lines_per = _lines_per_chunk(comp)
    data_len = len(data)
    chunk_spans: list[tuple[int, int, int]] = []
    for chunk_idx, chunk_off_u64 in enumerate(table):
        pos = int(chunk_off_u64)
        if multipart:
            if pos < tables_end or pos + 12 > data_len:
                raise ExrError("Truncated multi-part chunk header")
            pnum, y_coord, packed_size = struct.unpack_from("<iii", data, pos)
            payload_off = pos + 12
            if pnum != part_idx:
                raise ExrError(f"Multi-part chunk part index {pnum} != {part_idx}")
        else:
            if pos < tables_end or pos + 8 > data_len:
                raise ExrError("Truncated scanline chunk header")
            y_coord, packed_size = struct.unpack_from("<ii", data, pos)
            payload_off = pos + 8
        if packed_size < 0 or payload_off + packed_size > data_len:
            raise ExrError("Truncated scanline chunk payload")
        if not 0 <= y_coord < height:
            raise ExrError(f"Scanline y={y_coord} out of dataWindow [0..{height - 1}]")
        expected_y = chunk_idx * lines_per
        if y_coord != expected_y:
            return None
        nlines = min(lines_per, height - y_coord)
        expected_bytes = nlines * bytes_per_line
        if comp == COMPRESSION_NONE:
            if packed_size != expected_bytes:
                raise ExrError(f"Uncompressed chunk size {packed_size} != {expected_bytes}")
        else:
            if packed_size > expected_bytes:
                raise ExrError("ZIP chunk larger than uncompressed scanline block")
            if packed_size < expected_bytes and not _has_valid_zlib_header(data, payload_off, packed_size):
                raise ExrError("Corrupt EXR ZIP chunk header")
        chunk_spans.append((y_coord, payload_off, packed_size))
    return chunk_spans


def _try_build_raw_part(
    data: bytes,
    multipart: bool,
    part_idx: int,
    meta: dict,
    table: np.ndarray,
    tables_end: int,
    target_comp_code: int,
) -> RawExrPart | None:
    """Validate and build a RawExrPart when the source part matches target multi-part layout.

    Returns ``None`` when the source part is structurally valid but requires
    decode + re-encode (for example, mismatched compression, non-zero window
    origin, non-increasing line order, or non-canonical chunk ordering). Raises
    ``ExrError`` on truncated or corrupted chunk headers and payloads.
    """
    x0, y0, x1, y1 = meta["data_window"]
    width, height = x1 - x0 + 1, y1 - y0 + 1
    comp = meta["compression"]
    ch_spec: list[tuple[str, int]] = meta["channels"]
    if comp != target_comp_code or x0 != 0 or y0 != 0 or meta["line_order"] != 0 or not ch_spec:
        return None
    if meta["display_window"] is not None and meta["display_window"] != meta["data_window"]:
        return None

    # Verify channel names and custom attribute keys satisfy _build_header invariants.
    ch_names = [name for name, _ptype in ch_spec]
    if any(not name or not name.isascii() for name in ch_names):
        return None
    if ch_names != sorted(ch_names) or len(set(ch_names)) != len(ch_names):
        return None
    for attr_map in (meta["string_attrs"], meta["float_attrs"]):
        for key in attr_map:
            if not key or not key.isascii() or "\0" in key or key in RESERVED_ATTR_NAMES:
                return None

    bytes_per_line = sum(width * (2 if ptype == PIXEL_HALF else 4) for _n, ptype in ch_spec)
    chunk_spans = _validate_raw_chunk_spans(
        data,
        table,
        tables_end,
        multipart=multipart,
        part_idx=part_idx,
        height=height,
        comp=comp,
        bytes_per_line=bytes_per_line,
    )
    if chunk_spans is None:
        return None

    return RawExrPart(
        name=meta["name"],
        width=width,
        height=height,
        compression=COMPRESSION_CODE_TO_NAME[comp],
        channels=list(ch_spec),
        source_data=data,
        chunk_spans=chunk_spans,
        string_attrs=meta["string_attrs"],
        float_attrs=meta["float_attrs"],
        write_rec709=meta["chromaticities"] is not None,
        chromaticities=meta["chromaticities"],
    )


def _read_file_buffer(path: Path, stack: ExitStack | None = None):
    """Open *path* as a read-only mmap when *stack* is provided, else read bytes."""
    if stack is not None:
        fh = stack.enter_context(path.open("rb"))
        size = os.fstat(fh.fileno()).st_size
        if size > 0:
            try:
                return stack.enter_context(mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ))
            except (OSError, ValueError):
                pass
        return fh.read()
    return path.read_bytes()


def load_exr_parts_for_assembly(
    path: str | Path,
    *,
    target_compression: str = "zip",
    mmap_stack: ExitStack | None = None,
) -> list[RawExrPart | ExrPart]:
    """Load parts from an EXR file for multi-part assembly, preferring zero-copy chunk passthrough.

    Parts whose scanline format, window, channel order, and compression match
    ``target_compression`` are returned as validated ``RawExrPart`` objects
    without decompressing chunk payloads. Incompatible parts cleanly fall back
    to decoded ``ExrPart`` objects configured with ``target_compression``.
    When ``mmap_stack`` is supplied, source files are memory-mapped and closed
    when the caller exits ``mmap_stack``.
    """
    target_comp_code = _parse_compression_code(target_compression)
    target_comp_name = COMPRESSION_CODE_TO_NAME[target_comp_code]
    try:
        data = _read_file_buffer(Path(path), mmap_stack)
    except OSError as exc:
        raise ExrError(f"Could not read EXR file: {exc}") from exc

    multipart, _version_word, headers, offset_tables, tables_end = _parse_exr_container(data)
    result: list[RawExrPart | ExrPart] = []
    for part_idx, (meta, table) in enumerate(zip(headers, offset_tables)):
        raw_part = _try_build_raw_part(
            data, multipart, part_idx, meta, table, tables_end, target_comp_code
        )
        if raw_part is not None:
            result.append(raw_part)
        else:
            decoded = _decode_part_chunks(data, multipart, part_idx, meta, table)
            decoded.compression = target_comp_name
            result.append(decoded)
    return result


def try_load_depth_part_raw(
    path: str | Path,
    *,
    target_compression: str = "zip",
    mmap_stack: ExitStack | None = None,
) -> RawExrPart | None:
    """Return a zero-copy RawExrPart for a standard single-channel FLOAT Z depth EXR, or None.

    Returns ``None`` whenever the depth file fails any ``depth_exr.read_distances``
    precondition or uses a different compression, letting the caller fall back
    to ``depth_exr.read_distances`` for decoding or canonical ``DepthExrError``
    reporting.
    """
    target_comp_code = _parse_compression_code(target_compression)
    try:
        data = _read_file_buffer(Path(path), mmap_stack)
    except OSError:
        return None
    if len(data) < 12 or struct.unpack_from("<i", data, 0)[0] != EXR_MAGIC:
        return None
    if struct.unpack_from("<i", data, 4)[0] != EXR_VERSION:
        return None

    try:
        meta, offset = _parse_header(data, 8)
    except ExrError:
        return None

    if meta["line_order"] != 0 or meta["compression"] != target_comp_code:
        return None
    if meta["channels"] != [("Z", PIXEL_FLOAT)]:
        return None
    x0, y0, x1, y1 = meta["data_window"]
    width, height = x1 - x0 + 1, y1 - y0 + 1
    if x0 != 0 or y0 != 0 or width <= 0 or height <= 0 or width * height > _MAX_DEPTH_EXR_PIXELS:
        return None
    if meta["display_window"] is not None and meta["display_window"] != meta["data_window"]:
        return None

    lines_per = _lines_per_chunk(target_comp_code)
    chunk_count = (height + lines_per - 1) // lines_per
    if meta["chunk_count"] is not None and meta["chunk_count"] != chunk_count:
        return None
    table_end = offset + 8 * chunk_count
    if table_end > len(data):
        return None

    table = np.frombuffer(data, dtype="<u8", count=chunk_count, offset=offset).copy()
    try:
        chunk_spans = _validate_raw_chunk_spans(
            data,
            table,
            table_end,
            multipart=False,
            part_idx=0,
            height=height,
            comp=target_comp_code,
            bytes_per_line=width * 4,
        )
    except ExrError:
        return None
    if chunk_spans is None:
        return None

    return RawExrPart(
        name="depth",
        width=width,
        height=height,
        compression=COMPRESSION_CODE_TO_NAME[target_comp_code],
        channels=[("Z", PIXEL_FLOAT)],
        source_data=data,
        chunk_spans=chunk_spans,
        string_attrs={"dollyAovPass": "depth", "dollyColorSpace": "data_linear"},
        float_attrs={},
        write_rec709=False,
        chromaticities=None,
    )


def read_exr_parts(path: str | Path) -> list[ExrPart]:
    """Read all scanline parts of a single-part or multi-part OpenEXR file."""
    try:
        data = Path(path).read_bytes()
    except OSError as exc:
        raise ExrError(f"Could not read EXR file: {exc}") from exc

    multipart, _version_word, headers, offset_tables, _tables_end = _parse_exr_container(data)
    return [
        _decode_part_chunks(data, multipart, part_idx, meta, table)
        for part_idx, (meta, table) in enumerate(zip(headers, offset_tables))
    ]


def read_exr(path: str | Path, *, part_index: int = 0) -> ExrPart:
    """Read a single part from an OpenEXR file without decoding other parts."""
    try:
        data = Path(path).read_bytes()
    except OSError as exc:
        raise ExrError(f"Could not read EXR file: {exc}") from exc
    multipart, _version_word, headers, offset_tables, _tables_end = _parse_exr_container(data)
    if not 0 <= part_index < len(headers):
        raise ExrError(f"Part index {part_index} out of range (file has {len(headers)} parts)")
    return _decode_part_chunks(data, multipart, part_index, headers[part_index], offset_tables[part_index])


def read_exr_rgb(path: str | Path, *, part_index: int = 0) -> np.ndarray:
    """Read an OpenEXR part's R, G, B channels as an (H, W, 3) float32 array."""
    part = read_exr(path, part_index=part_index)
    for ch in ("R", "G", "B"):
        if ch not in part.channels:
            raise ExrError(f"EXR {path} is missing channel '{ch}'")
    return np.stack(
        [
            np.asarray(part.channels["R"], dtype=np.float32),
            np.asarray(part.channels["G"], dtype=np.float32),
            np.asarray(part.channels["B"], dtype=np.float32),
        ],
        axis=-1,
    )
