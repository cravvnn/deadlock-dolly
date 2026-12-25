"""Read-only packet boundaries for completed Source 2 replay files.

Only record framing is inspected; packet payloads are skipped, not decoded or
executed. An unavailable/unsupported index leaves normal exact seeking intact.
"""
from __future__ import annotations

from array import array
from bisect import bisect_left, bisect_right
from collections import OrderedDict
from dataclasses import dataclass
import math
import mmap
import os
from pathlib import Path
import stat
import struct
import threading
from typing import Callable

_MAGIC = b"PBDEMS2\0"
SOURCETV_CLIENT_NAME = "SourceTV Demo"
_HEADER_FIELDS = {
    2: "patch_version", 3: "server_name", 4: "client_name", 5: "map_name",
    6: "game_directory", 7: "fullpackets_version", 11: "demo_version_name",
    12: "demo_version_guid", 13: "build_num", 14: "game_build_num",
}
_MAX_BYTES = (1 << 32) - 1
_MAX_RECORDS = 2_000_000
_MAX_PAYLOAD = 128 * 1024 * 1024
_MAX_HEADER = 64 * 1024
_MAX_METADATA = 1024 * 1024
_CACHE_ENTRIES = 2
_CACHE: OrderedDict[tuple, PacketIndex | None] = OrderedDict()
_INFO_CACHE_ENTRIES = 16
_INFO_CACHE: OrderedDict[tuple, DemoFileInfo | None] = OrderedDict()
_CACHE_LOCK = threading.Lock()


class _InvalidIndex(ValueError):
    pass


@dataclass(frozen=True)
class DemoFileInfo:
    """Bounded ``CDemoFileInfo`` summary read in O(1) from ``file_info_offset``."""

    total_ticks: int
    playback_time: float | None = None

    @property
    def tick_rate(self) -> float | None:
        if not self.playback_time or self.playback_time <= 0 or self.total_ticks <= 0:
            return None
        return self.total_ticks / self.playback_time


@dataclass(frozen=True)
class PacketIndex:
    ticks: array
    total_ticks: int
    playback_time: float | None = None

    @property
    def tick_rate(self) -> float | None:
        if not self.playback_time or self.playback_time <= 0 or self.total_ticks <= 0:
            return None
        return self.total_ticks / self.playback_time

    def following(self, tick: int) -> int | None:
        if not self.ticks or tick <= 0 or tick < self.ticks[0]:
            return None
        position = bisect_left(self.ticks, tick)
        return int(self.ticks[position]) if position < len(self.ticks) else None

    def preceding(self, tick: int) -> int | None:
        if not self.ticks or tick <= 0:
            return None
        position = bisect_right(self.ticks, tick) - 1
        return int(self.ticks[position]) if position >= 0 else None


def _identity(info):
    return (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns)


def _core(info):
    return (info.st_dev, info.st_ino, info.st_size)


def _varint(stream):
    value = 0
    for index in range(5):
        byte = stream.read(1)
        if not byte:
            raise _InvalidIndex("Truncated varint")
        number = byte[0]
        if index == 4 and number > 15:
            raise _InvalidIndex("Oversized uint32 varint")
        value |= (number & 127) << (7 * index)
        if number < 128:
            return value
    raise _InvalidIndex("Unterminated uint32 varint")


def _fields(data):
    from io import BytesIO
    stream = BytesIO(data)
    values = {}
    while stream.tell() < len(data):
        key = _varint(stream)
        field, wire = key >> 3, key & 7
        if not field or field in values:
            raise _InvalidIndex("Unsupported metadata fields")
        if wire == 0:
            value = _varint(stream)
        elif wire in (1, 5):
            size = 8 if wire == 1 else 4
            value = stream.read(size)
            if len(value) != size:
                raise _InvalidIndex("Truncated fixed metadata")
        elif wire == 2:
            size = _varint(stream)
            if size > len(data) - stream.tell():
                raise _InvalidIndex("Truncated metadata string")
            value = stream.read(size)
        else:
            raise _InvalidIndex("Unsupported metadata wire type")
        values[field] = (wire, value)
    return values


def _scan_buffer(data, size, check_cancelled):
    if size < 16 or data[:8] != _MAGIC:
        raise _InvalidIndex("Unsupported replay header")
    info_offset, spawn_offset = struct.unpack_from("<II", data, 8)
    if not 16 <= info_offset < size or not 16 <= spawn_offset < size:
        raise _InvalidIndex("Incomplete replay header")
    ticks = array("I")
    stop_tick = None
    info_tick = None
    playback_time = None
    spawn_seen = False
    seen_header = False
    last_record_tick = -1
    records = 0
    pos = 16
    while pos < size:
        if records >= _MAX_RECORDS:
            raise _InvalidIndex("Replay record limit exceeded")
        if records & 1023 == 0 and check_cancelled is not None:
            check_cancelled()
        records += 1
        offset = pos
        if pos >= size:
            raise _InvalidIndex("Truncated varint")
        b = data[pos]; pos += 1
        if b < 128:
            command = b
        else:
            command = b & 127
            shift = 7
            while True:
                if pos >= size:
                    raise _InvalidIndex("Truncated varint")
                b = data[pos]; pos += 1
                if shift == 28 and b > 15:
                    raise _InvalidIndex("Oversized uint32 varint")
                command |= (b & 127) << shift
                if b < 128:
                    break
                shift += 7
                if shift > 28:
                    raise _InvalidIndex("Unterminated uint32 varint")
        if pos >= size:
            raise _InvalidIndex("Truncated varint")
        b = data[pos]; pos += 1
        if b < 128:
            tick = b
        else:
            tick = b & 127
            shift = 7
            while True:
                if pos >= size:
                    raise _InvalidIndex("Truncated varint")
                b = data[pos]; pos += 1
                if shift == 28 and b > 15:
                    raise _InvalidIndex("Oversized uint32 varint")
                tick |= (b & 127) << shift
                if b < 128:
                    break
                shift += 7
                if shift > 28:
                    raise _InvalidIndex("Unterminated uint32 varint")
        if pos >= size:
            raise _InvalidIndex("Truncated varint")
        b = data[pos]; pos += 1
        if b < 128:
            payload_size = b
        else:
            payload_size = b & 127
            shift = 7
            while True:
                if pos >= size:
                    raise _InvalidIndex("Truncated varint")
                b = data[pos]; pos += 1
                if shift == 28 and b > 15:
                    raise _InvalidIndex("Oversized uint32 varint")
                payload_size |= (b & 127) << shift
                if b < 128:
                    break
                shift += 7
                if shift > 28:
                    raise _InvalidIndex("Unterminated uint32 varint")
        kind = command & ~64
        if not 0 <= kind <= 18:
            raise _InvalidIndex("Unsupported replay command")
        compressed = bool(command & 64)
        payload_end = pos + payload_size
        if payload_size > _MAX_PAYLOAD or payload_end > size:
            raise _InvalidIndex("Replay payload outside file")
        if records == 1:
            # SourceTV stamps the file header with signon tick 0xffffffff; a
            # player's own ``record`` demo stamps it with tick 0.
            if command != 1 or tick not in (0, 0xffffffff) or payload_size > _MAX_HEADER:
                raise _InvalidIndex("Missing initial file header")
            fields = _fields(bytes(data[pos:payload_end]))
            if fields.get(1) != (2, _MAGIC):
                raise _InvalidIndex("Mismatched file stamp")
            seen_header = True
        elif kind == 1:
            raise _InvalidIndex("Repeated file header")
        if tick != 0xffffffff:
            if tick > 0x7fffffff or tick < last_record_tick:
                raise _InvalidIndex("Nonmonotonic replay ticks")
            last_record_tick = tick
        elif ticks:
            raise _InvalidIndex("Signon record after playback")
        if stop_tick is not None and kind not in (2, 15):
            raise _InvalidIndex("Playback data after Stop")
        if kind == 7:
            if tick == 0xffffffff or stop_tick is not None or not payload_size:
                raise _InvalidIndex("Invalid packet record")
            if not ticks or tick > ticks[-1]:
                ticks.append(tick)
        elif kind == 0:
            if compressed or payload_size or tick == 0xffffffff or stop_tick is not None:
                raise _InvalidIndex("Invalid Stop record")
            stop_tick = tick
        if offset == spawn_offset:
            if kind != 15:
                raise _InvalidIndex("Mismatched spawn-groups offset")
            spawn_seen = True
        if offset == info_offset:
            if command != 2 or stop_tick is None or payload_size > _MAX_METADATA:
                raise _InvalidIndex("Invalid completed FileInfo")
            fields = _fields(bytes(data[pos:payload_end]))
            if fields.get(2) != (0, tick):
                raise _InvalidIndex("Mismatched playback tick count")
            info_tick = tick
            recorded = fields.get(1)
            if recorded is not None and recorded[0] == 5 and len(recorded[1]) == 4:
                seconds = struct.unpack("<f", recorded[1])[0]
                if math.isfinite(seconds) and seconds > 0:
                    playback_time = float(seconds)
        elif kind == 2:
            raise _InvalidIndex("Mismatched FileInfo offset")
        pos = payload_end
    if (not seen_header or not spawn_seen or not ticks or info_tick is None or
            stop_tick != info_tick or ticks[-1] > info_tick):
        raise _InvalidIndex("Incomplete replay packet index")
    return PacketIndex(ticks, info_tick, playback_time)


def _scan(stream, size, check_cancelled):
    if size < 16:
        raise _InvalidIndex("Unsupported replay header")
    try:
        fd = stream.fileno()
    except (AttributeError, OSError, ValueError):
        fd = -1
    if fd >= 0:
        try:
            with mmap.mmap(fd, size, access=mmap.ACCESS_READ) as mapped:
                return _scan_buffer(mapped, size, check_cancelled)
        except (OSError, ValueError):
            pass
    raw = stream.read(size)
    return _scan_buffer(raw, len(raw), check_cancelled)


def replay_header(path) -> dict | None:
    """Bounded ``CDemoFileHeader`` metadata for diagnostics, or None.

    A replay this installed build cannot reconstruct can fatal Deadlock while
    it loads, so the recorded map, game build and demo version are what a
    support report needs. Only the first record is read; packet payloads are
    never decoded or executed, and every malformed shape returns None.
    """
    try:
        selected = Path(path).resolve(strict=True)
        size = selected.stat().st_size
        if not 16 <= size <= _MAX_BYTES:
            return None
        with selected.open("rb") as stream:
            header = stream.read(16)
            if len(header) != 16 or header[:8] != _MAGIC:
                return None
            info_offset, spawn_offset = struct.unpack_from("<II", header, 8)
            if not 16 <= info_offset < size or not 16 <= spawn_offset < size:
                return None
            command, tick, payload_size = _varint(stream), _varint(stream), _varint(stream)
            if command != 1 or tick not in (0, 0xffffffff) or not 0 < payload_size <= _MAX_HEADER:
                return None
            fields = _fields(stream.read(payload_size))
    except (OSError, TypeError, ValueError):
        return None
    if fields.get(1) != (2, _MAGIC):
        return None
    result = {"name": selected.name}
    for field, label in _HEADER_FIELDS.items():
        entry = fields.get(field)
        if entry is None:
            continue
        wire, value = entry
        if wire == 2:
            text = value.decode("utf-8", "replace")
            if text:
                result[label] = text
        elif wire == 0:
            result[label] = value
    return result


def recorded_by_player(path) -> str | None:
    header = replay_header(path)
    if not header:
        return None
    client = header.get("client_name")
    if not isinstance(client, str) or not client or client == SOURCETV_CLIENT_NAME:
        return None
    return client


def _read_file_info_fast(stream, size: int) -> DemoFileInfo | None:
    """Read ``CDemoFileInfo`` directly via the PBDEMS2 header offset in O(1)."""
    if size < 16:
        return None
    header = stream.read(16)
    if len(header) != 16 or header[:8] != _MAGIC:
        return None
    info_offset, spawn_offset = struct.unpack_from("<II", header, 8)
    if not 16 <= info_offset < size or not 16 <= spawn_offset < size:
        return None

    # Validate the opening CDemoFileHeader record at offset 16 (already buffered).
    try:
        h_cmd, h_tick, h_size = _varint(stream), _varint(stream), _varint(stream)
        if h_cmd != 1 or h_tick not in (0, 0xffffffff) or not 0 < h_size <= _MAX_HEADER:
            return None
        if stream.tell() + h_size > size:
            return None
        h_payload = stream.read(h_size)
        if len(h_payload) != h_size or _fields(h_payload).get(1) != (2, _MAGIC):
            return None

        # Verify spawn_offset points to a DEM_SpawnGroups record (kind 15).
        stream.seek(spawn_offset)
        if (_varint(stream) & ~64) != 15:
            return None

        # Seek directly to file_info_offset and decode the single DEM_FileInfo record.
        stream.seek(info_offset)
        command, tick, payload_size = _varint(stream), _varint(stream), _varint(stream)
        if command != 2 or tick == 0xffffffff or tick > 0x7fffffff or payload_size > _MAX_METADATA:
            return None
        if stream.tell() + payload_size > size:
            return None
        payload = stream.read(payload_size)
        if len(payload) != payload_size:
            return None
        fields = _fields(payload)
    except (OSError, _InvalidIndex):
        return None

    if fields.get(2) != (0, tick):
        return None
    playback_time = None
    recorded = fields.get(1)
    if recorded is not None and recorded[0] == 5 and len(recorded[1]) == 4:
        seconds = struct.unpack("<f", recorded[1])[0]
        if math.isfinite(seconds) and seconds > 0:
            playback_time = float(seconds)
    return DemoFileInfo(total_ticks=tick, playback_time=playback_time)


def read_demo_file_info(path, *, fallback: bool = True) -> DemoFileInfo | None:
    """Read ``total_ticks`` and ``playback_time`` in O(1) from ``CDemoFileInfo``.

    Seeks directly to ``file_info_offset`` stored at byte offset 8 of the
    PBDEMS2 header. When the header offset is zero, truncated, or invalid and
    ``fallback`` is true, falls back to ``packet_index(path)``.
    """
    try:
        selected = Path(path).resolve(strict=True)
        if not stat.S_ISREG(selected.stat().st_mode):
            return None
        with selected.open("rb") as stream:
            before = os.fstat(stream.fileno())
            if not stat.S_ISREG(before.st_mode) or not 16 <= before.st_size <= _MAX_BYTES:
                return None
            identity = _identity(before)
            key = (str(selected), *identity)
            with _CACHE_LOCK:
                if key in _INFO_CACHE:
                    _INFO_CACHE.move_to_end(key)
                    cached = _INFO_CACHE[key]
                    if cached is not None or not fallback:
                        return cached
            result = _read_file_info_fast(stream, before.st_size)
            if (identity != _identity(os.fstat(stream.fileno())) or
                    _core(before) != _core(selected.stat())):
                return None
    except (OSError, TypeError, ValueError):
        return None

    if result is None and fallback:
        index = packet_index(selected)
        if index is not None:
            result = DemoFileInfo(total_ticks=index.total_ticks, playback_time=index.playback_time)

    if result is not None or fallback:
        with _CACHE_LOCK:
            _INFO_CACHE[key] = result
            _INFO_CACHE.move_to_end(key)
            while len(_INFO_CACHE) > _INFO_CACHE_ENTRIES:
                _INFO_CACHE.popitem(last=False)
    return result


def read_demo_total_ticks(path) -> int | None:
    """Return total playback ticks in O(1) from ``CDemoFileInfo``, falling back to ``packet_index``."""
    info = read_demo_file_info(path)
    return info.total_ticks if info is not None else None


def packet_index(path, *, check_cancelled: Callable[[], None] | None = None) -> PacketIndex | None:
    try:
        selected = Path(path).resolve(strict=True)
        if not stat.S_ISREG(selected.stat().st_mode):
            return None
        with selected.open("rb") as stream:
            before = os.fstat(stream.fileno())
            if not stat.S_ISREG(before.st_mode) or not 16 <= before.st_size <= _MAX_BYTES:
                return None
            identity = _identity(before)
            key = (str(selected), *identity)
            with _CACHE_LOCK:
                present = key in _CACHE
                cached = _CACHE.get(key)
                if present:
                    _CACHE.move_to_end(key)
            if check_cancelled is not None:
                check_cancelled()
            if present:
                result = cached
            else:
                try:
                    result = _scan(stream, before.st_size, check_cancelled)
                except _InvalidIndex:
                    result = None
            if (identity != _identity(os.fstat(stream.fileno())) or
                    _core(before) != _core(selected.stat())):
                return None
            if not present:
                with _CACHE_LOCK:
                    _CACHE[key] = result
                    _CACHE.move_to_end(key)
                    while len(_CACHE) > _CACHE_ENTRIES:
                        _CACHE.popitem(last=False)
            return result
    except (OSError, TypeError, ValueError):
        return None
