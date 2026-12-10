"""The DLYTME01 block: cut blends and the speed curve for the native docks.

``pack`` writes the seqlocked block into the free tail of the 8 KiB Anim
waveform page, after DLYWAV01 (page bytes 0..4,120) and DLYPFX01
(4,352..4,504), so the shared mapping does not grow
(``native/include/dolly_shot_timing.hpp`` mirrors it)::

    header  8s magic, I sequence, I abi, I cut count (equals DLYCUT01's),
            I speed key count, I flags (0), I reserved (0),
            d shot duration (Project.duration), d output duration at gain 1
    blends  32 x (f blend_s, f effective_s, I ease id)
    keys    64 x (f time_s, f speed, I ease id)

``effective_s`` is the blend that plays (``Project.master_blends``; 0 for a
cut that stays hard), so the Cuts lane draws a wedge only where one plays.
DLYCUT01 and DLYTME01 are published one after the other: a dock uses the
blends only while both cut counts agree.
"""
from __future__ import annotations

import struct

from .path import BLEND_EASES, MAX_CAMERA_CUTS, MAX_SPEED_KEYS, SPEED_EASES, Project

MAGIC = b"DLYTME01"
ABI = 1
PAGE_OFFSET = 4608
# object_wire.ANIM_WAVE_OFFSET (2 MiB + 172,032) + PAGE_OFFSET.
WIRE_OFFSET = 2 * 1024 * 1024 + 172032 + PAGE_OFFSET
HEADER = struct.Struct("<8s6I2d")
BLEND = struct.Struct("<2fI")
KEY = struct.Struct("<2fI")
BLENDS_OFFSET = HEADER.size
KEYS_OFFSET = BLENDS_OFFSET + MAX_CAMERA_CUTS * BLEND.size
BLOCK_BYTES = KEYS_OFFSET + MAX_SPEED_KEYS * KEY.size
assert HEADER.size == 48 and BLEND.size == KEY.size == 12
assert WIRE_OFFSET == 2273792 and BLOCK_BYTES == 1200
# DLYPFX01 ends at page byte 4,504; the 8 KiB page ends at 8,192.
assert 4504 <= PAGE_OFFSET and PAGE_OFFSET + BLOCK_BYTES <= 8192


def pack(sequence: int, project: Project | None) -> bytes:
    """The DLYTME01 block (``BLOCK_BYTES``) for one shot."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("Shot timing sequence must be a 32-bit integer")
    from . import speed_curve
    project = project if project is not None else Project()
    data = bytearray(BLOCK_BYTES)
    cuts = project.camera_cuts[:MAX_CAMERA_CUTS]
    effective = {}
    if any(cut.blend_s > 0 for cut in cuts):
        starts = {cut.start_s: index for index, cut in enumerate(cuts)}
        for _span, begin, end, _ease, _cam, _offset in project.master_blends():
            if begin in starts:
                effective[starts[begin]] = end - begin
    for index, cut in enumerate(cuts):
        BLEND.pack_into(data, BLENDS_OFFSET + index * BLEND.size, cut.blend_s,
                        min(effective.get(index, 0.0), cut.blend_s),
                        BLEND_EASES.index(cut.blend_ease))
    keys = project.speed_keys[:MAX_SPEED_KEYS]
    for index, key in enumerate(keys):
        KEY.pack_into(data, KEYS_OFFSET + index * KEY.size, key.time_s, key.speed,
                      SPEED_EASES.index(key.ease))
    shot_duration = getattr(project, "shot_duration", None)
    duration = float(shot_duration()) if callable(shot_duration) else float(project.duration)
    output = speed_curve.out_duration(project) if keys and duration > 0 else duration
    HEADER.pack_into(data, 0, MAGIC, sequence, ABI, len(cuts), len(keys), 0, 0,
                     duration, output)
    return bytes(data)


def unpack(data: bytes) -> dict | None:
    """Decode a block for tests and diagnostics (None for an invalid block)."""
    if len(data) != BLOCK_BYTES:
        return None
    magic, sequence, abi, cut_count, key_count, flags, reserved, shot, out = \
        HEADER.unpack_from(data, 0)
    if (magic != MAGIC or abi != ABI or flags or reserved or sequence & 1
            or cut_count > MAX_CAMERA_CUTS or key_count > MAX_SPEED_KEYS):
        return None
    blends = []
    for index in range(cut_count):
        blend, effective, ease = BLEND.unpack_from(data, BLENDS_OFFSET + index * BLEND.size)
        if ease >= len(BLEND_EASES):
            return None
        blends.append({"blend_s": blend, "effective_s": effective,
                       "ease": BLEND_EASES[ease]})
    keys = []
    for index in range(key_count):
        time, speed, ease = KEY.unpack_from(data, KEYS_OFFSET + index * KEY.size)
        if ease >= len(SPEED_EASES):
            return None
        keys.append({"time_s": time, "speed": speed, "ease": SPEED_EASES[ease]})
    return {"sequence": sequence, "blends": blends, "keys": keys,
            "shot_duration": shot, "out_duration": out}


__all__ = ["ABI", "BLOCK_BYTES", "MAGIC", "PAGE_OFFSET", "WIRE_OFFSET", "pack", "unpack"]
