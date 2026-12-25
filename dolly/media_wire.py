"""Optional video/ReShade/AOV transport; camera and editor payloads stay independent."""
from __future__ import annotations

import math
import ntpath
import struct

from . import shutter

ABI = 3
MAPPING_BYTES = 12288
STATUS_OFFSET = 8192
AOV_OFFSET = 6192
AOV_ABI = 1
AOV_STATUS_OFFSET = 10624
AOV_STATUS_ABI = 1

COMMAND = struct.Struct("<8s6I4I2048s2048s2048s")
AOV_COMMAND = struct.Struct("<8s6IfI8I952s")
STATUS = struct.Struct("<8s10I3Q2I768s768s768s2Q")
AOV_STATUS = struct.Struct("<8s10I5Q2f8I384s")

VIDEO_STATES = ("idle", "starting", "recording", "finalizing", "completed", "cancelled", "failed")
COMMANDS = {"start_video": 1, "stop_video": 2, "cancel_video": 3,
            "configure_reshade": 4, "disable_reshade": 5, "toggle_reshade": 6,
            "start_source_audio": 7, "stop_source_audio": 8, "silence_ui": 9,
            "probe_hdr_tap": 10}
ENCODERS = ("media_foundation", "ffmpeg")
CODECS = ("auto", "h264_nvenc", "hevc_nvenc", "h264_mf", "libx264", "libx265",
          "h264_qsv", "hevc_qsv", "h264_amf", "hevc_amf", "lossless")

AOV_BEAUTY_HDR = 1 << 0
AOV_PLAYERS_HDR = 1 << 1
AOV_NORMAL_WS = 1 << 2
AOV_NORMAL_DEPTH = 1 << 3
AOV_EMISSION = 1 << 4
AOV_SHADOWS = 1 << 5
AOV_DEPTH_EXR_ZIP = 1 << 6
AOV_MULTIPART = 1 << 7
AOV_CRYPTO_HERO = 1 << 8
AOV_CRYPTO_OBJECT = 1 << 9
AOV_CRYPTO_MATERIAL = 1 << 10
AOV_CRYPTO_ANY = AOV_CRYPTO_HERO | AOV_CRYPTO_OBJECT | AOV_CRYPTO_MATERIAL
AOV_MASK_ALL = 0x7FF

AOV_FLAG_REQUIRE_HDR_PROOF = 1 << 0
AOV_FLAG_WRITE_EXPOSURE_META = 1 << 1
AOV_FLAG_TILED_EXR = 1 << 2
AOV_FLAG_DECODE_NORMAL_WS = 1 << 3
AOV_FLAG_PROBE_ONLY = 1 << 4
AOV_FLAG_LINEAR_SHUTTER = 1 << 5
AOV_FLAG_CENTERED_SHUTTER = 1 << 6
AOV_FLAG_PRE_TONEMAP_POST_FX = 1 << 7
AOV_FLAGS_ALL = 0xFF

AOV_TAP_MODES = ("auto", "tap_a", "tap_b")
AOV_COMPRESSIONS = ("none", "zip", "zips", "piz")
AOV_TAP_STATES = ("idle", "armed", "tap_a_ready", "tap_b_ready", "missed", "failed_proof")
AOV_TAP_POINTS = ("none", "tap_a", "tap_b")


def _path(value: str, required: bool = False, max_bytes: int = 2048) -> bytes:
    if not isinstance(value, str) or any(ord(c) < 32 for c in value):
        raise ValueError("Media path must be text without control characters")
    if required and not value:
        raise ValueError("Choose a media path")
    if value and (not ntpath.isabs(value) or not ntpath.splitdrive(value)[0]):
        raise ValueError("Choose an absolute Windows media path")
    encoded = value.encode("utf-16-le")
    if len(encoded) >= max_bytes:
        raise ValueError(f"Media path is too long (maximum {max_bytes // 2 - 1} UTF-16 characters)")
    return encoded + b"\0\0"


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
    blur = 0
    if shutter_samples > 1:
        blur = (shutter.samples_code(shutter_samples) << 11
                | shutter.angle_code(shutter_angle_deg) << 14)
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


def pack_aov_command(sequence, *, aov_mask=0, flags=AOV_FLAG_REQUIRE_HDR_PROOF,
                     tap_mode="auto", compression="zip", exposure_scale=0.0,
                     tile_size=0, shutter_profile=0, odt_mode=0, lut_shaper=0,
                     crypto_ranks=0, aov_dir=""):
    if type(sequence) is not int or not 0 < sequence <= 0xfffffffe or sequence & 1:
        raise ValueError("Invalid AOV command sequence")
    if type(aov_mask) is not int or aov_mask < 0 or (aov_mask & ~AOV_MASK_ALL):
        raise ValueError("Invalid AOV mask")
    if type(flags) is not int or flags < 0 or (flags & ~AOV_FLAGS_ALL):
        raise ValueError("Invalid AOV flags")
    if isinstance(tap_mode, str):
        if tap_mode not in AOV_TAP_MODES:
            raise ValueError("Unknown HDR tap mode")
        tap_code = AOV_TAP_MODES.index(tap_mode)
    elif type(tap_mode) is int and 0 <= tap_mode < len(AOV_TAP_MODES):
        tap_code = tap_mode
    else:
        raise ValueError("Unknown HDR tap mode")
    if isinstance(compression, str):
        if compression not in AOV_COMPRESSIONS:
            raise ValueError("Unknown EXR compression")
        comp_code = AOV_COMPRESSIONS.index(compression)
    elif type(compression) is int and 0 <= compression < len(AOV_COMPRESSIONS):
        comp_code = compression
    else:
        raise ValueError("Unknown EXR compression")
    if isinstance(exposure_scale, bool) or not isinstance(exposure_scale, (int, float)) or not math.isfinite(exposure_scale) or exposure_scale < 0.0:
        raise ValueError("Exposure scale must be a non-negative finite number")
    if type(tile_size) is not int or tile_size not in (0, 32, 64, 128, 256):
        raise ValueError("EXR tile size must be 0, 32, 64, 128 or 256")
    if isinstance(shutter_profile, str):
        if shutter_profile not in shutter.PROFILES:
            raise ValueError("Unknown shutter profile")
        prof_code = shutter.PROFILES.index(shutter_profile)
    elif type(shutter_profile) is int and 0 <= shutter_profile <= 2:
        prof_code = shutter_profile
    else:
        raise ValueError("Unknown shutter profile")
    if isinstance(odt_mode, str):
        if odt_mode not in shutter.ODT_MODES:
            raise ValueError("Unknown ODT mode")
        odt_code = shutter.ODT_MODES.index(odt_mode)
    elif type(odt_mode) is int and 0 <= odt_mode <= 3:
        odt_code = odt_mode
    else:
        raise ValueError("Unknown ODT mode")
    if isinstance(lut_shaper, str):
        if lut_shaper not in shutter.LUT_SHAPERS:
            raise ValueError("Unknown LUT shaper")
        shaper_code = shutter.LUT_SHAPERS.index(lut_shaper)
    elif type(lut_shaper) is int and 0 <= lut_shaper <= 2:
        shaper_code = lut_shaper
    else:
        raise ValueError("Unknown LUT shaper")
    if type(crypto_ranks) is not int or crypto_ranks not in (0, 6):
        raise ValueError("Cryptomatte ranks must be 0 or 6")
    needs_dir = bool(aov_mask) and not bool(flags & AOV_FLAG_PROBE_ONLY)
    return AOV_COMMAND.pack(
        b"DLYAOV01", sequence, AOV_ABI, aov_mask, flags, tap_code, comp_code,
        float(exposure_scale), tile_size,
        prof_code, odt_code, shaper_code, crypto_ranks, 0, 0, 0, 0,
        _path(str(aov_dir) if aov_dir else "", required=needs_dir, max_bytes=952),
    )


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


def unpack_aov_status(data):
    if len(data) != AOV_STATUS.size:
        raise ValueError("Wrong AOV status size")
    if not any(data):
        return {"available": False, "tap_state": "idle", "proven_hdr": False}
    fields = AOV_STATUS.unpack(data)
    (magic, seq, abi, tap_state, tap_w, tap_h, tap_fmt, tap_point, proven_hdr,
     has_non_finite, hooks_installed, tap_a_count, tap_b_count, scene_draws,
     exr_written, exr_failed, max_lum, frac_gt1, *rest) = fields
    message = rest[-1]
    if (magic != b"DLYAOS01" or abi != AOV_STATUS_ABI or (seq & 1)
            or tap_state >= len(AOV_TAP_STATES) or tap_point >= len(AOV_TAP_POINTS)):
        raise ValueError("AOV status does not match this Dolly build")
    return {
        "available": True,
        "sequence": seq,
        "tap_state": AOV_TAP_STATES[tap_state],
        "tap_width": tap_w,
        "tap_height": tap_h,
        "tap_format": tap_fmt,
        "tap_point": AOV_TAP_POINTS[tap_point],
        "proven_hdr": bool(proven_hdr),
        "has_non_finite": bool(has_non_finite),
        "hooks_installed": bool(hooks_installed),
        "tap_a_count": tap_a_count,
        "tap_b_count": tap_b_count,
        "scene_color_draws": scene_draws,
        "exr_frames_written": exr_written,
        "exr_frames_failed": exr_failed,
        "max_luminance": max_lum,
        "fraction_gt_one": frac_gt1,
        "crypto_unique_ids": int(rest[0]),
        "crypto_overflow": bool(rest[1]),
        "shutter_linear_active": bool(rest[2]),
        "optical_patched_cbvs": int(rest[3]),
        "message": _text(message),
    }
