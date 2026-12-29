"""Reader for the depth sequence's OpenEXR frames (single-channel float Z).

The native depth writer produces a standard single-part scanline OpenEXR with
exactly one 32-bit FLOAT channel named ``Z``, lossless ZIP16 compression
(OpenEXRCore + libdeflate), increasing line order, and positive camera-axis
distances. Legacy uncompressed (``NONE``) and ``ZIPS`` depth EXRs are also
accepted for backwards compatibility. Anything outside that exact shape fails
with ``DepthExrError``.
"""

from __future__ import annotations

import struct
from pathlib import Path

import numpy as np

_MAGIC = 20000630
_VERSION = 2


class DepthExrError(ValueError):
    """The file is not a supported single-channel depth EXR frame."""


def _attribute(data: bytes, offset: int):
    end = data.find(b"\0", offset)
    if end < 0:
        raise DepthExrError("truncated attribute name")
    name = data[offset:end].decode("ascii", "replace")
    offset = end + 1
    end = data.find(b"\0", offset)
    if end < 0:
        raise DepthExrError("truncated attribute type")
    kind = data[offset:end].decode("ascii", "replace")
    offset = end + 1
    if offset + 4 > len(data):
        raise DepthExrError("truncated attribute size")
    size = struct.unpack_from("<i", data, offset)[0]
    offset += 4
    if size < 0 or offset + size > len(data):
        raise DepthExrError("truncated attribute payload")
    return name, kind, data[offset:offset + size], offset + size


def read_distances(path) -> np.ndarray:
    path = Path(path)
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise DepthExrError(f"depth frame could not be read: {exc}") from exc
    if len(data) < 12 or struct.unpack_from("<i", data, 0)[0] != _MAGIC:
        raise DepthExrError("not an OpenEXR file")
    version = struct.unpack_from("<i", data, 4)[0]
    if version != _VERSION:
        raise DepthExrError(f"unsupported EXR version {version}")
    offset = 8
    channels = None
    data_window = None
    compression = None
    line_order = None
    while True:
        if offset >= len(data):
            raise DepthExrError("truncated header")
        if data[offset] == 0:
            offset += 1
            break
        name, kind, payload, offset = _attribute(data, offset)
        if name == "channels":
            if kind != "chlist":
                raise DepthExrError("unexpected channels attribute")
            channels = payload
        elif name == "dataWindow":
            if kind != "box2i" or len(payload) != 16:
                raise DepthExrError("unexpected dataWindow attribute")
            data_window = struct.unpack("<4i", payload)
        elif name == "compression":
            compression = payload[0] if payload else None
        elif name == "lineOrder":
            line_order = payload[0] if payload else None
    if channels is None or data_window is None:
        raise DepthExrError("missing channels or dataWindow")
    if compression not in (0, 2, 3):
        raise DepthExrError("only uncompressed, ZIPS, and ZIP16 depth frames are supported")
    if line_order != 0:
        raise DepthExrError("only increasing line order is supported")
    if (len(channels) != 19 or channels[:2] != b"Z\0" or channels[-1] != 0
            or struct.unpack_from("<i", channels, 2)[0] != 2
            or struct.unpack_from("<2i", channels, 10) != (1, 1)):
        raise DepthExrError("expected exactly one unsampled FLOAT Z channel")
    x_min, y_min, x_max, y_max = data_window
    width, height = x_max - x_min + 1, y_max - y_min + 1
    if width <= 0 or height <= 0 or width * height > 64 * 1024 * 1024:
        raise DepthExrError("unsupported frame dimensions")
    if compression in (2, 3):
        from . import exr_io
        lines_per_chunk = 16 if compression == 3 else 1
        chunk_count = (height + lines_per_chunk - 1) // lines_per_chunk
        table_end = offset + 8 * chunk_count
        if table_end > len(data):
            raise DepthExrError("truncated scanline table")
        offsets = np.frombuffer(data, dtype="<u8", count=chunk_count, offset=offset)
        chunk_jobs: list[tuple[int, int, int, int, int]] = []
        data_len = len(data)
        row_bytes = width * 4
        for index in range(chunk_count):
            chunk_offset = int(offsets[index])
            if chunk_offset < table_end or chunk_offset + 8 > data_len:
                raise DepthExrError("scanline offset out of range")
            y, packed_size = struct.unpack_from("<2i", data, chunk_offset)
            local_y = index * lines_per_chunk
            expected_y = y_min + local_y
            lines_here = min(lines_per_chunk, height - local_y)
            if y != expected_y or packed_size < 0 or chunk_offset + 8 + packed_size > data_len:
                raise DepthExrError("unexpected scanline shape")
            chunk_jobs.append((local_y, lines_here, chunk_offset + 8, packed_size, lines_here * row_bytes))

        rows = np.empty((height, width), dtype=np.float32)
        rows_u8 = rows.view(np.uint8).reshape(height, row_bytes)
        mv = memoryview(data)
        try:
            def _decode_batch(batch) -> None:
                max_sz = lines_per_chunk * row_bytes
                reordered_buf = np.empty(max_sz, dtype=np.uint8)
                out_buf = np.empty(max_sz, dtype=np.uint8)
                for local_y, lines_here, pos, packed_size, expected_bytes in batch:
                    try:
                        raw_u8 = exr_io._zip_decompress_to_array(
                            mv[pos:pos + packed_size],
                            expected_bytes,
                            reordered_buf,
                            out_buf,
                        )
                    except exr_io.ExrError as exc:
                        raise DepthExrError(str(exc)) from exc
                    if exr_io._IS_LITTLE_ENDIAN:
                        rows_u8[local_y:local_y + lines_here] = raw_u8.reshape(lines_here, row_bytes)
                    else:
                        rows[local_y:local_y + lines_here] = np.frombuffer(
                            raw_u8, dtype="<f4"
                        ).reshape(lines_here, width)

            workers = exr_io._codec_worker_count(chunk_count, height * row_bytes)
            if workers == 1:
                _decode_batch(chunk_jobs)
            else:
                num_batches = min(chunk_count, workers * 2)
                batch_size = (chunk_count + num_batches - 1) // num_batches
                batches = [chunk_jobs[i:i + batch_size] for i in range(0, chunk_count, batch_size)]
                pool = exr_io._get_codec_pool()
                list(pool.map(_decode_batch, batches))
        finally:
            mv.release()
        return rows
    table_end = offset + 8 * height
    if table_end > len(data):
        raise DepthExrError("truncated scanline table")
    offsets = np.frombuffer(data, dtype="<u8", count=height, offset=offset)
    row_stride = 8 + width * 4
    first_off = int(offsets[0])
    if (first_off >= table_end
            and first_off + height * row_stride <= len(data)
            and np.array_equal(offsets, first_off + np.arange(height, dtype=np.uint64) * row_stride)):
        row_dtype = np.dtype([("y", "<i4"), ("size", "<i4"), ("z", "<f4", (width,))])
        block = np.frombuffer(data, dtype=row_dtype, count=height, offset=first_off)
        expected_y = np.arange(y_min, y_min + height, dtype="<i4")
        if not np.array_equal(block["y"], expected_y) or not np.all(block["size"] == width * 4):
            raise DepthExrError("unexpected scanline shape")
        return np.array(block["z"], dtype=np.float32, copy=True)
    rows = np.empty((height, width), dtype=np.float32)
    for index in range(height):
        row_offset = int(offsets[index])
        if row_offset < table_end or row_offset + 8 > len(data):
            raise DepthExrError("scanline offset out of range")
        y, size = struct.unpack_from("<2i", data, row_offset)
        if y != y_min + index or size != width * 4:
            raise DepthExrError("unexpected scanline shape")
        if row_offset + 8 + size > len(data):
            raise DepthExrError("truncated scanline data")
        rows[index] = np.frombuffer(data, dtype="<f4", count=width, offset=row_offset + 8)
    return rows
