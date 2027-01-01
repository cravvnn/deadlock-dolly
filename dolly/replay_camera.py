"""Read-only, exact-build verification of the replay's stock camera handoff.

GameInProgress alone does not end the scripted opening camera. Observe the
camera manager actually consumed by the main view, without skipping replay
packets, changing spectator mode, or invoking game functions.
"""
from pathlib import Path
import math
import struct

from .preload import _Memory, _image_bytes, PreloadError, game_file

from ._runtime_generated import ReplayCamera as _profile

CLIENT_SHA256 = _profile.CLIENT_SHA256
MANAGER = _profile.MANAGER
MANAGER_VTABLE = _profile.MANAGER_VTABLE
GAMEPLAY_CAMERA_VTABLE = _profile.GAMEPLAY_CAMERA_VTABLE
RULES_GLOBAL = _profile.RULES_GLOBAL
RULES_VTABLE = _profile.RULES_VTABLE
CODE_SPANS = _profile.CODE_SPANS


def follow_supported_for_client(client_sha256: str | None) -> bool:
    """Return True when Follow camera, targets, capabilities, and anchor are covered."""
    if not isinstance(client_sha256, str) or not client_sha256:
        return False
    digest = client_sha256.casefold()
    if digest == CLIENT_SHA256:
        return True
    from . import definitions as _defs
    remote = _defs.runtime_profile_for(digest)
    return bool(
        remote is not None
        and remote.replay_camera
        and remote.follow_target
        and remote.follow_capabilities
        and remote.follow_anchor
    )


class ReplayCameraMonitor:
    def __init__(self, session):
        self.session = session
        self.memory = None
        self.command = tuple(session.command)
        self._owned()
        executable = Path(self.command[0]).resolve()
        path = executable.parents[2] / 'citadel/bin/win64/client.dll'
        try:
            data, observed = game_file(path)
        except PreloadError as exc:
            raise PreloadError('Replay camera verification requires the installed client.') from exc
        from . import definitions as _defs
        remote = _defs.runtime_profile_for(observed) if observed != CLIENT_SHA256 else None
        rc = remote.replay_camera if remote and remote.replay_camera else None
        if rc is not None:
            self._client_sha256 = observed
            self._manager = rc['manager']
            self._manager_vtable = rc['manager_vtable']
            self._gameplay_camera_vtable = rc['gameplay_camera_vtable']
            self._rules_global = rc['rules_global']
            self._rules_vtable = rc['rules_vtable']
            self._hud_root = rc['hud_root']
            self._hud_root_vtable = rc['hud_root_vtable']
            spans = rc.get('code_spans') or ()
        elif observed == CLIENT_SHA256:
            self._client_sha256 = CLIENT_SHA256
            self._manager = MANAGER
            self._manager_vtable = MANAGER_VTABLE
            self._gameplay_camera_vtable = GAMEPLAY_CAMERA_VTABLE
            self._rules_global = RULES_GLOBAL
            self._rules_vtable = RULES_VTABLE
            self._hud_root = _profile.HUD_ROOT
            self._hud_root_vtable = _profile.HUD_ROOT_VTABLE
            spans = CODE_SPANS
        else:
            raise PreloadError('Automatic replay camera handoff is unsupported for this game build. '
                               'Use manual startup or update Dolly.')
        try:
            self.memory = _Memory(session, executable)
            module = self.memory.modules.get('client.dll')
            if not module or module[1] != path.resolve():
                raise PreloadError('Replay camera module differs from the reviewed installation.')
            self.base = module[0]
            for rva, size in spans:
                if self.memory.read(self.base+rva, size) != _image_bytes(data, rva, size):
                    raise PreloadError('Replay camera code differs from the reviewed game build.')
            self.identity = {'client_sha256': self._client_sha256, 'pid': session.pid,
                             'method': 'reviewed_stock_camera_handoff'}
        except BaseException:
            self.close()
            raise

    def _owned(self):
        if (not self.session.running or not self.command
                or '-dev' not in self.command or '-insecure' not in self.command
                or tuple(self.session.command) != self.command
                or tuple(self.session.process.args) != self.command
                or not self.session.owns_console_port()):
            raise PreloadError('Replay camera verification requires the owned development session.')

    def sample(self):
        self._owned()
        if self.memory is None:
            raise PreloadError('Replay camera monitor is closed.')
        m = self.memory
        rules_global = getattr(self, '_rules_global', RULES_GLOBAL)
        rules_vtable = getattr(self, '_rules_vtable', RULES_VTABLE)
        manager = getattr(self, '_manager', MANAGER)
        manager_vtable = getattr(self, '_manager_vtable', MANAGER_VTABLE)
        gameplay_camera_vtable = getattr(self, '_gameplay_camera_vtable', GAMEPLAY_CAMERA_VTABLE)
        unavailable = {'coherent': False, 'ready': False}
        try:
            rules = m.pointer(self.base+rules_global)
            if not rules:
                return unavailable
            rules_type = m.pointer(rules)
            raw_state = m.read(rules+_profile.RULES_STATE, 4)
            before = m.read(self.base+manager, _profile.MANAGER_SIZE)
            current, previous = struct.unpack_from('<QQ', before, _profile.CURRENT_CAMERA)
            if not current:
                return unavailable
            current_type = m.pointer(current)
            previous_type = m.pointer(previous) if previous else None
            if (raw_state != m.read(rules+_profile.RULES_STATE, 4)
                    or m.pointer(self.base+rules_global) != rules
                    or m.pointer(rules) != rules_type
                    or m.read(self.base+manager, _profile.MANAGER_SIZE) != before
                    or m.pointer(current) != current_type
                    or (previous and m.pointer(previous) != previous_type)):
                return unavailable
        except PreloadError:
            return unavailable
        if (rules_type != self.base+rules_vtable
                or struct.unpack_from('<Q', before)[0] != self.base+manager_vtable):
            raise PreloadError('Replay camera object type differs from the reviewed build.')
        state = struct.unpack('<i', raw_state)[0]
        blend = before[_profile.BLENDING]
        weight = struct.unpack_from('<f', before, _profile.BLEND_WEIGHT)[0]
        if (not 0 <= state <= 11 or blend not in (0, 1)
                or not math.isfinite(weight) or not 0 <= weight <= 1
                or (blend and not previous)):
            raise PreloadError('Replay camera state differs from the reviewed build.')
        return {'coherent': True, 'game_state': state, 'blending': bool(blend),
                'camera_vtable_rva': hex(current_type-self.base),
                'ready': state == 7 and not blend and current_type == self.base+gameplay_camera_vtable}

    def sample_startup(self):
        camera = self.sample()
        result = dict(camera, camera_ready=bool(camera.get('ready')),
                      hud_takeover_count=None, ready=False)
        if not camera.get('coherent') or not camera.get('ready'):
            return result
        m = self.memory
        hud_root_rva = getattr(self, '_hud_root', _profile.HUD_ROOT)
        hud_root_vtable = getattr(self, '_hud_root_vtable', _profile.HUD_ROOT_VTABLE)
        try:
            root = m.pointer(self.base+hud_root_rva)
            if not root:
                return result
            root_type = m.pointer(root)
            count_bytes = m.read(root+_profile.HUD_TAKEOVER_COUNT, 4)
            if (m.pointer(self.base+hud_root_rva) != root
                    or m.pointer(root) != root_type
                    or m.read(root+_profile.HUD_TAKEOVER_COUNT, 4) != count_bytes):
                return dict(result, coherent=False)
        except PreloadError:
            return dict(result, coherent=False)
        if root_type != self.base+hud_root_vtable:
            raise PreloadError('Replay HUD object type differs from the reviewed build.')
        count = struct.unpack('<i', count_bytes)[0]
        if not 0 <= count <= 16:
            raise PreloadError('Replay HUD takeover count differs from the reviewed range.')
        if self.sample() != camera:
            return dict(result, coherent=False)
        self._owned()
        return dict(result, hud_takeover_count=count, ready=count == 0)

    def close(self):
        if self.memory is not None:
            self.memory.close()
            self.memory = None
