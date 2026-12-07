"""Unit tests for pure-UDP Live Link Face OSC decoding, FACS mapping,
One-Euro smoothing, neutral calibration, RDP decimation, and character preview
cache refresh."""
from __future__ import annotations

from pathlib import Path
import socket
import struct
import tempfile
import time
import unittest

from dolly import anim_timeline, face_capture as fc, vpk_thumbnails


def _build_osc_bundle(messages: list[bytes]) -> bytes:
    buf = bytearray(b"#bundle\x00" + b"\x00" * 8)
    for msg in messages:
        buf.extend(struct.pack(">i", len(msg)))
        buf.extend(msg)
    return bytes(buf)


class LiveLinkFaceOscTests(unittest.TestCase):
    def test_encode_decode_single_and_bundle_messages(self):
        m1 = fc.encode_osc_message("/jawOpen", 0.625)
        m2 = fc.encode_osc_message("/blendshape/mouthSmileLeft", 0.5)
        m3 = fc.encode_osc_message("/W", 0, 0.9)  # eyeBlinkLeft
        bundle = _build_osc_bundle([m1, m2, m3])
        decoded = fc.decode_osc_packet(bundle)
        self.assertEqual(len(decoded), 3)
        bs, he = fc.parse_livelink_osc_messages(decoded)
        self.assertAlmostEqual(bs["jawOpen"], 0.625, places=3)
        self.assertAlmostEqual(bs["mouthSmileLeft"], 0.5, places=3)
        self.assertAlmostEqual(bs["eyeBlinkLeft"], 0.9, places=3)
        self.assertEqual(he, {})

    def test_packed_61_float_livelink_payload_maps_to_rig_pose_and_facs24(self):
        vec = [0.0] * 61
        vec[fc.ARKIT_52.index("jawOpen")] = 0.8
        vec[fc.ARKIT_52.index("mouthSmileLeft")] = 0.9
        vec[fc.ARKIT_52.index("mouthSmileRight")] = 0.3
        vec[fc.ARKIT_52.index("eyeBlinkLeft")] = 1.0
        vec[fc.ARKIT_52.index("eyeBlinkRight")] = 0.0
        vec[fc.ARKIT_52.index("noseSneerLeft")] = 0.6
        vec[fc.ARKIT_52.index("tongueOut")] = 0.5
        vec[52] = 0.35   # headYaw radians (~20 deg)
        vec[53] = -0.25  # headPitch radians (~-14.3 deg)
        pkt = fc.encode_osc_message("/LiveLink", "iPhone", *vec)
        bs, he = fc.parse_livelink_osc_messages(fc.decode_osc_packet(pkt))
        pose = fc.arkit_to_rig_pose(bs, he, deadzone=0.0)
        self.assertEqual(pose["face"]["jaw"], 80)
        self.assertEqual(pose["face"]["smile"], 60)
        self.assertEqual(pose["face"]["blink"], 50)
        self.assertEqual(pose["face_expr"]["sneer"], 60)
        self.assertEqual(pose["face_expr"]["tongue"], 50)
        self.assertAlmostEqual(pose["controls"]["head_yaw"], 20.05, places=1)
        self.assertAlmostEqual(pose["controls"]["head_pitch"], -14.32, places=1)

        facs = fc.arkit_to_facs24(bs)
        self.assertEqual(len(facs), 24)
        self.assertAlmostEqual(facs["eyeClosed"][0], 1.0)
        self.assertAlmostEqual(facs["eyeClosed"][1], 0.0)
        # Native dolly_rig_morphs.cpp sign: +1 = wide/lid raiser, -1 = closed.
        self.assertAlmostEqual(facs["eyeClosedAndLidRaiser"][0], -1.0)
        self.assertAlmostEqual(facs["eyeClosedAndLidRaiser"][1], 0.0)
        self.assertAlmostEqual(facs["lipCornerPuller"][0], 0.9)
        self.assertAlmostEqual(facs["lipCornerPuller"][1], 0.3)
        self.assertAlmostEqual(facs["jawOpen"], 0.8)

    def test_hrt_small_degree_angles_do_not_whiplash_as_radians(self):
        # FaceCap /HRT sends degrees; 1.5 deg near center must stay 1.5 deg, not ~86 deg!
        pkt = fc.encode_osc_message("/HRT", -1.2, 1.5, 0.0)
        bs, he = fc.parse_livelink_osc_messages(fc.decode_osc_packet(pkt))
        pose = fc.arkit_to_rig_pose(bs, he, deadzone=0.0)
        self.assertAlmostEqual(pose["controls"]["head_yaw"], 1.5, places=2)
        self.assertAlmostEqual(pose["controls"]["head_pitch"], -1.2, places=2)

    def test_malformed_packets_rejected_cleanly(self):
        for bad in (b"", b"not-osc", b"/bad\x00\x00\x00\x00,f\x00\x00\x01", b"#bundle\x00\x00\x00"):
            with self.assertRaises(ValueError):
                fc.decode_osc_packet(bad)

    def test_one_euro_filter_smooths_jitter_and_tracks_fast_step(self):
        flt = fc.OneEuroFilter(min_cutoff=1.2, beta=0.1)
        vals = [flt.filter(0.5 + (0.04 if i % 2 else -0.04), i * (1.0 / 60.0)) for i in range(20)]
        spread = max(vals[-6:]) - min(vals[-6:])
        self.assertLess(spread, 0.04)
        # Fast blink step responds quickly.
        stepped = [flt.filter(1.0, (20 + i) * (1.0 / 60.0)) for i in range(6)]
        self.assertGreater(stepped[-1], 0.80)

    def test_neutral_calibration_and_udp_loopback_recording(self):
        rx = fc.LiveLinkFaceReceiver(fc.FaceCaptureConfig(host="127.0.0.1", port=0, deadzone=0.0))
        port = rx.start()
        try:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                # Baseline with resting slight smile = 0.25
                sock.sendto(fc.encode_osc_message("/mouthSmileLeft", 0.25), ("127.0.0.1", port))
                sock.sendto(fc.encode_osc_message("/mouthSmileRight", 0.25), ("127.0.0.1", port))
                time.sleep(0.08)
                rx.calibrate_neutral()
                rx.start_recording()
                # Resting smile should now read ~0; jaw peaks at 0.9 then returns to 0.
                for i in range(15):
                    jaw = 0.9 if 5 <= i <= 9 else 0.0
                    pkt = _build_osc_bundle([
                        fc.encode_osc_message("/mouthSmileLeft", 0.25),
                        fc.encode_osc_message("/mouthSmileRight", 0.25),
                        fc.encode_osc_message("/jawOpen", jaw),
                    ])
                    sock.sendto(pkt, ("127.0.0.1", port))
                    time.sleep(0.015)
                time.sleep(0.06)
                samples = rx.stop_recording()
                pose, _facs, stats = rx.snapshot()
            finally:
                sock.close()
        finally:
            rx.stop()

        self.assertTrue(stats.calibrated)
        self.assertGreaterEqual(stats.packets_received, 10)
        self.assertLessEqual(abs(pose["face"]["smile"]), 5)
        self.assertGreater(len(samples), 4)
        # Decimate & record into Anim timeline.
        timeline, written = fc.record_face_take_to_timeline({}, uid=7, samples=samples, epsilon=4.0)
        self.assertGreaterEqual(written, 2)
        self.assertLess(written, len(samples))
        self.assertEqual(len(timeline["poses"]), written)

    def test_rdp_decimation_keeps_blink_peak_and_drops_flat_midpoints(self):
        samples = []
        for i in range(31):
            t = i * 0.05
            blink = 100 if i == 15 else 0
            samples.append((t, {"controls": {}, "face": {"blink": blink}, "face_expr": {}}))
        reduced = fc.decimate_face_frames(samples, epsilon=2.0, min_dt=0.04)
        self.assertLess(len(reduced), 10)
        self.assertTrue(any(p["face"]["blink"] == 100 for _t, p in reduced))

    def test_livelink_binary_v6_length_prefixed_and_fixed_uuid_variants(self):
        # Variant 1: Official iOS Live Link Face (4-byte length-prefixed device_id)
        pkt_ios = fc.encode_livelink_binary_packet(
            {"jawOpen": 0.85, "mouthSmileLeft": 0.7, "mouthSmileRight": 0.5, "eyeBlinkLeft": 1.0},
            {"headYaw": 0.35, "headPitch": -0.2},
            subject="AndrewPhone",
            device_id="12345678-1234-1234-1234-1234567890AB",
            version=6,
            length_prefixed_device_id=True,
        )
        bs, he, proto = fc.decode_face_datagram(pkt_ios)
        self.assertEqual(proto, "LiveLink (AndrewPhone)")
        self.assertAlmostEqual(bs["jawOpen"], 0.85, places=3)
        self.assertAlmostEqual(bs["eyeBlinkLeft"], 1.0, places=3)
        self.assertAlmostEqual(he["headYaw"], 20.05, places=1)
        self.assertAlmostEqual(he["headPitch"], -11.46, places=1)

        # Variant 2: PyLiveLinkFace fixed 37-byte $UUID
        pkt_py = fc.encode_livelink_binary_packet(
            {"jawOpen": 0.45, "tongueOut": 0.9},
            {"headYaw": -0.15},
            subject="iPhone",
            device_id="$00000000-0000-0000-0000-000000000000",
            version=6,
            length_prefixed_device_id=False,
        )
        bs2, he2, proto2 = fc.decode_face_datagram(pkt_py)
        self.assertEqual(proto2, "LiveLink (iPhone)")
        self.assertAlmostEqual(bs2["jawOpen"], 0.45, places=3)
        self.assertAlmostEqual(bs2["tongueOut"], 0.9, places=3)
        self.assertAlmostEqual(he2["headYaw"], -8.59, places=1)

    def test_udp_loopback_livelink_binary_and_shutdown_all_receivers(self):
        rx = fc.LiveLinkFaceReceiver(fc.FaceCaptureConfig(host="127.0.0.1", port=0, deadzone=0.0))
        port = rx.start()
        try:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                # Send an unrecognized packet first to verify drop diagnostics.
                sock.sendto(b"\xde\xad\xbe\xefhello", ("127.0.0.1", port))
                # Send official Live Link binary packets.
                pkt = fc.encode_livelink_binary_packet(
                    {"jawOpen": 0.75, "mouthSmileLeft": 0.8, "mouthSmileRight": 0.8},
                    {"headYaw": 0.25},
                    subject="iPhone",
                )
                for _ in range(5):
                    sock.sendto(pkt, ("127.0.0.1", port))
                    time.sleep(0.015)
                time.sleep(0.06)
                pose, _facs, stats = rx.snapshot()
            finally:
                sock.close()
        finally:
            fc.shutdown_all_receivers()

        self.assertIsNone(rx._sock)
        self.assertEqual(stats.packets_dropped, 1)
        self.assertTrue(stats.last_drop_preview.startswith("de ad be ef"))
        self.assertGreaterEqual(stats.packets_received, 3)
        self.assertEqual(stats.last_protocol, "LiveLink (iPhone)")
        self.assertGreaterEqual(pose["face"]["jaw"], 60)
        self.assertGreater(pose["controls"]["head_yaw"], 10.0)

    def test_local_lan_ipv4_addresses_returns_valid_list(self):
        ips = fc.local_lan_ipv4_addresses()
        self.assertTrue(ips)
        self.assertTrue(all(isinstance(ip, str) and "." in ip for ip in ips))


class RefreshCharacterPreviewsTests(unittest.TestCase):
    def test_refresh_clears_character_tiles_preserves_lights_and_portraits_and_writes_stamp(self):
        with tempfile.TemporaryDirectory() as tmp:
            cache = Path(tmp)
            thumbs = cache / "thumbs"
            lights = thumbs / "lights"
            portraits = thumbs / "portraits"
            lights.mkdir(parents=True)
            portraits.mkdir(parents=True)

            hero_model = "models/heroes_staging/haze/haze.vmdl"
            prop_model = "models/props/crate_01.vmdl"
            hero_tile = vpk_thumbnails.thumbnail_path(hero_model, cache)
            prop_tile = vpk_thumbnails.thumbnail_path(prop_model, cache)
            light_tile = lights / "spot.png"
            portrait_tile = vpk_thumbnails.portrait_thumbnail_path(hero_model, cache)

            for path in (hero_tile, prop_tile, light_tile, portrait_tile):
                path.write_bytes(b"\x89PNG\r\n\x1a\nfake")

            removed, queued = vpk_thumbnails.refresh_character_thumbnails(cache_dir=cache)
            self.assertEqual(removed, 1)
            self.assertEqual(queued, 0)
            self.assertFalse(hero_tile.exists())
            self.assertTrue(prop_tile.exists())
            self.assertTrue(light_tile.exists())
            self.assertTrue(portrait_tile.exists())
            self.assertTrue((thumbs / vpk_thumbnails.THUMB_REFRESH_NAME).is_file())

    def test_refresh_reads_catalog_cache_and_clears_modded_character_rows(self):
        from dolly import vpk_models
        with tempfile.TemporaryDirectory() as tmp:
            cache = Path(tmp)
            thumbs = cache / "thumbs"
            thumbs.mkdir(parents=True)
            mod_hero = "models/heroes_custom/neon_haze/neon_haze.vmdl_c"
            prop_model = "models/props/barrel_01.vmdl_c"
            hero_tile = vpk_thumbnails.thumbnail_path(mod_hero, cache)
            prop_tile = vpk_thumbnails.thumbnail_path(prop_model, cache)
            hero_tile.write_bytes(b"\x89PNG\r\n\x1a\nfake")
            prop_tile.write_bytes(b"\x89PNG\r\n\x1a\nfake")
            catalog = vpk_models.Catalog(
                vpk="",
                size=0,
                mtime_ns=0,
                rows=(
                    vpk_models.ModelRow(
                        id=0, category="Characters", favorite=False, name="Neon Haze",
                        model=mod_hero, thumb=f"thumbs/{vpk_models.thumb_name(mod_hero)}.png",
                    ),
                    vpk_models.ModelRow(
                        id=1, category="Props", favorite=False, name="Barrel 01",
                        model=prop_model, thumb=f"thumbs/{vpk_models.thumb_name(prop_model)}.png",
                    ),
                ),
            )
            vpk_models.write_cache(catalog, cache)
            removed, queued = vpk_thumbnails.refresh_character_thumbnails(cache_dir=cache)
            self.assertEqual(removed, 1)
            self.assertEqual(queued, 0)
            self.assertFalse(hero_tile.exists())
            self.assertTrue(prop_tile.exists())


class WebcamFaceAddonTests(unittest.TestCase):
    def test_addon_status_reports_missing_model_in_empty_dir(self):
        from dolly import webcam_face as wf
        with tempfile.TemporaryDirectory() as tmp:
            status = wf.addon_status(Path(tmp))
            self.assertFalse(status.has_model)
            self.assertFalse(status.ready)
            self.assertIn("face_landmarker.task", status.summary)

    def test_matrix_and_mediapipe_categories_ingest_into_timeline(self):
        import math
        from types import SimpleNamespace
        from dolly import webcam_face as wf

        # 20 deg yaw rotation around Y axis
        rad = math.radians(20.0)
        c, s = math.cos(rad), math.sin(rad)
        mat = [
            [c, 0.0, s, 0.0],
            [0.0, 1.0, 0.0, 0.0],
            [-s, 0.0, c, 0.0],
            [0.0, 0.0, 0.0, 1.0],
        ]
        he = wf.matrix_to_head_degrees(mat)
        self.assertAlmostEqual(he["headYaw"], 20.0, places=2)
        self.assertAlmostEqual(he["headPitch"], 0.0, places=2)

        cats = [
            SimpleNamespace(category_name="jawOpen", score=0.75),
            SimpleNamespace(category_name="mouthSmileLeft", score=0.8),
            SimpleNamespace(category_name="mouthSmileRight", score=0.8),
            SimpleNamespace(category_name="_neutral", score=0.1),
        ]
        bs = wf.extract_mediapipe_blendshapes(cats)
        self.assertAlmostEqual(bs["jawOpen"], 0.75)
        self.assertNotIn("_neutral", bs)

        tracker = wf.WebcamFaceTracker(fc.FaceCaptureConfig(deadzone=0.0))
        tracker.start_recording()
        for i in range(10):
            tracker._ingest_frame({"jawOpen": 0.9 if i == 5 else 0.0}, he, i * 0.05)
        samples = tracker.stop_recording()
        self.assertEqual(len(samples), 10)
        tl, written = fc.record_face_take_to_timeline({}, uid=4, samples=samples, epsilon=3.0)
        self.assertGreaterEqual(written, 2)
        self.assertEqual(len(tl["poses"]), written)


class FaceCaptureWindowTests(unittest.TestCase):
    def test_window_opens_receives_livelink_binary_and_stops_on_close_or_root_destroy(self):
        import tkinter as tk
        from types import SimpleNamespace
        from dolly import face_capture_ui, gui_theme, object_model, path as path_mod

        try:
            root = tk.Tk()
        except tk.TclError:
            self.skipTest("Tk display unavailable")
        root.withdraw()
        try:
            gui_theme.initialize(root)
            hero = object_model.PlacedObject(
                uid=11,
                name="Abrams",
                model="models/heroes_staging/atlas/atlas.vmdl_c",
            )
            fake_app = SimpleNamespace(
                root=root,
                project=path_mod.Project(objects=[hero]),
                _anim_playhead=0.0,
            )
            win = face_capture_ui.open_face_capture_window(fake_app)
            root.update()
            self.assertIs(fake_app._face_capture_window, win)

            # Switch tabs cleanly while idle.
            win._set_source("webcam")
            root.update()
            win._set_source("iphone")
            root.update()

            # Start listening on an ephemeral loopback port and send a real Live Link v6 binary packet.
            win._port_var.set("0")
            win._toggle_listen()
            rx = win._active_source
            self.assertIsInstance(rx, fc.LiveLinkFaceReceiver)
            bound_port = rx.bound_port
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                pkt = fc.encode_livelink_binary_packet(
                    {"jawOpen": 0.8, "mouthSmileLeft": 0.7, "mouthSmileRight": 0.7},
                    {"headYaw": 0.3, "headPitch": -0.15},
                    subject="iPhone",
                )
                for _ in range(3):
                    sock.sendto(pkt, ("127.0.0.1", bound_port))
                    time.sleep(0.015)
                time.sleep(0.05)
                win._poll()
                root.update()
            finally:
                sock.close()

            self.assertGreaterEqual(fake_app.project.objects[0].rig_pose["face"]["jaw"], 50)
            self.assertIn("LiveLink (iPhone)", win._pill._state_key[1])

            # Closing the Face Capture window must immediately stop the receiver socket.
            win.close()
            self.assertIsNone(win._active_source)
            self.assertIsNone(rx._sock)
            self.assertIsNone(fake_app._face_capture_window)

            # Re-open, start listening again, and destroy parent root directly — <Destroy> must stop it!
            win2 = face_capture_ui.open_face_capture_window(fake_app)
            win2._port_var.set("0")
            win2._toggle_listen()
            rx2 = win2._active_source
            self.assertIsNotNone(rx2)
            root.destroy()
            self.assertIsNone(win2._active_source)
            self.assertIsNone(rx2._sock)
            self.assertEqual(len(fc._ACTIVE_RECEIVERS), 0)
        finally:
            try:
                root.destroy()
            except tk.TclError:
                pass
            fc.shutdown_all_receivers()


if __name__ == "__main__":
    unittest.main()
