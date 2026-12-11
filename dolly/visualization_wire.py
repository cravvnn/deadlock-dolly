"""Bounded, optional path guides for the native editor's existing DX11 overlay.

The separate ``<native mapping name>.viewer`` mapping is at most 2 MiB. A
64-byte little-endian header is followed by authored key times, bounded
per-key authoring metadata, and an unchanged native camera path. The publishing transport writes an odd sequence at offset
8 before replacing a packet, then commits its even sequence. This module only
builds immutable packets; it never accesses the game or evaluates per frame.
"""

from __future__ import annotations

import math
import struct

from .native_path import MAX_CAMERA_KEYS, compile_master, compile_project
from .path import POSITION_CHANNELS, TANGENT_MODES, Project, camera_ease_word, channel_value

MAGIC = b"DLYVIS01"
ABI = 4
# ABI 5 appends the cut-assembled camera path (native_path.compile_master) of
# a shot with cut strips after the edited camera's path: header flag bit 2
# marks it and the reserved last header word holds its byte length. Shots
# without cut strips keep ABI 4 and their exact bytes.
MASTER_ABI = 5
FLAG_MASTER = 4
# ABI 6 (only a multi-camera shot whose other cameras have keys) replaces the
# trailing master path with a multi-camera tail so the camera-preview PiP can
# show Cam A..H while another camera is edited: header flag bit 3 marks it and
# the reserved last header word holds the whole tail's byte length. The tail is
# MULTICAM_HEADER (master bytes, edited camera id, mask of cameras below, 0,
# eight path byte lengths, eight key counts), the master path (flag bit 2),
# then each masked camera's key times, one key-source byte per key (0 a
# manual key, 1 an Attach key, so the PiP refuses Attach edits up front) and
# its own compiled path. Every other shot keeps ABI 4 / 5 and its exact bytes.
MULTICAM_ABI = 6
FLAG_MULTICAM = 8
MULTICAM_HEADER = struct.Struct("<4I8I8I")
MAPPING_BYTES = 2 * 1024 * 1024
HEADER = struct.Struct("<8s9IQ3I")
# ABI 4 retains the authored values/source prefix and appends XYZ tangent
# intent. Auto carries the evaluator's effective slopes; authored modes carry
# saved slopes even while interpolation keeps them dormant. Flag bit 1 says
# whether Smooth position authoring is active; bit 0 remains unwrapped angles.
# The u32 after the source flag carries the key's ease word (path.
# camera_ease_word: 0 not authored, 0x40000000 | preset, or a DLYANM01 Bezier
# word); a shot without an authored ease keeps it 0 and its exact bytes.
KEY_METADATA = struct.Struct("<7dII" + "II2d" * 3)
HEADER_BYTES = HEADER.size
SEQUENCE_OFFSET = 8
MAX_SAMPLES = 4096
MAX_MARKERS = 128
DEFAULT_SAMPLES = 2048
DEFAULT_MARKERS = 64


def _integer(value, label, low, high):
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise ValueError(f"{label} must be an integer from {low} to {high}")
    return value


def build_visualization(project: Project | None, *, sequence=2, enabled=True,
                        selected_camera=0, sample_budget=DEFAULT_SAMPLES,
                        marker_budget=DEFAULT_MARKERS, revision=0, session_id=0) -> bytes:
    """Build a viewer packet without modifying a shot or its playback curves.

    Empty shots produce a clearing packet. Large shots keep every camera's
    position in the sampled line; glyphs are evenly spaced and always include
    the selected camera. This budget changes only drawing, never playback.
    """
    revision = _integer(revision, "Shot revision", 0, 0xFFFFFFFF)
    session_id = _integer(session_id, "Shot session", 0, 0xFFFFFFFFFFFFFFFF)
    sequence = _integer(sequence, "Viewer sequence", 2, 0xFFFFFFFE)
    if sequence & 1:
        raise ValueError("Viewer sequence must be even")
    if not isinstance(enabled, bool):
        raise ValueError("Viewer enabled must be a boolean")
    selected_camera = _integer(selected_camera, "Selected camera", 0, MAX_CAMERA_KEYS - 1)
    sample_budget = _integer(sample_budget, "Viewer sample budget", 2, MAX_SAMPLES)
    marker_budget = _integer(marker_budget, "Viewer marker budget", 1, MAX_MARKERS)
    if project is not None and not isinstance(project, Project):
        raise ValueError("Viewer compilation requires a Project")
    keys = project.keyframes if project is not None else []
    if enabled and not keys and project is not None and project.camera_cuts:
        # A freshly added camera has no keys yet: keep the cut-assembled guide
        # (and Anim camera lock) alive by carrying the camera playback falls
        # back to as the drawn path. Its key count differs from the edited
        # camera's, so native curve edits stay rejected until it has keys.
        fallback = project._playable(0)
        if fallback is not None and project.master_spans():
            master = compile_master(project)
            return _packet(project.camera_view(fallback), master, sequence=sequence,
                           selected_camera=0, sample_budget=sample_budget,
                           marker_budget=marker_budget, revision=revision,
                           session_id=session_id)
    if not enabled or not keys:
        return HEADER.pack(MAGIC, sequence, ABI, 0, 0, 0, 0, sample_budget, marker_budget, revision, session_id, 0, 0, 0)
    if selected_camera >= len(keys):
        raise ValueError("Selected camera is outside this shot")
    master = compile_master(project) if project.camera_cuts else b""
    tail = _multicam_tail(project, master)
    if tail:
        packet = _packet(project, master, sequence=sequence, selected_camera=selected_camera,
                         sample_budget=sample_budget, marker_budget=marker_budget,
                         revision=revision, session_id=session_id, tail=tail)
        if packet is not None:
            return packet
    return _packet(project, master, sequence=sequence, selected_camera=selected_camera,
                   sample_budget=sample_budget, marker_budget=marker_budget,
                   revision=revision, session_id=session_id)


def _multicam_tail(project: Project, master: bytes) -> bytes:
    """The ABI 6 tail, or b"" when no other camera has keys."""
    active = project.active_camera_id
    others = [camera for camera in project.cameras
              if camera.id != active and camera.keyframes]
    if len(project.cameras) < 2 or not others:
        return b""
    sizes = [0] * 8
    counts = [0] * 8
    counts[active] = len(project.keyframes)
    mask = 0
    body = bytearray(master)
    for camera in sorted(others, key=lambda item: item.id):
        try:
            path = compile_project(project.camera_view(camera.id))
        except ValueError:
            continue  # a camera that cannot compile is simply not previewable
        keys = camera.keyframes
        body += struct.pack(f"<{len(keys)}d", *(float(key.time) for key in keys))
        body += bytes(int(key.source == "attach") for key in keys)
        body += path
        sizes[camera.id] = len(path)
        counts[camera.id] = len(keys)
        mask |= 1 << camera.id
    if not mask:
        return b""
    return MULTICAM_HEADER.pack(len(master), active, mask, 0, *sizes, *counts) + bytes(body)


def _packet(project: Project, master: bytes, *, sequence, selected_camera, sample_budget,
            marker_budget, revision, session_id, tail: bytes = b"") -> bytes | None:
    keys = project.keyframes
    payload = compile_project(project)
    budget = max(sample_budget, len(keys))
    flags = int(project.rotation_mode == "unwrapped") | int(project.interpolation == "smooth") << 1
    abi = MULTICAM_ABI if tail else MASTER_ABI if master else ABI
    flags |= (FLAG_MASTER if master else 0) | (FLAG_MULTICAM if tail else 0)
    result = bytearray(HEADER.pack(MAGIC, sequence, abi, 1, selected_camera,
                         len(keys), len(payload), budget, marker_budget, revision, session_id,
                         len(keys) * KEY_METADATA.size,
                         flags, len(tail) if tail else len(master)))
    result += struct.pack(f"<{len(keys)}d", *(float(key.time) for key in keys))
    from .native_path import CHANNELS
    # Prepare each channel once rather than evaluating/validating a whole shot
    # for every key. The compiler above has already validated these inputs.
    samples = {name: project._camera_channel_samples(name) for name in POSITION_CHANNELS}
    for index, key in enumerate(keys):
        tangents = []
        for name in POSITION_CHANNELS:
            tangent = project.camera_tangent(index, name)
            if tangent.mode == "auto":
                channel = samples[name]
                if channel.interpolation == "track":
                    # Track tables use sub-knots; each key time is one of them.
                    incoming = outgoing = channel.tangents[channel.times.index(float(key.time))]
                elif channel.incoming_tangents is not None:
                    incoming, outgoing = channel.incoming_tangents[index], channel.outgoing_tangents[index]
                elif channel.tangents is not None:
                    incoming = outgoing = channel.tangents[index]
                elif len(keys) == 1:
                    incoming = outgoing = 0.0
                else:
                    # Match camera_tangent_slopes' finite secant fallback.
                    def slope(left):
                        value = ((channel.values[left + 1] - channel.values[left])
                                 / (channel.times[left + 1] - channel.times[left]))
                        return value if math.isfinite(value) else 0.0
                    incoming, outgoing = slope(max(0, index - 1)), slope(min(index, len(keys) - 2))
            elif tangent.mode == "flat":
                incoming = outgoing = 0.0
            else:
                incoming, outgoing = tangent.incoming, tangent.outgoing
            tangents.extend((TANGENT_MODES.index(tangent.mode), 0, incoming, outgoing))
        result += KEY_METADATA.pack(*(float(channel_value(key, name)) for name in CHANNELS),
                                    int(key.source == "attach"), camera_ease_word(key), *tangents)
    result += payload + (tail if tail else master)
    if len(result) > MAPPING_BYTES:
        if tail:
            return None  # too large for the other cameras: the ABI 5 packet instead
        raise ValueError("Viewer packet exceeds its fixed mapping size")
    return bytes(result)
