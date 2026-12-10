"""Optional video/ReShade transport; camera and editor payloads stay independent."""
from __future__ import annotations

import math
import ntpath
import struct

from . import shutter

ABI = 3
MAPPING_BYTES = 12288
STATUS_OFFSET = 8192
COMMAND = struct.Struct("<8s6I4I2048s2048s2048s")
STATUS = struct.Struct("<8s10I3Q2I768s768s768s2Q")
VIDEO_STATES = ("idle", "starting", "recording", "finalizing", "completed", "cancelled", "failed")
COMMANDS = {"start_video": 1, "stop_video": 2, "cancel_video": 3,
            "configure_reshade": 4, "disable_reshade": 5, "toggle_reshade": 6,
            "start_source_audio": 7, "stop_source_audio": 8, "silence_ui": 9}
# Encoder values match native dolly::video::Encoder.
ENCODERS = ("media_foundation", "ffmpeg")
# Codec values match native dolly::video::Codec. libx264/libx265 require a GPL
# FFmpeg build; the LGPL build documents which entries are actually present.
CODECS = ("auto", "h264_nvenc", "hevc_nvenc", "h264_mf", "libx264", "libx265",
          "h264_qsv", "hevc_qsv", "h264_amf", "hevc_amf", "lossless")


def _path(value: str, required: bool = False) -> bytes:
    if not isinstance(value, str) or any(ord(c) < 32 for c in value):
        raise ValueError("Media path must be text without control characters")
    if required and not value:
        raise ValueError("Choose a media path")
    # The native consumer is always Windows; drive-relative paths are unsafe.
    if value and (not ntpath.isabs(value) or not ntpath.splitdrive(value)[0]):
        raise ValueError("Choose an absolute Windows media path")
    encoded = value.encode("utf-16-le")
    if len(encoded) >= 2048:
        raise ValueError("Media path is too long (maximum 1,023 UTF-16 characters)")
    return encoded + b"\0\0"


# Which plate a recording pass produces, for native passes that differ per plate
# (weather, lens effects). Index = native video::Plate; 0 is an older editor.
PLATES = ("unspecified", "color", "world", "players", "effects_black", "effects_white", "depth")


def pack_command(sequence, command, *, path="", config_path="", fps=60, bitrate=20000000,
                 encoder=0, codec=0, quality=0, preset=0, ffmpeg_path="", fixed_step=False,
                 depth=False, depth_exr=False, shot_only=False, white_clear=False, max_frames=0, camera_track=False,
                 camera_only=False, plate="unspecified", clean_world_plate=False,
                 shutter_samples=1, shutter_angle_deg=180.0):
    if type(sequence) is not int or not 0 < sequence <= 0xfffffffe or sequence & 1:
        raise ValueError("Invalid media command sequence")
    if command not in COMMANDS:
        raise ValueError("Unknown media command")
    if type(max_frames) is not int or not 0 <= max_frames <= 65535:
        raise ValueError("Video frame limit must be an integer between 0 and 65535")
    if max_frames and command != "start_video":
        raise ValueError("A frame limit applies only to starting a video")
    if type(fps) is not int or fps not in (30, 60, 120, 300, 600):
        raise ValueError("Choose 30, 60, 120, 300 or 600 video FPS")
    if type(bitrate) is not int or not 1000000 <= bitrate <= 80000000:
        raise ValueError("Video bitrate must be between 1 and 80 Mbps")
    if type(encoder) is not int or encoder not in range(len(ENCODERS)):
        raise ValueError("Unknown video encoder")
    if type(codec) is not int or codec not in range(len(CODECS)):
        raise ValueError("Unknown video codec")
    if type(quality) is not int or not 0 <= quality <= 63:
        raise ValueError("Video quality must be between 0 and 63")
    if type(preset) is not int or not 0 <= preset <= 15:
        raise ValueError("Video preset must be between 0 and 15")
    if type(fixed_step) is not bool:
        raise ValueError("Fixed-step recording must be a boolean")
    if type(depth) is not bool:
        raise ValueError("Depth recording must be a boolean")
    if type(depth_exr) is not bool:
        raise ValueError("Depth EXR recording must be a boolean")
    if depth_exr and not depth:
        raise ValueError("The depth EXR sequence requires the depth master")
    if type(shot_only) is not bool:
        raise ValueError("Shot-only recording must be a boolean")
    if type(white_clear) is not bool:
        raise ValueError("The white matte background must be a boolean")
    if type(camera_only) is not bool:
        raise ValueError("Camera-only capture must be on or off")
    if camera_only and (command != "start_video" or not fixed_step or not shot_only
                        or not camera_track or not max_frames or depth or depth_exr
                        or white_clear or encoder != 0 or codec != 0
                        or not str(path).lower().endswith(".json")):
        raise ValueError("Camera-only capture requires a bounded fixed-step camera shot and .json output")
    needs_ffmpeg = command == "start_video" and encoder == 1
    if codec == len(CODECS) - 1 and path and not str(path).lower().endswith(".mkv"):
        raise ValueError("Lossless video requires a .mkv destination")
    # Reserved bit 0: fixed-step export. Bit 1: paired depth master (.mov).
    # Bit 2: also write the float EXR sequence. Bit 3: capture only frames
    # with a replay time so layered takes stay aligned. Bit 4: force a white
    # clear for the matte pass. Bits 16..31: hard admission limit (0 unlimited).
    # Bit 5 requests camera metadata; bit 6 requests camera-only capture.
    # Older native builds reject an unsupported camera flag or nonzero limit.
    if type(camera_track) is not bool:
        raise ValueError("Camera track must be on or off")
    if plate not in PLATES:
        raise ValueError("Unknown recording plate")
    if type(clean_world_plate) is not bool:
        raise ValueError("Clean World plate must be a boolean")
    if type(shutter_samples) is not int or shutter_samples not in shutter.SAMPLES:
        raise ValueError("Motion blur samples must be 1, 4, 8, 16 or 32")
    if (isinstance(shutter_angle_deg, bool) or not isinstance(shutter_angle_deg, (int, float))
            or not math.isfinite(shutter_angle_deg) or shutter_angle_deg not in shutter.ANGLES):
        raise ValueError("Shutter angle must be 90, 180 or 360 degrees")
    if shutter_samples > 1 and (command != "start_video" or not fixed_step or camera_only):
        raise ValueError("Motion blur requires a fixed-step video recording")
    # Bits 11..13: motion blur samples code; 14..15: shutter angle code (B-18).
    # Without motion blur the angle code is forced to 0, so a remembered UI
    # angle never changes the bytes of a no-blur command.
    blur = 0
    if shutter_samples > 1:
        blur = (shutter.samples_code(shutter_samples) << 11
                | shutter.angle_code(shutter_angle_deg) << 14)
    # Bits 7..9: the plate this pass records (PLATES index).
    # Bit 10: exclude lens rain and ReShade on the World plate.
    reserved = ((1 if fixed_step else 0) | (2 if depth else 0) | (4 if depth_exr else 0)
                | (8 if shot_only else 0) | (16 if white_clear else 0) | (32 if camera_track else 0)
                | (64 if camera_only else 0) | (PLATES.index(plate) << 7)
                | (1024 if clean_world_plate else 0) | blur | (max_frames << 16))
    return COMMAND.pack(b"DLYMED01", sequence, ABI, COMMANDS[command], fps, bitrate,
                        reserved,
                        encoder, codec, quality, preset,
                        _path(path, command in ("start_video", "configure_reshade", "start_source_audio")),
                        _path(config_path, command == "configure_reshade"),
                        _path(ffmpeg_path, needs_ffmpeg))


def _text(data):
    text = data.decode("utf-16-le", errors="replace")
    return text.split("\0", 1)[0]


def unpack_status(data):
    if len(data) != STATUS.size:
        raise ValueError("Wrong media status size")
    if not any(data):
        return {"available": False, "state": "idle", "ack": 0, "reshade": {"state": 0, "open": False}}
    fields = STATUS.unpack(data)
    (magic, seq, abi, ack, command_error, video_state, fps, width, height,
     reshade_state, reshade_open, written, dropped, duration, video_error,
     reshade_error, video_message, reshade_message, command_message,
     video_first_qpc, qpc_frequency) = fields
    if (magic != b"DLYMDS01" or abi != ABI or seq & 1 or video_state >= len(VIDEO_STATES)
            or reshade_open not in (0, 1) or fps not in (0, 30, 60, 120, 300, 600)
            or width > 16384 or height > 16384):
        raise ValueError("Media status does not match this Dolly build")
    return {"available": True, "ack": ack, "command_error": command_error,
            "command_message": _text(command_message), "state": VIDEO_STATES[video_state],
            "fps": fps, "width": width, "height": height, "frames_written": written,
            "frames_dropped": dropped, "duration_100ns": duration,
            "duration": duration / 10000000, "error_code": video_error,
            "video_first_qpc": video_first_qpc, "qpc_frequency": qpc_frequency,
            "error": _text(video_message),
            "reshade": {"state": reshade_state, "open": bool(reshade_open),
                        "error_code": reshade_error, "message": _text(reshade_message)}}
