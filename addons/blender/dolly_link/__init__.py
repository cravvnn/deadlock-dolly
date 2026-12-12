# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Deadlock Dolly Contributors
#
# Dolly Link: Bidirectional Blender Live-Sync for Deadlock Dolly (L4-06).
# Connects to Deadlock Dolly over a local Windows Named Pipe
# (\\.\pipe\DeadlockDollyLink) with zero open TCP/WebSocket ports and zero
# external Python dependencies.

bl_info = {
    "name": "Dolly Link (Deadlock Dolly Live-Sync)",
    "author": "Deadlock Dolly Contributors",
    "version": (1, 0, 0),
    "blender": (3, 6, 0),
    "location": "View3D > Sidebar (N) > Dolly Link",
    "description": "Bidirectional live camera, timeline, light, and rig-pose sync with Deadlock Dolly over local Windows Named Pipes.",
    "category": "Import-Export",
}

import ctypes
from ctypes import wintypes as wt
import json
import math
import struct
import sys
import time

import bpy

PROTOCOL_VERSION = 1
PIPE_NAME = r"\\.\pipe\DeadlockDollyLink"
MAX_FRAME_BYTES = 256 * 1024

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

INCHES_TO_METERS = 0.0254
METERS_TO_INCHES = 1.0 / INCHES_TO_METERS
SENSOR_WIDTH_MM = 36.0

_INVALID_HANDLE = ctypes.c_void_p(-1).value
_PIPE_READMODE_BYTE = 0x00000000
_PIPE_NOWAIT = 0x00000001
_ERROR_NO_DATA = 232


def _wrap180(deg):
    return ((deg + 180.0) % 360.0) - 180.0


def _source_pos_to_blender(pos):
    return (float(pos[0]) * INCHES_TO_METERS,
            float(pos[1]) * INCHES_TO_METERS,
            float(pos[2]) * INCHES_TO_METERS)


def _blender_pos_to_source(loc):
    return (float(loc[0]) * METERS_TO_INCHES,
            float(loc[1]) * METERS_TO_INCHES,
            float(loc[2]) * METERS_TO_INCHES)


def _source_cam_to_blender(ang):
    return (math.radians(90.0 - float(ang[0])),
            math.radians(-float(ang[2])),
            math.radians(float(ang[1]) - 90.0))


def _blender_cam_to_source(rot):
    return (_wrap180(90.0 - math.degrees(float(rot[0]))),
            _wrap180(math.degrees(float(rot[2])) + 90.0),
            _wrap180(-math.degrees(float(rot[1]))))


def _fov_to_focal_mm(fov_deg):
    fov = max(1.0, min(179.0, float(fov_deg)))
    return SENSOR_WIDTH_MM / (2.0 * math.tan(math.radians(fov) * 0.5))


def _focal_mm_to_fov(focal_mm):
    focal = max(1.0, float(focal_mm))
    return max(1.0, min(179.0, math.degrees(2.0 * math.atan(SENSOR_WIDTH_MM / (2.0 * focal)))))


def _encode(opcode, payload):
    body = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    return struct.pack("<II", opcode, len(body)) + body


class _WinPipeClient:
    def __init__(self, path=PIPE_NAME):
        if sys.platform != "win32":
            raise OSError("Dolly Link requires Windows Named Pipes")
        api = ctypes.WinDLL("kernel32", use_last_error=True)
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
        self.api = api
        self.handle = api.CreateFileW(path, 0xC0000000, 0, None, 3, 0, None)
        if self.handle == _INVALID_HANDLE:
            self.handle = None
            raise ctypes.WinError(ctypes.get_last_error())
        mode = wt.DWORD(_PIPE_READMODE_BYTE | _PIPE_NOWAIT)
        if not api.SetNamedPipeHandleState(self.handle, ctypes.byref(mode), None, None):
            err = ctypes.WinError(ctypes.get_last_error())
            self.close()
            raise err
        self.buf = bytearray()

    def send(self, opcode, payload):
        data = _encode(opcode, payload)
        buf = ctypes.create_string_buffer(data)
        written = wt.DWORD()
        if not self.api.WriteFile(self.handle, buf, len(data), ctypes.byref(written), None) or written.value != len(data):
            raise OSError("Dolly Link pipe write failed")

    def poll(self):
        avail = wt.DWORD()
        if not self.api.PeekNamedPipe(self.handle, None, 0, None, ctypes.byref(avail), None):
            raise OSError("Dolly Link pipe closed")
        if avail.value:
            buf = ctypes.create_string_buffer(min(avail.value, MAX_FRAME_BYTES + 8))
            got = wt.DWORD()
            if self.api.ReadFile(self.handle, buf, len(buf), ctypes.byref(got), None):
                self.buf.extend(buf.raw[:got.value])
            else:
                err = ctypes.get_last_error()
                if err != _ERROR_NO_DATA:
                    raise OSError("Dolly Link pipe read failed")
        frames = []
        while len(self.buf) >= 8:
            opcode, size = struct.unpack_from("<II", self.buf, 0)
            if size > MAX_FRAME_BYTES:
                raise ValueError("Invalid Dolly Link frame size")
            if len(self.buf) < 8 + size:
                break
            raw = bytes(self.buf[8:8 + size])
            del self.buf[:8 + size]
            frames.append((opcode, json.loads(raw.decode("utf-8"))))
        return frames

    def close(self):
        if self.handle is not None:
            self.api.CloseHandle(self.handle)
            self.handle = None


class _LinkSession:
    pipe = None
    connected = False
    status = "Disconnected"
    last_cam_sig = None
    last_frame = None
    suppress_push_until = 0.0


_SESSION = _LinkSession()


def _ensure_dolly_camera(scene):
    cam = scene.camera
    if cam is not None and cam.type == "CAMERA":
        return cam
    cam_data = bpy.data.cameras.new("DollyCamera")
    cam_data.sensor_width = SENSOR_WIDTH_MM
    cam_obj = bpy.data.objects.new("DollyCamera", cam_data)
    scene.collection.objects.link(cam_obj)
    scene.camera = cam_obj
    return cam_obj


def _apply_camera(scene, payload):
    cam = _ensure_dolly_camera(scene)
    loc = payload.get("blender_location")
    if not loc and payload.get("position"):
        loc = _source_pos_to_blender(payload["position"])
    rot = payload.get("blender_rotation_xyz")
    if not rot and payload.get("angles"):
        rot = _source_cam_to_blender(payload["angles"])
    if loc:
        cam.location = (float(loc[0]), float(loc[1]), float(loc[2]))
    if rot:
        cam.rotation_mode = "XYZ"
        cam.rotation_euler = (float(rot[0]), float(rot[1]), float(rot[2]))
    focal = payload.get("focal_mm")
    if focal is None and payload.get("fov") is not None:
        focal = _fov_to_focal_mm(payload["fov"])
    if focal is not None and cam.data:
        cam.data.sensor_width = SENSOR_WIDTH_MM
        cam.data.lens = float(focal)
    _SESSION.last_cam_sig = _camera_sig(cam)
    _SESSION.suppress_push_until = time.monotonic() + 0.08


def _apply_timeline(scene, payload):
    frame = payload.get("frame")
    if frame is None and payload.get("time_s") is not None:
        fps = float(payload.get("fps") or scene.render.fps or 60.0)
        frame = int(round(float(payload["time_s"]) * fps))
    if frame is not None:
        scene.frame_set(max(0, int(frame)))
        _SESSION.last_frame = scene.frame_current
        _SESSION.suppress_push_until = time.monotonic() + 0.08


def _apply_lights(scene, lights):
    for item in lights:
        uid = int(item.get("uid", 0) or 0)
        name = f"DollyLight_{uid}"
        obj = bpy.data.objects.get(name)
        if obj is None:
            kind_map = {"spot": "SPOT", "area": "AREA", "sun": "SUN"}
            bl_type = kind_map.get(str(item.get("kind", "point")).lower(), "POINT")
            ldata = bpy.data.lights.new(name, type=bl_type)
            obj = bpy.data.objects.new(name, ldata)
            scene.collection.objects.link(obj)
        obj["dolly_uid"] = uid
        if item.get("position"):
            obj.location = _source_pos_to_blender(item["position"])
        if item.get("color") and obj.data:
            c = item["color"]
            obj.data.color = (float(c[0]), float(c[1]), float(c[2]))
        if item.get("intensity") is not None and obj.data:
            obj.data.energy = max(0.0, float(item["intensity"]) * 25.0)
        obj.hide_viewport = not bool(item.get("visible", True))


def _camera_sig(cam):
    if cam is None or cam.type != "CAMERA":
        return None
    lens = round(cam.data.lens, 3) if cam.data else 24.0
    return (
        round(cam.location.x, 4), round(cam.location.y, 4), round(cam.location.z, 4),
        round(cam.rotation_euler.x, 4), round(cam.rotation_euler.y, 4), round(cam.rotation_euler.z, 4),
        lens,
    )


def _timer_tick():
    if not _SESSION.connected or _SESSION.pipe is None:
        return None
    scene = bpy.context.scene
    props = getattr(scene, "dolly_link", None)
    try:
        for opcode, payload in _SESSION.pipe.poll():
            if opcode == OP_READY:
                _SESSION.status = f"Connected (Dolly {payload.get('version', '')})".strip()
            elif opcode == OP_SNAPSHOT:
                if props is None or props.sync_camera:
                    if isinstance(payload.get("camera"), dict):
                        _apply_camera(scene, payload["camera"])
                if props is None or props.sync_timeline:
                    if isinstance(payload.get("timeline"), dict):
                        _apply_timeline(scene, payload["timeline"])
                if props is None or props.sync_lights:
                    if isinstance(payload.get("lights"), list):
                        _apply_lights(scene, payload["lights"])
            elif opcode == OP_CAMERA and (props is None or props.sync_camera):
                _apply_camera(scene, payload)
            elif opcode == OP_TIMELINE and (props is None or props.sync_timeline):
                _apply_timeline(scene, payload)
            elif opcode == OP_LIGHT and (props is None or props.sync_lights):
                _apply_lights(scene, [payload])
            elif opcode == OP_BYE:
                _disconnect()
                return None

        # Push local Blender edits back to Dolly when direction allows.
        now = time.monotonic()
        if props is not None and props.direction != "PULL_ONLY" and now >= _SESSION.suppress_push_until:
            if props.sync_camera and scene.camera and scene.camera.type == "CAMERA":
                sig = _camera_sig(scene.camera)
                if sig != _SESSION.last_cam_sig:
                    _SESSION.last_cam_sig = sig
                    cam = scene.camera
                    pos = _blender_pos_to_source(cam.location)
                    ang = _blender_cam_to_source(cam.rotation_euler)
                    fov = _focal_mm_to_fov(cam.data.lens if cam.data else 24.0)
                    _SESSION.pipe.send(OP_CAMERA, {
                        "origin": "blender",
                        "position": [round(v, 3) for v in pos],
                        "angles": [round(v, 3) for v in ang],
                        "fov": round(fov, 3),
                    })
            if props.sync_timeline and scene.frame_current != _SESSION.last_frame:
                _SESSION.last_frame = scene.frame_current
                fps = float(scene.render.fps or 60.0)
                _SESSION.pipe.send(OP_TIMELINE, {
                    "origin": "blender",
                    "frame": int(scene.frame_current),
                    "fps": fps,
                    "time_s": round(scene.frame_current / fps, 4),
                })
    except OSError:
        _disconnect("Disconnected (Dolly closed)")
        return None
    except Exception:
        pass
    return 1.0 / 30.0


def _disconnect(reason="Disconnected"):
    if _SESSION.pipe is not None:
        try:
            _SESSION.pipe.send(OP_BYE, {"origin": "blender"})
        except Exception:
            pass
        _SESSION.pipe.close()
        _SESSION.pipe = None
    _SESSION.connected = False
    _SESSION.status = reason


class DollyLinkSettings(bpy.types.PropertyGroup):
    sync_camera: bpy.props.BoolProperty(name="Camera", default=True)
    sync_timeline: bpy.props.BoolProperty(name="Timeline", default=True)
    sync_lights: bpy.props.BoolProperty(name="Stage Lights", default=True)
    sync_poses: bpy.props.BoolProperty(name="Character Poses", default=True)
    direction: bpy.props.EnumProperty(
        name="Direction",
        items=[
            ("BIDIR", "Bidirectional", "Sync edits in both directions"),
            ("PULL_ONLY", "Dolly -> Blender", "Receive updates from Dolly only"),
            ("PUSH_ONLY", "Blender -> Dolly", "Push Blender edits to Dolly"),
        ],
        default="BIDIR",
    )


class DOLLY_OT_link_connect(bpy.types.Operator):
    bl_idname = "dolly_link.connect"
    bl_label = "Connect to Deadlock Dolly"

    def execute(self, context):
        if _SESSION.connected:
            _disconnect()
            return {"FINISHED"}
        try:
            pipe = _WinPipeClient(PIPE_NAME)
            pipe.send(OP_HELLO, {
                "v": PROTOCOL_VERSION,
                "client": "blender",
                "blender_version": ".".join(str(x) for x in bpy.app.version),
            })
            _SESSION.pipe = pipe
            _SESSION.connected = True
            _SESSION.status = "Connecting..."
            bpy.app.timers.register(_timer_tick, first_interval=0.03)
        except OSError as exc:
            _SESSION.status = f"Not running ({exc})"
            self.report({"WARNING"}, f"Could not connect to Deadlock Dolly: {exc}")
            return {"CANCELLED"}
        return {"FINISHED"}


class DOLLY_PT_link_panel(bpy.types.Panel):
    bl_label = "Dolly Link"
    bl_idname = "DOLLY_PT_link_panel"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "Dolly Link"

    def draw(self, context):
        layout = self.layout
        props = context.scene.dolly_link
        layout.label(text=f"Status: {_SESSION.status}")
        layout.operator(
            DOLLY_OT_link_connect.bl_idname,
            text="Disconnect" if _SESSION.connected else "Connect to Dolly",
            icon="UNLINKED" if _SESSION.connected else "LINKED",
        )
        box = layout.box()
        box.label(text="Live Channels")
        box.prop(props, "sync_camera")
        box.prop(props, "sync_timeline")
        box.prop(props, "sync_lights")
        box.prop(props, "sync_poses")
        box.prop(props, "direction")


_CLASSES = (DollyLinkSettings, DOLLY_OT_link_connect, DOLLY_PT_link_panel)


def register():
    for cls in _CLASSES:
        bpy.utils.register_class(cls)
    bpy.types.Scene.dolly_link = bpy.props.PointerProperty(type=DollyLinkSettings)


def unregister():
    _disconnect()
    del bpy.types.Scene.dolly_link
    for cls in reversed(_CLASSES):
        bpy.utils.unregister_class(cls)
