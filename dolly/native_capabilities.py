"""Validated optional native feature admission, separate from camera telemetry.

The block records reviewed startup prerequisites, not rendered-output quality.
Older verified helpers leave it zero and retain their original startup contract.
"""
from __future__ import annotations

import struct

OFFSET = 2 * 1024 * 1024 + 23144
WIRE = struct.Struct('<8s10I')
MAGIC = b'DLYCAP01'
ABI = 1
FEATURES = ('camera_core', 'camera_effects', 'follow_anchor')
STATES = ('unchecked', 'ready', 'not_required', 'unavailable')
REASONS = ('none', 'core_admission', 'signature_mismatch', 'hook_installation', 'initialization_exception')


def unpack(data, game_pid):
    if len(data) != WIRE.size:
        raise ValueError('Native capability report is truncated')
    if not any(data):
        return None
    magic, sequence, abi, pid, count, *values = WIRE.unpack(data)
    if magic != MAGIC or abi != ABI or sequence & 1 or pid != game_pid or count != len(FEATURES):
        raise ValueError('Native capability report has an invalid protocol or process identity')
    result = {}
    for name, state, reason in zip(FEATURES, values[::2], values[1::2]):
        if state >= len(STATES) or reason >= len(REASONS):
            raise ValueError('Native capability report has an unknown result')
        if (state == 3) != (reason != 0) or (name == 'camera_core' and state == 2):
            raise ValueError('Native capability report has an inconsistent result')
        result[name] = {'state': STATES[state], 'reason': REASONS[reason]}
    return result


def available(report, feature):
    if feature == 'native_fog_volume':
        if not isinstance(report, dict) or 'error' in report:
            return False
        entry = report.get('native_fog_volume')
        return isinstance(entry, dict) and entry.get('state') == 'ready'
    if feature not in ('camera', 'follow'):
        raise ValueError('Unknown native capability: ' + str(feature))
    if report is None:
        return True  # Older verified helpers refused startup on these failures.
    if 'error' in report:
        return False
    core = report['camera_core']['state'] == 'ready'
    effects = report['camera_effects']['state'] in ('ready', 'not_required')
    follow = report['follow_anchor']['state'] in ('ready', 'not_required')
    return core and effects and (feature == 'camera' or follow)


FOG_VOLUME_BACKENDS = ('native', 'dx11_sdf')


def select_fog_volume_backend(
    report,
    *,
    client_sha256=None,
    scenesystem_sha256=None,
    definitions=None,
    force_fallback=False,
):
    """Choose the localized fog volume backend: native env_volumetric_fog_volume first,
    falling back gracefully to DX11 SDF volume raymarching whenever the active build is
    not pinned/verified or the native capability is unavailable.
    """
    from .definitions import fog_volume_profile_for

    if force_fallback:
        return {
            'backend': 'dx11_sdf',
            'reason': 'fallback_forced',
            'build': None,
            'entity_class': 'env_volumetric_fog_volume',
        }
    profile = fog_volume_profile_for(
        client_sha256,
        scenesystem_sha256=scenesystem_sha256,
        document=definitions,
    )
    if profile is None:
        return {
            'backend': 'dx11_sdf',
            'reason': 'build_not_pinned',
            'build': None,
            'entity_class': 'env_volumetric_fog_volume',
        }
    if not profile.live_verified:
        return {
            'backend': 'dx11_sdf',
            'reason': 'unverified_build',
            'build': profile.build,
            'entity_class': profile.entity_class,
        }
    if not available(report, 'native_fog_volume'):
        return {
            'backend': 'dx11_sdf',
            'reason': 'native_unavailable',
            'build': profile.build,
            'entity_class': profile.entity_class,
        }
    return {
        'backend': 'native',
        'reason': 'verified_native',
        'build': profile.build,
        'entity_class': profile.entity_class,
    }


# Live replay stream swap results, written by the bridge into the replay ring's
# client_status field (native/include/dolly_replay_stream.hpp, enum Gate).
REPLAY_STREAM_GATES = {
    0: 'none', 1: 'attached', 2: 'detached',
    10: 'not_armed', 11: 'engine_unreviewed', 12: 'player_vtable', 13: 'demo_name',
    14: 'not_paused', 15: 'buffer_vtable', 16: 'read_queue_busy', 17: 'header_proof',
    18: 'race', 19: 'unreadable',
}


def replay_stream_gate(code):
    """Name of a replay stream swap result; unknown codes are reported as such."""
    return REPLAY_STREAM_GATES.get(int(code), 'unknown')
