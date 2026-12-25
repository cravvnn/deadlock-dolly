"""Pure-Python + NumPy OpenEXR single-part and multi-part scanline I/O.

Supports uncompressed (NONE), single-scanline zlib (ZIPS), and 16-scanline
zlib (ZIP / ZIP16) with OpenEXR byte-interleave and delta predictor, HALF
(float16) and FLOAT (float32) channels, Rec.709 chromaticities, custom string
and float metadata attributes, and atomic temporary-file publication.

Interoperates directly with the native OpenEXRCore + libdeflate writer in
``native/src/dolly_exr_writer.cpp`` so Python AOV post-processing (Players HDR
EXR, 0-pass depth normals, Shadows-only multiply, and multi-part EXR assembly)
reads and writes standard OpenEXR files accepted by Nuke, Blender, After
Effects, and DaVinci Resolve.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import os
from pathlib import Path
import secrets
import struct
from typing import Mapping, Sequence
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


class ExrError(ValueError):
    """Raised when an OpenEXR file or part cannot be read or written."""


@dataclass
class ExrPart:
    name: str
    width: int
    height: int
    channels: dict[str, np.ndarray]
    compression: str = "zip"
    string_attrs: dict[str, str] = field(default_factory=dict)
    float_attrs: dict[str, float] = field(default_factory=dict)
    write_rec709: bool = True
    chromaticities: tuple[float, ...] | None = None


def _pack_attr(name: str, kind: str, payload: bytes) -> bytes:
    return name.encode("ascii") + b"\0" + kind.encode("ascii") + b"\0" + struct.pack("<i", len(payload)) + payload


def _validate_part(part: ExrPart) -> tuple[int, int, int, list[tuple[str, int, np.ndarray]]]:
    if not isinstance(part.width, int) or not isinstance(part.height, int):
        raise ExrError("EXR width and height must be integers")
    if part.width <= 0 or part.height <= 0 or part.width * part.height > MAX_EXR_PIXELS:
        raise ExrError(f"Unsupported EXR dimensions: {part.width}x{part.height}")
    comp_key = str(part.compression or "zip").lower()
    if comp_key not in COMPRESSION_NAME_TO_CODE:
        raise ExrError(f"Unsupported Python EXR compression: {part.compression!r}")
    comp_code = COMPRESSION_NAME_TO_CODE[comp_key]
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
        elif arr.dtype == np.float32:
            ptype = PIXEL_FLOAT
            buf = np.ascontiguousarray(arr, dtype="<f4")
        else:
            ptype = PIXEL_FLOAT
            buf = np.ascontiguousarray(arr, dtype="<f4")
        ordered.append((ch_name, ptype, buf))
    return part.width, part.height, comp_code, ordered


def _zip_compress_block(raw: bytes) -> bytes:
    if not raw:
        return raw
    src = np.frombuffer(raw, dtype=np.uint8)
    reordered = np.empty_like(src)
    half = (len(src) + 1) // 2
    reordered[:half] = src[0::2]
    reordered[half:] = src[1::2]
    pred = np.empty_like(reordered)
    pred[0] = reordered[0]
    if len(reordered) > 1:
        pred[1:] = ((reordered[1:].astype(np.int16) - reordered[:-1].astype(np.int16) + 128) & 0xFF).astype(np.uint8)
    packed = zlib.compress(pred.tobytes(), level=4)
    return packed if len(packed) < len(raw) else raw


def _zip_decompress_block(packed: bytes, expected_len: int) -> bytes:
    if expected_len == 0:
        return b""
    if len(packed) == expected_len:
        return packed
    if len(packed) > expected_len:
        raise ExrError("ZIP chunk larger than uncompressed scanline block")
    try:
        dec = zlib.decompress(packed)
    except zlib.error as exc:
        raise ExrError(f"Corrupt EXR ZIP chunk: {exc}") from exc
    if len(dec) != expected_len:
        raise ExrError(f"Decoded EXR ZIP chunk size {len(dec)} != expected {expected_len}")
    buf = np.frombuffer(dec, dtype=np.uint8)
    deltas = np.empty(len(buf), dtype=np.int64)
    deltas[0] = int(buf[0])
    if len(buf) > 1:
        deltas[1:] = buf[1:].astype(np.int64) - 128
    reordered = (np.cumsum(deltas) & 0xFF).astype(np.uint8)
    half = (len(reordered) + 1) // 2
    out = np.empty_like(reordered)
    out[0::2] = reordered[:half]
    out[1::2] = reordered[half:]
    return out.tobytes()


def _lines_per_chunk(comp_code: int) -> int:
    if comp_code == COMPRESSION_ZIP:
        return 16
    return 1


def _build_header(
    part: ExrPart,
    width: int,
    height: int,
    comp_code: int,
    ordered_channels: Sequence[tuple[str, int, np.ndarray]],
    *,
    multipart: bool,
    part_name: str | None = None,
) -> tuple[bytes, int, bool]:
    lines_per = _lines_per_chunk(comp_code)
    chunk_count = (height + lines_per - 1) // lines_per
    long_names = False

    chlist = bytearray()
    for ch_name, ptype, _ in ordered_channels:
        if len(ch_name) > 31:
            long_names = True
        chlist += ch_name.encode("ascii") + b"\0"
        chlist += struct.pack("<iB3Bii", ptype, 0, 0, 0, 0, 1, 1)
    chlist += b"\0"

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

    if part.write_rec709 or part.chromaticities is not None:
        chroma = part.chromaticities if part.chromaticities is not None else REC709_CHROMATICITIES
        hdr += _pack_attr("chromaticities", "chromaticities", struct.pack("<8f", *(float(v) for v in chroma)))

    if multipart:
        resolved_name = (part_name if part_name is not None else (part.name or "part")).encode("utf-8")
        hdr += _pack_attr("name", "string", resolved_name)
        hdr += _pack_attr("type", "string", b"scanlineimage")
        hdr += _pack_attr("chunkCount", "int", struct.pack("<i", chunk_count))

    for key, val in sorted((part.string_attrs or {}).items()):
        skey = str(key)
        if not skey or not skey.isascii() or "\0" in skey:
            raise ExrError(f"Invalid EXR attribute name: {skey!r}")
        if skey in RESERVED_ATTR_NAMES:
            raise ExrError(f"Custom EXR attribute cannot overwrite reserved header field: {skey!r}")
        if len(skey) > 31:
            long_names = True
        hdr += _pack_attr(skey, "string", str(val).encode("utf-8"))
    for key, val in sorted((part.float_attrs or {}).items()):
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
    lines_per = _lines_per_chunk(comp_code)
    chunks: list[tuple[int, bytes]] = []
    for y0 in range(0, height, lines_per):
        y1 = min(height, y0 + lines_per)
        # OpenEXR scanline order: for each scanline y in [y0..y1), for each channel in alpha order.
        block_parts: list[bytes] = []
        for y in range(y0, y1):
            for _ch_name, _ptype, arr in ordered_channels:
                block_parts.append(arr[y].tobytes())
        raw = b"".join(block_parts)
        if comp_code in (COMPRESSION_ZIP, COMPRESSION_ZIPS):
            payload = _zip_compress_block(raw)
        else:
            payload = raw
        chunks.append((y0, payload))
    return chunks


def _atomic_write_bytes(path: Path, payload: bytes) -> Path:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(f".{path.name}.{secrets.token_hex(6)}.dolly_tmp")
    try:
        with tmp.open("wb") as handle:
            handle.write(payload)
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


def write_multipart_exr(path: str | Path, parts: Sequence[ExrPart]) -> Path:
    """Write a single-part (if len == 1) or OpenEXR 2.0 multi-part scanline EXR."""
    if not parts:
        raise ExrError("At least one EXR part is required")
    multipart = len(parts) > 1
    seen_names: set[str] = set()
    validated: list[tuple[ExrPart, str, int, int, int, list[tuple[str, int, np.ndarray]]]] = []
    for idx, part in enumerate(parts):
        w, h, comp_code, ordered = _validate_part(part)
        pname = part.name or f"part_{idx}"
        if multipart:
            if pname in seen_names:
                raise ExrError(f"Duplicate multi-part EXR part name: {pname!r}")
            seen_names.add(pname)
        validated.append((part, pname, w, h, comp_code, ordered))

    headers: list[bytes] = []
    chunk_counts: list[int] = []
    long_names = False
    for part, pname, w, h, comp_code, ordered in validated:
        hdr, count, is_long = _build_header(
            part, w, h, comp_code, ordered, multipart=multipart, part_name=pname
        )
        headers.append(hdr)
        chunk_counts.append(count)
        long_names = long_names or is_long

    version_word = EXR_VERSION | (EXR_FLAG_LONG_NAMES if long_names else 0) | (EXR_FLAG_MULTIPART if multipart else 0)
    out = bytearray()
    out += struct.pack("<ii", EXR_MAGIC, version_word)
    for hdr in headers:
        out += hdr
    if multipart:
        out += b"\0"

    table_positions: list[int] = []
    for count in chunk_counts:
        table_positions.append(len(out))
        out += b"\0" * (8 * count)

    for part_idx, (_part, _pname, _w, h, comp_code, ordered) in enumerate(validated):
        chunks = _encode_part_chunks(h, comp_code, ordered)
        offsets: list[int] = []
        for y0, payload in chunks:
            offsets.append(len(out))
            if multipart:
                out += struct.pack("<iii", part_idx, y0, len(payload))
            else:
                out += struct.pack("<ii", y0, len(payload))
            out += payload
        table_off = table_positions[part_idx]
        struct.pack_into(f"<{len(offsets)}Q", out, table_off, *offsets)

    return _atomic_write_bytes(Path(path), bytes(out))


def write_exr(
    path: str | Path,
    channels: Mapping[str, np.ndarray],
    *,
    compression: str = "zip",
    string_attrs: Mapping[str, str] | None = None,
    float_attrs: Mapping[str, float] | None = None,
    write_rec709: bool = True,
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
    return write_multipart_exr(path, [part])


def write_rgba16f_exr(
    path: str | Path,
    rgba16f: np.ndarray,
    *,
    include_alpha: bool = True,
    compression: str = "zip",
    string_attrs: Mapping[str, str] | None = None,
    float_attrs: Mapping[str, float] | None = None,
    write_rec709: bool = True,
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
    )


def _read_attr(data: bytes, offset: int) -> tuple[str, str, bytes, int]:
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
    meta: dict = {
        "name": "main",
        "type": None,
        "channels": None,
        "data_window": None,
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


def read_exr_parts(path: str | Path) -> list[ExrPart]:
    """Read all scanline parts of a single-part or multi-part OpenEXR file."""
    try:
        data = Path(path).read_bytes()
    except OSError as exc:
        raise ExrError(f"Could not read EXR file: {exc}") from exc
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
        table = np.frombuffer(data, dtype="<u8", count=count, offset=offset)
        offset += 8 * count
        offset_tables.append(table)

    parts: list[ExrPart] = []
    for part_idx, (meta, table) in enumerate(zip(headers, offset_tables)):
        x0, y0, x1, y1 = meta["data_window"]
        width, height = x1 - x0 + 1, y1 - y0 + 1
        comp = meta["compression"]
        lines_per = _lines_per_chunk(comp)
        ch_spec: list[tuple[str, int]] = meta["channels"]
        arrays: dict[str, np.ndarray] = {
            name: np.empty((height, width), dtype=np.float16 if ptype == PIXEL_HALF else np.float32)
            for name, ptype in ch_spec
        }
        bytes_per_line = sum(width * (2 if ptype == PIXEL_HALF else 4) for _n, ptype in ch_spec)

        for chunk_off_u64 in table:
            pos = int(chunk_off_u64)
            if multipart:
                if pos + 12 > len(data):
                    raise ExrError("Truncated multi-part chunk header")
                pnum, y_coord, packed_size = struct.unpack_from("<iii", data, pos)
                pos += 12
                if pnum != part_idx:
                    raise ExrError(f"Multi-part chunk part index {pnum} != {part_idx}")
            else:
                if pos + 8 > len(data):
                    raise ExrError("Truncated scanline chunk header")
                y_coord, packed_size = struct.unpack_from("<ii", data, pos)
                pos += 8
            if packed_size < 0 or pos + packed_size > len(data):
                raise ExrError("Truncated scanline chunk payload")
            local_y = y_coord - y0
            if not 0 <= local_y < height:
                raise ExrError(f"Scanline y={y_coord} out of dataWindow [{y0}..{y1}]")
            nlines = min(lines_per, height - local_y)
            expected_bytes = nlines * bytes_per_line
            packed = data[pos:pos + packed_size]
            if comp in (COMPRESSION_ZIP, COMPRESSION_ZIPS):
                raw = _zip_decompress_block(packed, expected_bytes)
            else:
                if len(packed) != expected_bytes:
                    raise ExrError(f"Uncompressed chunk size {len(packed)} != {expected_bytes}")
                raw = packed

            cursor = 0
            for dy in range(nlines):
                row_idx = local_y + dy
                for ch_name, ptype in ch_spec:
                    nbytes = width * (2 if ptype == PIXEL_HALF else 4)
                    dt = "<f2" if ptype == PIXEL_HALF else "<f4"
                    arrays[ch_name][row_idx] = np.frombuffer(raw, dtype=dt, count=width, offset=cursor)
                    cursor += nbytes

        parts.append(
            ExrPart(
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
        )
    return parts


def read_exr(path: str | Path, *, part_index: int = 0) -> ExrPart:
    """Read a single part from an OpenEXR file."""
    parts = read_exr_parts(path)
    if not 0 <= part_index < len(parts):
        raise ExrError(f"Part index {part_index} out of range (file has {len(parts)} parts)")
    return parts[part_index]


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
