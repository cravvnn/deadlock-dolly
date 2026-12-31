"""Exact-build, read-only type/flag checks for the stock follow-camera rig."""
from pathlib import Path
import struct

from .follow_camera import ENABLED, FOLLOW_AIM, PREFIX, validate_value
from .preload import PreloadError, _image_bytes, game_file
from .replay_camera import CLIENT_SHA256, ReplayCameraMonitor

from ._runtime_generated import FollowCapabilities as _profile

TIER0_SHA256 = _profile.TIER0_SHA256
CLIENT_SPANS = _profile.CLIENT_SPANS
TIER0_SPANS = _profile.TIER0_SPANS
REFS = _profile.REFS
BLOCKED_FLAGS = sum(1 << bit for bit in (2, 9, 10, 13, 15, 18, 22))
OWN_HEALTH_HUD = 'citadel_hud_hide_own_health'
OWN_HEALTH_SPANS = _profile.OWN_HEALTH_SPANS
OWN_HEALTH_ALLOWED_FLAGS = 0x40080088


class FollowCapabilityMonitor(ReplayCameraMonitor):
    def __init__(self, session):
        super().__init__(session)
        try:
            executable = Path(self.command[0]).resolve()
            client_path = executable.parents[2] / 'citadel/bin/win64/client.dll'
            tier0_path = executable.parent / 'tier0.dll'
            client_data, client_digest = game_file(client_path)
            tier0_data, tier0_digest = game_file(tier0_path)
            from . import definitions as _defs
            remote = _defs.runtime_profile_for(client_digest) if client_digest != CLIENT_SHA256 else None
            fc = remote.follow_capabilities if remote and remote.follow_capabilities else None
            if fc is not None:
                exp_client = client_digest
                exp_tier0 = fc['tier0_sha256']
                client_image_size = remote.client_image_size
                tier0_image_size = fc['tier0_image_size']
                client_spans = fc.get('client_spans') or ()
                tier0_spans = fc.get('tier0_spans') or ()
                self._refs = fc['refs']
                self._enabled_ref = fc['enabled_ref']
                self._follow_aim_ref = fc['follow_aim_ref']
                self._own_health_ref = fc['own_health_ref']
                self._own_health_spans = fc.get('own_health_spans') or ()
            else:
                exp_client = CLIENT_SHA256
                exp_tier0 = TIER0_SHA256
                client_image_size = _profile.CLIENT_IMAGE_SIZE
                tier0_image_size = _profile.TIER0_IMAGE_SIZE
                client_spans = CLIENT_SPANS
                tier0_spans = TIER0_SPANS
                self._refs = REFS
                self._enabled_ref = _profile.ENABLED_REF
                self._follow_aim_ref = _profile.FOLLOW_AIM_REF
                self._own_health_ref = _profile.OWN_HEALTH_REF
                self._own_health_spans = OWN_HEALTH_SPANS
            if client_digest != exp_client:
                raise PreloadError('Game Follow client build is unsupported.')
            if tier0_digest != exp_tier0:
                raise PreloadError('Game Follow tier0 build is unsupported.')
            module = self.memory.modules.get('tier0.dll')
            if not module or module[1] != tier0_path.resolve():
                raise PreloadError('Game Follow tier0 module path differs from the reviewed installation.')
            for base, data, spans, image_size in (
                    (self.base, client_data, client_spans, client_image_size),
                    (module[0], tier0_data, tier0_spans, tier0_image_size)):
                pe_offset = struct.unpack_from('<I', data, 0x3c)[0]
                size_address = pe_offset + 24 + 56
                if (struct.unpack_from('<I', data, size_address)[0] != image_size
                        or self.memory.read(base + size_address, 4) != struct.pack('<I', image_size)):
                    raise PreloadError('Game Follow module image size differs from the reviewed build.')
                for rva, size in spans:
                    if self.memory.read(base + rva, size) != _image_bytes(data, rva, size):
                        raise PreloadError('Game Follow code differs from the reviewed build.')
            self.identity.update(tier0_sha256=exp_tier0,
                                 method='reviewed_stock_follow_cvar_refs')
            self._client_data = client_data
        except BaseException:
            self.close()
            raise

    def sample(self):
        self._owned()
        if self.memory is None:
            raise PreloadError('Game Follow capability monitor is closed.')
        active_refs = getattr(self, '_refs', REFS)
        refs = {PREFIX + suffix: (rva, _profile.FLOAT_TYPE) for suffix, rva in active_refs.items()}
        refs.update({
            ENABLED: (getattr(self, '_enabled_ref', _profile.ENABLED_REF), 0),
            FOLLOW_AIM: (getattr(self, '_follow_aim_ref', _profile.FOLLOW_AIM_REF), 0),
        })
        result = {}
        for name, (rva, expected_type) in refs.items():
            result[name] = self._sample_ref(name, rva, expected_type, 0x80080,
                                           lambda value: validate_value(name, value))
        self._owned()
        return result

    def sample_own_health(self):
        self._owned()
        if self.memory is None:
            raise PreloadError('Game Follow capability monitor is closed.')
        for rva, size in getattr(self, '_own_health_spans', OWN_HEALTH_SPANS):
            if self.memory.read(self.base + rva, size) != _image_bytes(self._client_data, rva, size):
                raise PreloadError('Health HUD panel code differs from the reviewed build.')
        def boolean(value):
            if value not in (0, 1):
                raise ValueError('Health HUD panel setting must be boolean.')
            return float(value)
        result = self._sample_ref(
            OWN_HEALTH_HUD, getattr(self, '_own_health_ref', _profile.OWN_HEALTH_REF),
            0, 0x80000, boolean, allowed_flags=OWN_HEALTH_ALLOWED_FLAGS)
        self._owned()
        return result

    def _sample_ref(self, name, rva, expected_type, required_flags, validator,
                    allowed_flags=None):
        ref = self.memory.read(self.base + rva, 16)
        identifier, data = struct.unpack('<QQ', ref)
        if not data or identifier & 0xffff == 0xffff:
            raise PreloadError('Game Follow setting is not registered: ' + name)
        header = self.memory.read(data, _profile.CVAR_DATA_SIZE)
        name_pointer = struct.unpack_from('<Q', header)[0]
        expected_name = name.encode('ascii') + b'\0'
        actual_name = self.memory.read(name_pointer, len(expected_name))
        if (self.memory.read(self.base + rva, 16) != ref
                or self.memory.read(data, _profile.CVAR_DATA_SIZE) != header
                or self.memory.read(name_pointer, len(expected_name)) != actual_name):
            raise PreloadError('Game Follow setting changed during verification: ' + name)
        value_type = struct.unpack_from('<H', header, _profile.CVAR_TYPE)[0]
        flags = struct.unpack_from('<Q', header, _profile.CVAR_FLAGS)[0]
        if actual_name != expected_name or value_type != expected_type:
            raise PreloadError('Game Follow setting identity/type differs: ' + name)
        value = header[_profile.CVAR_VALUE] if value_type == 0 else struct.unpack_from('<f', header, _profile.CVAR_VALUE)[0]
        try:
            value = validator(value)
        except ValueError as exc:
            raise PreloadError('Game Follow setting value is invalid: ' + name) from exc
        capability = {'value': value, 'type': value_type, 'flags': flags, 'ref_rva': hex(rva)}
        if (flags & BLOCKED_FLAGS or flags & required_flags != required_flags
                or (allowed_flags is not None and flags & ~allowed_flags)):
            error = PreloadError('Game Follow setting has unsupported runtime flags: ' + name + f' ({flags:#x})')
            error.capability = capability
            raise error
        return capability
