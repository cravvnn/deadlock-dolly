"""The replay loop region and bookmark block (``DLYDWS01``).

Python publishes it, the Kara transport reads it
(``native/include/dolly_demo_workspace_wire.hpp`` mirrors this layout; tests
assert the two stay in step). It lives in the unused tail of the live FX
filter page: ``WIRE_OFFSET`` = ``kEditorFxFilterOffset + 13,312`` =
2,294,784, so the mapping does not grow.

Layout (1,360 bytes, seqlocked like every block)::

     0  magic[8]     "DLYDWS01"
     8  sequence     odd while writing, even when stable
    12  abi          1
    16  flags        FLAG_* below
    20  revision     bumps when anything below or a flag changes
    24  in_tick
    28  out_tick
    32  resume_tick
    36  marker_count 0..32
    40  keys[8]      vk | modifiers << 16, 0 unbound (KEY_ACTIONS order)
    72  range_ticks  out - in when FLAG_RANGE_OK, else 0
    76  reserved     0
    80  markers[32]  tick u32 | color u8 | flags u8 | reserved u16 | label[32]
"""
from __future__ import annotations

import struct
from typing import Iterable, Mapping

WIRE_MAGIC = b"DLYDWS01"
WIRE_ABI = 1
# kEditorFxFilterOffset (2,281,472) + 13,312: the tail of the FX filter page.
WIRE_OFFSET = 2294784
HEADER = struct.Struct("<8s8I8I2I")
ROW = struct.Struct("<IBBH32s")
MAX_MARKERS = 32
LABEL_BYTES = 32
KEY_SLOTS = 8
BLOCK_BYTES = HEADER.size + MAX_MARKERS * ROW.size
assert HEADER.size == 80 and ROW.size == 40 and BLOCK_BYTES == 1360

FLAG_AVAILABLE = 1 << 0
FLAG_HAS_IN = 1 << 1
FLAG_HAS_OUT = 1 << 2
FLAG_LOOP_ON = 1 << 3
FLAG_LOOP_HELD = 1 << 4
FLAG_SEAMLESS = 1 << 5
FLAG_RESUME = 1 << 6
FLAG_RANGE_ON = 1 << 7
FLAG_RANGE_OK = 1 << 8
FLAG_READ_ONLY = 1 << 9
FLAG_MASK = 0x3FF

# The chords keys[0..4] carry (editor_actions.REPLAY_LOOP_ACTIONS order).
KEY_ACTIONS = ("set_loop_in", "set_loop_out", "toggle_loop_region",
               "clear_loop_region", "add_demo_marker")
MARKER_COLORS = 8
_M32 = 0xFFFFFFFF


def label_bytes(label: str) -> bytes:
    """A marker label as at most 32 UTF-8 bytes, cut on a code-point boundary."""
    data = str(label).encode("utf-8")
    if len(data) <= LABEL_BYTES:
        return data
    cut = LABEL_BYTES
    while cut > 0 and (data[cut] & 0xC0) == 0x80:
        cut -= 1
    return data[:cut]


def keys_from_bindings(bindings: Mapping | None) -> tuple[int, ...]:
    """``keys[8]``: each loop chord as ``vk | modifiers << 16`` (0 when unbound)."""
    values = []
    for name in KEY_ACTIONS:
        binding = (bindings or {}).get(name)
        try:
            values.append(0 if binding is None else
                          (int(binding.vk) | (int(binding.modifiers) << 16)) & _M32)
        except (AttributeError, TypeError, ValueError):
            values.append(0)
    return tuple(values + [0] * (KEY_SLOTS - len(values)))


def pack(sequence: int, *, flags: int = 0, revision: int = 0, in_tick: int | None = None,
         out_tick: int | None = None, resume_tick: int | None = None,
         markers: Iterable = (), keys: Iterable[int] = (), range_ticks: int = 0) -> bytes:
    """The DLYDWS01 block (``BLOCK_BYTES``).

    ``markers`` holds ``(tick, color, label)`` rows or objects with those
    attributes, strictly ascending by tick. ``HAS_IN`` / ``HAS_OUT`` /
    ``RESUME`` follow the ticks given; every other flag comes from ``flags``.
    """
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= _M32:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    if isinstance(flags, bool) or not isinstance(flags, int) or flags & ~FLAG_MASK:
        raise ValueError("Unknown demo workspace flag.")
    rows = []
    for marker in markers:
        if isinstance(marker, tuple):
            tick, color, label = marker
        else:
            tick, color, label = marker.tick, marker.color, marker.label
        rows.append((int(tick), int(color), label_bytes(label)))
    if len(rows) > MAX_MARKERS:
        raise ValueError(f"At most {MAX_MARKERS} bookmarks are published.")
    previous = -1
    for tick, color, _label in rows:
        if not 0 <= tick <= 0x7FFFFFFF or tick <= previous:
            raise ValueError("Bookmarks must be published in ascending tick order.")
        if not 0 <= color < MARKER_COLORS:
            raise ValueError("Bookmark colour is out of range.")
        previous = tick
    flags &= ~(FLAG_HAS_IN | FLAG_HAS_OUT | FLAG_RESUME)
    if not flags & FLAG_AVAILABLE:
        in_tick = out_tick = resume_tick = None
        rows, flags, range_ticks = [], 0, 0
    if in_tick is not None:
        flags |= FLAG_HAS_IN
    if out_tick is not None:
        flags |= FLAG_HAS_OUT
    if resume_tick is not None:
        flags |= FLAG_RESUME
    if in_tick is not None and out_tick is not None and int(out_tick) <= int(in_tick):
        raise ValueError("Loop Out must come after In.")
    key_values = [int(k) & _M32 for k in keys][:KEY_SLOTS]
    key_values += [0] * (KEY_SLOTS - len(key_values))
    if not flags & FLAG_RANGE_OK:
        range_ticks = 0
    data = bytearray(BLOCK_BYTES)
    HEADER.pack_into(data, 0, WIRE_MAGIC, sequence, WIRE_ABI, flags, int(revision) & _M32,
                     int(in_tick or 0), int(out_tick or 0), int(resume_tick or 0), len(rows),
                     *key_values, int(range_ticks) & _M32, 0)
    for index, (tick, color, label) in enumerate(rows):
        ROW.pack_into(data, HEADER.size + index * ROW.size, tick, color, 0, 0, label)
    return bytes(data)


def unpack(data: bytes) -> dict | None:
    """Parse a DLYDWS01 block (``None`` for an unpublished, all-zero block)."""
    if len(data) != BLOCK_BYTES:
        raise ValueError("Demo workspace block returned the wrong size")
    if not any(data):
        return None
    fields = HEADER.unpack_from(data)
    magic, sequence, abi, flags, revision, in_tick, out_tick, resume_tick, count = fields[:9]
    keys, range_ticks, reserved = fields[9:17], fields[17], fields[18]
    if (magic != WIRE_MAGIC or abi != WIRE_ABI or sequence & 1 or flags & ~FLAG_MASK
            or count > MAX_MARKERS or reserved):
        raise ValueError("Demo workspace block does not match this build")
    markers = []
    for index in range(count):
        tick, color, row_flags, row_reserved, label = ROW.unpack_from(data, HEADER.size + index * ROW.size)
        markers.append({"tick": tick, "color": color,
                        "label": label.split(b"\0", 1)[0].decode("utf-8", "replace")})
    return {"sequence": sequence, "flags": flags, "revision": revision,
            "in_tick": in_tick if flags & FLAG_HAS_IN else None,
            "out_tick": out_tick if flags & FLAG_HAS_OUT else None,
            "resume_tick": resume_tick if flags & FLAG_RESUME else None,
            "keys": tuple(keys), "range_ticks": range_ticks, "markers": markers}


# SetDemoMarker carries its label in pose[1..6]: six exact integers below 2**48,
# each six little-endian UTF-8 bytes (36-byte capacity, 32 used).
LABEL_SLOTS = 6
_SLOT_BYTES = 6


def pack_label_pose(label: str) -> list[float]:
    data = label_bytes(label).ljust(LABEL_SLOTS * _SLOT_BYTES, b"\0")
    return [float(int.from_bytes(data[i * _SLOT_BYTES:(i + 1) * _SLOT_BYTES], "little"))
            for i in range(LABEL_SLOTS)]


def unpack_label_pose(values: Iterable) -> str:
    raw = bytearray()
    values = list(values)
    if len(values) != LABEL_SLOTS:
        raise ValueError("A bookmark label needs six slots.")
    for value in values:
        if isinstance(value, bool) or not isinstance(value, (int, float)) or value != int(value) \
                or not 0 <= value < (1 << 48):
            raise ValueError("The bookmark label is invalid.")
        raw += int(value).to_bytes(_SLOT_BYTES, "little")
    text = bytes(raw).split(b"\0", 1)[0]
    if len(text) > LABEL_BYTES:
        raise ValueError("The bookmark label is longer than 32 bytes.")
    try:
        return text.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError("The bookmark label is not valid UTF-8.") from exc


def golden() -> bytes:
    """The fixed block both test suites compare byte for byte."""
    return pack(2, flags=FLAG_AVAILABLE | FLAG_LOOP_ON | FLAG_SEAMLESS | FLAG_RANGE_OK,
                revision=7, in_tick=51200, out_tick=53120,
                markers=[(51840, 2, "Teamfight ult"),
                         (52500, 0, "abcdefghijklmnopqrstuvwxyz012345")],
                keys=(0xDB, 0xDD, 0x4C | (4 << 16), 0x4C | (2 << 16), 0x4D),
                range_ticks=1920)
