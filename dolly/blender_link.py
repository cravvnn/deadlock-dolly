"""Bidirectional Blender Live-Sync ("Dolly Link") over Windows Named Pipes (L4-06).

Zero open TCP/WebSocket ports, zero telemetry, zero external dependencies.
Uses a local Windows Named Pipe (``\\\\.\\pipe\\DeadlockDollyLink``) with
length-prefixed JSON frames (matching :mod:`dolly.discord_ipc`) to sync
camera pose/FOV, timeline playhead, Stage lights, and character rig poses
bidirectionally between Deadlock Dolly and the MIT ``dolly_link`` Blender
add-on.
"""
from __future__ import annotations

import ctypes
from ctypes import wintypes as wt
import json
import logging
import math
from pathlib import Path
import struct
import sys
import threading
import time
from typing import Any, Callable, Mapping
import zipfile

from . import anim_timeline, rig_pose
from .path import Project

LOG = logging.getLogger(__name__)

PROTOCOL_VERSION = 1
DEFAULT_PIPE_NAME = r"\\.\pipe\DeadlockDollyLink"
MAX_FRAME_BYTES = 256 * 1024
MAX_FRAMES_PER_FEED = 64

# Wire opcodes (shared with addons/blender/dolly_link/__init__.py).
OP_HELLO = 0
OP_READY = 1
OP_SNAPSHOT = 2
OP_CAMERA = 3
OP_TIMELINE = 4
OP_LIGHT = 5
OP_POSE = 6
OP_PING = 7
OP_PONG = 8
OP_BYE = 9
MAX_OPCODE = OP_BYE

INCHES_TO_METERS = 0.0254
METERS_TO_INCHES = 1.0 / INCHES_TO_METERS
SENSOR_WIDTH_MM = 36.0


# -- Frame codec ---------------------------------------------------------------

def encode_frame(opcode: int, payload: Mapping[str, Any]) -> bytes:
    """Encode ``(opcode, payload)`` into a length-prefixed UTF-8 JSON frame."""
    if not isinstance(opcode, int) or isinstance(opcode, bool) or not 0 <= opcode <= MAX_OPCODE:
        raise ValueError(f"Invalid Dolly Link opcode: {opcode!r}")
    body = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    if len(body) > MAX_FRAME_BYTES:
        raise ValueError(f"Dolly Link frame exceeds {MAX_FRAME_BYTES} bytes")
    return struct.pack("<II", opcode, len(body)) + body


class FrameReader:
    """Incremental parser for length-prefixed Dolly Link frames."""

    def __init__(self) -> None:
        self.buffer = bytearray()

    def feed(self, data: bytes) -> list[tuple[int, dict[str, Any]]]:
        if not data:
            return []
        self.buffer.extend(data)
        if len(self.buffer) > 2 * (MAX_FRAME_BYTES + 8):
            raise ValueError("Dolly Link receive buffer exceeded")
        out: list[tuple[int, dict[str, Any]]] = []
        while len(self.buffer) >= 8:
            opcode, size = struct.unpack_from("<II", self.buffer, 0)
            if opcode > MAX_OPCODE or size > MAX_FRAME_BYTES:
                raise ValueError(f"Invalid Dolly Link frame header ({opcode}, {size})")
            if len(self.buffer) < 8 + size:
                break
            raw = bytes(self.buffer[8:8 + size])
            del self.buffer[:8 + size]
            obj = json.loads(raw.decode("utf-8"))
            if not isinstance(obj, dict):
                raise ValueError("Dolly Link frame payload must be a JSON object")
            out.append((opcode, obj))
            if len(out) > MAX_FRAMES_PER_FEED:
                raise ValueError("Too many Dolly Link frames in one read")
        return out


# -- Source 2 <-> Blender coordinate & lens transforms -------------------------

def source_pos_to_blender(pos: tuple[float, float, float] | list[float]) -> tuple[float, float, float]:
    """Convert Source 2 world inches ``(x, y, z)`` to Blender Z-up meters."""
    return (
        float(pos[0]) * INCHES_TO_METERS,
        float(pos[1]) * INCHES_TO_METERS,
        float(pos[2]) * INCHES_TO_METERS,
    )


def blender_pos_to_source(pos: tuple[float, float, float] | list[float]) -> tuple[float, float, float]:
    """Convert Blender Z-up meters ``(x, y, z)`` to Source 2 world inches."""
    return (
        float(pos[0]) * METERS_TO_INCHES,
        float(pos[1]) * METERS_TO_INCHES,
        float(pos[2]) * METERS_TO_INCHES,
    )


def _wrap180(deg: float) -> float:
    return ((deg + 180.0) % 360.0) - 180.0


def source_camera_to_blender(
    angles: tuple[float, float, float] | list[float],
) -> tuple[float, float, float]:
    """Convert Source 2 camera ``(pitch, yaw, roll)`` degrees to Blender XYZ radians.

    Source 2 camera: +X forward, +Y left, +Z up; positive pitch looks down,
    positive yaw turns left, positive roll banks clockwise.
    Blender camera: -Z forward, +X right, +Y up (XYZ Euler in radians).
    """
    pitch_deg, yaw_deg, roll_deg = float(angles[0]), float(angles[1]), float(angles[2])
    rx = math.radians(90.0 - pitch_deg)
    ry = math.radians(-roll_deg)
    rz = math.radians(yaw_deg - 90.0)
    return (rx, ry, rz)


def blender_camera_to_source(
    euler_xyz_rad: tuple[float, float, float] | list[float],
) -> tuple[float, float, float]:
    """Convert Blender camera XYZ Euler radians back to Source 2 ``(pitch, yaw, roll)`` deg."""
    rx, ry, rz = float(euler_xyz_rad[0]), float(euler_xyz_rad[1]), float(euler_xyz_rad[2])
    pitch_deg = _wrap180(90.0 - math.degrees(rx))
    yaw_deg = _wrap180(math.degrees(rz) + 90.0)
    roll_deg = _wrap180(-math.degrees(ry))
    return (pitch_deg, yaw_deg, roll_deg)


def fov_to_focal_mm(fov_deg: float, sensor_width_mm: float = SENSOR_WIDTH_MM) -> float:
    """Convert horizontal FOV degrees to Blender camera focal length (mm)."""
    fov = max(1.0, min(179.0, float(fov_deg)))
    return float(sensor_width_mm) / (2.0 * math.tan(math.radians(fov) * 0.5))


def focal_mm_to_fov(focal_mm: float, sensor_width_mm: float = SENSOR_WIDTH_MM) -> float:
    """Convert Blender camera focal length (mm) to horizontal FOV degrees."""
    focal = max(1.0, float(focal_mm))
    return max(1.0, min(179.0, math.degrees(2.0 * math.atan(float(sensor_width_mm) / (2.0 * focal)))))


# -- Scene snapshot & payload helpers ------------------------------------------

def build_scene_snapshot(
    project: Project | None,
    *,
    camera_pose: tuple[float, float, float, float, float, float, float] | None = None,
    time_s: float = 0.0,
    fps: float = 60.0,
    playing: bool = False,
) -> dict[str, Any]:
    """Serialize Dolly's live camera, timeline, Stage lights, and hero actors."""
    if camera_pose is not None and len(camera_pose) >= 7:
        cx, cy, cz, cp, cyaw, cr, cfov = [float(v) for v in camera_pose[:7]]
    elif project is not None and project.keyframes:
        k0 = project.keyframes[0]
        cx, cy, cz = float(k0.x), float(k0.y), float(k0.z)
        cp, cyaw, cr, cfov = float(k0.pitch), float(k0.yaw), float(k0.roll), float(k0.fov)
    else:
        cx = cy = cz = cp = cyaw = cr = 0.0
        cfov = 90.0

    duration_s = 15.0
    if project is not None and project.anim_timeline:
        duration_s = float(anim_timeline.settings(project.anim_timeline)[0])
    elif project is not None and project.keyframes:
        duration_s = max(1.0, float(project.keyframes[-1].time))

    lights: list[dict[str, Any]] = []
    actors: list[dict[str, Any]] = []
    if project is not None:
        for obj in project.objects:
            if getattr(obj, "is_light", False) or obj.kind in ("point", "spot", "area", "sun", "light"):
                lights.append({
                    "uid": int(obj.uid or 0),
                    "name": str(obj.name or f"Light {obj.uid}"),
                    "kind": str(obj.kind or "point"),
                    "position": [float(v) for v in obj.position[:3]],
                    "angles": [float(v) for v in obj.angles[:3]],
                    "color": [float(v) for v in getattr(obj, "color", (1.0, 1.0, 1.0))[:3]],
                    "intensity": float(getattr(obj, "intensity", 10.0) or 10.0),
                    "radius": float(getattr(obj, "radius", 300.0) or 300.0),
                    "inner_cone": float(getattr(obj, "inner_cone", 20.0) or 20.0),
                    "outer_cone": float(getattr(obj, "outer_cone", 45.0) or 45.0),
                    "softness": float(getattr(obj, "softness", 0.0) or 0.0),
                    "visible": bool(obj.visible),
                })
            elif getattr(obj, "is_character", False):
                bones = {}
                if isinstance(obj.rig_pose, dict) and isinstance(obj.rig_pose.get("bones"), dict):
                    bones = {
                        str(k): [float(x) for x in v[:3]]
                        for k, v in obj.rig_pose["bones"].items()
                    }
                actors.append({
                    "uid": int(obj.uid or 0),
                    "name": str(obj.name or f"Actor {obj.uid}"),
                    "model": str(obj.model or ""),
                    "position": [float(v) for v in obj.position[:3]],
                    "angles": [float(v) for v in obj.angles[:3]],
                    "visible": bool(obj.visible),
                    "pose_bones": bones,
                })

    rate = max(1.0, float(fps or 60.0))
    t_now = max(0.0, float(time_s or 0.0))
    return {
        "v": PROTOCOL_VERSION,
        "project_name": str(project.name if project is not None else "Untitled"),
        "camera": {
            "position": [cx, cy, cz],
            "angles": [cp, cyaw, cr],
            "fov": cfov,
            "blender_location": list(source_pos_to_blender((cx, cy, cz))),
            "blender_rotation_xyz": list(source_camera_to_blender((cp, cyaw, cr))),
            "focal_mm": round(fov_to_focal_mm(cfov), 3),
        },
        "timeline": {
            "time_s": t_now,
            "frame": int(round(t_now * rate)),
            "fps": rate,
            "duration_s": duration_s,
            "playing": bool(playing),
        },
        "lights": lights,
        "actors": actors,
    }


# -- Windows Named Pipe transport (ctypes, zero external deps) -----------------

_INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
_PIPE_ACCESS_DUPLEX = 0x00000003
_PIPE_TYPE_BYTE = 0x00000000
_PIPE_READMODE_BYTE = 0x00000000
_PIPE_NOWAIT = 0x00000001
_ERROR_PIPE_CONNECTED = 535
_ERROR_PIPE_LISTENING = 536
_ERROR_NO_DATA = 232


def _kernel32():
    api = ctypes.WinDLL("kernel32", use_last_error=True)
    api.CreateNamedPipeW.argtypes = [
        wt.LPCWSTR, wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_void_p,
    ]
    api.CreateNamedPipeW.restype = wt.HANDLE
    api.ConnectNamedPipe.argtypes = [wt.HANDLE, ctypes.c_void_p]
    api.ConnectNamedPipe.restype = wt.BOOL
    api.DisconnectNamedPipe.argtypes = [wt.HANDLE]
    api.DisconnectNamedPipe.restype = wt.BOOL
    api.CreateFileW.argtypes = [
        wt.LPCWSTR, wt.DWORD, wt.DWORD, ctypes.c_void_p, wt.DWORD, wt.DWORD, wt.HANDLE,
    ]
    api.CreateFileW.restype = wt.HANDLE
    api.SetNamedPipeHandleState.argtypes = [
        wt.HANDLE, ctypes.POINTER(wt.DWORD), ctypes.c_void_p, ctypes.c_void_p,
    ]
    api.SetNamedPipeHandleState.restype = wt.BOOL
    api.PeekNamedPipe.argtypes = [
        wt.HANDLE, ctypes.c_void_p, wt.DWORD, ctypes.c_void_p,
        ctypes.POINTER(wt.DWORD), ctypes.c_void_p,
    ]
    api.PeekNamedPipe.restype = wt.BOOL
    api.ReadFile.argtypes = [
        wt.HANDLE, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD), ctypes.c_void_p,
    ]
    api.ReadFile.restype = wt.BOOL
    api.WriteFile.argtypes = [
        wt.HANDLE, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD), ctypes.c_void_p,
    ]
    api.WriteFile.restype = wt.BOOL
    api.CloseHandle.argtypes = [wt.HANDLE]
    api.CloseHandle.restype = wt.BOOL
    return api


class NamedPipeServer:
    """Nonblocking single-client Windows Named Pipe server."""

    def __init__(self, pipe_name: str = DEFAULT_PIPE_NAME) -> None:
        if sys.platform != "win32":
            raise OSError("Dolly Link Named Pipe server requires Windows")
        self.pipe_name = pipe_name
        self.api = _kernel32()
        self.handle = self.api.CreateNamedPipeW(
            pipe_name,
            _PIPE_ACCESS_DUPLEX,
            _PIPE_TYPE_BYTE | _PIPE_READMODE_BYTE | _PIPE_NOWAIT,
            1,
            MAX_FRAME_BYTES + 16,
            MAX_FRAME_BYTES + 16,
            0,
            None,
        )
        if self.handle == _INVALID_HANDLE_VALUE:
            self.handle = None
            raise ctypes.WinError(ctypes.get_last_error())
        self.connected = False

    def poll_connect(self) -> bool:
        if self.handle is None:
            return False
        if self.connected:
            return True
        ok = self.api.ConnectNamedPipe(self.handle, None)
        if ok:
            self.connected = True
            return True
        err = ctypes.get_last_error()
        if err == _ERROR_PIPE_CONNECTED:
            self.connected = True
            return True
        if err == _ERROR_PIPE_LISTENING:
            return False
        raise ctypes.WinError(err)

    def send(self, data: bytes) -> None:
        if self.handle is None or not self.connected:
            raise OSError("Dolly Link pipe is not connected")
        buf = ctypes.create_string_buffer(data)
        written = wt.DWORD()
        if not self.api.WriteFile(self.handle, buf, len(data), ctypes.byref(written), None) or written.value != len(data):
            self.disconnect_client()
            raise OSError("Dolly Link pipe write failed")

    def receive(self) -> bytes:
        if self.handle is None or not self.connected:
            return b""
        avail = wt.DWORD()
        if not self.api.PeekNamedPipe(self.handle, None, 0, None, ctypes.byref(avail), None):
            self.disconnect_client()
            raise OSError("Dolly Link client disconnected")
        if not avail.value:
            return b""
        buf = ctypes.create_string_buffer(min(avail.value, MAX_FRAME_BYTES + 8))
        got = wt.DWORD()
        if not self.api.ReadFile(self.handle, buf, len(buf), ctypes.byref(got), None):
            err = ctypes.get_last_error()
            if err == _ERROR_NO_DATA:
                return b""
            self.disconnect_client()
            raise OSError("Dolly Link pipe read failed")
        return buf.raw[:got.value]

    def disconnect_client(self) -> None:
        if self.handle is not None and self.connected:
            self.api.DisconnectNamedPipe(self.handle)
        self.connected = False

    def close(self) -> None:
        if self.handle is not None:
            if self.connected:
                self.api.DisconnectNamedPipe(self.handle)
            self.api.CloseHandle(self.handle)
            self.handle = None
        self.connected = False


class NamedPipeClient:
    """Nonblocking Windows Named Pipe client (mirrors the Blender add-on side)."""

    def __init__(self, pipe_name: str = DEFAULT_PIPE_NAME) -> None:
        if sys.platform != "win32":
            raise OSError("Dolly Link Named Pipe client requires Windows")
        self.pipe_name = pipe_name
        self.api = _kernel32()
        self.handle = self.api.CreateFileW(pipe_name, 0xC0000000, 0, None, 3, 0, None)
        if self.handle == _INVALID_HANDLE_VALUE:
            self.handle = None
            raise ctypes.WinError(ctypes.get_last_error())
        mode = wt.DWORD(_PIPE_READMODE_BYTE | _PIPE_NOWAIT)
        if not self.api.SetNamedPipeHandleState(self.handle, ctypes.byref(mode), None, None):
            err = ctypes.WinError(ctypes.get_last_error())
            self.close()
            raise err

    def send(self, data: bytes) -> None:
        if self.handle is None:
            raise OSError("Dolly Link client closed")
        buf = ctypes.create_string_buffer(data)
        written = wt.DWORD()
        if not self.api.WriteFile(self.handle, buf, len(data), ctypes.byref(written), None) or written.value != len(data):
            raise OSError("Dolly Link client write failed")

    def receive(self) -> bytes:
        if self.handle is None:
            raise OSError("Dolly Link client closed")
        avail = wt.DWORD()
        if not self.api.PeekNamedPipe(self.handle, None, 0, None, ctypes.byref(avail), None):
            raise OSError("Dolly Link server closed")
        if not avail.value:
            return b""
        buf = ctypes.create_string_buffer(min(avail.value, MAX_FRAME_BYTES + 8))
        got = wt.DWORD()
        if not self.api.ReadFile(self.handle, buf, len(buf), ctypes.byref(got), None):
            err = ctypes.get_last_error()
            if err == _ERROR_NO_DATA:
                return b""
            raise OSError("Dolly Link client read failed")
        return buf.raw[:got.value]

    def close(self) -> None:
        if self.handle is not None:
            self.api.CloseHandle(self.handle)
            self.handle = None


# -- Bidirectional host service ------------------------------------------------

class DollyLinkHost:
    """Background Named Pipe host owned by the Dolly desktop application."""

    def __init__(
        self,
        *,
        pipe_name: str = DEFAULT_PIPE_NAME,
        app_version: str = "",
        snapshot_provider: Callable[[], dict[str, Any]] | None = None,
        on_camera: Callable[[dict[str, Any]], None] | None = None,
        on_timeline: Callable[[dict[str, Any]], None] | None = None,
        on_light: Callable[[dict[str, Any]], None] | None = None,
        on_pose: Callable[[dict[str, Any]], None] | None = None,
        on_status: Callable[[str], None] | None = None,
    ) -> None:
        self.pipe_name = pipe_name
        self.app_version = app_version
        self._snapshot_provider = snapshot_provider
        self._on_camera = on_camera
        self._on_timeline = on_timeline
        self._on_light = on_light
        self._on_pose = on_pose
        self._on_status = on_status

        self.sync_camera = True
        self.sync_timeline = True
        self.sync_lights = True
        self.sync_poses = True

        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._server: NamedPipeServer | None = None
        self._outbox: list[bytes] = []
        self._state = "stopped"
        self._peer_info: dict[str, Any] = {}
        self._seq = 0

    @property
    def state(self) -> str:
        with self._lock:
            return self._state

    @property
    def running(self) -> bool:
        return self._thread is not None and self._thread.is_alive()

    @property
    def peer_info(self) -> dict[str, Any]:
        with self._lock:
            return dict(self._peer_info)

    def _set_state(self, state: str) -> None:
        with self._lock:
            changed = self._state != state
            self._state = state
        if changed and self._on_status is not None:
            try:
                self._on_status(state)
            except Exception:
                LOG.debug("Dolly Link status callback error", exc_info=True)

    def start(self) -> None:
        if self.running:
            return
        self._stop.clear()
        self._server = NamedPipeServer(self.pipe_name)
        self._set_state("listening")
        self._thread = threading.Thread(target=self._run, name="dolly-link-host", daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=2.0)
            self._thread = None
        if self._server is not None:
            self._server.close()
            self._server = None
        with self._lock:
            self._outbox.clear()
            self._peer_info.clear()
        self._set_state("stopped")

    def enqueue(self, opcode: int, payload: Mapping[str, Any]) -> bool:
        with self._lock:
            if self._state != "connected":
                return False
            self._seq += 1
            msg = dict(payload)
            msg.setdefault("seq", self._seq)
            msg.setdefault("origin", "dolly")
            self._outbox.append(encode_frame(opcode, msg))
            if len(self._outbox) > 64:
                del self._outbox[:-64]
            return True

    def push_snapshot(self) -> bool:
        if self._snapshot_provider is None:
            return False
        snap = self._snapshot_provider()
        return self.enqueue(OP_SNAPSHOT, snap)

    def push_camera(self, pos: tuple[float, float, float], angles: tuple[float, float, float], fov: float) -> bool:
        if not self.sync_camera:
            return False
        return self.enqueue(OP_CAMERA, {
            "position": [float(pos[0]), float(pos[1]), float(pos[2])],
            "angles": [float(angles[0]), float(angles[1]), float(angles[2])],
            "fov": float(fov),
            "blender_location": list(source_pos_to_blender(pos)),
            "blender_rotation_xyz": list(source_camera_to_blender(angles)),
            "focal_mm": round(fov_to_focal_mm(fov), 3),
        })

    def push_timeline(self, time_s: float, fps: float = 60.0, playing: bool = False) -> bool:
        if not self.sync_timeline:
            return False
        rate = max(1.0, float(fps or 60.0))
        return self.enqueue(OP_TIMELINE, {
            "time_s": max(0.0, float(time_s)),
            "frame": int(round(max(0.0, float(time_s)) * rate)),
            "fps": rate,
            "playing": bool(playing),
        })

    def _handle_frame(self, opcode: int, payload: dict[str, Any]) -> None:
        if opcode == OP_HELLO:
            with self._lock:
                self._peer_info = dict(payload)
            self._set_state("connected")
            ready_msg = {
                "v": PROTOCOL_VERSION,
                "app": "deadlock-dolly",
                "version": self.app_version,
            }
            if self._server is not None and self._server.connected:
                self._server.send(encode_frame(OP_READY, ready_msg))
                if self._snapshot_provider is not None:
                    self._server.send(encode_frame(OP_SNAPSHOT, self._snapshot_provider()))
        elif opcode == OP_PING:
            if self._server is not None and self._server.connected:
                self._server.send(encode_frame(OP_PONG, {"t": time.time()}))
        elif opcode == OP_BYE:
            if self._server is not None:
                self._server.disconnect_client()
            with self._lock:
                self._peer_info.clear()
            self._set_state("listening")
        elif opcode == OP_CAMERA and self.sync_camera and self._on_camera is not None:
            self._on_camera(payload)
        elif opcode == OP_TIMELINE and self.sync_timeline and self._on_timeline is not None:
            self._on_timeline(payload)
        elif opcode == OP_LIGHT and self.sync_lights and self._on_light is not None:
            self._on_light(payload)
        elif opcode == OP_POSE and self.sync_poses and self._on_pose is not None:
            self._on_pose(payload)

    def _run(self) -> None:
        reader = FrameReader()
        while not self._stop.is_set() and self._server is not None:
            try:
                if not self._server.connected:
                    if not self._server.poll_connect():
                        self._stop.wait(0.05)
                        continue
                    reader = FrameReader()
                    self._set_state("connected")
                raw = self._server.receive()
                if raw:
                    for opcode, payload in reader.feed(raw):
                        self._handle_frame(opcode, payload)
                pending: list[bytes] = []
                with self._lock:
                    if self._outbox:
                        pending = self._outbox
                        self._outbox = []
                for frame_bytes in pending:
                    self._server.send(frame_bytes)
                self._stop.wait(0.015)
            except OSError:
                with self._lock:
                    self._outbox.clear()
                    self._peer_info.clear()
                if self._server is not None:
                    self._server.disconnect_client()
                if not self._stop.is_set():
                    self._set_state("listening")
                    self._stop.wait(0.1)
            except Exception:
                LOG.debug("Dolly Link host frame error", exc_info=True)
                self._stop.wait(0.05)


# -- Blender add-on packager ---------------------------------------------------

def blender_addon_source_dir() -> Path:
    """Return the repository path to ``addons/blender/dolly_link``."""
    return Path(__file__).resolve().parent.parent / "addons" / "blender" / "dolly_link"


def export_blender_addon_zip(destination: str | Path, *, source_dir: str | Path | None = None) -> Path:
    """Package the MIT ``dolly_link`` Blender add-on into a 1-click installable ``.zip``."""
    src = Path(source_dir) if source_dir is not None else blender_addon_source_dir()
    init_file = src / "__init__.py"
    if not init_file.is_file():
        raise FileNotFoundError(f"Blender add-on source not found: {init_file}")
    dest = Path(destination)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(dest, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for item in sorted(src.rglob("*")):
            if not item.is_file() or "__pycache__" in item.parts or item.suffix == ".pyc":
                continue
            arcname = Path("dolly_link") / item.relative_to(src)
            zf.write(item, arcname.as_posix())
    return dest


__all__ = [
    "DEFAULT_PIPE_NAME",
    "DollyLinkHost",
    "FrameReader",
    "INCHES_TO_METERS",
    "MAX_FRAME_BYTES",
    "METERS_TO_INCHES",
    "NamedPipeClient",
    "NamedPipeServer",
    "OP_BYE",
    "OP_CAMERA",
    "OP_HELLO",
    "OP_LIGHT",
    "OP_PING",
    "OP_PONG",
    "OP_POSE",
    "OP_READY",
    "OP_SNAPSHOT",
    "OP_TIMELINE",
    "PROTOCOL_VERSION",
    "SENSOR_WIDTH_MM",
    "blender_addon_source_dir",
    "blender_camera_to_source",
    "blender_pos_to_source",
    "build_scene_snapshot",
    "encode_frame",
    "export_blender_addon_zip",
    "focal_mm_to_fov",
    "fov_to_focal_mm",
    "source_camera_to_blender",
    "source_pos_to_blender",
]
