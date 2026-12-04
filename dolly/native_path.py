"""Compile authored camera channels once for the native render-view bridge.

The little-endian, version-1 format has a 160-byte header followed by N
296-byte segments (at most 4095; 4096 authored camera keys):

  header: 8s magic, 4I version/segment_count/channel_count/reserved,
          3d duration/first_camera_time/last_camera_time, 7d first, 7d last
  segment: 2d begin/end, followed by seven channel records
  channel: 2I kind/flags, 4d left/right/left_derivative/right_derivative

Magic is b"DLYPATH\\0". Kinds are step=0, linear=1, cubic Hermite=2 and
eased=3. Flag bit 0 clamps the result to its two endpoints (the editor's PCHIP
rule). An eased channel (a camera key's authored Bezier ease, path.Keyframe
ease / ease_bezier) stores the DLYANM01 Bezier easing word in ``flags`` and the
piece's fraction range [u0, u1] of its source key segment in
left_derivative / right_derivative (0 and 1 for a whole segment):
value = left + (right - left) * (B(u0 + u (u1 - u0)) - B(u0)) / (B(u1) - B(u0)),
B the 2D cubic Bezier ease (anim_timeline.bezier_ease), or ``left`` when
B(u1) == B(u0). Shots without an authored ease never contain kind 3, so their
blobs keep their exact bytes.
Hermite derivatives use shot seconds; evaluation uses normalized segment
position and the segment duration. Unknown bits, versions and trailing bytes
are rejected by the native parser. No console command or cvar name is stored.

Channel order is X, Y, Z, pitch, yaw, roll, aspect ratio. Captured lenses use
version 2: an eighth lens-scale channel, 176-byte header and 336-byte segments.
The old FOV field remains legacy metadata. native_effects wraps the camera blob with supported DOF
curves; their final timestamp extends the overall native shot duration.
"""

from __future__ import annotations

from bisect import bisect_right
import struct

from . import anim_timeline
from .path import Project, camera_key_ease


CHANNELS = ("x", "y", "z", "pitch", "yaw", "roll", "aspect_ratio")
MAGIC = b"DLYPATH\0"
VERSION = 1
MAX_CAMERA_KEYS = 4096
HEADER = struct.Struct("<8sIIII17d")
LENS_HEADER = struct.Struct("<8sIIII19d")
SEGMENT_TIMES = struct.Struct("<2d")
CHANNEL_RECORD = struct.Struct("<II4d")
HEADER_BYTES = HEADER.size
SEGMENT_BYTES = SEGMENT_TIMES.size + len(CHANNELS) * CHANNEL_RECORD.size


def compile_project(project: Project) -> bytes:
    """Return one immutable path blob without changing the saved project.

The current Project evaluator remains the definition of camera motion:
nonuniform position Hermite, bounded angular/zoom PCHIP, shortest yaw/roll
unwrapping, two-key linear motion, and linear fallback for invalid tangents.
The callback consumes these coefficients rather than a sampled pose stream.
"""
    if not isinstance(project, Project):
        raise ValueError("Native camera compilation requires a Project")
    project.validate()
    keys = project.keyframes
    if not keys:
        raise ValueError("Add a camera keyframe before compiling the shot")
    if len(keys) > MAX_CAMERA_KEYS:
        raise ValueError(f"Native camera paths support at most {MAX_CAMERA_KEYS:,} camera keys")
    if project.interpolation == "track":
        return _compile_track(project)
    times = [float(key.time) for key in keys]
    channels: list[tuple[tuple[float, ...], int, int, tuple[float, ...], tuple[float, ...]]] = []
    names = CHANNELS + (("lens_scale",) if any(k.lens_scale is not None for k in keys) else ())
    for name in names:
        samples = project._camera_channel_samples(name)
        values, interpolation = samples.values, samples.interpolation
        # The native clamp bit follows the evaluator: the spline mode is
        # intentionally unclamped for every channel.
        requested_interpolation = (project.lens_interpolation
                                   if name in ("aspect_ratio", "lens_scale") else project.interpolation)
        flags = int(name not in ("x", "y", "z") and requested_interpolation != "spline")
        kind = 0 if interpolation == "step" else 1
        incoming = outgoing = (0.0,) * len(keys)
        if samples.tangents is not None:
            incoming = samples.incoming_tangents or samples.tangents
            outgoing = samples.outgoing_tangents or samples.tangents
            kind = 2
        channels.append((values, kind, flags, incoming, outgoing))
    result = bytearray((LENS_HEADER if len(names) == 8 else HEADER).pack(
        MAGIC, 2 if len(names) == 8 else VERSION, len(keys) - 1, len(names), 0,
        project.duration, times[0], times[-1],
        *(channel[0][0] for channel in channels),
        *(channel[0][-1] for channel in channels),
    ))
    eases = [camera_key_ease(key) for key in keys]
    for index in range(len(keys) - 1):
        result.extend(SEGMENT_TIMES.pack(times[index], times[index + 1]))
        ease = eases[index]
        for values, kind, flags, incoming, outgoing in channels:
            if ease is None:
                result.extend(CHANNEL_RECORD.pack(
                    kind, flags, values[index], values[index + 1],
                    outgoing[index], incoming[index + 1],
                ))
            else:
                kind, word = _ease_record(ease)
                result.extend(CHANNEL_RECORD.pack(
                    kind, flags if word is None else word, values[index], values[index + 1],
                    0.0, 1.0 if kind == 3 else 0.0))
    return bytes(result)


def _ease_record(ease) -> tuple[int, int | None]:
    """``(kind, Bezier word or None)`` of an authored segment ease."""
    if ease == "step":
        return 0, None
    if ease == "linear":
        return 1, None
    return 3, anim_timeline.pack_bezier(ease)


def _eased_piece(samples, begin: float, end: float):
    """The kind 0 / 1 / 3 record of [begin, end] inside an eased key segment,
    or None when that span is not eased."""
    if samples.eases is None:
        return None
    times = samples.key_times
    middle = 0.5 * (begin + end)
    if len(times) < 2 or middle <= times[0] or middle >= times[-1]:
        return None
    left = bisect_right(times, middle) - 1
    ease = samples.eases[left]
    if ease is None:
        return None
    t0, t1 = times[left], times[left + 1]
    u0 = min(max((begin - t0) / (t1 - t0), 0.0), 1.0)
    u1 = min(max((end - t0) / (t1 - t0), 0.0), 1.0)
    a, b = samples.evaluate(begin), samples.evaluate(end)
    kind, word = _ease_record(ease)
    if kind == 3:
        return 3, a, b, u0, u1, word
    return kind, a, b, 0.0, 0.0, None


def _piece(samples, begin: float, end: float) -> tuple[int, float, float, float, float]:
    """Restrict one channel to [begin, end] inside a single source segment.

    A cubic Hermite restricted to a sub-interval is again an exact cubic
    Hermite, so the native evaluator reproduces the editor's samples exactly.
    """
    times, values = samples.times, samples.values
    if len(times) == 1:
        return 1, values[0], values[0], 0.0, 0.0, None
    eased = _eased_piece(samples, begin, end)
    if eased is not None:
        return eased
    left = min(max(bisect_right(times, 0.5 * (begin + end)) - 1, 0), len(times) - 2)
    t0, t1 = times[left], times[left + 1]
    if samples.interpolation == "step":
        return 0, values[left], samples.evaluate(end), 0.0, 0.0, None
    if samples.tangents is None:
        return 1, samples.evaluate(begin), samples.evaluate(end), 0.0, 0.0, None
    outgoing = samples.outgoing_tangents or samples.tangents
    incoming = samples.incoming_tangents or samples.tangents
    span = t1 - t0

    def at(time: float) -> tuple[float, float]:
        u = min(max((time - t0) / span, 0.0), 1.0)
        u2, u3 = u * u, u * u * u
        v0, v1, d0, d1 = values[left], values[left + 1], outgoing[left], incoming[left + 1]
        value = ((2 * u3 - 3 * u2 + 1) * v0 + (u3 - 2 * u2 + u) * span * d0
                 + (-2 * u3 + 3 * u2) * v1 + (u3 - u2) * span * d1)
        rate = ((6 * u2 - 6 * u) * v0 + (3 * u2 - 4 * u + 1) * span * d0
                + (-6 * u2 + 6 * u) * v1 + (3 * u2 - 2 * u) * span * d1) / span
        return value, rate

    (a, da), (b, db) = at(begin), at(end)
    return 2, a, b, da, db, None


def _compile_track(project: Project) -> bytes:
    """Track paths: one segment per position sub-knot, all channels restricted."""
    names = CHANNELS + (("lens_scale",) if any(k.lens_scale is not None for k in project.keyframes) else ())
    samples = {name: project._camera_channel_samples(name) for name in names}
    knots = samples["x"].times
    if len(knots) - 1 > MAX_CAMERA_KEYS - 1:
        raise ValueError("This Track path needs too many native segments; use fewer cameras")
    records = []
    for name in names:
        requested = project.lens_interpolation if name in ("aspect_ratio", "lens_scale") else project.interpolation
        flags = int(name not in ("x", "y", "z") and requested != "spline")
        records.append((samples[name], flags))
    first = [s.evaluate(knots[0]) for s, _ in records]
    last = [s.evaluate(knots[-1]) for s, _ in records]
    result = bytearray((LENS_HEADER if len(names) == 8 else HEADER).pack(
        MAGIC, 2 if len(names) == 8 else VERSION, len(knots) - 1, len(names), 0,
        project.duration, float(project.keyframes[0].time), float(project.keyframes[-1].time),
        *first, *last,
    ))
    for index in range(len(knots) - 1):
        begin, end = knots[index], knots[index + 1]
        result.extend(SEGMENT_TIMES.pack(begin, end))
        for channel, flags in records:
            kind, left, right, d0, d1, word = _piece(channel, begin, end)
            result.extend(CHANNEL_RECORD.pack(kind, flags if word is None else word,
                                              left, right, d0, d1))
    return bytes(result)


def compile_master(project: Project) -> bytes:
    """The cut-assembled camera of a shot with cut strips as one path blob.

    Each :meth:`Project.master_spans` span restricts its camera's exact
    curves to the span, shifted by the span's offset so a cut strip replays
    its camera from that camera's first key (the same exact Hermite
    restriction Track uses; held endpoints outside a camera's keys are
    constant). A time shift leaves every rate unchanged. A cut is one step
    segment ``[cut - CUT_HOLD, cut]`` holding the outgoing camera, so the
    native evaluator (which keeps segments connected) switches cameras at
    the cut time itself and never blends two cameras. A shot without cut
    strips compiles exactly like :func:`compile_project`.
    """
    from .path import CUT_HOLD
    if not isinstance(project, Project):
        raise ValueError("Native camera compilation requires a Project")
    project.validate()
    spans = project.master_spans()
    if not spans:
        return compile_project(project)
    lens = project.master_has_lens()
    names = CHANNELS + (("lens_scale",) if lens else ())
    flags = [int(name not in ("x", "y", "z") and (
        project.lens_interpolation if name in ("aspect_ratio", "lens_scale")
        else project.interpolation) != "spline") for name in names]
    views = {}

    def channels(cam):
        if cam not in views:
            view = project.camera_view(cam)
            has_lens = any(key.lens_scale is not None for key in view.keyframes)
            samples = {}
            for name in names:
                if name == "lens_scale" and not has_lens:
                    samples[name] = None  # the default lens, held constant
                else:
                    samples[name] = view._camera_channel_samples(name)
            views[cam] = samples
        return views[cam]

    def piece(samples, begin, end):
        if samples is None:
            return 1, .75, .75, 0.0, 0.0, None
        times = samples.times
        if len(times) == 1 or end <= times[0] or begin >= times[-1]:
            held = samples.evaluate(begin)
            return 1, held, held, 0.0, 0.0, None
        return _piece(samples, begin, end)

    pieces = []  # per span: [(begin, end, [(kind, left, right, d0, d1, word)] per channel)]
    for index, (begin, end, cam, offset) in enumerate(spans):
        samples = channels(cam)
        stop = end if index + 1 == len(spans) else end - CUT_HOLD
        cam_begin, cam_stop = begin + offset, stop + offset
        cam_knots = {cam_begin, cam_stop}
        for name in names:
            channel = samples[name]
            if channel is not None:
                cam_knots.update(t for t in channel.times if cam_begin + 1e-9 < t < cam_stop - 1e-9)
        cam_knots = sorted(cam_knots)
        shot_knots = [begin if i == 0 else stop if i + 1 == len(cam_knots) else k - offset
                      for i, k in enumerate(cam_knots)]
        pieces.append([(s_left, s_right, [piece(samples[name], c_left, c_right)
                                          for name in names])
                       for (s_left, s_right), (c_left, c_right)
                       in zip(zip(shot_knots, shot_knots[1:]), zip(cam_knots, cam_knots[1:]))])
    records = []
    for index, span_pieces in enumerate(pieces):
        records.extend(span_pieces)
        if index + 1 < len(pieces):
            # The cut: hold the outgoing camera's exact last value, then land
            # on the incoming camera's exact first value at the cut time.
            outgoing, incoming = span_pieces[-1], pieces[index + 1][0]
            records.append((outgoing[1], incoming[0], [
                (0, before[2], after[1], 0.0, 0.0, None)
                for before, after in zip(outgoing[2], incoming[2])]))
    if len(records) > MAX_CAMERA_KEYS - 1:
        raise ValueError("These camera cuts need too many native segments; use fewer cameras")
    first = [entry[1] for entry in records[0][2]]
    last = [entry[2] for entry in records[-1][2]]
    result = bytearray((LENS_HEADER if lens else HEADER).pack(
        MAGIC, 2 if lens else VERSION, len(records), len(names), 0,
        max(project.duration, records[-1][1]), records[0][0], records[-1][1], *first, *last,
    ))
    for begin, end, entries in records:
        result.extend(SEGMENT_TIMES.pack(begin, end))
        for flag, (kind, left, right, d0, d1, word) in zip(flags, entries):
            result.extend(CHANNEL_RECORD.pack(kind, flag if word is None else word,
                                              left, right, d0, d1))
    return bytes(result)


def evaluate_blob(blob: bytes, time: float) -> tuple[float, ...]:
    """Evaluate a compiled path blob like ``NativePath::evaluate`` (tests, tools)."""
    version = struct.unpack_from("<I", blob, 8)[0]
    header = LENS_HEADER if version == 2 else HEADER
    channels = 8 if version == 2 else 7
    fields = header.unpack_from(blob, 0)
    count = fields[2]
    first_time, last_time = fields[6], fields[7]
    first, last = fields[8:8 + channels], fields[8 + channels:8 + 2 * channels]
    if time <= first_time or not count:
        return tuple(first)
    if time >= last_time:
        return tuple(last)
    size = SEGMENT_TIMES.size + channels * CHANNEL_RECORD.size
    begins = [SEGMENT_TIMES.unpack_from(blob, header.size + i * size)[0] for i in range(count)]
    index = bisect_right(begins, time) - 1
    offset = header.size + index * size
    begin, end = SEGMENT_TIMES.unpack_from(blob, offset)
    span = end - begin
    u = (time - begin) / span
    u2, u3 = u * u, u * u * u
    result = []
    for channel in range(channels):
        kind, flags, left, right, d0, d1 = CHANNEL_RECORD.unpack_from(
            blob, offset + SEGMENT_TIMES.size + channel * CHANNEL_RECORD.size)
        value = left
        if kind == 1:
            value = (1 - u) * left + u * right
        elif kind == 2:
            value = ((2 * u3 - 3 * u2 + 1) * left + (u3 - 2 * u2 + u) * span * d0
                     + (-2 * u3 + 3 * u2) * right + (u3 - u2) * span * d1)
            if flags & 1:
                value = max(min(left, right), min(max(left, right), value))
        elif kind == 3:
            value = eased_value(flags, left, right, d0, d1, u)
        result.append(value)
    return tuple(result)


def eased_value(word: int, left: float, right: float, u0: float, u1: float, u: float) -> float:
    """A kind 3 channel at piece time ``u`` (mirrors ``NativePath::evaluate``)."""
    if word & 0xC0000000 != anim_timeline.EASING_BEZIER:
        return left
    grid = (anim_timeline._from_grid_x(word & 0x7F), anim_timeline._from_grid_y(word >> 7 & 0xFF),
            anim_timeline._from_grid_x(word >> 15 & 0x7F), anim_timeline._from_grid_y(word >> 22 & 0xFF))
    b0 = anim_timeline.bezier_ease(grid, u0)
    b1 = anim_timeline.bezier_ease(grid, u1)
    if abs(b1 - b0) <= 1e-12:
        return left
    bu = anim_timeline.bezier_ease(grid, u0 + u * (u1 - u0))
    return left + (right - left) * (bu - b0) / (b1 - b0)
