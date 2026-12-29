"""Commands for the optional native recorder and ReShade runtime."""
from __future__ import annotations

import ctypes
import mmap
import os
import struct
from copy import deepcopy

from . import media_wire as wire
from .native_errors import NativeBridgeError


def _clone_media_status(status: dict) -> dict:
    """Fast isolated copy for unpacked media status (flat primitives + reshade sub-dict)."""
    copied = dict(status)
    reshade = copied.get("reshade")
    if isinstance(reshade, dict):
        copied["reshade"] = dict(reshade)
    return copied


class MediaTransport:
    def _init_media(self):
        self._media_mapping = None
        self._media_sequence = 0
        self._optical_still_sequence = 0
        self._media_last_command = ""
        self._source_audio_recording = False
        self._media_last = {"available": False, "state": "idle", "ack": 0,
                            "reshade": {"state": 0, "open": False}}
        self._media_aov_last = {"available": False, "tap_state": "idle", "proven_hdr": False}

    def _media_atomic(self, offset, value=None):
        if self._atomic32 is None:
            if value is None:
                return struct.unpack_from("<I", self._media_mapping, offset)[0]
            struct.pack_into("<I", self._media_mapping, offset, value)
        else:
            slot = ctypes.c_int32.from_buffer(self._media_mapping, offset)
            if value is None:
                return self._read32(ctypes.byref(slot), 0, 0) & 0xffffffff
            self._atomic32(ctypes.byref(slot), ctypes.c_int32(value))

    def _ensure_media(self):
        self._check_open()
        if self._media_mapping is not None:
            return
        name = "Local\\DeadlockDollyNative_" + self.token + ".media"
        if self._mapping_factory is None:
            if os.name != "nt":
                raise NativeBridgeError("Video and ReShade require Windows")
            mapping = mmap.mmap(-1, wire.MAPPING_BYTES, tagname=name, access=mmap.ACCESS_WRITE)
        else:
            mapping = self._mapping_factory(name, wire.MAPPING_BYTES)
        try:
            if len(mapping) != wire.MAPPING_BYTES:
                raise NativeBridgeError("Unexpected media mapping size")
            mapping[:] = b"\0" * wire.MAPPING_BYTES
        except BaseException:
            close = getattr(mapping, "close", None)
            if close:
                close()
            raise
        self._media_mapping = mapping

    def media_status(self):
        with self._lock:
            if self._media_mapping is None or self._closed:
                return _clone_media_status(self._media_last)
            for _ in range(3):
                before = self._media_atomic(wire.STATUS_OFFSET + 8)
                if before & 1:
                    continue
                data = bytes(self._media_mapping[wire.STATUS_OFFSET:wire.STATUS_OFFSET + wire.STATUS.size])
                if before == self._media_atomic(wire.STATUS_OFFSET + 8):
                    try:
                        self._media_last = wire.unpack_status(data)
                        return _clone_media_status(self._media_last)
                    except ValueError as exc:
                        raise NativeBridgeError(str(exc)) from exc
            # A transient concurrent publication must not interrupt a recording.
            return _clone_media_status(self._media_last)

    def video_status(self):
        return self.media_status()

    def media_aov_status(self):
        default = {"available": False, "tap_state": "idle", "proven_hdr": False}
        with self._lock:
            if self._media_mapping is None or self._closed:
                return dict(getattr(self, "_media_aov_last", default))
            for _ in range(3):
                before = self._media_atomic(wire.AOV_STATUS_OFFSET + 8)
                if before & 1:
                    continue
                data = bytes(
                    self._media_mapping[wire.AOV_STATUS_OFFSET:wire.AOV_STATUS_OFFSET + wire.AOV_STATUS.size]
                )
                if before == self._media_atomic(wire.AOV_STATUS_OFFSET + 8):
                    try:
                        self._media_aov_last = wire.unpack_aov_status(data)
                        return dict(self._media_aov_last)
                    except ValueError as exc:
                        raise NativeBridgeError(str(exc)) from exc
            return dict(getattr(self, "_media_aov_last", default))

    def _media_command(self, command, *, wait=True, timeout=5, required=True, aov=None, **options):
        with self._operations:
            with self._lock:
                self._ensure_media()
                seq = self._media_sequence + 2
                if seq > 0xfffffffe:
                    seq = 2
                packet = wire.pack_command(seq, command, **options)
                aov_packet = wire.pack_aov_command(seq, **aov) if aov is not None else None
                self._media_atomic(8, seq - 1)
                self._media_mapping[:8] = packet[:8]
                self._media_mapping[12:len(packet)] = packet[12:]
                if aov_packet is not None:
                    self._media_mapping[wire.AOV_OFFSET:wire.AOV_OFFSET + len(aov_packet)] = aov_packet
                else:
                    self._media_mapping[wire.AOV_OFFSET:wire.AOV_OFFSET + wire.AOV_COMMAND.size] = (
                        b"\0" * wire.AOV_COMMAND.size
                    )
                self._media_atomic(8, seq)
                self._media_sequence = seq
                self._media_last_command = command
            if not wait:
                return None
            deadline = self._clock() + timeout
            while self._clock() < deadline:
                self._check_open()
                status = self.media_status()
                if status.get("ack") == seq:
                    if status.get("command_error"):
                        raise NativeBridgeError(status.get("command_message") or "Native media command was rejected")
                    return status
                self._check_game()
                self._sleep(.02)
            if not required:
                return None
            raise NativeBridgeError("Native media did not acknowledge the request. Reconnect with the complete matching Dolly build.")

    def start_video(self, path, *, fps=60, bitrate=20000000, encoder=0, codec=0,
                    quality=0, preset=0, ffmpeg_path="", fixed_step=False, depth=False,
                    depth_exr=False, shot_only=False, white_clear=False, max_frames=0, camera_track=False,
                    camera_only=False, plate="unspecified", clean_world_plate=False,
                    shutter_samples=1, shutter_angle_deg=180.0, aov=None):
        blur = ({"shutter_samples": shutter_samples, "shutter_angle_deg": shutter_angle_deg}
                if shutter_samples != 1 else {})
        return self._media_command("start_video", path=str(path), fps=fps, bitrate=bitrate,
                                   encoder=encoder, codec=codec, quality=quality,
                                   preset=preset, ffmpeg_path=str(ffmpeg_path) if ffmpeg_path else "",
                                   fixed_step=bool(fixed_step), depth=bool(depth),
                                   depth_exr=bool(depth_exr), shot_only=bool(shot_only),
                                   white_clear=bool(white_clear), max_frames=max_frames, camera_track=camera_track,
                                   camera_only=camera_only, plate=plate,
                                   clean_world_plate=bool(clean_world_plate), aov=aov, **blur)

    def probe_hdr_tap(self, enabled: bool = True, *, tap_mode: str = "auto",
                      require_hdr_proof: bool = True, timeout: float = 5.0):
        flags = wire.AOV_FLAG_PROBE_ONLY | (wire.AOV_FLAG_REQUIRE_HDR_PROOF if require_hdr_proof else 0)
        aov = {
            "aov_mask": wire.AOV_BEAUTY_HDR if enabled else 0,
            "flags": flags,
            "tap_mode": tap_mode,
        }
        return self._media_command("probe_hdr_tap", timeout=timeout, aov=aov)

    def stop_video(self, cancel=False):
        if type(cancel) is not bool:
            raise ValueError("Video cancel must be a boolean")
        return self._media_command("cancel_video" if cancel else "stop_video")

    def configure_optical_still(self, config):
        """Seqlocked write of DLYOPT01 into Media SHM free tail (+7216, 0 B growth)."""
        from . import optical_still_wire as owire
        with self._lock:
            self._ensure_media()
            seq = int(getattr(self, "_optical_still_sequence", 0)) + 2
            if seq > 0xFFFFFFFE:
                seq = 2
            packet = owire.pack_optical_still(config, sequence=seq)
            base = owire.WIRE_OFFSET
            self._media_atomic(base + 8, seq - 1)
            self._media_mapping[base:base + 8] = packet[:8]
            self._media_mapping[base + 12:base + len(packet)] = packet[12:]
            self._media_atomic(base + 8, seq)
            self._optical_still_sequence = seq
            return seq

    def clear_optical_still(self):
        from . import optical_still_wire as owire
        return self.configure_optical_still(owire.OpticalStillConfig())

    def configure_reshade(self, dll_path, config_path):
        return self._media_command("configure_reshade", path=str(dll_path), config_path=str(config_path))

    def disable_reshade(self):
        return self._media_command("disable_reshade")

    def toggle_reshade(self):
        return self._media_command("toggle_reshade")

    def start_source_audio(self, csv_path):
        status = self._media_command("start_source_audio", path=str(csv_path))
        self._source_audio_recording = True
        return status

    def stop_source_audio(self):
        status = self._media_command("stop_source_audio")
        self._source_audio_recording = False
        return status

    def silence_ui(self, timeout=0.25):
        try:
            return self._media_command("silence_ui", timeout=timeout, required=False) is not None
        except Exception:
            return False

    def _close_media(self):
        with self._operations:
            self._finish_media_and_unmap()

    def _media_game_exited(self):
        exited = getattr(self, "_game_exited", None)
        return exited is not None and bool(exited())

    def _finish_media_and_unmap(self):
        import logging
        if self._media_mapping is None:
            return
        try:
            if self._media_game_exited():
                logging.getLogger(__name__).warning("Deadlock exited; skipped native media finalization.")
                return
            state = self.media_status()
            unconfirmed_audio = (self._media_last_command == "start_source_audio"
                                 and state.get("ack") != self._media_sequence)
            unconfirmed_start = (self._media_last_command == "start_video"
                                 and state.get("ack") != self._media_sequence)
            if self._source_audio_recording or unconfirmed_audio:
                try:
                    self.stop_source_audio()
                except (RuntimeError, OSError, ValueError):
                    logging.getLogger(__name__).exception("Could not finish source audio before disconnect")
            if state.get("state") in ("starting", "recording", "finalizing") or unconfirmed_start:
                try:
                    self.stop_video()
                    deadline = self._clock() + 10
                    while self._clock() < deadline:
                        if self.media_status().get("state") not in ("starting", "recording", "finalizing"):
                            break
                        if self._media_game_exited():
                            break
                        self._sleep(.05)
                    else:
                        logging.getLogger(__name__).warning("Video is still finalizing; keep Deadlock open until the output is complete.")
                except (RuntimeError, OSError, ValueError):
                    logging.getLogger(__name__).exception("Could not finish video before disconnect")
            if state.get("reshade", {}).get("state"):
                self.disable_reshade()
        except (RuntimeError, OSError, ValueError):
            logging.getLogger(__name__).exception("Could not finish native media before disconnect; game heartbeat recovery will request finalization")
        finally:
            with self._lock:
                mapping, self._media_mapping = self._media_mapping, None
                close = getattr(mapping, "close", None)
                if close:
                    close()
