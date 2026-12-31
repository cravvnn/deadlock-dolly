"""Read-only verification of the stock spectator's exact player target."""
import struct

from .follow_capabilities import FollowCapabilityMonitor
from .preload import PreloadError
from .preload import _image_bytes, game_file
from .replay_camera import ReplayCameraMonitor

from ._runtime_generated import FollowTarget as _profile

# Keep this pin independent of the shared replay-camera identity. A camera-only
# review must not enable stale player-target data. The FollowTarget group and
# observer schema, typed objects and target/health HUD consumers were reviewed
# together for build 6812; the 6813/6814 relocations, the 6817 span moves and
# the subsequent reviewed updates through build 6965 carry that review forward.
# Update only with an independent target review.
REVIEWED_CLIENT_SHA256 = 'e1afea21fd2ad66380e0eef49b1e83e2539b3f2c4776e8f39e11f5b2db089f14'

TARGET_SPANS = _profile.TARGET_SPANS
HEALTH_CONTEXT_SPANS = _profile.HEALTH_CONTEXT_SPANS
CONTROLLER_VTABLE = _profile.CONTROLLER_VTABLE
OBSERVER_PAWN_VTABLE = _profile.OBSERVER_PAWN_VTABLE
PLAYER_PAWN_VTABLE = _profile.PLAYER_PAWN_VTABLE
FAMILIAR_CLONE_PAWN_VTABLE = _profile.FAMILIAR_CLONE_PAWN_VTABLE
SERVICES_VTABLES = _profile.SERVICES_VTABLES
CONTROLLER_FINAL_VTABLE = _profile.CONTROLLER_FINAL_VTABLE
# Build 6745: C_BasePlayerPawn::m_pObserverServices schema field and both
# stock pawn getters (0x815ee0/0x815f00) agree on +0xe98. The old +0xe40
# field no longer holds observer services. Audit those getters for Follow too.
OBSERVER_SERVICES_OFFSET = _profile.OBSERVER_SERVICES_OFFSET


def valid_pawn_identity(handle, index):
    return (type(handle) is int and type(index) is int
            and handle not in (0xffffffff, 0xfffffffe) and 0 < index < 0x7fff
            and handle & 0x7fff == index)


class FollowTargetMonitor(FollowCapabilityMonitor):

    def __init__(self, session):
        from pathlib import Path
        from .preload import _image_bytes
        super().__init__(session)
        try:
            path = Path(self.command[0]).resolve().parents[2] / 'citadel/bin/win64/client.dll'
            data, digest = game_file(path)
            from . import definitions as _defs
            remote = _defs.runtime_profile_for(digest) if digest != REVIEWED_CLIENT_SHA256 else None
            ft = remote.follow_target if remote and remote.follow_target else None
            if ft is not None:
                self._ft_entity_list = ft['entity_list']
                self._ft_controller = ft['controller']
                self._ft_controller_vtable = ft['controller_vtable']
                self._ft_observer_pawn_vtable = ft['observer_pawn_vtable']
                self._ft_player_pawn_vtable = ft['player_pawn_vtable']
                self._ft_familiar_clone_vtable = ft['familiar_clone_pawn_vtable']
                self._ft_services_vtables = ft['services_vtables']
                self._ft_controller_final_vtable = ft['controller_final_vtable']
                self._ft_observer_services_offset = ft['observer_services_offset']
                self._ft_observer_predicate = ft.get('observer_predicate') or _profile.OBSERVER_PREDICATE
                self._ft_get_observer_mode = ft.get('get_observer_mode') or _profile.GET_OBSERVER_MODE
                self._ft_get_observer_target = ft.get('get_observer_target') or _profile.GET_OBSERVER_TARGET
                self._ft_player_predicate = ft.get('player_predicate') or _profile.PLAYER_PREDICATE
                self._ft_player_data_predicate = ft.get('player_data_predicate') or _profile.PLAYER_DATA_PREDICATE
                self._ft_controller_predicate = ft.get('controller_predicate') or _profile.CONTROLLER_PREDICATE
                target_spans = ft.get('target_spans') or ()
                self._ft_health_context_spans = ft.get('health_context_spans') or ()
            elif digest == REVIEWED_CLIENT_SHA256:
                self._ft_entity_list = _profile.ENTITY_LIST
                self._ft_controller = _profile.CONTROLLER
                self._ft_controller_vtable = CONTROLLER_VTABLE
                self._ft_observer_pawn_vtable = OBSERVER_PAWN_VTABLE
                self._ft_player_pawn_vtable = PLAYER_PAWN_VTABLE
                self._ft_familiar_clone_vtable = FAMILIAR_CLONE_PAWN_VTABLE
                self._ft_services_vtables = SERVICES_VTABLES
                self._ft_controller_final_vtable = CONTROLLER_FINAL_VTABLE
                self._ft_observer_services_offset = OBSERVER_SERVICES_OFFSET
                self._ft_observer_predicate = _profile.OBSERVER_PREDICATE
                self._ft_get_observer_mode = _profile.GET_OBSERVER_MODE
                self._ft_get_observer_target = _profile.GET_OBSERVER_TARGET
                self._ft_player_predicate = _profile.PLAYER_PREDICATE
                self._ft_player_data_predicate = _profile.PLAYER_DATA_PREDICATE
                self._ft_controller_predicate = _profile.CONTROLLER_PREDICATE
                target_spans = TARGET_SPANS
                self._ft_health_context_spans = HEALTH_CONTEXT_SPANS
            else:
                raise PreloadError('Game Follow is not reviewed for this game update. '
                                   'Its camera profile still belongs to the previous review.')
            for rva, size in target_spans:
                if self.memory.read(self.base + rva, size) != _image_bytes(data, rva, size):
                    raise PreloadError('Game Follow observer code differs from the reviewed build.')
        except BaseException:
            self.close()
            raise

    def sample_health_hud_context(self):
        self._owned()
        if self.memory is None:
            raise PreloadError('Game Follow target monitor is closed.')
        for rva, size in getattr(self, '_ft_health_context_spans', HEALTH_CONTEXT_SPANS):
            if self.memory.read(self.base + rva, size) != _image_bytes(self._client_data, rva, size):
                raise PreloadError('Health HUD player getter code differs from the reviewed build.')
        before = ReplayCameraMonitor.sample(self)
        if not before.get('coherent') or not before.get('ready'):
            raise PreloadError('Health HUD requires a settled stock gameplay camera.')
        result = self.sample_target(require_chase=False, _require_health_context=True)
        after = ReplayCameraMonitor.sample(self)
        if not after.get('coherent') or not after.get('ready') or after != before:
            raise PreloadError('Health HUD stock camera changed during verification.')
        return result

    def sample_selection_context(self):
        return self.sample_target(require_chase=False, _selection_only=True)

    def sample_target(self, *, require_chase=True, _require_health_context=False, _selection_only=False):
        self._owned()
        if self.memory is None:
            raise PreloadError('Game Follow target monitor is closed.')
        reads = []

        def read(address, size):
            value = self.memory.read(address, size)
            reads.append((address, value))
            return value

        def pointer(address):
            return struct.unpack('<Q', read(address, 8))[0]

        def uint(address):
            return struct.unpack('<I', read(address, 4))[0]

        def require_type(address, rvas, label):
            observed = pointer(address) if address else 0
            if not address or observed not in tuple(self.base + rva for rva in rvas):
                got = hex(observed - self.base) if observed else 'null'
                raise PreloadError(
                    f'Game Follow {label} object type differs from the reviewed build (got {got}).')

        entity_system = pointer(self.base + getattr(self, '_ft_entity_list', _profile.ENTITY_LIST))
        if not entity_system:
            raise PreloadError('Game Follow entity system is unavailable.')

        def resolve(handle):
            index = handle & 0x7fff
            if handle in (0xffffffff, 0xfffffffe) or index >= 0x7fff:
                raise PreloadError('Game Follow observer handle is unavailable.')
            chunk = pointer(entity_system + 8 * (index >> 9))
            if not chunk:
                raise PreloadError('Game Follow observer identity chunk is unavailable.')
            identity = chunk + _profile.IDENTITY_STRIDE * (index & 0x1ff)
            if uint(identity + _profile.IDENTITY_HANDLE) != handle:
                raise PreloadError('Game Follow observer handle serial differs.')
            instance = pointer(identity)
            if not instance or pointer(instance + _profile.ENTITY_IDENTITY) != identity:
                raise PreloadError('Game Follow observer identity backpointer differs.')
            return instance

        ctrl_vt = getattr(self, '_ft_controller_vtable', CONTROLLER_VTABLE)
        obs_pawn_vt = getattr(self, '_ft_observer_pawn_vtable', OBSERVER_PAWN_VTABLE)
        ply_pawn_vt = getattr(self, '_ft_player_pawn_vtable', PLAYER_PAWN_VTABLE)
        clone_vt = getattr(self, '_ft_familiar_clone_vtable', FAMILIAR_CLONE_PAWN_VTABLE)
        svc_vts = getattr(self, '_ft_services_vtables', SERVICES_VTABLES)
        ctrl_final_vt = getattr(self, '_ft_controller_final_vtable', CONTROLLER_FINAL_VTABLE)
        obs_svc_off = getattr(self, '_ft_observer_services_offset', OBSERVER_SERVICES_OFFSET)
        obs_pred = getattr(self, '_ft_observer_predicate', _profile.OBSERVER_PREDICATE)
        get_obs_mode = getattr(self, '_ft_get_observer_mode', _profile.GET_OBSERVER_MODE)
        get_obs_tgt = getattr(self, '_ft_get_observer_target', _profile.GET_OBSERVER_TARGET)
        ply_pred = getattr(self, '_ft_player_predicate', _profile.PLAYER_PREDICATE)
        ply_data_pred = getattr(self, '_ft_player_data_predicate', _profile.PLAYER_DATA_PREDICATE)
        ctrl_pred = getattr(self, '_ft_controller_predicate', _profile.CONTROLLER_PREDICATE)

        controller = pointer(self.base + getattr(self, '_ft_controller', _profile.CONTROLLER))
        require_type(controller, (ctrl_vt,), 'observer controller')
        pawn = resolve(uint(controller + _profile.CONTROLLER_PAWN))
        require_type(pawn, (obs_pawn_vt, ply_pawn_vt), 'observer pawn')
        observer_pawn = pointer(pawn) == self.base + obs_pawn_vt
        if _require_health_context and not observer_pawn:
            raise PreloadError(
                'Health HUD requires the reviewed spectator pawn; reveal deferred.')
        if _require_health_context:
            if (read(controller + _profile.NETWORK_STATE, 1)[0] in (2, 3)
                    or read(pawn + _profile.NETWORK_STATE, 1)[0] in (2, 3)
                    or pointer(self.base + obs_pawn_vt + _profile.OBSERVER_PREDICATE_SLOT) != self.base + obs_pred):
                raise PreloadError('Health HUD requires the reviewed spectator player branch.')
        services = pointer(pawn + obs_svc_off)
        require_type(services, svc_vts, 'observer services')
        vtable = pointer(services)
        if (pointer(vtable + _profile.OBSERVER_MODE_SLOT) != self.base + get_obs_mode
                or pointer(vtable + _profile.OBSERVER_TARGET_SLOT) != self.base + get_obs_tgt):
            raise PreloadError('Game Follow observer getters differ from the reviewed build.')
        mode = read(services + _profile.OBSERVER_MODE, 1)[0]
        if not _selection_only and (mode not in (0, 1, 2, 3) or (require_chase and mode not in (2, 3))):
            error = PreloadError(f'Game Follow requires a selected player chase view (observer mode {mode}).')
            error.observer_mode = mode
            raise error
        handle = uint(services + _profile.OBSERVER_TARGET)
        if _selection_only:
            pass
        elif handle not in (0xffffffff, 0xfffffffe):
            target = resolve(handle)
            require_type(target, (ply_pawn_vt, clone_vt),
                         'selected player')
            player_pawn = pointer(target) == self.base + ply_pawn_vt
            if _require_health_context and not player_pawn:
                raise PreloadError(
                    'Health HUD requires the reviewed player pawn; reveal deferred.')
            if _require_health_context:
                if (pointer(self.base + ply_pawn_vt + _profile.PLAYER_PREDICATE_SLOT) != self.base + ply_pred
                        or pointer(self.base + ply_pawn_vt + _profile.PLAYER_DATA_PREDICATE_SLOT) != self.base + ply_data_pred):
                    raise PreloadError('Health HUD player predicates differ from the reviewed build.')
                target_controller = resolve(uint(target + _profile.PAWN_CONTROLLER))
                require_type(target_controller, (ctrl_vt,), 'selected player controller')
                if (pointer(self.base + ctrl_vt + _profile.CONTROLLER_PREDICATE_SLOT) != self.base + ctrl_pred
                        # Final network-bound type, not the temporary base
                        # vtable installed earlier inside the constructor.
                        or pointer(target_controller + _profile.CONTROLLER_FINAL_DATA) != self.base + ctrl_final_vt):
                    raise PreloadError('Health HUD player data receiver differs from the reviewed build.')
        elif require_chase or _require_health_context:
            raise PreloadError('Game Follow observer target is unavailable.')
        if any(self.memory.read(address, len(value)) != value for address, value in reads):
            raise PreloadError('Game Follow observer target changed during verification.')
        self._owned()
        if _selection_only:
            return {'observer_mode': mode, 'previous_target_handle': handle}
        return {'handle': handle, 'entity_index': handle & 0x7fff, 'mode': mode}
