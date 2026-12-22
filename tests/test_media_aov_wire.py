"""Wire ABI and transport tests for DLYAOV01 / DLYAOS01 (Pillar 1 W1-1)."""
from __future__ import annotations

import struct
import unittest
from pathlib import Path
from types import SimpleNamespace

from dolly import media_wire as wire
from dolly.media_transport import MediaTransport

ROOT = Path(__file__).resolve().parents[1]
MEDIA_HEADER = ROOT / "native" / "include" / "dolly_media.hpp"


class _FakeMapping:
    def __init__(self, size: int):
        self.buf = bytearray(size)
        self.closed = False

    def read(self, offset: int, size: int) -> bytes:
        return bytes(self.buf[offset:offset + size])

    def write(self, offset: int, data: bytes) -> None:
        self.buf[offset:offset + len(data)] = data

    def close(self) -> None:
        self.closed = True


class _FakeBridge(MediaTransport):
    def __init__(self):
        import threading
        self._lock = threading.Lock()
        self._operations = threading.Lock()
        self._closed = False
        self._atomic32 = None
        self._mapping_factory = None
        self._media_mapping = bytearray(wire.MAPPING_BYTES)
        self._media_sequence = 0
        self._media_last_command = ""
        self._source_audio_recording = False
        self._media_last = {"available": False, "state": "idle", "ack": 0,
                            "reshade": {"state": 0, "open": False}}
        self._media_aov_last = {"available": False, "tap_state": "idle", "proven_hdr": False}
        self._clock_val = 0.0
        self._on_write = None

    def _clock(self):
        self._clock_val += 0.01
        return self._clock_val

    def _sleep(self, _dt):
        pass

    def _check_open(self):
        pass

    def _check_game(self):
        pass

    def _media_atomic(self, offset, value=None):
        result = super()._media_atomic(offset, value)
        if offset == 8 and value is not None and (value & 1) == 0 and self._on_write is not None:
            self._on_write(self._media_mapping, bytes(self._media_mapping[:wire.COMMAND.size]))
        return result


class MediaAovWireTests(unittest.TestCase):
    def test_abi_layout_matches_native_header(self):
        self.assertEqual(wire.COMMAND.size, 6192)
        self.assertEqual(wire.AOV_OFFSET, 6192)
        self.assertEqual(wire.AOV_COMMAND.size, 1024)
        self.assertLessEqual(wire.AOV_OFFSET + wire.AOV_COMMAND.size, wire.STATUS_OFFSET)
        self.assertEqual(wire.STATUS_OFFSET, 8192)
        self.assertEqual(wire.AOV_STATUS_OFFSET, 10624)
        self.assertEqual(wire.AOV_STATUS.size, 512)
        self.assertLessEqual(wire.AOV_STATUS_OFFSET + wire.AOV_STATUS.size, wire.MAPPING_BYTES)

        header = MEDIA_HEADER.read_text(encoding="utf-8")
        self.assertIn(f"kMediaAovOffset = {wire.AOV_OFFSET};", header)
        self.assertIn(f"kMediaAovStatusOffset = {wire.AOV_STATUS_OFFSET};", header)
        self.assertIn(f"kMediaAovAbi = {wire.AOV_ABI};", header)
        self.assertIn("kMediaAovStatusAbi = 1;", header)
        media_cpp = (ROOT / "native" / "src" / "dolly_media_win.cpp").read_text(encoding="utf-8")
        self.assertIn("case 10:", media_cpp)

    def test_pack_aov_command_round_trip(self):
        raw = wire.pack_aov_command(
            4,
            aov_mask=wire.AOV_BEAUTY_HDR | wire.AOV_NORMAL_WS | wire.AOV_MULTIPART,
            flags=wire.AOV_FLAG_DECODE_NORMAL_WS | wire.AOV_FLAG_WRITE_EXPOSURE_META,
            tap_mode="tap_b",
            compression="piz",
            exposure_scale=1.5,
            tile_size=64,
            aov_dir=r"C:\renders\shot01\aov",
        )
        self.assertEqual(len(raw), 1024)
        fields = wire.AOV_COMMAND.unpack(raw)
        self.assertEqual(fields[0], b"DLYAOV01")
        self.assertEqual(fields[1], 4)
        self.assertEqual(fields[2], wire.AOV_ABI)
        self.assertEqual(fields[3], wire.AOV_BEAUTY_HDR | wire.AOV_NORMAL_WS | wire.AOV_MULTIPART)
        self.assertEqual(fields[4], wire.AOV_FLAG_DECODE_NORMAL_WS | wire.AOV_FLAG_WRITE_EXPOSURE_META)
        self.assertEqual(fields[5], wire.AOV_TAP_MODES.index("tap_b"))
        self.assertEqual(fields[6], wire.AOV_COMPRESSIONS.index("piz"))
        self.assertAlmostEqual(fields[7], 1.5, places=5)
        self.assertEqual(fields[8], 64)
        path_text = fields[-1].decode("utf-16-le").split("\0", 1)[0]
        self.assertEqual(path_text, r"C:\renders\shot01\aov")

    def test_pack_aov_command_validation(self):
        with self.assertRaises(ValueError):
            wire.pack_aov_command(3, aov_mask=wire.AOV_BEAUTY_HDR, aov_dir=r"C:\out")
        with self.assertRaises(ValueError):
            wire.pack_aov_command(2, aov_mask=0x8000, aov_dir=r"C:\out")
        with self.assertRaises(ValueError):
            wire.pack_aov_command(2, aov_mask=wire.AOV_BEAUTY_HDR, flags=0x8000, aov_dir=r"C:\out")
        with self.assertRaises(ValueError):
            wire.pack_aov_command(2, aov_mask=wire.AOV_BEAUTY_HDR, tap_mode="bogus", aov_dir=r"C:\out")
        with self.assertRaises(ValueError):
            wire.pack_aov_command(2, aov_mask=wire.AOV_BEAUTY_HDR, compression="dwaa", aov_dir=r"C:\out")
        with self.assertRaises(ValueError):
            wire.pack_aov_command(2, aov_mask=wire.AOV_BEAUTY_HDR, tile_size=48, aov_dir=r"C:\out")
        with self.assertRaises(ValueError):
            wire.pack_aov_command(2, aov_mask=wire.AOV_BEAUTY_HDR, aov_dir=r"relative\path")
        with self.assertRaises(ValueError):
            wire.pack_aov_command(2, aov_mask=wire.AOV_BEAUTY_HDR, aov_dir="")
        # Probe-only does not require aov_dir.
        probe = wire.pack_aov_command(
            2, aov_mask=wire.AOV_BEAUTY_HDR, flags=wire.AOV_FLAG_PROBE_ONLY, aov_dir=""
        )
        self.assertEqual(len(probe), 1024)

    def test_unpack_aov_status_round_trip(self):
        self.assertEqual(
            wire.unpack_aov_status(bytes(wire.AOV_STATUS.size)),
            {"available": False, "tap_state": "idle", "proven_hdr": False},
        )
        msg = "HDR tap ready".encode("utf-16-le").ljust(384, b"\0")
        raw = wire.AOV_STATUS.pack(
            b"DLYAOS01", 6, wire.AOV_STATUS_ABI,
            2,            # tap_a_ready
            1920, 1080,   # width, height
            10,           # DXGI_FORMAT_R16G16B16A16_FLOAT
            1,            # tap_a
            1,            # proven_hdr
            0,            # has_non_finite
            1,            # hooks_installed
            12, 0, 84,    # tap_a_count, tap_b_count, scene_draws
            42, 0,        # exr_written, exr_failed
            14.25, 0.18,  # max_luminance, fraction_gt_one
            0, 0, 0, 0, 0, 0, 0, 0,
            msg,
        )
        parsed = wire.unpack_aov_status(raw)
        self.assertTrue(parsed["available"])
        self.assertEqual(parsed["sequence"], 6)
        self.assertEqual(parsed["tap_state"], "tap_a_ready")
        self.assertEqual(parsed["tap_width"], 1920)
        self.assertEqual(parsed["tap_height"], 1080)
        self.assertEqual(parsed["tap_format"], 10)
        self.assertEqual(parsed["tap_point"], "tap_a")
        self.assertTrue(parsed["proven_hdr"])
        self.assertFalse(parsed["has_non_finite"])
        self.assertTrue(parsed["hooks_installed"])
        self.assertEqual(parsed["exr_frames_written"], 42)
        self.assertAlmostEqual(parsed["max_luminance"], 14.25, places=4)
        self.assertAlmostEqual(parsed["fraction_gt_one"], 0.18, places=4)
        self.assertEqual(parsed["message"], "HDR tap ready")

    def test_transport_probe_and_start_video_write_aov_block(self):
        bridge = _FakeBridge()

        def auto_ack(mapping, cmd_data):
            seq = struct.unpack_from("<I", cmd_data, 8)[0]
            # Write minimal valid DLYMDS01 status with ack=seq
            status_raw = wire.STATUS.pack(
                b"DLYMDS01", seq, wire.ABI, seq, 0, 0, 60, 1920, 1080,
                0, 0, 0, 0, 0, 0, 0,
                b"\0" * 512, b"\0" * 512, b"\0" * 512, 0, 0,
            )
            mapping[wire.STATUS_OFFSET:wire.STATUS_OFFSET + len(status_raw)] = status_raw
            aov_raw = wire.AOV_STATUS.pack(
                b"DLYAOS01", seq, wire.AOV_STATUS_ABI,
                2, 1920, 1080, 10, 1, 1, 0, 1, 1, 0, 10, 0, 0, 6.5, 0.05,
                *([0] * 8),
                b"Tap A HDR".decode("ascii").encode("utf-16-le").ljust(384, b"\0"),
            )
            mapping[wire.AOV_STATUS_OFFSET:wire.AOV_STATUS_OFFSET + len(aov_raw)] = aov_raw

        bridge._on_write = auto_ack
        status = bridge.probe_hdr_tap(True, tap_mode="auto", require_hdr_proof=True)
        self.assertEqual(status["ack"], 2)

        written_aov = bytes(bridge._media_mapping[wire.AOV_OFFSET:wire.AOV_OFFSET + wire.AOV_COMMAND.size])
        aov_fields = wire.AOV_COMMAND.unpack(written_aov)
        self.assertEqual(aov_fields[0], b"DLYAOV01")
        self.assertEqual(aov_fields[1], 2)
        self.assertEqual(aov_fields[3], wire.AOV_BEAUTY_HDR)
        self.assertEqual(aov_fields[4], wire.AOV_FLAG_PROBE_ONLY | wire.AOV_FLAG_REQUIRE_HDR_PROOF)

        aov_status = bridge.media_aov_status()
        self.assertTrue(aov_status["available"])
        self.assertTrue(aov_status["proven_hdr"])
        self.assertEqual(aov_status["tap_state"], "tap_a_ready")

        # Transient odd seqlock sequence must return the last good AOV status, not reset to idle.
        struct.pack_into("<I", bridge._media_mapping, wire.AOV_STATUS_OFFSET + 8, 3)
        cached = bridge.media_aov_status()
        self.assertTrue(cached["available"])
        self.assertTrue(cached["proven_hdr"])
        self.assertEqual(cached["tap_state"], "tap_a_ready")

        # Starting a regular video without aov clears the DLYAOV01 block to zeros.
        bridge.start_video(r"C:\out\take.mp4", fps=60)
        cleared_aov = bytes(bridge._media_mapping[wire.AOV_OFFSET:wire.AOV_OFFSET + wire.AOV_COMMAND.size])
        self.assertEqual(cleared_aov, bytes(wire.AOV_COMMAND.size))


if __name__ == "__main__":
    unittest.main()
