"""Bounded Windows shared-memory transport for the native render camera.

Only the editor writes control bytes; only its launched game writes status.
Sequence counters publish coherent snapshots. The heartbeat is independent of
command snapshots, so a long wait cannot look like an abandoned editor.
"""
from __future__ import annotations

import ctypes
from collections import deque
from copy import deepcopy
import hashlib
import json
import math
import mmap
import os
import re
import struct
import threading
import time
import uuid

from .native_effects import compile_shot, EFFECTS
from .native_errors import NativeBridgeError
from .path import (CONFETTI_SPAWN_HEIGHT_DEFAULT, CONFETTI_SPAWN_HEIGHT_MAX,
                   CONFETTI_SPAWN_HEIGHT_MIN)
from .particles import (PARTICLE_DEFAULT, PARTICLE_IDS, PARTICLE_INTENSITY_DEFAULT,
                        PARTICLE_INTENSITY_MAX, PARTICLE_INTENSITY_MIN)
from .runtime import resource_root
from . import skybox
from .weather import (ATMO_EXT_WIRE_OFFSET, ATMO_WIRE_OFFSET, LENS_WIRE_OFFSET,
                      TRAILS_WIRE_OFFSET, WEATHER_OFF,
                      WIRE_OFFSET as WEATHER_OFFSET, WeatherSettings, pack_trails_wire)
from .media_transport import MediaTransport

ABI = 5
CONFETTI_FLAG = 8
CONFETTI_DESPAWN_FLAG = 32
CONFETTI_HEIGHT_SHIFT = 16
PARTICLE_PRESET_SHIFT = 6
PARTICLE_PRESET_MASK = 0xF
PARTICLE_INTENSITY_SHIFT = 10
PARTICLE_INTENSITY_MASK = 0x3F
PARTICLE_INTENSITY_SCALE = 20


def _intensity_bits(value: float) -> int:
    raw = int(round(float(value) * PARTICLE_INTENSITY_SCALE))
    return max(2, min(PARTICLE_INTENSITY_MASK, raw))
CONTROL_BYTES = 2 * 1024 * 1024
# The legacy tail is 24576 bytes (camera list + framing grid). The Object Picker
# block lives in one appended 4 KiB page after it; keep this in step with
# dolly_protocol.hpp kMappingBytes. Replay events append a separate 32 KiB block
# after dolly/object_wire.OBJECT_MAPPING_BYTES, the Scene sandbox appends its
# own 32 KiB page after that, the character poses (DLYRIG01) a 12 KiB rig
# page after the sandbox, the animation timeline (DLYANM01) a 64 KiB Anim
# page after the rig page, the high-res waveform (DLYWAV01) an 8 KiB page
# after that, Stage Collab presence (DLYPER01) a 4 KiB page, the live FX
# filter (DLYFXF01) a 16 KiB page (whose unused tail holds DLYDWS01), the
# Stage FX multi-CP animation page (DLYFX002) a 16 KiB page, and the Stage
# Constraints page (DLYCON01) a 16 KiB page last; no existing offsets move.
MAPPING_BYTES = CONTROL_BYTES + 24576 + 4096 + 32768 + 32768 + 12288 + 65536 + 8192 + 4096 + 16384 + 16384 + 16384 + 8192 + 4096 + 32768 + 8192 + 16384 + 131072
assert MAPPING_BYTES == 2531328
PAYLOAD_OFFSET = 1024
MAX_PAYLOAD_BYTES = CONTROL_BYTES - PAYLOAD_OFFSET
CONTROL = struct.Struct("<8s6IQ2I2d512s")
STATUS = struct.Struct("<8s6IQ3diI14d2dQ256s512s2d2IQd")
_ZERO_STATUS = b"\0" * STATUS.size
CONTROL_MAGIC = b"DLYCAM01"
STATUS_MAGIC = b"DLYSTAT1"
STATES = ("starting", "probe", "armed", "playing", "completed", "stopped", "fault", "unsupported")
CONFETTI_DIAGNOSTICS_OFFSET = CONTROL_BYTES + 22440
CONFETTI_DIAGNOSTICS = struct.Struct("<8s2I15Id")
CONFETTI_DIAGNOSTICS_MAGIC = b"DLYCFT01"
CONFETTI_DIAGNOSTICS_ABI = 1
FOLLOW_ANCHOR_DIAGNOSTICS_OFFSET = CONTROL_BYTES + 23088
FOLLOW_ANCHOR_DIAGNOSTICS = struct.Struct("<8s4I4Q")
LOCAL_PAWN_POSE_OFFSET = CONTROL_BYTES + 23168
LOCAL_PAWN_POSE = struct.Struct("<8s4I3d4f")
LOCAL_PAWN_POSE_MAGIC = b"DLYPAWN1"
LOCAL_PAWN_POSE_ABI = 1
LOCAL_PAWN_FLAG_VALID = 1
LOCAL_PAWN_FLAG_EYE_Z = 2
LOCAL_PAWN_FLAG_ANGLES = 4
CVAR_UNHIDE_REQUEST_OFFSET = 2328832
CVAR_UNHIDE_REQUEST = struct.Struct("<8s2I")
CVAR_UNHIDE_REQUEST_MAGIC = b"DLYUNHR1"
CVAR_UNHIDE_STATUS_OFFSET = 2328896
CVAR_UNHIDE_STATUS = struct.Struct("<8s10I")
CVAR_UNHIDE_STATUS_MAGIC = b"DLYUNHD1"
CVAR_UNHIDE_STATUS_ABI = 1
CVAR_UNHIDE_FLAG_READY = 1
CVAR_UNHIDE_FLAG_DIRECT_SERVER = 2
CVAR_UNHIDE_FLAG_LEGACY_UNLOCKER = 4
CONFETTI_STATES = ("unavailable", "ready", "configured", "running", "waiting", "seeking",
                   "manager_unavailable", "create_failed")
CONFETTI_DIAGNOSTIC_FIELDS = ("state", "handles", "starts", "start_failures", "frames",
                              "running_frames", "resets", "stop_disabled", "stop_reconfigured",
                              "stop_seek", "stop_backward", "stop_invalid", "stop_shutdown",
                              "stop_create_failed", "state_changes", "max_backward_delta")


class NativeStatusBusy(NativeBridgeError):
    """Every bounded status reread saw an odd or torn sequence; poll again."""


class NativeEditorStatusBusy(NativeStatusBusy):
    """The editor status block was mid-publication on every reread."""


def _next_even_sequence(current):
    sequence = current + 2
    return 2 if sequence > 0xFFFFFFFE else sequence


def _winerror_from(exc):
    seen = set()
    while exc is not None and id(exc) not in seen:
        seen.add(id(exc))
        code = getattr(exc, "winerror", None)
        if isinstance(code, int):
            return code
        exc = exc.__cause__ or exc.__context__
    return None


def _load_atomic_library():
    native = resource_root() / "native"
    dll = native / "bin" / "win64" / "DollyNative.dll"
    try:
        metadata = json.loads((native / "build_info.json").read_text(encoding="utf-8"))
        data = dll.read_bytes()
    except (OSError, ValueError) as exc:
        raise NativeBridgeError(
            f"The native camera helper is missing or invalid at {dll}: {exc}. "
            "Extract the complete Dolly package or rebuild it.") from exc
    if (not isinstance(metadata, dict) or type(metadata.get("abi")) is not int
            or metadata["abi"] != ABI
            or metadata.get("sha256") != hashlib.sha256(data).hexdigest()):
        raise NativeBridgeError("The native camera helper failed its ABI or SHA-256 check. Extract the complete matching Dolly package.")
    offset = struct.unpack_from("<I", data, 60)[0] if len(data) >= 64 else len(data)
    if (data[:2] != b"MZ" or offset < 64 or offset + 26 > len(data)
            or data[offset:offset + 4] != b"PE\0\0"
            or struct.unpack_from("<H", data, offset + 4)[0] != 0x8664
            or not struct.unpack_from("<H", data, offset + 22)[0] & 0x2000
            or struct.unpack_from("<H", data, offset + 24)[0] != 0x20B):
        raise NativeBridgeError("The native camera helper must be a Windows x64 DLL.")
    try:
        library = ctypes.WinDLL(str(dll.resolve()), use_last_error=True, winmode=0x1100)
        protocol = library.DollyNativeProtocolVersion
        protocol.argtypes = []
        protocol.restype = ctypes.c_uint32
        if protocol() != ABI:
            raise NativeBridgeError("The loaded native camera helper has a different protocol. Restart Dolly with the complete updated package.")
        return library
    except (OSError, AttributeError, ImportError) as exc:
        code = _winerror_from(exc)
        if code == 4551:
            raise NativeBridgeError(
                "Windows Application Control blocked DollyNative.dll (WinError 4551). "
                "Right-click the Dolly ZIP, choose Properties > Unblock before extracting, "
                "and extract the complete package again. If it persists, allow Dolly in "
                "Windows Security or Smart App Control, or use a machine where Application "
                "Control is not enforced. This is a Windows policy, not a missing Dolly file.") from exc
        if code == 126:
            raise NativeBridgeError(
                f"The native camera helper or one of its dependencies is missing from {dll} "
                "(WinError 126). Extract the complete Dolly package.") from exc
        if code == 193:
            raise NativeBridgeError(
                f"The native camera helper at {dll} is not a valid Windows x64 DLL "
                "(WinError 193). Extract the complete package.") from exc
        raise NativeBridgeError(
            f"The native camera helper could not load from {dll}: {exc}. "
            "Rebuild Dolly or extract the complete updated package.") from exc


def _check_stage_name(name):
    """A ``stage:`` identity must be the strict sentinel the native side admits."""
    from .stage_mode import STAGE_PREFIX, is_stage_session_name
    if name.startswith(STAGE_PREFIX) and not is_stage_session_name(name):
        raise ValueError("Stage session names must be stage:<map> with a lowercase map name")


def _number(value, label, *, positive=False):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{label} must be a finite number")
    result = float(value)
    if not math.isfinite(result) or result < 0 or (positive and result == 0):
        raise ValueError(f"{label} must be {'positive' if positive else 'nonnegative'} and finite")
    return result


def _pid(value):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 < value <= 0xFFFFFFFF:
        raise ValueError("Native camera requires a valid process ID")
    return value


class NativeBridge(MediaTransport):
    _supports_partial_sandbox_publish = True

    @classmethod
    def create(cls, *, mapping_factory=None, clock=time.monotonic,
               sleep=time.sleep, start_heartbeat=True, editor_pid=None, token=None):
        editor_pid = _pid(os.getpid() if editor_pid is None else editor_pid)
        token = uuid.uuid4().hex if token is None else token
        if not isinstance(token, str) or re.fullmatch(r"[a-f0-9]{32}", token) is None:
            raise ValueError("Native camera session token must be 32 lowercase hex digits")
        name = "Local\\DeadlockDollyNative_" + token
        if mapping_factory is None:
            if os.name != "nt":
                raise NativeBridgeError("Native camera sessions require 64-bit Windows")
            mapping = mmap.mmap(-1, MAPPING_BYTES, tagname=name, access=mmap.ACCESS_WRITE)
        else:
            mapping = mapping_factory(name, MAPPING_BYTES)
        try:
            return cls(mapping, token, editor_pid, clock, sleep, start_heartbeat,
                       mapping_factory=mapping_factory)
        except Exception:
            close = getattr(mapping, "close", None)
            if close is not None:
                close()
            raise

    def __init__(self, mapping, token, editor_pid, clock, sleep, start_heartbeat,
                 *, mapping_factory=None):
        if len(mapping) != MAPPING_BYTES:
            raise NativeBridgeError("Native camera mapping has an unexpected size")
        self._mapping = mapping
        self._mapping_factory = mapping_factory
        self._init_media()
        self._viewer_mapping = None
        self._viewer_sequence = 0
        self._viewer_enabled = False
        self._viewer_error = ""
        self._viewer_last_packet = None
        self._sandbox_block_cache = {}
        self._last_camera_cuts = None
        self._scene_anim_packed = None
        self._scene_anim_pack_cache = {}
        self._preview_mapping = None
        self._preview_sequence = 0
        self._preview_enabled = False
        self._preview_error = ""
        self.token = token
        self.editor_pid = editor_pid
        self.game_pid = 0
        self._game_exited = None
        self._clock = clock
        self._sleep = sleep
        self._lock = threading.RLock()
        self._operations = threading.RLock()
        self._heartbeat_stop = threading.Event()
        self._heartbeat_lock = threading.Lock()
        self._thread = None
        self._closed = False
        self._last_fault = None
        self._command = 0
        self._unhide_seq = 0
        self._sequence = 0
        self._heartbeat = 0
        self._flags = 0
        self._frozen = False
        self._relief = True
        self._confetti_enabled = False
        self._confetti_spawn_height = round(CONFETTI_SPAWN_HEIGHT_DEFAULT)
        self._confetti_despawn_on_ground = False
        self._particles_preset = PARTICLE_DEFAULT
        self._particles_intensity = PARTICLE_INTENSITY_DEFAULT
        self._weather = WEATHER_OFF
        self._weather_map = ""
        self._weather_start = 0
        self._weather_sequence = 0
        self._lens_sequence = 0
        self._atmosphere_sequence = 0
        self._atmosphere_ext_sequence = 0
        self._trails_sequence = 0
        self._trails = ("", 0.0, 0.0)
        self._start = 0.0
        self._speed = 1.0
        self._demo = b""
        self._prepared = False
        self._manual = False
        self._editor_values = {}
        self._editor_sequence = 0
        self._editor_owner_sequence = 0
        self._editor_ack = 0
        self._editor_dof_sequence = 0
        self._editor_citadel_dof_sequence = 0
        self._editor_follow_sequence = 0
        self._editor_cameras_sequence = 0
        self._lite_replay_sequence = 0
        self._cinematic_sequence = 0
        self._replay_events_sequence = 0
        self._editor_framing_grid_sequence = 0
        self._editor_cinema_sequence = 0
        self._editor_shake_keys_sequence = 0
        self._editor_level_view_sequence = 0
        self._editor_extra_keys_sequence = 0
        self._editor_debug_view_sequence = 0
        self._editor_scene_keys_sequence = 0
        self._editor_object_sequence = 0
        self._editor_scene_sandbox_sequence = 0
        self._editor_scene_rig_sequence = 0
        self._editor_scene_light_ext_sequence = 0
        self._editor_scene_custom_mesh_sequence = 0
        self._editor_scene_anim_sequence = 0
        self._editor_anim_layers_sequence = 0
        self._dense_anim_sequence = 0
        self._dense_anim_mapping = None
        self._dense_anim_key = None
        self._editor_stage_fx_sequence = 0
        self._editor_camera_cuts_sequence = 0
        self._editor_shot_timing_sequence = 0
        self._editor_anim_audio_sequence = 0
        self._editor_anim_wave_sequence = 0
        self._editor_anim_bus_sequence = 0
        self._post_fx_sequence = 0
        self._optical_dof_keys_sequence = 0
        self._fx_filter_sequence = 0
        self._demo_workspace_sequence = 0
        self._phys_shake_sequence = 0
        self._pov_smooth_sequence = 0
        self._proj_follow_v2_sequence = 0
        self._map_edits_sequence = 0
        self._actor_look_sequence = 0
        self._actor_look_cache = None
        self._dxr_sun_sequence = 0
        self._dxr_sun_cache = None
        self._editor_attach_sequence = 0
        self._shader_loading = False
        self._shader_loading_stage = False
        self._pov = False
        self._capabilities_seen = False
        self._graphics_samples = deque(maxlen=120)
        self._graphics_sample_at = -math.inf
        self._graphics_error = ""
        self._input_samples = deque(maxlen=120)
        self._input_sample_at = -math.inf
        self._input_error = ""
        self._view_samples = deque(maxlen=120)
        self._view_sample_at = -math.inf
        self._editor_view_poll_at = -math.inf
        self._mode = 0
        self._atomic32 = self._atomic64 = None
        self._read32 = None
        self._atomic_library = None
        if os.name == "nt" and isinstance(mapping, mmap.mmap):
            self._atomic_library = _load_atomic_library()
            try:
                self._atomic32 = self._atomic_library.DollyAtomicExchange32
                self._atomic64 = self._atomic_library.DollyAtomicExchange64
                self._read32 = self._atomic_library.DollyAtomicCompareExchange32
            except AttributeError as exc:
                raise NativeBridgeError("This native camera helper is from an older build. Rebuild Dolly and replace the complete package, including _internal.") from exc
            self._atomic32.argtypes = [ctypes.POINTER(ctypes.c_int32), ctypes.c_int32]
            self._atomic32.restype = ctypes.c_int32
            self._atomic64.argtypes = [ctypes.POINTER(ctypes.c_int64), ctypes.c_int64]
            self._atomic64.restype = ctypes.c_int64
            self._read32.argtypes = [ctypes.POINTER(ctypes.c_int32), ctypes.c_int32, ctypes.c_int32]
            self._read32.restype = ctypes.c_int32
        mapping[:] = b"\0" * MAPPING_BYTES
        self._publish(0, b"", increment=False)
        self._beat()
        if start_heartbeat:
            self._thread = threading.Thread(target=self._heartbeat_loop,
                                            name="dolly-native-heartbeat", daemon=True)
            self._thread.start()

    def _store(self, offset, value, bits=32):
        atomic = self._atomic32 if bits == 32 else self._atomic64
        if atomic is None:
            struct.pack_into("<I" if bits == 32 else "<Q", self._mapping, offset, value)
        else:
            typ = ctypes.c_int32 if bits == 32 else ctypes.c_int64
            slot = typ.from_buffer(self._mapping, offset)
            atomic(ctypes.byref(slot), typ(value))

    def _publish_block(self, offset, attr, build):
        previous = getattr(self, attr, 0)
        odd, even = (previous + 1) & 0xffffffff, (previous + 2) & 0xffffffff
        data = build(odd)
        mv = memoryview(data)
        self._store(offset + 8, odd)
        self._mapping[offset:offset + 8] = mv[:8]
        self._mapping[offset + 12:offset + len(data)] = mv[12:]
        self._store(offset + 8, even)
        setattr(self, attr, even)
        return even

    def _read_block(self, offset, size, busy_message, busy=NativeBridgeError):
        for _ in range(4):
            first = self._load_sequence(offset + 8)
            if first & 1:
                continue
            data = bytes(self._mapping[offset:offset + size])
            if first == self._load_sequence(offset + 8):
                return data
        raise busy(busy_message)

    def _check_open(self):
        if self._closed:
            raise NativeBridgeError("Native camera session is closed")

    def _load_sequence(self, offset=CONTROL_BYTES + 8):
        if self._read32 is None:
            return struct.unpack_from("<I", self._mapping, offset)[0]
        slot = ctypes.c_int32.from_buffer(self._mapping, offset)
        return self._read32(ctypes.byref(slot), 0, 0) & 0xFFFFFFFF

    def _beat(self):
        # The heartbeat slot is independent of every command snapshot, so it
        # must not queue behind the controller lock: a long lock hold once
        # starved the beat until the native worker ended an active take.
        with self._heartbeat_lock:
            if self._closed or self._heartbeat_stop.is_set():
                return
            self._heartbeat = (self._heartbeat + 1) & 0xFFFFFFFFFFFFFFFF
            self._store(32, self._heartbeat, 64)

    def touch_heartbeat(self):
        """Advance the native bridge heartbeat slot immediately and check liveness."""
        self._check_open()
        self._beat()

    def _heartbeat_loop(self):
        last = time.monotonic()
        while not self._heartbeat_stop.wait(0.1):
            self._beat()
            now = time.monotonic()
            if now - last > 0.5:
                import logging
                logging.getLogger(__name__).warning(
                    "Native heartbeat paused for %.2f s; an active recording kept running.",
                    now - last)
            last = now

    def _publish(self, mode, payload=b"", *, increment=True):
        with self._lock:
            self._check_open()
            if len(payload) > MAX_PAYLOAD_BYTES:
                raise ValueError("Native camera path exceeds the shared-memory capacity")
            if increment and self._command == 0xFFFFFFFF:
                raise NativeBridgeError("Native camera command counter exhausted; relaunch the session")
            command = self._command + int(increment)
            odd = (self._sequence + 1) & 0xFFFFFFFF
            even = (odd + 1) & 0xFFFFFFFF
            header = CONTROL.pack(CONTROL_MAGIC, ABI, odd, command, mode,
                                  self.editor_pid, self.game_pid, 0, self._flags,
                                  len(payload), self._start, self._speed, self._demo)
            self._store(12, odd)
            # Neither the header copy nor the sequence publication touches the
            # aligned heartbeat at 32:40; it belongs to the heartbeat writer.
            self._mapping[:12] = header[:12]
            self._mapping[16:32] = header[16:32]
            self._mapping[40:CONTROL.size] = header[40:]
            if payload:
                self._mapping[PAYLOAD_OFFSET:PAYLOAD_OFFSET + len(payload)] = payload
            self._store(12, even)
            self._sequence = even
            self._command = command
            self._mode = mode
            return command

    def bind_game(self, pid, exited=None):
        pid = _pid(pid)
        with self._operations, self._lock:
            self._check_open()
            if self.game_pid:
                if self.game_pid != pid:
                    raise NativeBridgeError("Native camera cannot attach to another game process")
                return
            self.game_pid = pid
            self._game_exited = exited
            self._last_fault = None
            self._publish(self._mode, increment=False)

    def _check_game(self):
        exited = self._game_exited
        if exited is not None and exited():
            raise NativeBridgeError("Deadlock exited before the native camera answered.")

    def _confetti_diagnostics(self):
        for _ in range(4):
            first = self._load_sequence(CONFETTI_DIAGNOSTICS_OFFSET + 8)
            if first & 1:
                continue
            data = bytes(self._mapping[CONFETTI_DIAGNOSTICS_OFFSET:
                                       CONFETTI_DIAGNOSTICS_OFFSET + CONFETTI_DIAGNOSTICS.size])
            if first != self._load_sequence(CONFETTI_DIAGNOSTICS_OFFSET + 8):
                continue
            if not any(data):
                return None
            values = CONFETTI_DIAGNOSTICS.unpack(data)
            magic, sequence, abi = values[:3]
            if (magic != CONFETTI_DIAGNOSTICS_MAGIC or sequence != first
                    or abi != CONFETTI_DIAGNOSTICS_ABI):
                raise NativeBridgeError(
                    "Native confetti diagnostics do not match this editor build")
            if values[3] >= len(CONFETTI_STATES) or values[4] > 6:
                raise NativeBridgeError("Native confetti diagnostics are invalid")
            result = dict(zip(CONFETTI_DIAGNOSTIC_FIELDS, values[3:]))
            result["state_name"] = CONFETTI_STATES[result["state"]]
            return result
        return None

    def _cvar_unhide_status(self):
        for _ in range(4):
            first = self._load_sequence(CVAR_UNHIDE_STATUS_OFFSET + 8)
            if first & 1:
                continue
            data = bytes(self._mapping[CVAR_UNHIDE_STATUS_OFFSET:
                                      CVAR_UNHIDE_STATUS_OFFSET + CVAR_UNHIDE_STATUS.size])
            if first != self._load_sequence(CVAR_UNHIDE_STATUS_OFFSET + 8):
                continue
            if not any(data):
                return None
            (magic, sequence, abi, flags, ack_seq, cvars_unhidden,
             cmds_unhidden, total_cvars, total_cmds, sweeps, err) = CVAR_UNHIDE_STATUS.unpack(data)
            if magic != CVAR_UNHIDE_STATUS_MAGIC or sequence != first or abi != CVAR_UNHIDE_STATUS_ABI:
                return None
            return {
                "ready": bool(flags & CVAR_UNHIDE_FLAG_READY),
                "direct_server_mode": bool(flags & CVAR_UNHIDE_FLAG_DIRECT_SERVER),
                "legacy_unlocker_loaded": bool(flags & CVAR_UNHIDE_FLAG_LEGACY_UNLOCKER),
                "ack_seq": ack_seq,
                "cvars_unhidden": cvars_unhidden,
                "concommands_unhidden": cmds_unhidden,
                "total_cvars": total_cvars,
                "total_concommands": total_cmds,
                "sweeps": sweeps,
                "error": err,
            }
        return None

    def cvar_unhide_status(self):
        with self._lock:
            self._check_open()
            return self._cvar_unhide_status() or {
                "ready": False,
                "direct_server_mode": False,
                "legacy_unlocker_loaded": False,
                "ack_seq": 0,
                "cvars_unhidden": 0,
                "concommands_unhidden": 0,
                "total_cvars": 0,
                "total_concommands": 0,
                "sweeps": 0,
                "error": 0,
            }

    def request_cvar_unhide(self, timeout=5.0):
        deadline = self._clock() + max(0.2, float(timeout))
        with self._lock:
            self._check_open()
            self._unhide_seq = (self._unhide_seq + 1) & 0xFFFFFFFF
            if self._unhide_seq == 0:
                self._unhide_seq = 1
            seq = self._unhide_seq
            self._mapping[CVAR_UNHIDE_REQUEST_OFFSET:
                          CVAR_UNHIDE_REQUEST_OFFSET + CVAR_UNHIDE_REQUEST.size] = (
                CVAR_UNHIDE_REQUEST.pack(CVAR_UNHIDE_REQUEST_MAGIC, seq, 1))
        while True:
            st = self.cvar_unhide_status()
            if st.get("ack_seq") == seq:
                return st
            if self._clock() >= deadline:
                return st
            self._sleep(0.02)

    def _follow_anchor_diagnostics(self):
        for _ in range(4):
            first = self._load_sequence(FOLLOW_ANCHOR_DIAGNOSTICS_OFFSET + 8)
            if first & 1:
                continue
            data = bytes(self._mapping[FOLLOW_ANCHOR_DIAGNOSTICS_OFFSET:
                                      FOLLOW_ANCHOR_DIAGNOSTICS_OFFSET + FOLLOW_ANCHOR_DIAGNOSTICS.size])
            if first != self._load_sequence(FOLLOW_ANCHOR_DIAGNOSTICS_OFFSET + 8):
                continue
            if not any(data):
                return None
            magic, sequence, abi, flags, target, scopes, blends, corrections, rejected = FOLLOW_ANCHOR_DIAGNOSTICS.unpack(data)
            if magic != b"DLYFANC1" or sequence != first or abi != 1 or flags & ~1:
                raise NativeBridgeError("Native Follow camera diagnostics do not match this editor build")
            return {"installed": bool(flags & 1), "target_handle": target,
                    "scopes": scopes, "blends": blends,
                    "corrections": corrections, "rejected": rejected}
        return None

    def _local_pawn_pose(self):
        for _ in range(4):
            first = self._load_sequence(LOCAL_PAWN_POSE_OFFSET + 8)
            if first & 1:
                continue
            data = bytes(self._mapping[LOCAL_PAWN_POSE_OFFSET:
                                      LOCAL_PAWN_POSE_OFFSET + LOCAL_PAWN_POSE.size])
            if first != self._load_sequence(LOCAL_PAWN_POSE_OFFSET + 8):
                continue
            if not any(data):
                return None
            (magic, sequence, abi, flags, handle,
             ox, oy, oz, ap, ay, ar, eye_z) = LOCAL_PAWN_POSE.unpack(data)
            if magic != LOCAL_PAWN_POSE_MAGIC or sequence != first or abi != LOCAL_PAWN_POSE_ABI:
                return None
            if not (flags & LOCAL_PAWN_FLAG_VALID):
                return None
            if not all(math.isfinite(v) for v in (ox, oy, oz)):
                return None
            angles_valid = bool(flags & LOCAL_PAWN_FLAG_ANGLES) and all(
                math.isfinite(v) for v in (ap, ay, ar)
            )
            eye_z_valid = bool(flags & LOCAL_PAWN_FLAG_EYE_Z) and math.isfinite(eye_z) and 5.0 < eye_z < 200.0
            return {
                "valid": True,
                "handle": int(handle),
                "origin": (float(ox), float(oy), float(oz)),
                "angles": (float(ap), float(ay), float(ar)) if angles_valid else None,
                "angles_valid": angles_valid,
                "eye_z": float(eye_z) if eye_z_valid else None,
                "eye_z_valid": eye_z_valid,
            }
        return None

    def local_pawn_pose(self):
        """Read the latest live Stage local-pawn world feet telemetry, if valid."""
        with self._lock:
            self._check_open()
            return self._local_pawn_pose()

    @staticmethod
    def _optional_status(reader):
        try:
            return reader()
        except (NativeBridgeError, OSError, ValueError, struct.error) as exc:
            return {"error": str(exc)}

    def capabilities(self):
        from . import native_capabilities as wire
        def read():
            for _ in range(4):
                first = self._load_sequence(wire.OFFSET + 8)
                if first:
                    self._capabilities_seen = True
                if first & 1:
                    continue
                data = bytes(self._mapping[wire.OFFSET:wire.OFFSET + wire.WIRE.size])
                if first != self._load_sequence(wire.OFFSET + 8):
                    continue
                if struct.unpack_from('<I', data, 8)[0] != first:
                    continue
                if any(data):
                    self._capabilities_seen = True
                result = wire.unpack(data, self.game_pid)
                if result is None and self._capabilities_seen:
                    raise NativeBridgeError('Native capability report disappeared')
                return result
            raise NativeBridgeError('Native capability report is busy; retry the feature')
        with self._lock:
            self._check_open()
            return self._optional_status(read)

    def capability_available(self, feature):
        from .native_capabilities import available
        return available(self.capabilities(), feature)

    def require_capability(self, feature):
        from .native_capabilities import available
        report = self.capabilities()
        if not available(report, feature):
            reason = report.get('error') if isinstance(report, dict) else None
            if not reason:
                reason = ', '.join(name.replace('_', ' ') + ': ' + value['state']
                                   + ' (' + value['reason'].replace('_', ' ') + ')'
                                   for name, value in report.items()
                                   if value['state'] not in ('ready', 'not_required'))
            label = 'Game Follow' if feature == 'follow' else 'Native camera'
            raise NativeBridgeError(label + ' is unavailable: ' + str(reason))

    def status(self):
        with self._lock:
            self._check_open()
            self._sample_graphics()
            self._sample_input()
            for _ in range(8):
                first = self._load_sequence()
                if first & 1:
                    self._sleep(0.0005)
                    continue
                data = bytes(self._mapping[CONTROL_BYTES:CONTROL_BYTES + STATUS.size])
                second = self._load_sequence()
                if first == second and not second & 1 and struct.unpack_from("<I", data, 8)[0] == first:
                    break
                self._sleep(0.0005)
            else:
                raise NativeStatusBusy("Native camera status is busy; retry the operation")
            if data == _ZERO_STATUS:
                return {"state": "starting", "state_code": 0, "abi": ABI,
                        "game_pid": self.game_pid, "ack_command": 0, "complete": False,
                        "frame_count": 0, "phase": 0.0,
                        "message": "Waiting for the native camera plugin",
                        "confetti_diagnostics": None}
            values = STATUS.unpack(data)
            magic, sequence, abi, state, pid, ack, error = values[:7]
            if magic != STATUS_MAGIC or abi != ABI:
                raise NativeBridgeError("Native camera protocol does not match this editor build")
            if not self.game_pid or pid != self.game_pid:
                raise NativeBridgeError("Native camera status belongs to a different game process")
            if state >= len(STATES) or ack > self._command:
                raise NativeBridgeError("Native camera returned an invalid state or command acknowledgment")
            frame_count, real_time, engine_time, phase, tick, paused = values[7:13]
            original, applied = list(values[13:20]), list(values[20:27])
            original_fov, applied_fov, hook_calls, message, demo, maximum_ms, interval_ms = values[27:34]
            effect_count, effect_error, effect_frames, effect_phase = values[34:]
            if effect_count > len(EFFECTS) or effect_error > 3:
                raise NativeBridgeError("Native effect status is invalid")
            numbers = [effect_phase, real_time, engine_time, phase, *original, *applied,
                       original_fov, applied_fov, maximum_ms, interval_ms]
            if not all(math.isfinite(value) for value in numbers) or paused not in (0, 1):
                raise NativeBridgeError("Native camera returned non-finite view or timing data")
            result = {"state": STATES[state], "state_code": state, "abi": abi,
                    "game_pid": pid, "ack_command": ack, "error": error,
                    "complete": state == 4, "frame_count": frame_count,
                    "real_time": real_time, "engine_time": engine_time,
                    "phase": phase, "tick": tick, "paused": bool(paused),
                    "original_pose": original, "applied_pose": applied,
                    "original_fov": original_fov, "applied_fov": applied_fov,
                    "hook_calls": hook_calls,
                    "effect_count": effect_count, "effect_error": effect_error,
                    "effect_frames": effect_frames, "effect_phase": effect_phase,
                    "message": message.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
                    "demo_name": demo.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
                    "max_frame_interval_ms": maximum_ms, "frame_interval_ms": interval_ms,
                    "confetti_diagnostics": self._optional_status(self._confetti_diagnostics),
                    "follow_anchor_diagnostics": self._optional_status(self._follow_anchor_diagnostics),
                    "capabilities": self.capabilities()}
            now = self._clock()
            if now - self._view_sample_at >= 1:
                self._view_sample_at = now
                self._view_samples.append({"sampled_at": now, **deepcopy(result)})
            return result

    def _wait(self, command, states, timeout):
        deadline = self._clock() + timeout
        while True:
            try:
                snapshot = self.status()
            except NativeStatusBusy as busy:
                pending = str(busy)
            else:
                acknowledged = snapshot["ack_command"] == command
                # A previous command's fault remains visible until the callback
                # processes this command. In particular, Release and a fresh Hold
                # must be allowed to recover instead of failing on that old error.
                # Unsupported is a session-wide startup/build failure, independent
                # of command acknowledgments, and cannot be recovered by a shot.
                if snapshot["state"] == "unsupported" or (acknowledged and snapshot["state"] == "fault"):
                    fault = {
                        "state": snapshot.get("state"),
                        "error": snapshot.get("error"),
                        "effect_error": snapshot.get("effect_error"),
                        "effect_count": snapshot.get("effect_count"),
                        "message": snapshot.get("message"),
                        "command": command,
                        "tick": snapshot.get("tick"),
                        "frame_count": snapshot.get("frame_count"),
                    }
                    self._last_fault = fault
                    message = str(fault.get("message")
                                  or "Native camera refused this game build or view")
                    effect_error = fault.get("effect_error")
                    if effect_error and "effect error" not in message.casefold():
                        message += f" (native effect error {effect_error})"
                    raise NativeBridgeError(message)
                if acknowledged and snapshot["state"] in states:
                    return snapshot
                pending = snapshot.get("message", snapshot["state"])
            self._check_game()
            remaining = deadline - self._clock()
            if remaining <= 0:
                raise NativeBridgeError("Native camera did not acknowledge the command in time: " + pending)
            self._sleep(min(0.01, remaining))

    def prepare(self, project, start, speed, frozen, demo_name, timeout=5, *, pov=False):
        start = _number(start, "Start time")
        speed = _number(speed, "Playback speed", positive=True)
        timeout = _number(timeout, "Native acknowledgment timeout")
        if not isinstance(frozen, bool):
            raise ValueError("Frozen preview must be a boolean")
        if not isinstance(demo_name, str) or not demo_name or any(c in demo_name for c in "\0\r\n"):
            raise ValueError("Native camera requires the current replay name")
        _check_stage_name(demo_name)
        demo = demo_name.encode("utf-8")
        if len(demo) >= 512:
            raise ValueError("Replay name is too long for the native camera protocol")
        payload = compile_shot(project, gain=speed, curve=pov is not True)
        if type(pov) is not bool or (pov and (frozen or project.tracks or project.setup_values
                                             or any(key.source != "free" for key in project.all_camera_keys()))):
            raise ValueError("POV segments cannot override the game's camera or effects")
        if start > project.duration:
            raise ValueError("Native start time exceeds the shot duration")
        with self._operations:
            self._check_open()
            if not self.game_pid:
                raise NativeBridgeError("Native camera requires its launched game process")
            self._prepared = False
            self._manual = False
            self._start, self._speed, self._demo = start, speed, demo
            self._frozen = bool(frozen)
            self._pov = pov
            self._confetti_enabled = project.confetti_enabled
            self._confetti_spawn_height = round(project.confetti_spawn_height)
            self._confetti_despawn_on_ground = project.confetti_despawn_on_ground
            self._particles_preset = project.particles_preset
            self._particles_intensity = float(project.particles_intensity)
            from . import stage_mode
            self._weather = project.weather
            self._weather_start = 0 if stage_mode.is_stage_session_name(demo_name) else int(project.start_tick)
            self._publish_weather()
            if getattr(project, "objects", None):
                self.wait_scene_sandbox_ready(timeout=min(float(timeout), 5.0))
            self._flags = self._compose_flags()
            command = self._publish(1, payload)
            try:
                result = self._wait(command, {"armed"}, timeout)
            except Exception:
                self._publish(0)
                raise
            self._prepared = True
            return result

    def _compose_flags(self):
        confetti = 0
        if self._confetti_enabled:
            confetti = (CONFETTI_FLAG |
                        (CONFETTI_DESPAWN_FLAG if self._confetti_despawn_on_ground else 0) |
                        (self._confetti_spawn_height << CONFETTI_HEIGHT_SHIFT) |
                        (PARTICLE_IDS.index(self._particles_preset) << PARTICLE_PRESET_SHIFT) |
                        (_intensity_bits(self._particles_intensity) << PARTICLE_INTENSITY_SHIFT))
        return (1 if self._frozen else 0) | (16 if self._pov else 2) | (0 if self._relief else 4) | confetti

    def set_seek_relief(self, enabled):
        with self._operations, self._lock:
            self._check_open()
            self._relief = bool(enabled)
            self._flags = self._compose_flags()
            self._publish(self._mode, increment=False)

    def set_confetti(self, enabled, spawn_height=CONFETTI_SPAWN_HEIGHT_DEFAULT,
                     despawn_on_ground=False, *, preset=None, intensity=None):
        if not isinstance(enabled, bool) or not isinstance(despawn_on_ground, bool):
            raise ValueError("Particle switches must be booleans")
        height = _number(spawn_height, "Particle spawn height", positive=True)
        if not CONFETTI_SPAWN_HEIGHT_MIN <= height <= CONFETTI_SPAWN_HEIGHT_MAX:
            raise ValueError(
                f"Particle spawn height must be between {CONFETTI_SPAWN_HEIGHT_MIN:g} "
                f"and {CONFETTI_SPAWN_HEIGHT_MAX:g}")
        if preset is not None and preset not in PARTICLE_IDS:
            raise ValueError("Choose a particle preset from the library")
        level = None
        if intensity is not None:
            level = _number(intensity, "Particle intensity", positive=True)
            if not PARTICLE_INTENSITY_MIN <= level <= PARTICLE_INTENSITY_MAX:
                raise ValueError(
                    f"Particle intensity must be between {PARTICLE_INTENSITY_MIN:g} "
                    f"and {PARTICLE_INTENSITY_MAX:g}")
        with self._operations, self._lock:
            self._check_open()
            self._confetti_enabled = enabled
            self._confetti_spawn_height = round(height)
            self._confetti_despawn_on_ground = despawn_on_ground
            if preset is not None:
                self._particles_preset = preset
            if level is not None:
                self._particles_intensity = level
            self._flags = self._compose_flags()
            self._publish(self._mode, increment=False)

    def _publish_weather(self):
        self._publish_block(
            WEATHER_OFFSET, "_weather_sequence",
            lambda sequence: self._weather.pack_wire(sequence, self._weather_map,
                                                     self._weather_start))
        self._publish_block(
            LENS_WIRE_OFFSET, "_lens_sequence",
            lambda sequence: self._weather.pack_lens_wire(sequence, self._weather_start))
        sky_file = skybox.sky_file(self._weather)
        self._publish_block(
            ATMO_WIRE_OFFSET, "_atmosphere_sequence",
            lambda sequence: self._weather.pack_atmosphere_wire(sequence, sky_file))
        self._publish_block(
            ATMO_EXT_WIRE_OFFSET, "_atmosphere_ext_sequence",
            lambda sequence: self._weather.pack_atmosphere_ext_wire(sequence))

    def set_weather(self, settings, start_tick=None):
        if not isinstance(settings, WeatherSettings):
            raise ValueError("Weather settings are invalid")
        settings.validate()
        if start_tick is not None and (isinstance(start_tick, bool) or not isinstance(start_tick, int)
                                       or start_tick < 0):
            raise ValueError("Weather start tick must be a nonnegative integer")
        with self._operations, self._lock:
            self._check_open()
            self._weather = settings
            if start_tick is not None:
                self._weather_start = start_tick
            self._publish_weather()

    def set_hero_trails(self, store_path="", window_start=0.0, window_end=0.0, replay=""):
        store = str(store_path or "")
        name = str(replay or "")
        window = (float(window_start), float(window_end))
        packed = bytearray(pack_trails_wire(0, store_path=store, window_start=window[0],
                                            window_end=window[1], replay=name))
        with self._operations, self._lock:
            self._check_open()
            self._trails = (store, *window, name)

            def _build(sequence):
                struct.pack_into("<I", packed, 8, sequence)
                return packed

            self._publish_block(TRAILS_WIRE_OFFSET, "_trails_sequence", _build)

    def set_weather_map(self, map_name):
        name = map_name if isinstance(map_name, str) else ""
        if name == self._weather_map:
            return
        with self._operations, self._lock:
            self._check_open()
            self._weather_map = name
            self._publish_weather()

    def set_particles(self, enabled, spawn_height, despawn_on_ground, preset, intensity):
        self.set_confetti(enabled, spawn_height, despawn_on_ground,
                          preset=preset, intensity=intensity)

    def play(self, timeout=3):
        timeout = _number(timeout, "Native acknowledgment timeout")
        with self._operations:
            self._check_open()
            if not self._prepared:
                raise NativeBridgeError("Prepare a native camera path before playing")
            if self._editor_values.get("enabled"):
                self.configure_editor(owner="flight")
            command = self._publish(2)
            try:
                return self._wait(command, {"playing", "completed"}, timeout)
            except Exception:
                self._prepared = False
                self._publish(0)
                if self._editor_values.get("enabled"):
                    self.configure_editor(owner="panel")
                raise

    def release(self, timeout=3):
        timeout = _number(timeout, "Native acknowledgment timeout")
        with self._operations:
            self._check_open()
            self._prepared = False
            self._manual = False
            command = self._publish(0)
            if not self.game_pid:
                return self.status()
            return self._wait(command, {"stopped"}, timeout)

    def hold(self, timeout=3):
        """Freeze the native callback's latest phase without a read/write race."""
        timeout = _number(timeout, "Native acknowledgment timeout")
        with self._operations:
            self._check_open()
            if not self._prepared and not self._manual:
                raise NativeBridgeError("Prepare a native camera path before holding")
            command = self._publish(3)
            return self._wait(command, {"armed"}, timeout)

    def _wait_editor_input(self, timeout, cancelled=None, *, require_paused=True):
        required = ("enabled", "ready", "overlay_available", "input_available")
        if require_paused:
            required += ("paused",)
        deadline = self._clock() + timeout
        editor = {}
        while True:
            if cancelled is not None and cancelled():
                raise NativeBridgeError("Opening the paused camera was cancelled.")
            try:
                native = self.status()
            except NativeStatusBusy:
                pass
            else:
                if native["state"] == "unsupported":
                    raise NativeBridgeError(native.get("message") or "Native camera does not support this game build")
                try:
                    editor = self.editor_status()
                except NativeEditorStatusBusy:
                    pass
                else:
                    if all(editor.get(key) for key in required):
                        return editor
            self._check_game()
            remaining = deadline - self._clock()
            if remaining <= 0:
                missing = [label for key, label in (("overlay_available", "DX11 panel"),
                           ("input_available", "game input"), ("ready", "replay view"),
                           ("paused", "paused replay"))
                           if key in required and not editor.get(key)]
                raise NativeBridgeError("Timed out waiting for " + ", ".join(missing or ["editor initialization"]) +
                    ". Let the replay finish loading, then retry Paused camera. Export diagnostics if it persists.")
            self._sleep(min(0.02, remaining))

    def start_flight(self, demo_name, pose=None, timeout=8, *, cancelled=None, owner="flight",
                     playback=False, phase=0.0):
        timeout = _number(timeout, "Native acknowledgment timeout")
        phase = _number(phase, "Manual camera phase")
        if phase < 0:
            raise ValueError("Manual camera phase must be nonnegative")
        if owner not in ("flight", "panel"):
            raise ValueError("Native flight owner must be flight or panel")
        if playback is not None and not isinstance(playback, bool):
            raise ValueError("Native flight playback mode must be a boolean or None")
        if cancelled is not None and not callable(cancelled):
            raise ValueError("Native flight cancellation must be callable")
        if not isinstance(demo_name, str) or not demo_name or any(c in demo_name for c in "\0\r\n"):
            raise ValueError("Native flight requires the current replay name")
        _check_stage_name(demo_name)
        demo = demo_name.encode("utf-8")
        if len(demo) >= 512:
            raise ValueError("Replay name is too long")
        payload = b""
        if pose is not None:
            try:
                numbers = tuple(float(x) for x in pose)
            except (TypeError, ValueError) as exc:
                raise ValueError("Manual camera requires seven finite values") from exc
            if len(numbers) != 7 or not all(math.isfinite(x) and abs(x) <= 1e8 for x in numbers) or not .25 <= numbers[6] <= 8:
                raise ValueError("Manual camera pose is invalid")
            payload = struct.pack("<7d", *numbers)
        with self._operations:
            self._check_open()
            if not self.game_pid:
                raise NativeBridgeError("Native flight requires its launched game process")
            self._prepared = False
            self._manual = False
            self._demo, self._start, self._speed = demo, phase, 1.0
            self._frozen = playback is not True
            self._pov = False
            self._flags = self._compose_flags()
            self.configure_editor(enabled=True, owner="panel")
            try:
                self._wait_editor_input(timeout, cancelled, require_paused=playback is False)
                if cancelled is not None and cancelled():
                    raise NativeBridgeError("Opening the paused camera was cancelled.")
                self.configure_editor(owner=owner)
                command = self._publish(4, payload)
                result = self._wait(command, {"armed"}, timeout)
            except Exception:
                self._publish(0)
                self.configure_editor(owner="panel")
                raise
            self._manual = True
            return result

    def configure_editor(self, **values):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            changed = dict(self._editor_values)
            changed.update(values)
            owner_sequence = self._editor_owner_sequence + int("owner" in values)
            if owner_sequence > 0xffffffff:
                raise NativeBridgeError("Editor owner counter exhausted; relaunch Dolly")
            self._publish_block(wire.CONFIG_OFFSET, "_editor_sequence",
                                lambda odd: wire.pack_config(odd, owner_sequence, self._editor_ack, changed))
            self._editor_owner_sequence = owner_sequence
            self._editor_values = changed

    def configure_editor_dof(self, values, *, enabled):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.DOF_OFFSET, "_editor_dof_sequence",
                                lambda odd: wire.pack_dof(odd, enabled, values))

    def configure_editor_citadel_dof(self, sensor_size, focus_distance, *, available, enabled):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.CITADEL_DOF_OFFSET, "_editor_citadel_dof_sequence",
                                lambda odd: wire.pack_citadel_dof(odd, available, enabled, sensor_size, focus_distance))

    def configure_editor_follow(self, settings, *, available=False, active=False, pending=False,
                                show_hud=False, hud_presets=None):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            available = bool(available and self.capability_available('follow'))
            self._publish_block(
                wire.FOLLOW_OFFSET, "_editor_follow_sequence",
                lambda odd: wire.pack_follow(
                    odd, settings, available=available, active=active, pending=pending,
                    show_hud=show_hud, hud_presets=hud_presets))

    def configure_editor_cameras(self, project, revision, first=0, *, can_undo=False, can_redo=False):
        """Bounded camera-list page. Existing editor ABI and offsets stay unchanged."""
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.CAMERA_LIST_OFFSET, "_editor_cameras_sequence",
                                lambda odd: wire.pack_camera_list(odd, project, revision, first,
                                                                  can_undo=can_undo, can_redo=can_redo))

    def configure_shader_loading(self, loading, *, stage=False):
        from .lite_mode import (
            LITE_FLAG_SHADER_LOADING,
            LITE_FLAG_SHADER_STAGE,
            REPLAY_INFO,
            REPLAY_INFO_OFFSET,
            pack_replay_info,
        )
        from .path import Project
        with self._lock:
            self._check_open()
            self._shader_loading = bool(loading)
            self._shader_loading_stage = bool(loading and stage)

            def build(odd):
                data = bytes(self._mapping[REPLAY_INFO_OFFSET:REPLAY_INFO_OFFSET + REPLAY_INFO.size])
                if data[:8] != b'DLYLITE1':
                    data = pack_replay_info(odd, Project(), 1)
                values = list(REPLAY_INFO.unpack(data))
                values[1] = odd
                values[6] = values[6] & ~(LITE_FLAG_SHADER_LOADING | LITE_FLAG_SHADER_STAGE)
                if self._shader_loading:
                    values[6] |= LITE_FLAG_SHADER_LOADING
                    if self._shader_loading_stage:
                        values[6] |= LITE_FLAG_SHADER_STAGE
                return REPLAY_INFO.pack(*values)
            self._publish_block(REPLAY_INFO_OFFSET, "_lite_replay_sequence", build)

    def configure_lite_replay(self, project, revision, first=0, total_ticks=None, *, timed_shot=False):
        from .lite_mode import pack_replay_info, REPLAY_INFO_OFFSET
        with self._lock:
            self._check_open()

            def build(odd):
                data = pack_replay_info(odd, project, revision, first, total_ticks,
                                        timed_shot=bool(timed_shot))
                if self._shader_loading:
                    from .lite_mode import (
                        LITE_FLAG_SHADER_LOADING,
                        LITE_FLAG_SHADER_STAGE,
                        REPLAY_INFO,
                    )
                    values = list(REPLAY_INFO.unpack(data))
                    values[6] |= LITE_FLAG_SHADER_LOADING
                    if self._shader_loading_stage:
                        values[6] |= LITE_FLAG_SHADER_STAGE
                    data = REPLAY_INFO.pack(*values)
                return data
            self._publish_block(REPLAY_INFO_OFFSET, "_lite_replay_sequence", build)

    def configure_editor_cinematic(self, token, revision, state):
        from . import editor_wire as wire
        if not 0 < token <= 0xffffffff or not 0 <= revision <= 0xffffffff or state not in (1, 2, 3):
            raise ValueError("Invalid cinematic preparation result")
        with self._lock:
            self._check_open()
            self._publish_block(wire.CINEMATIC_OFFSET, "_cinematic_sequence",
                                lambda odd: wire.CINEMATIC_STATUS.pack(b'DLYCIN01', odd, 1, token, revision, state))

    def configure_replay_events(self, index):
        from . import replay_event_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.OFFSET, "_replay_events_sequence",
                                lambda odd: wire.pack(odd, index))

    def configure_framing_grid(self, *, enabled=False, binding=None, guide=None):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.FRAMING_GRID_OFFSET, "_editor_framing_grid_sequence",
                                lambda odd: wire.pack_framing_grid(odd, enabled, binding, guide))

    def configure_cinema(self, settings):
        from . import cinema
        with self._lock:
            self._check_open()
            self._publish_block(cinema.CINEMA_OFFSET, "_editor_cinema_sequence",
                                lambda odd: cinema.pack(odd, settings))
            self._publish_block(cinema.SHAKE_KEYS_OFFSET, "_editor_shake_keys_sequence",
                                lambda odd: cinema.pack_shake_keys(odd, settings, fixed_size=True))

    def configure_level_view(self, *, binding=None, standard_aspect=None):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.LEVEL_VIEW_OFFSET, "_editor_level_view_sequence",
                                lambda odd: wire.pack_level_view(odd, binding, standard_aspect))

    def configure_extra_keys(self, *, record_binding=None, clear_binding=None):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.EXTRA_KEYS_OFFSET, "_editor_extra_keys_sequence",
                                lambda odd: wire.pack_extra_keys(odd, record_binding, clear_binding))

    def configure_scene_keys(self, bindings):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.SCENE_KEYS_OFFSET, "_editor_scene_keys_sequence",
                                lambda odd: wire.pack_scene_keys(odd, bindings))

    def configure_editor_debug_view(self, view_index, *, available=False, exposure_pin=0.0):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._publish_block(wire.DEBUG_VIEW_OFFSET, "_editor_debug_view_sequence",
                                lambda odd: wire.pack_debug_view(
                                    odd, view_index, available=available, exposure_pin=exposure_pin))

    def configure_object_picker(self, objects, *, active=False, preview=False, selected=-1,
                                distance=None, binding=None):
        from . import object_wire as wire
        with self._lock:
            self._check_open()
            distance = wire.DISTANCE_DEFAULT if distance is None else distance
            reserved = 0
            if binding is not None:
                reserved = binding.vk | binding.modifiers << 16

            def build(odd):
                data = bytearray(wire.pack_config(odd, objects, active=active, preview=preview,
                                                  selected=selected, distance=distance))
                # Patch the bindable action into the reserved header field (the wire
                # packer leaves it zero so the layout stays a pure function of state).
                reserved_offset = wire.OBJECT_CONFIG_HEADER.size - 4
                struct.pack_into("<I", data, reserved_offset, reserved)
                return data
            self._publish_block(wire.OBJECT_CONFIG_OFFSET, "_editor_object_sequence", build)

    @staticmethod
    def _sandbox_object_keys(objects):
        """Extract detached per-block keys for light_ext, sandbox, rig and anim."""
        from . import object_wire as wire
        from .object_library import MAX_OBJECTS
        from .shot_history import clone_plain
        if not isinstance(objects, (list, tuple)) or len(objects) > MAX_OBJECTS:
            return None
        light_rows = []
        light_mount_rows = []
        custom_mesh_rows = []
        sandbox_rows = []
        rig_rows = []
        anim_obj_rows = []
        _attr = wire._attr
        for index, obj in enumerate(objects):
            if hasattr(obj, "library_id"):
                lib_id = obj.library_id
                kind = obj.kind
                uid = obj.uid
                pos = obj.position
                ang = obj.angles
                scale = obj.scale
                color = obj.color
                intensity = obj.intensity
                radius = obj.radius
                inner = obj.inner_cone
                outer = obj.outer_cone
                softness = obj.softness
                light_type = obj.light_type
                model = obj.model
                name = obj.name
                visible = obj.visible
                cast_shadows = obj.cast_shadows
                include_in_players = obj.include_in_players
                volumetric_fog = obj.volumetric_fog
                attach_camera = obj.attach_camera
                natural_falloff = obj.natural_falloff
                fog_height_falloff = getattr(obj, "fog_height_falloff", 0.25)
                soft_y = obj.soft_y
                luminaire_scale = obj.luminaire_scale
                attach_uid = obj.attach_uid
                attach_bone = obj.attach_bone
                rig_pose = obj.rig_pose
                mount_mode = getattr(obj, "mount_mode", "world")
                mount_target_uid = getattr(obj, "mount_target_uid", 0)
                mount_anchor = getattr(obj, "mount_anchor", "origin")
                mount_offset = getattr(obj, "mount_offset", (0.0, 0.0, 0.0))
                orbit_speed_deg = getattr(obj, "orbit_speed_deg", 0.0)
                mount_lag = getattr(obj, "mount_lag", 0.0)
                lock_on_mode = getattr(obj, "lock_on_mode", "off")
                lock_target_uid = getattr(obj, "lock_target_uid", 0)
                lock_anchor = getattr(obj, "lock_anchor", "chest")
                isolation_mode = getattr(obj, "isolation_mode", "off")
                isolation_target_uid = getattr(obj, "isolation_target_uid", 0)
                beam_haze = getattr(obj, "beam_haze", False)
                beam_haze_intensity = getattr(obj, "beam_haze_intensity", 0.0)
                beam_haze_g = getattr(obj, "beam_haze_g", 0.5)
                beam_haze_falloff = getattr(obj, "beam_haze_falloff", 1.0)
                mesh_path = getattr(obj, "mesh_path", "")
                mesh_shader = getattr(obj, "mesh_shader", "lit_npr")
                mesh_unlit = getattr(obj, "mesh_unlit", False)
                mesh_emissive_color = getattr(obj, "mesh_emissive_color", (1.0, 1.0, 1.0))
                mesh_emissive = getattr(obj, "mesh_emissive", 0.0)
                mesh_roughness = getattr(obj, "mesh_roughness", 0.55)
                mesh_metallic = getattr(obj, "mesh_metallic", 0.0)
                mesh_outline = getattr(obj, "mesh_outline", 0.0)
                text3d_content = getattr(obj, "text3d_content", "")
                text3d_font = getattr(obj, "text3d_font", "Segoe UI")
                text3d_size = getattr(obj, "text3d_size", 24.0)
                text3d_extrude = getattr(obj, "text3d_extrude", 4.0)
                text3d_bevel = getattr(obj, "text3d_bevel", 0.5)
            elif isinstance(obj, dict):
                lib_id = obj.get("library_id")
                kind = obj.get("kind", "")
                uid = obj.get("uid", 0)
                pos = obj.get("position", (0.0, 0.0, 0.0))
                ang = obj.get("angles", (0.0, 0.0, 0.0))
                scale = obj.get("scale", 1.0)
                color = obj.get("color", wire.DEFAULT_COLOR)
                intensity = obj.get("intensity", wire.DEFAULT_INTENSITY)
                radius = obj.get("radius", wire.DEFAULT_RADIUS)
                inner = obj.get("inner_cone", wire.DEFAULT_INNER_CONE)
                outer = obj.get("outer_cone", wire.DEFAULT_OUTER_CONE)
                softness = obj.get("softness", 0.0)
                light_type = obj.get("light_type", "spot")
                model = obj.get("model", "")
                name = obj.get("name", "")
                visible = obj.get("visible", True)
                cast_shadows = obj.get("cast_shadows", True)
                include_in_players = obj.get("include_in_players", False)
                volumetric_fog = obj.get("volumetric_fog", False)
                attach_camera = obj.get("attach_camera", False)
                natural_falloff = obj.get("natural_falloff", False)
                fog_height_falloff = obj.get("fog_height_falloff", 0.25)
                soft_y = obj.get("soft_y", None)
                luminaire_scale = obj.get("luminaire_scale", 1.0)
                attach_uid = obj.get("attach_uid", 0)
                attach_bone = obj.get("attach_bone", "")
                rig_pose = obj.get("rig_pose", {})
                mount_mode = obj.get("mount_mode", "world")
                mount_target_uid = obj.get("mount_target_uid", 0)
                mount_anchor = obj.get("mount_anchor", "origin")
                mount_offset = obj.get("mount_offset", (0.0, 0.0, 0.0))
                orbit_speed_deg = obj.get("orbit_speed_deg", 0.0)
                mount_lag = obj.get("mount_lag", 0.0)
                lock_on_mode = obj.get("lock_on_mode", "off")
                lock_target_uid = obj.get("lock_target_uid", 0)
                lock_anchor = obj.get("lock_anchor", "chest")
                isolation_mode = obj.get("isolation_mode", "off")
                isolation_target_uid = obj.get("isolation_target_uid", 0)
                beam_haze = obj.get("beam_haze", False)
                beam_haze_intensity = obj.get("beam_haze_intensity", 0.0)
                beam_haze_g = obj.get("beam_haze_g", 0.5)
                beam_haze_falloff = obj.get("beam_haze_falloff", 1.0)
                mesh_path = obj.get("mesh_path", "")
                mesh_shader = obj.get("mesh_shader", "lit_npr")
                mesh_unlit = obj.get("mesh_unlit", False)
                mesh_emissive_color = obj.get("mesh_emissive_color", (1.0, 1.0, 1.0))
                mesh_emissive = obj.get("mesh_emissive", 0.0)
                mesh_roughness = obj.get("mesh_roughness", 0.55)
                mesh_metallic = obj.get("mesh_metallic", 0.0)
                mesh_outline = obj.get("mesh_outline", 0.0)
                text3d_content = obj.get("text3d_content", "")
                text3d_font = obj.get("text3d_font", "Segoe UI")
                text3d_size = obj.get("text3d_size", 24.0)
                text3d_extrude = obj.get("text3d_extrude", 4.0)
                text3d_bevel = obj.get("text3d_bevel", 0.5)
            else:
                return None
            if (not isinstance(pos, (list, tuple)) or not isinstance(ang, (list, tuple))
                    or not isinstance(color, (list, tuple))
                    or not isinstance(mount_offset, (list, tuple))
                    or not isinstance(mesh_emissive_color, (list, tuple))):
                return None
            is_light = kind == "light" or wire.is_light_id(lib_id)
            is_custom_mesh = kind == "custom_mesh" or wire.is_custom_mesh_id(lib_id)
            eff_uid = uid or (index + 1)
            if is_light and (soft_y is not None or luminaire_scale != 1.0):
                light_rows.append((eff_uid, soft_y, luminaire_scale))
            if is_light:
                light_mount_rows.append((
                    eff_uid, mount_mode, mount_target_uid, mount_anchor, tuple(mount_offset),
                    orbit_speed_deg, mount_lag, lock_on_mode, lock_target_uid, lock_anchor,
                    isolation_mode, isolation_target_uid, beam_haze,
                    beam_haze_intensity, beam_haze_g, beam_haze_falloff,
                ))
            if is_custom_mesh:
                custom_mesh_rows.append((
                    eff_uid, lib_id, tuple(color), mesh_path, mesh_shader, bool(mesh_unlit),
                    tuple(mesh_emissive_color), mesh_emissive, mesh_roughness, mesh_metallic,
                    mesh_outline, text3d_content, text3d_font, text3d_size, text3d_extrude,
                    text3d_bevel,
                ))
            sandbox_rows.append((
                uid, lib_id, kind, tuple(pos), tuple(ang), scale, tuple(color),
                intensity, radius, inner, outer, softness, light_type, model, name,
                visible, cast_shadows, include_in_players, volumetric_fog,
                attach_camera, natural_falloff, fog_height_falloff,
            ))
            rig_rows.append((eff_uid, attach_uid, attach_bone, is_light, model, rig_pose))
            anim_obj_rows.append((
                uid, is_light, visible, radius, inner, outer, softness,
            ))
        return (tuple(light_rows), tuple(light_mount_rows), tuple(custom_mesh_rows),
                tuple(sandbox_rows), rig_rows, tuple(anim_obj_rows))

    @staticmethod
    def _cuts_block_key(cuts_source):
        if cuts_source is None:
            return None
        ids = tuple(cuts_source.camera_ids())
        cams = tuple((cid, cuts_source.camera_name(cid), len(cuts_source.camera_keys(cid)))
                     for cid in ids)
        cuts = tuple((c.cam_id, c.start_s, c.duration_s, c.blend_s, c.blend_ease)
                     for c in cuts_source.camera_cuts)
        speed = tuple((k.time_s, k.speed, k.ease) for k in cuts_source.speed_keys)
        shot_duration = getattr(cuts_source, "shot_duration", None)
        duration = float(shot_duration()) if callable(shot_duration) else float(cuts_source.duration)
        return (cuts_source.active_camera_id, cams, cuts, speed, duration)

    def configure_scene_sandbox(self, objects, *, active=False, selected=-1, cache_dir="",
                                prewarmed=False, anim=None, anim_playhead=0.0,
                                anim_playhead_epoch=0, anim_autokey=False, cameras=None,
                                skip_unchanged=False):
        """Optional Scene sandbox v2 block: stable-uid rows plus the thumbnail cache.

        The block lives in its own appended 32 KiB page
        (``object_wire.SCENE_SANDBOX_OFFSET``); the mapping is sized to include
        it. ``objects`` is the project's placed list. Unchanged sub-blocks reuse
        their cached packed bytes (and skip shared-memory writes entirely when
        ``skip_unchanged=True``) while preserving wire ordering.
        """
        from . import anim_timeline, camera_cuts, custom_mesh_wire, light_mount_wire, object_wire as wire, shot_timing, stage_constraints, stage_fx
        from .shot_history import clone_plain
        with self._lock:
            self._check_open()
            cache = self._sandbox_block_cache
            keys = self._sandbox_object_keys(objects)
            if keys is None:
                light_key = light_mount_key = custom_mesh_key = sandbox_key = rig_live = anim_obj_key = None
            else:
                light_key, light_mount_key, custom_mesh_key, sandbox_rows, rig_live, anim_obj_key = keys
                sandbox_key = (active, selected, cache_dir, prewarmed, sandbox_rows)

            def _publish_cached_subblock(name, offset, seq_attr, key, pack_fn, *, clone_key=False):
                entry = cache.get(name)
                if key is not None and entry is not None and entry[0] == key:
                    if not skip_unchanged:
                        cached_bytes = entry[1]
                        self._publish_block(offset, seq_attr, lambda _odd: cached_bytes)
                    return
                packed_box: list[bytes] = []

                def _build(odd):
                    data = pack_fn(odd)
                    packed_box.append(data)
                    return data

                self._publish_block(offset, seq_attr, _build)
                if key is not None and packed_box:
                    stored_key = clone_plain(key) if clone_key else key
                    cache[name] = (stored_key, packed_box[0])
                else:
                    cache.pop(name, None)

            # The barn light extension (DLYLGT01) and light mount / isolation /
            # beam haze extension (DLYLGT02) go first, so a native reader that
            # sees the new DLYSCN01 sequence also sees all rows atomically.
            _publish_cached_subblock(
                "light_ext", wire.SCENE_LIGHT_EXT_OFFSET, "_editor_scene_light_ext_sequence",
                light_key, lambda odd: wire.pack_light_ext(odd, objects))
            if len(self._mapping) >= light_mount_wire.OFFSET + light_mount_wire.PAGE_BYTES:
                _publish_cached_subblock(
                    "light_mount", light_mount_wire.OFFSET, "_editor_scene_light_mount_sequence",
                    light_mount_key, lambda odd: light_mount_wire.pack_light_mounts(objects, sequence=odd))
            if len(self._mapping) >= custom_mesh_wire.OFFSET + custom_mesh_wire.PAGE_BYTES:
                _publish_cached_subblock(
                    "custom_mesh", custom_mesh_wire.OFFSET, "_editor_scene_custom_mesh_sequence",
                    custom_mesh_key, lambda odd: custom_mesh_wire.pack_custom_meshes(objects, sequence=odd))
            _publish_cached_subblock(
                "sandbox", wire.SCENE_SANDBOX_OFFSET, "_editor_scene_sandbox_sequence",
                sandbox_key, lambda odd: wire.pack_sandbox(
                    odd, objects, active=active, selected=selected,
                    cache_dir=cache_dir, prewarmed=prewarmed))
            _publish_cached_subblock(
                "rig", wire.SCENE_RIG_OFFSET, "_editor_scene_rig_sequence",
                rig_live, lambda odd: wire.pack_rig(odd, objects), clone_key=True)

            anim_dict = anim if isinstance(anim, dict) else None
            # Ordering invariant (Drop 7A): publish DLYLAY01 animation layers
            # and DLYDNS01 dense sidecar BEFORE bumping DLYANM01 seqlock so
            # native runtime never evaluates an updated timeline against stale layers.
            layers_data = (anim or {}).get("layers", []) if isinstance(anim, dict) or anim is None else None
            if len(self._mapping) >= wire.SCENE_ANIM_LAYERS_OFFSET + wire.SCENE_ANIM_LAYERS_PAGE_BYTES:
                from . import anim_layers
                _publish_cached_subblock(
                    "anim_layers", wire.SCENE_ANIM_LAYERS_OFFSET, "_editor_anim_layers_sequence",
                    layers_data, lambda odd: anim_layers.pack(odd, layers_data or []), clone_key=True)
            dense_data = (anim or {}).get("dense_streams", []) if isinstance(anim, dict) or anim is None else None
            if dense_data is not None:
                self._publish_dense_anim_unlocked(dense_data)

            epoch = int(anim_playhead_epoch or 0) & 0xFFFFFFFF
            playhead_f = float(anim_playhead or 0.0)
            autokey_b = bool(anim_autokey)
            anim_header_key = (playhead_f, epoch, autokey_b)
            anim_body_live = (
                (anim_dict.get("duration_s"), anim_dict.get("loop"),
                 anim_dict.get("clips"), anim_dict.get("poses"),
                 anim_dict.get("moves"), anim_obj_key)
                if anim_dict is not None and anim_obj_key is not None else
                (None, None, None, None, None, anim_obj_key)
                if anim is None and anim_obj_key is not None else None
            )
            cached_anim = cache.get("anim")
            if (anim_body_live is not None and cached_anim is not None
                    and cached_anim[0] == anim_body_live and self._scene_anim_packed is not None):
                if cached_anim[1] != anim_header_key:
                    packed = self._scene_anim_packed
                    header_len = anim_timeline.HEADER.size
                    previous = getattr(self, "_editor_scene_anim_sequence", 0)
                    odd, even = (previous + 1) & 0xffffffff, (previous + 2) & 0xffffffff
                    anim_timeline.patch_header(
                        packed, odd, playhead=playhead_f,
                        playhead_epoch=epoch, autokey=autokey_b)
                    mv = memoryview(packed)
                    off = wire.SCENE_ANIM_OFFSET
                    self._store(off + 8, odd)
                    self._mapping[off:off + 8] = mv[:8]
                    self._mapping[off + 12:off + header_len] = mv[12:header_len]
                    self._store(off + 8, even)
                    self._editor_scene_anim_sequence = even
                    cache["anim"] = (cached_anim[0], anim_header_key)
                elif not skip_unchanged:
                    packed = self._scene_anim_packed
                    self._publish_block(
                        wire.SCENE_ANIM_OFFSET, "_editor_scene_anim_sequence",
                        lambda _odd: packed)
            else:
                packed_box: list[bytes] = []

                def _pack_anim(odd):
                    data = anim_timeline.pack_cached(
                        self._scene_anim_pack_cache, odd, anim or {}, objects,
                        playhead=playhead_f, playhead_epoch=epoch, autokey=autokey_b)
                    packed_box.append(data)
                    return data

                self._publish_block(
                    wire.SCENE_ANIM_OFFSET, "_editor_scene_anim_sequence", _pack_anim)
                if anim_body_live is not None and packed_box:
                    self._scene_anim_packed = bytearray(packed_box[0])
                    pc = self._scene_anim_pack_cache
                    clips_snap = (pc["clips"][0] if "clips" in pc and anim_body_live[2] is not None
                                  else clone_plain(anim_body_live[2]))
                    poses_snap = (pc["poses"][0] if "poses" in pc and anim_body_live[3] is not None
                                  else clone_plain(anim_body_live[3]))
                    moves_snap = (pc["moves"][0] if "moves" in pc and anim_body_live[4] is not None
                                  else clone_plain(anim_body_live[4]))
                    stored_anim_body = (
                        anim_body_live[0], anim_body_live[1],
                        clips_snap, poses_snap, moves_snap, anim_body_live[5],
                    )
                    cache["anim"] = (stored_anim_body, anim_header_key)
                else:
                    self._scene_anim_packed = None
                    cache.pop("anim", None)

            # Its Stage FX cues follow in the same page's tail (DLYFX001), plus
            # additive overflow cues 32..95 in DLYFX003 and CP0-CP3 curves in DLYFX002.
            cues = (anim or {}).get("fx", []) if isinstance(anim, dict) or anim is None else None
            fx_entry = cache.get("fx")
            has_cp_page = len(self._mapping) >= stage_fx.CP_OFFSET + stage_fx.CP_BLOCK_BYTES
            has_ext_page = (
                hasattr(stage_fx, "EXT_OFFSET")
                and hasattr(stage_fx, "pack_ext")
                and len(self._mapping) >= stage_fx.EXT_OFFSET + stage_fx.EXT_BLOCK_BYTES
            )
            if cues is not None and fx_entry is not None and fx_entry[0] == cues:
                if not skip_unchanged:
                    fx_bytes, cp_bytes = fx_entry[1], fx_entry[2]
                    ext_bytes = fx_entry[3] if len(fx_entry) > 3 else None
                    self._publish_block(stage_fx.FX_OFFSET, "_editor_stage_fx_sequence",
                                        lambda _odd: fx_bytes)
                    if has_ext_page and ext_bytes is not None:
                        self._publish_block(stage_fx.EXT_OFFSET, "_editor_stage_fx_ext_sequence",
                                            lambda _odd: ext_bytes)
                    if has_cp_page and cp_bytes is not None:
                        self._publish_block(stage_fx.CP_OFFSET, "_editor_stage_fx_cp_sequence",
                                            lambda _odd: cp_bytes)
            else:
                cues_arg = (anim or {}).get("fx", [])
                fx_box: list[bytes] = []
                cp_box: list[bytes] = []
                ext_box: list[bytes] = []

                def _pack_fx(odd):
                    data = stage_fx.pack(odd, cues_arg)
                    fx_box.append(data)
                    return data

                self._publish_block(stage_fx.FX_OFFSET, "_editor_stage_fx_sequence", _pack_fx)
                if has_ext_page:
                    def _pack_ext(odd):
                        data = stage_fx.pack_ext(odd, cues_arg)
                        ext_box.append(data)
                        return data

                    self._publish_block(stage_fx.EXT_OFFSET, "_editor_stage_fx_ext_sequence", _pack_ext)
                if has_cp_page:
                    def _pack_cp(odd):
                        data = stage_fx.pack_cp(odd, cues_arg)
                        cp_box.append(data)
                        return data

                    self._publish_block(stage_fx.CP_OFFSET, "_editor_stage_fx_cp_sequence", _pack_cp)
                if cues is not None and fx_box:
                    cache["fx"] = (
                        clone_plain(cues),
                        fx_box[0],
                        cp_box[0] if cp_box else None,
                        ext_box[0] if ext_box else None,
                    )
                else:
                    cache.pop("fx", None)

            # Keyframable Stage constraints ride in their own additive DLYCON01
            # page strictly after DLYFX002.
            constraints = ((anim or {}).get("constraints", [])
                           if isinstance(anim, dict) or anim is None else None)
            if len(self._mapping) >= stage_constraints.OFFSET + stage_constraints.BLOCK_BYTES:
                con_arg = (anim or {}).get("constraints", [])
                _publish_cached_subblock(
                    "constraints", stage_constraints.OFFSET, "_editor_stage_constraints_sequence",
                    constraints, lambda odd: stage_constraints.pack(odd, con_arg), clone_key=True)

            # The shot's cameras and cut strips (DLYCUT01) sit in the gap
            # between DLYANM01 and DLYFX001 of the same page. Remember the last
            # explicit project so callers that omit cameras= never wipe them.
            if cameras is not None:
                self._last_camera_cuts = cameras
            cuts_source = cameras if cameras is not None else getattr(self, "_last_camera_cuts", None)
            cuts_key = self._cuts_block_key(cuts_source)
            cuts_entry = cache.get("cuts")
            if cuts_entry is not None and cuts_entry[0] == cuts_key:
                if not skip_unchanged:
                    cuts_bytes, timing_bytes = cuts_entry[1], cuts_entry[2]
                    self._publish_block(camera_cuts.CUTS_OFFSET, "_editor_camera_cuts_sequence",
                                        lambda _odd: cuts_bytes)
                    self._publish_block(shot_timing.WIRE_OFFSET, "_editor_shot_timing_sequence",
                                        lambda _odd: timing_bytes)
            else:
                cuts_box: list[bytes] = []
                timing_box: list[bytes] = []

                def _pack_cuts(odd):
                    data = camera_cuts.pack(odd, cuts_source)
                    cuts_box.append(data)
                    return data

                def _pack_timing(odd):
                    data = shot_timing.pack(odd, cuts_source)
                    timing_box.append(data)
                    return data

                self._publish_block(camera_cuts.CUTS_OFFSET, "_editor_camera_cuts_sequence", _pack_cuts)
                self._publish_block(shot_timing.WIRE_OFFSET, "_editor_shot_timing_sequence", _pack_timing)
                if cuts_box and timing_box:
                    cache["cuts"] = (cuts_key, cuts_box[0], timing_box[0])
                else:
                    cache.pop("cuts", None)

    def clear_camera_cuts(self):
        """Reset cached camera cuts and publish neutral DLYCUT01 + DLYTME01 blocks."""
        from . import camera_cuts, shot_timing
        with self._lock:
            self._check_open()
            self._last_camera_cuts = None
            self._sandbox_block_cache.pop("cuts", None)
            self._publish_block(camera_cuts.CUTS_OFFSET, "_editor_camera_cuts_sequence",
                                lambda odd: camera_cuts.pack(odd, None))
            self._publish_block(shot_timing.WIRE_OFFSET, "_editor_shot_timing_sequence",
                                lambda odd: shot_timing.pack(odd, None))

    def wait_scene_sandbox_ready(self, timeout=5.0) -> bool:
        deadline = self._clock() + max(0.0, float(timeout))
        while True:
            try:
                status = self.scene_sandbox_status()
            except Exception:
                return True
            if not status or int(status.get("loading_models", 0) or 0) <= 0:
                return True
            remaining = deadline - self._clock()
            if remaining <= 0.0:
                return False
            self._sleep(min(0.02, remaining))

    def configure_stage_fx(self, fx_cues):
        """Optional Stage FX block (DLYFX001) in the Anim page's tail plus the
        additive DLYFX003 overflow cue page (32..95) and DLYFX002 multi-CP page."""
        from . import stage_fx
        cues = stage_fx.validate(fx_cues)
        with self._lock:
            self._check_open()
            self._sandbox_block_cache.pop("fx", None)
            self._publish_block(stage_fx.FX_OFFSET, "_editor_stage_fx_sequence",
                                lambda odd: stage_fx.pack(odd, cues))
            if (hasattr(stage_fx, "EXT_OFFSET")
                    and hasattr(stage_fx, "pack_ext")
                    and len(self._mapping) >= stage_fx.EXT_OFFSET + stage_fx.EXT_BLOCK_BYTES):
                self._publish_block(stage_fx.EXT_OFFSET, "_editor_stage_fx_ext_sequence",
                                    lambda odd: stage_fx.pack_ext(odd, cues))
            if len(self._mapping) >= stage_fx.CP_OFFSET + stage_fx.CP_BLOCK_BYTES:
                self._publish_block(stage_fx.CP_OFFSET, "_editor_stage_fx_cp_sequence",
                                    lambda odd: stage_fx.pack_cp(odd, cues))

    def configure_anim_layers(self, layers):
        """Publish DLYLAY01 (128 KiB animation layer stack) in its additive page."""
        from . import anim_layers, object_wire as wire
        validated = anim_layers.validate(layers or [])
        with self._lock:
            self._check_open()
            self._sandbox_block_cache.pop("anim_layers", None)
            if len(self._mapping) >= wire.SCENE_ANIM_LAYERS_OFFSET + wire.SCENE_ANIM_LAYERS_PAGE_BYTES:
                return self._publish_block(
                    wire.SCENE_ANIM_LAYERS_OFFSET, "_editor_anim_layers_sequence",
                    lambda odd: anim_layers.pack(odd, validated))
            return 0

    def _publish_dense_anim_unlocked(self, streams):
        from . import dense_anim
        validated = dense_anim.validate(streams or [])
        if not validated:
            if self._dense_anim_mapping is not None:
                self._close_dense_anim_unlocked()
            self._dense_anim_key = None
            return 0
        key = tuple((s["uid"], s["frame_count"], s["fps"], s["start_s"], s["data_zlib_b64"]) for s in validated)
        if key == self._dense_anim_key and self._dense_anim_mapping is not None:
            return self._dense_anim_sequence
        seq = _next_even_sequence(self._dense_anim_sequence)
        payload = dense_anim.pack(seq, validated)
        if os.name != "nt" or not isinstance(self._mapping, mmap.mmap):
            self._dense_anim_sequence = seq
            self._dense_anim_key = key
            return seq
        tag = dense_anim.mapping_name(self.token)
        mapping = self._dense_anim_mapping
        if mapping is None or len(mapping) < len(payload):
            if mapping is not None:
                try:
                    mapping.close()
                except Exception:
                    pass
            alloc_size = min(dense_anim.MAX_MAPPING_BYTES, max(65536, ((len(payload) + 65535) // 65536) * 65536))
            mapping = mmap.mmap(-1, alloc_size, tagname=tag, access=mmap.ACCESS_WRITE)
            self._dense_anim_mapping = mapping
        self._store_side_sequence(mapping, seq - 1)
        mapping[:8] = payload[:8]
        mapping[12:len(payload)] = payload[12:]
        self._store_side_sequence(mapping, seq)
        self._dense_anim_sequence = seq
        self._dense_anim_key = key
        return seq

    def _close_dense_anim_unlocked(self):
        mapping = getattr(self, "_dense_anim_mapping", None)
        if mapping is None:
            return
        try:
            seq = _next_even_sequence(self._dense_anim_sequence)
            self._store_side_sequence(mapping, seq - 1)
            mapping[:8] = b"\0" * 8
            self._store_side_sequence(mapping, seq)
        except Exception:
            pass
        finally:
            self._dense_anim_mapping = None
            self._dense_anim_key = None
            try:
                mapping.close()
            except Exception:
                pass

    def configure_dense_anim(self, streams):
        """Publish DLYDNS01 dense animation sidecar (`Local\\DollyDenseAnim_<pid>`)."""
        with self._lock:
            self._check_open()
            return self._publish_dense_anim_unlocked(streams)

    def configure_stage_constraints(self, constraints):
        """Optional Stage Constraints block (DLYCON01) in its additive 16 KiB
        extension page strictly after DLYFX002."""
        from . import stage_constraints
        items = stage_constraints.validate(constraints)
        with self._lock:
            self._check_open()
            self._sandbox_block_cache.pop("constraints", None)
            if len(self._mapping) >= stage_constraints.OFFSET + stage_constraints.BLOCK_BYTES:
                self._publish_block(stage_constraints.OFFSET, "_editor_stage_constraints_sequence",
                                    lambda odd: stage_constraints.pack(odd, items))

    def configure_wave2_post_fx(self, settings):
        """Optional Wave 2 Post-FX & Viewfinder block (DLYPFX02: L3-16 + L3-04)."""
        from . import wave2_wire
        with self._lock:
            self._check_open()
            if len(self._mapping) >= wave2_wire.POST_FX_EXT_OFFSET + wave2_wire.POST_FX_EXT_STRUCT.size:
                self._publish_block(wave2_wire.POST_FX_EXT_OFFSET, "_wave2_post_fx_sequence",
                                    lambda odd: wave2_wire.pack_post_fx_ext(settings, sequence=odd))

    def configure_wave2_camera(self, settings):
        """Optional Wave 2 Camera Guard/Clip/TimeDomain/Modifiers block (DLYCAM02)."""
        from . import wave2_wire
        with self._lock:
            self._check_open()
            if len(self._mapping) >= wave2_wire.CAMERA_EXT_OFFSET + wave2_wire.CAMERA_EXT_BYTES:
                self._publish_block(wave2_wire.CAMERA_EXT_OFFSET, "_wave2_camera_sequence",
                                    lambda odd: wave2_wire.pack_camera_ext(settings, sequence=odd))

    def configure_wave2_shader_curves(self, curves):
        """Optional Wave 2 ReShade Shader Curves block (DLYSHC01: XG-L3-03)."""
        from . import wave2_wire
        with self._lock:
            self._check_open()
            if len(self._mapping) >= wave2_wire.SHADER_CURVES_OFFSET + wave2_wire.SHADER_CURVES_BYTES:
                self._publish_block(wave2_wire.SHADER_CURVES_OFFSET, "_wave2_shader_curves_sequence",
                                    lambda odd: wave2_wire.pack_shader_curves(curves, sequence=odd))

    def configure_wave2_cut_attach(self, slots):
        """Optional Wave 2 Multi-Cam Cut Attach block (DLYCUT02: L1-08)."""
        from . import wave2_wire
        with self._lock:
            self._check_open()
            if len(self._mapping) >= wave2_wire.CUT_ATTACH_OFFSET + wave2_wire.CUT_ATTACH_BYTES:
                self._publish_block(wave2_wire.CUT_ATTACH_OFFSET, "_wave2_cut_attach_sequence",
                                    lambda odd: wave2_wire.pack_cut_attach(slots, sequence=odd))

    def configure_anim_audio(self, values):
        """Optional Anim audio block (DLYAUD01) plus high-resolution waveform
        block (DLYWAV01) in the appended 8 KiB wave page."""
        from . import editor_wire as wire
        values = dict(values or {})
        with self._lock:
            self._check_open()
            seq = self._publish_block(wire.ANIM_AUDIO_OFFSET, "_editor_anim_audio_sequence",
                                      lambda odd: wire.pack_anim_audio(odd, values))
            if len(self._mapping) >= wire.ANIM_WAVE_OFFSET + wire.ANIM_WAVE.size:
                self._publish_block(
                    wire.ANIM_WAVE_OFFSET, "_editor_anim_wave_sequence",
                    lambda odd: wire.pack_anim_wave(odd, values.get("wave_peaks"), values.get("wave_rms")))
            if len(self._mapping) >= wire.ANIM_BUS_OFFSET + wire.ANIM_BUS_BYTES:
                self._publish_block(
                    wire.ANIM_BUS_OFFSET, "_editor_anim_bus_sequence",
                    lambda odd: wire.pack_anim_bus(odd, values))
            return seq

    def configure_post_fx(self, settings, *, warp_hold=False):
        """Optional Post-FX block (DLYPFX01) in the Anim waveform page's tail:
        the shot's LUT, halation, flare, warp, grain and vignette. ``warp_hold``
        keeps the lens warp off while a layered export or still records."""
        from . import post_fx
        if not isinstance(settings, post_fx.PostFx):
            raise ValueError("Post-FX settings are invalid")
        settings.validate()
        hold = bool(warp_hold)
        with self._lock:
            self._check_open()
            if len(self._mapping) < post_fx.WIRE_OFFSET + post_fx.WIRE.size:
                return 0
            seq = self._publish_block(
                post_fx.WIRE_OFFSET, "_post_fx_sequence",
                lambda odd: settings.pack_wire(odd, warp_hold=hold))
            if len(self._mapping) >= post_fx.OPTICS_WIRE_OFFSET + post_fx.OPTICS_WIRE.size:
                self._publish_block(
                    post_fx.OPTICS_WIRE_OFFSET, "_post_fx_optics_sequence",
                    lambda odd: settings.pack_optics_wire(odd))
            return seq

    def configure_post_fx_optics(self, settings):
        """Publish DLYPFX03 (Moustache k1/k2, Glass-Edge optics, high-res still warp)."""
        from . import post_fx
        if not isinstance(settings, post_fx.PostFx):
            raise ValueError("Post-FX settings are invalid")
        settings.validate()
        with self._lock:
            self._check_open()
            if len(self._mapping) < post_fx.OPTICS_WIRE_OFFSET + post_fx.OPTICS_WIRE.size:
                return 0
            return self._publish_block(
                post_fx.OPTICS_WIRE_OFFSET, "_post_fx_optics_sequence",
                lambda odd: settings.pack_optics_wire(odd))

    def configure_optical_dof(self, settings):
        """Publish DLYODOF1 and DLYODKF1 (W3-2 Optical DOF settings + keyframe track)."""
        from . import optical_dof
        if not isinstance(settings, optical_dof.OpticalDof):
            raise ValueError("Optical DOF settings are invalid")
        normalized = settings.normalized()
        with self._lock:
            self._check_open()
            if len(self._mapping) < optical_dof.WIRE_OFFSET + optical_dof.WIRE_STRUCT.size:
                return 0
            seq = self._publish_block(
                optical_dof.WIRE_OFFSET, "_optical_dof_sequence",
                lambda odd: normalized.pack_wire(odd))
            if len(self._mapping) >= optical_dof.KEYFRAMES_WIRE_OFFSET + optical_dof.KEYFRAMES_WIRE_BYTES:
                self._publish_block(
                    optical_dof.KEYFRAMES_WIRE_OFFSET, "_optical_dof_keys_sequence",
                    lambda odd: normalized.pack_keyframes_wire(odd))
            return seq

    def configure_killfeed(self, settings, *, player_teams=(), followed_userid=0, followed_team=0):
        """Publish DLYKFD01 (Drop 2 C3-4 Clean Kill-Feed & Follow-only Projectile config)."""
        from . import killfeed_wire
        if not isinstance(settings, killfeed_wire.KillFeedConfig):
            settings = killfeed_wire.KILLFEED_DEFAULT
        with self._lock:
            self._check_open()
            if len(self._mapping) < killfeed_wire.OFFSET + killfeed_wire.WIRE_STRUCT.size:
                return 0
            return self._publish_block(
                killfeed_wire.OFFSET, "_killfeed_sequence",
                lambda odd: killfeed_wire.pack(
                    settings, sequence=odd, player_teams=player_teams,
                    followed_userid=int(followed_userid or 0),
                    followed_team=int(followed_team or 0)))

    def configure_render_queue(self, snapshot):
        """Publish DLYQUE01 (Drop 3 C4-4 Kara In-Game Export Queue read-only snapshot)."""
        from . import render_queue_wire as qwire
        with self._lock:
            self._check_open()
            if len(self._mapping) < qwire.WIRE_OFFSET + qwire.WIRE_SIZE:
                return 0
            return self._publish_block(
                qwire.WIRE_OFFSET, "_render_queue_sequence",
                lambda odd: qwire.pack_queue_snapshot(snapshot, sequence=odd))

    def configure_film_strip(self, snapshot):
        """Publish DLYFLM01 (Drop 5 C4-5/C4-6 Multi-Shot Film Strip snapshot)."""
        from . import film_wire as fwire
        with self._lock:
            self._check_open()
            if len(self._mapping) < fwire.WIRE_OFFSET + fwire.WIRE_SIZE:
                return 0
            return self._publish_block(
                fwire.WIRE_OFFSET, "_film_strip_sequence",
                lambda odd: fwire.pack_film_snapshot(snapshot, sequence=odd))

    def publish_wire_block(self, offset: int, payload: bytes, seq_attr: str) -> int:
        """Write an arbitrary seqlocked wire block (magic[8] + seq u32 at +8) inside kMappingBytes."""
        data = bytes(payload)
        if offset < 0 or len(data) < 12 or offset + len(data) > MAPPING_BYTES:
            raise ValueError(f"Wire block slice {offset}+{len(data)} is outside shared memory")
        with self._lock:
            self._check_open()
            if offset + len(data) > len(self._mapping):
                return 0
            return self._publish_block(offset, seq_attr, lambda _odd: data)

    def configure_phys_shake(self, settings) -> int:
        """Publish DLYPSHK1 (Wave D1-2 Unified Physical Camera Shake & Timeline Knocks)."""
        from . import phys_shake_wire
        if not isinstance(settings, phys_shake_wire.PhysicalShakeConfig):
            settings = phys_shake_wire.PHYSICAL_SHAKE_DEFAULT
        settings.validate()
        with self._lock:
            self._check_open()
            if len(self._mapping) < phys_shake_wire.OFFSET + phys_shake_wire.WIRE_BYTES:
                return 0
            return self._publish_block(
                phys_shake_wire.OFFSET, "_phys_shake_sequence",
                lambda odd: phys_shake_wire.pack(settings, sequence=odd & ~1))

    def configure_pov_smooth(self, settings) -> int:
        """Publish DLYPOVS1 (Wave D1-1 Zero-Phase Lookahead POV Smoothing config)."""
        from . import pov_smooth_wire
        if not isinstance(settings, pov_smooth_wire.PovSmoothConfig):
            settings = pov_smooth_wire.POV_SMOOTH_DEFAULT
        settings.validate()
        with self._lock:
            self._check_open()
            if len(self._mapping) < pov_smooth_wire.OFFSET + pov_smooth_wire.WIRE_BYTES:
                return 0
            return self._publish_block(
                pov_smooth_wire.OFFSET, "_pov_smooth_sequence",
                lambda odd: pov_smooth_wire.pack(settings, sequence=odd & ~1))

    def configure_proj_follow_v2(self, settings) -> int:
        """Publish DLYPRJ02 (Wave D1-4 Projectile-Follow v2 & Attach ADS Sub-Framing)."""
        from . import proj_follow_wire
        if not isinstance(settings, proj_follow_wire.ProjFollowV2Settings):
            settings = proj_follow_wire.PROJ_FOLLOW_V2_DEFAULT
        normalized = settings.normalized()
        with self._lock:
            self._check_open()
            if len(self._mapping) < proj_follow_wire.OFFSET + proj_follow_wire.WIRE_SIZE:
                return 0
            return self._publish_block(
                proj_follow_wire.OFFSET, "_proj_follow_v2_sequence",
                lambda odd: proj_follow_wire.pack_proj_follow_v2(normalized, seq=odd & ~1))

    def configure_map_edits(self, state) -> int:
        """Publish DLYMAP01 (Wave D1-4 Interactive Map Pieces & Click-to-Mute Map Lamps)."""
        from . import map_edits
        if not isinstance(state, map_edits.MapEditsState):
            state = map_edits.MAP_EDITS_DEFAULT
        normalized = state.normalized()
        with self._lock:
            self._check_open()
            if len(self._mapping) < map_edits.OFFSET + map_edits.WIRE_SIZE:
                return 0
            return self._publish_block(
                map_edits.OFFSET, "_map_edits_sequence",
                lambda odd: map_edits.pack_map_edit_wire(normalized, seq=odd & ~1))

    def configure_actor_look(self, config=None, *, force: bool = False) -> int:
        """Publish DLYMAT01 (C8-2 Per-Instance Native Actor Look)."""
        from . import actor_look_wire as aw
        if config is None:
            config = aw.ACTOR_LOOK_DEFAULT
        if not isinstance(config, aw.ActorLookConfig):
            raise ValueError("Actor look settings must be an ActorLookConfig")
        config.validate()
        payload = aw.pack(0, config)
        digest = hashlib.sha256(payload).digest()
        with self._lock:
            self._check_open()
            if len(self._mapping) < aw.OFFSET + aw.BLOCK_BYTES:
                return 0
            if not force and self._actor_look_cache == digest:
                return self._actor_look_sequence
            seq = self._publish_block(
                aw.OFFSET, "_actor_look_sequence",
                lambda _odd: payload)
            self._actor_look_cache = digest
            return seq

    def configure_dxr_sun(self, config=None, *, force: bool = False) -> int:
        """Publish DLYDXR01 (C8-3 DXR 1.1 Differential Sun Visibility & Sun Shadows)."""
        from . import dxr_sun_wire
        if config is None:
            config = dxr_sun_wire.DXR_SUN_DEFAULT
        if not isinstance(config, dxr_sun_wire.DxrSunConfig):
            raise ValueError("DXR sun settings must be a DxrSunConfig")
        config.validate()
        payload = dxr_sun_wire.pack(0, config)
        digest = hashlib.sha256(payload).digest()
        with self._lock:
            self._check_open()
            if len(self._mapping) < dxr_sun_wire.OFFSET + dxr_sun_wire.WIRE_BYTES:
                return 0
            if not force and self._dxr_sun_cache == digest:
                return self._dxr_sun_sequence
            seq = self._publish_block(
                dxr_sun_wire.OFFSET, "_dxr_sun_sequence",
                lambda _odd: payload)
            self._dxr_sun_cache = digest
            return seq

    def configure_fx_filter(self, items, fx, *, available=True, stage=False, revision=0, tick=0,
                            key=0):
        """Live FX filter block (DLYFXF01) in its own appended 16 KiB page: the
        effects showing around the tick and the shot's filter over them, plus
        the FX filter chord. Returns the even sequence (0 on an older mapping)."""
        from . import fx_filter
        if not isinstance(fx, fx_filter.FxFilter):
            raise ValueError("FX filter is invalid")
        fx.validate()
        items = list(items or ())
        with self._lock:
            self._check_open()
            if len(self._mapping) < fx_filter.WIRE_OFFSET + fx_filter.BLOCK_BYTES:
                return 0
            return self._publish_block(
                fx_filter.WIRE_OFFSET, "_fx_filter_sequence",
                lambda odd: fx_filter.pack(odd, items, fx, available=available, stage=stage,
                                           revision=revision, tick=tick, key=key))

    def configure_demo_workspace(self, **fields):
        """Replay loop region and bookmarks block (DLYDWS01) in the tail of the
        FX filter page (``demo_workspace_wire.pack`` fields). Returns the even
        sequence (0 on an older mapping)."""
        from . import demo_workspace_wire
        packed = bytearray(demo_workspace_wire.pack(0, **fields))
        with self._lock:
            self._check_open()
            if len(self._mapping) < demo_workspace_wire.WIRE_OFFSET + demo_workspace_wire.BLOCK_BYTES:
                return 0

            def _build(odd):
                struct.pack_into("<I", packed, 8, odd)
                return packed

            return self._publish_block(
                demo_workspace_wire.WIRE_OFFSET, "_demo_workspace_sequence", _build)

    def publish_collab_state(self, payload: bytes):
        """Stage Collab room and peer presence block (DLYPER01) in its own
        appended 4 KiB page (``object_wire.SCENE_COLLAB_OFFSET``).

        ``payload`` is a ``collab_wire.pack_collab_state`` block; its sequence
        word is replaced by this bridge's seqlock. Returns the even sequence.
        """
        from . import collab_wire, object_wire as wire
        data = bytes(payload)
        if len(data) != collab_wire.COLLAB_BLOCK_BYTES or data[:8] != collab_wire.COLLAB_MAGIC:
            raise ValueError("Stage Collab block must be a packed DLYPER01 block")
        with self._lock:
            self._check_open()
            if len(self._mapping) < wire.SCENE_COLLAB_OFFSET + len(data):
                return 0
            return self._publish_block(
                wire.SCENE_COLLAB_OFFSET, "_editor_collab_sequence",
                lambda odd: data[:8] + struct.pack("<I", odd) + data[12:])

    def scene_sandbox_status(self):
        from . import object_wire as wire
        with self._lock:
            self._check_open()
            raw = self._read_block(wire.SCENE_SANDBOX_STATUS_OFFSET,
                                   wire.SCENE_SANDBOX_STATUS.size,
                                   "Native scene sandbox status is updating.")
            return wire.unpack_sandbox_status(raw)

    def configure_editor_attach(self, offsets, attach=None, preview=False, snap_request=0, picker=False):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            even = self._publish_block(wire.ATTACH_OFFSET, "_editor_attach_sequence",
                                       lambda odd: wire.pack_attach(odd, offsets, attach, preview=bool(preview),
                                                                    snap_request=snap_request, picker=bool(picker)))
            self._editor_attach_diagnostics = {"sequence": even, "offsets": dict(offsets),
                "selection": deepcopy(attach), "preview": bool(preview), "snap_request": snap_request,
                "picker": bool(picker)}
            return even

    def editor_bone_picker(self):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            return wire.unpack_picker(self._read_block(wire.PICKER_OFFSET, wire.PICKER_RESULT.size,
                                                       "The Bone Picker is updating; retry in a moment.",
                                                       NativeStatusBusy))

    def editor_object_status(self):
        from . import object_wire as wire
        with self._lock:
            self._check_open()
            return wire.unpack_status(self._read_block(wire.OBJECT_STATUS_OFFSET, wire.OBJECT_STATUS.size,
                                                       "The Object Picker is updating; retry in a moment."))

    def editor_roster(self):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            return wire.unpack_roster(self._read_block(wire.ROSTER_OFFSET, wire.ROSTER_BYTES,
                                                       "The native attach roster is busy; retry in a moment.",
                                                       NativeStatusBusy))

    def editor_bones(self):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            data = self._read_block(wire.BONES_OFFSET, wire.BONES_BYTES,
                                    "The native bone picker is busy; retry in a moment.", NativeStatusBusy)
            return wire.unpack_bones(data) if any(data) else None

    def editor_attach_result(self):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            data = self._read_block(wire.ATTACH_RESULT_OFFSET, wire.ATTACH_RESULT.size,
                                    "The native attach result is busy; retry in a moment.")
            if not any(data):
                return None
            return wire.unpack_attach_result(data)

    def editor_status(self):
        from . import editor_wire as wire
        with self._lock:
            self._check_open()
            self._sample_graphics()
            # Manual flight polls this channel, not status(). Keep its camera
            # history alongside graphics samples even when no shot is playing.
            # A busy/invalid camera snapshot must not block editor recovery.
            now = self._clock()
            if now - self._editor_view_poll_at >= 1:
                self._editor_view_poll_at = now
                try:
                    self.status()
                except (NativeBridgeError, OSError, ValueError):
                    pass
            for _ in range(4):
                first = self._load_sequence(wire.STATUS_OFFSET + 8)
                if first & 1:
                    continue
                data = bytes(self._mapping[wire.STATUS_OFFSET:wire.STATUS_OFFSET + wire.STATUS_BYTES])
                second = self._load_sequence(wire.STATUS_OFFSET + 8)
                if first == second and not second & 1 and struct.unpack_from("<I", data, 8)[0] == first:
                    try:
                        return wire.unpack_status(data, self._editor_ack)
                    except ValueError as exc:
                        raise NativeBridgeError(str(exc)) from exc
            raise NativeEditorStatusBusy("Native editor status is being updated")

    def acknowledge_editor_event(self, sequence):
        with self._lock:
            self._check_open()
            if type(sequence) is not int or sequence != self._editor_ack + 1:
                raise NativeBridgeError("Native editor actions must be acknowledged in order")
            self._editor_ack = sequence
            self.configure_editor()

    def _sample_graphics(self, *, force=False):
        if self._closed:
            return
        now = self._clock()
        if not force and now - self._graphics_sample_at < 1:
            return
        self._graphics_sample_at = now
        from . import graphics_diagnostics as wire
        try:
            for _ in range(2):
                before = self._load_sequence(wire.OFFSET + 8)
                if before & 1:
                    continue
                data = bytes(self._mapping[wire.OFFSET:wire.OFFSET + wire.WIRE.size])
                after = self._load_sequence(wire.OFFSET + 8)
                if before != after or struct.unpack_from("<I", data, 8)[0] != before:
                    continue
                sample = wire.unpack(data)
                if sample is not None and (not self._graphics_samples or
                        sample["sample"] != self._graphics_samples[-1]["sample"]):
                    sample["sampled_at"] = now
                    self._graphics_samples.append(sample)
                self._graphics_error = ""
                return
            self._graphics_error = "Graphics snapshot was being updated; retained previous samples."
        except (NativeBridgeError, OSError, ValueError, struct.error) as exc:
            self._graphics_error = str(exc)

    def latest_graphics(self):
        with self._lock:
            return deepcopy(self._graphics_samples[-1]) if self._graphics_samples else None

    def graphics_diagnostics(self):
        with self._lock:
            self._sample_graphics(force=True)
            samples = deepcopy(list(self._graphics_samples))
            return {"cached_after_close": self._closed, "samples": samples,
                    "latest": samples[-1] if samples else None,
                    "read_error": self._graphics_error,
                    "note": "Read-only asynchronous observations; sampled_at is the first observation in monotonic bridge-clock seconds, not the native frame time. "
                            "No renderer state or camera timing is changed."}

    def _sample_input(self, *, force=False):
        if self._closed:
            return
        now = self._clock()
        if not force and now - self._input_sample_at < 1:
            return
        self._input_sample_at = now
        from . import input_diagnostics as wire
        try:
            for _ in range(2):
                before = self._load_sequence(wire.OFFSET + 8)
                if before & 1:
                    continue
                data = bytes(self._mapping[wire.OFFSET:wire.OFFSET + wire.WIRE.size])
                after = self._load_sequence(wire.OFFSET + 8)
                if before != after or struct.unpack_from("<I", data, 8)[0] != before:
                    continue
                sample = wire.unpack(data)
                if sample is not None and (not self._input_samples or
                        sample["sequence"] != self._input_samples[-1]["sequence"]):
                    sample["sampled_at"] = now
                    self._input_samples.append(sample)
                self._input_error = ""
                return
            self._input_error = "Input snapshot was being updated; retained previous samples."
        except (NativeBridgeError, OSError, ValueError, struct.error) as exc:
            self._input_error = str(exc)

    def input_diagnostics(self):
        with self._lock:
            self._sample_input(force=True)
            samples = deepcopy(list(self._input_samples))
            return {"cached_after_close": self._closed, "samples": samples,
                    "latest": samples[-1] if samples else None,
                    "read_error": self._input_error,
                    "note": "Read-only observations; cursor_clipped records Dolly's last successful cursor request. "
                            "Packet counters cover configured, focused input. "
                            "sampled_at is the first observation in monotonic bridge-clock seconds, not the native input event time. "
                            "No mouse registration, cursor state or camera timing is changed."}

    def _store_side_sequence(self, mapping, value):
        from . import visualization_wire as wire
        if self._atomic32 is None:
            struct.pack_into("<I", mapping, wire.SEQUENCE_OFFSET, value)
        else:
            slot = ctypes.c_int32.from_buffer(mapping, wire.SEQUENCE_OFFSET)
            self._atomic32(ctypes.byref(slot), ctypes.c_int32(value))

    def _open_side_mapping(self, name, label):
        from . import visualization_wire as wire
        if self._mapping_factory is None:
            if os.name != "nt":
                raise NativeBridgeError(label + " transport requires Windows")
            mapping = mmap.mmap(-1, wire.MAPPING_BYTES, tagname=name, access=mmap.ACCESS_WRITE)
        else:
            mapping = self._mapping_factory(name, wire.MAPPING_BYTES)
        if len(mapping) != wire.MAPPING_BYTES:
            close = getattr(mapping, "close", None)
            if close is not None:
                close()
            raise NativeBridgeError(label + " mapping has an unexpected size")
        return mapping

    def _viewer_write(self, packet):
        """Commit through the helper's release barrier, leaving no torn packet."""
        from . import visualization_wire as wire
        sequence = struct.unpack_from("<I", packet, wire.SEQUENCE_OFFSET)[0]
        self._store_side_sequence(self._viewer_mapping, sequence - 1)
        self._viewer_mapping[:wire.SEQUENCE_OFFSET] = packet[:wire.SEQUENCE_OFFSET]
        self._viewer_mapping[wire.SEQUENCE_OFFSET + 4:len(packet)] = packet[wire.SEQUENCE_OFFSET + 4:]
        self._store_side_sequence(self._viewer_mapping, sequence)
        self._viewer_sequence = sequence
        self._viewer_enabled = bool(struct.unpack_from("<I", packet, 16)[0])

    def publish_visualization(self, project=None, *, enabled=True, selected_camera=0, revision=0, session_id=0):
        from . import visualization_wire as wire
        with self._lock:
            try:
                self._check_open()
                sequence = _next_even_sequence(self._viewer_sequence)
                packet = wire.build_visualization(project, sequence=sequence,
                                                   enabled=enabled, selected_camera=selected_camera,
                                                   revision=revision, session_id=session_id)
                if self._viewer_mapping is None:
                    if not struct.unpack_from("<I", packet, 16)[0]:
                        self._viewer_enabled = False
                        self._viewer_error = ""
                        return True
                    name = "Local\\DeadlockDollyNative_" + self.token + ".viewer"
                    mapping = self._open_side_mapping(name, "Path viewer")
                    self._viewer_mapping = mapping
                    mapping[:] = b"\0" * wire.MAPPING_BYTES
                self._viewer_write(packet)
                self._viewer_last_packet = bytearray(packet)
                self._viewer_error = ""
                return True
            except Exception as exc:
                self._viewer_error = str(exc)
                self._viewer_last_packet = None
                # Invalid edits must not leave an earlier path misleadingly
                # visible. A clearing packet is independent of shot parsing.
                if self._viewer_mapping is not None:
                    try:
                        sequence = _next_even_sequence(self._viewer_sequence)
                        self._viewer_write(wire.build_visualization(None, sequence=sequence, enabled=False))
                    except Exception:
                        self._viewer_enabled = False
                return False

    def republish_visualization_revision(self, *, revision=0, session_id=0):
        """Update only sequence/revision/session_id in an already-published DLYVIS01 header."""
        from . import visualization_wire as wire
        with self._lock:
            self._check_open()
            if self._viewer_mapping is None or self._viewer_last_packet is None:
                return False
            if (isinstance(revision, bool) or not isinstance(revision, int)
                    or not 0 <= revision <= 0xFFFFFFFF):
                raise ValueError("Shot revision must be an integer from 0 to 4294967295")
            if (isinstance(session_id, bool) or not isinstance(session_id, int)
                    or not 0 <= session_id <= 0xFFFFFFFFFFFFFFFF):
                raise ValueError("Shot session must be an integer from 0 to 18446744073709551615")
            sequence = _next_even_sequence(self._viewer_sequence)
            packet = self._viewer_last_packet
            struct.pack_into("<I", packet, wire.SEQUENCE_OFFSET, sequence)
            # HEADER = <8s9IQ3I: revision is the 9th u32 (offset 40), session_id is Q (offset 44).
            struct.pack_into("<IQ", packet, 40, revision, session_id)
            self._store_side_sequence(self._viewer_mapping, sequence - 1)
            self._viewer_mapping[:wire.SEQUENCE_OFFSET] = packet[:wire.SEQUENCE_OFFSET]
            self._viewer_mapping[wire.SEQUENCE_OFFSET + 4:wire.HEADER_BYTES] = (
                packet[wire.SEQUENCE_OFFSET + 4:wire.HEADER_BYTES]
            )
            self._store_side_sequence(self._viewer_mapping, sequence)
            self._viewer_sequence = sequence
            return True

    def _close_visualization(self):
        self._viewer_last_packet = None
        if self._viewer_mapping is None:
            return
        from . import visualization_wire as wire
        mapping = self._viewer_mapping
        try:
            sequence = _next_even_sequence(self._viewer_sequence)
            self._store_side_sequence(mapping, sequence - 1)
            mapping[:8] = b"\0" * 8
            mapping[12:] = b"\0" * (wire.MAPPING_BYTES - 12)
            self._store_side_sequence(mapping, sequence)
            self._viewer_enabled = False
        except Exception as exc:
            self._viewer_error = "Path viewer close: " + str(exc)
        finally:
            self._viewer_mapping = None
            close = getattr(mapping, "close", None)
            if close is not None:
                try:
                    close()
                except Exception as exc:
                    self._viewer_error = "Path viewer close: " + str(exc)

    def _preview_write(self, packet):
        from . import visualization_preview_wire as wire
        sequence = struct.unpack_from("<I", packet, wire.SEQUENCE_OFFSET)[0]
        self._store_side_sequence(self._preview_mapping, sequence-1)
        self._preview_mapping[:wire.SEQUENCE_OFFSET] = packet[:wire.SEQUENCE_OFFSET]
        self._preview_mapping[wire.SEQUENCE_OFFSET+4:len(packet)] = packet[wire.SEQUENCE_OFFSET+4:]
        self._store_side_sequence(self._preview_mapping, sequence)
        self._preview_sequence = sequence
        self._preview_enabled = bool(struct.unpack_from("<I", packet, 16)[0])

    def publish_visualization_preview(self, packet=None, **identity):
        from . import visualization_preview_wire as wire
        with self._lock:
            try:
                self._check_open()
                sequence = _next_even_sequence(self._preview_sequence)
                wrapped = wire.build_preview(packet, sequence=sequence, **identity)
                if self._preview_mapping is None:
                    if packet is None:
                        self._preview_error = ""
                        return True
                    name = "Local\\DeadlockDollyNative_"+self.token+".viewer.preview"
                    mapping = self._open_side_mapping(name, "Path preview")
                    self._preview_mapping = mapping
                    mapping[:] = b"\0"*wire.MAPPING_BYTES
                self._preview_write(wrapped)
                self._preview_error = ""
                return True
            except Exception as exc:
                self._preview_error = str(exc)
                if self._preview_mapping is not None:
                    try:
                        sequence = _next_even_sequence(self._preview_sequence)
                        self._preview_write(wire.build_preview(sequence=sequence))
                    except Exception:
                        self._preview_enabled = False
                return False

    def _close_visualization_preview(self):
        if self._preview_mapping is None:
            return
        from . import visualization_preview_wire as wire
        mapping = self._preview_mapping
        try:
            sequence = _next_even_sequence(self._preview_sequence)
            self._store_side_sequence(mapping, sequence-1)
            packet = wire.build_preview(sequence=sequence)
            mapping[:8] = packet[:8]
            mapping[12:] = packet[12:]+b"\0"*(wire.MAPPING_BYTES-len(packet))
            self._store_side_sequence(mapping, sequence)
            self._preview_enabled = False
        except Exception as exc:
            self._preview_error = "Path preview close: "+str(exc)
        finally:
            self._preview_mapping = None
            close = getattr(mapping, "close", None)
            if close is not None:
                try:
                    close()
                except Exception as exc:
                    self._preview_error = "Path preview close: "+str(exc)

    def visualization_preview_diagnostics(self):
        with self._lock:
            return {"mapping_open": self._preview_mapping is not None,
                    "enabled": self._preview_enabled, "revision": self._preview_sequence,
                    "error": self._preview_error}

    def visualization_diagnostics(self):
        with self._lock:
            return {"mapping_open": self._viewer_mapping is not None,
                    "enabled": self._viewer_enabled, "revision": self._viewer_sequence,
                    "error": self._viewer_error}

    def diagnostics(self):
        try:
            result = self.status()
            try:
                result["editor"] = self.editor_status()
            except (NativeBridgeError, ValueError) as exc:
                result["editor"] = {"message": str(exc)}
        except (NativeBridgeError, OSError, ValueError) as exc:
            result = {"state": "unavailable", "message": str(exc)}
        with self._lock:
            result["attach_config"] = deepcopy(getattr(self, "_editor_attach_diagnostics", None))
            result["last_fault"] = deepcopy(self._last_fault)
        for key, reader in (("attach_roster", self.editor_roster),
                            ("attach_bones", self.editor_bones),
                            ("attach_result", self.editor_attach_result)):
            try:
                result[key] = reader()
            except (NativeBridgeError, OSError, ValueError) as exc:
                result[key] = {"error": str(exc)}
        result["graphics"] = self.graphics_diagnostics()
        result["input"] = self.input_diagnostics()
        result["visualization"] = self.visualization_diagnostics()
        result["visualization_preview"] = self.visualization_preview_diagnostics()
        try:
            result["media"] = self.media_status()
        except (NativeBridgeError, OSError, ValueError) as exc:
            result["media"] = {"error": str(exc)}
        with self._lock:
            result["view_history"] = {
                "samples": deepcopy(list(self._view_samples)),
                "cached_after_close": self._closed,
                "note": "At most one validated view observation per second, including manual flight. "
                        "original_pose is the game-provided view before Dolly's override; "
                        "it is not a separate measurement of engine camera caches. "
                        "sampled_at uses the same monotonic observation clock as input and graphics."}
        return result

    def close(self):
        with self._operations:
            if self._closed:
                return
            try:
                self._close_media()
                with self._lock:
                    self._sample_graphics(force=True)
                    self._sample_input(force=True)
            finally:
                try:
                    self.release(timeout=0.25)
                except (NativeBridgeError, OSError, ValueError):
                    pass
                finally:
                    self._heartbeat_stop.set()
                    if self._thread is not None and self._thread is not threading.current_thread():
                        self._thread.join(timeout=0.5)
                    with self._lock, self._heartbeat_lock:
                        self._close_dense_anim_unlocked()
                        self._close_visualization_preview()
                        self._close_visualization()
                        self._closed = True
                        close = getattr(self._mapping, "close", None)
                        if close is not None:
                            close()
