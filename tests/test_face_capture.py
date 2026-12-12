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

from dolly import anim_timeline, face_capture as fc, rig_pose, vpk_thumbnails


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


class AsymmetricFaceTests(unittest.TestCase):
    def test_wink_and_half_smirk_reconstruct_per_side(self):
        pose = fc.arkit_to_rig_pose(
            {"eyeBlinkLeft": 1.0, "eyeBlinkRight": 0.0,
             "mouthSmileLeft": 0.8, "mouthSmileRight": 0.0,
             "browOuterUpRight": 0.6, "cheekSquintLeft": 0.5,
             "mouthUpperUpLeft": 0.4, "mouthUpperUpRight": 0.4, "mouthShrugLower": 0.3},
            {}, deadzone=0.0, drive_eyes=False)
        face, lr = pose["face"], pose["face_lr"]
        # Native: left = symmetric + delta, right = symmetric - delta.
        self.assertEqual((face["blink"] + lr["blink_delta"], face["blink"] - lr["blink_delta"]),
                         (100, 0))
        self.assertEqual((face["smile"] + lr["smile_delta"], face["smile"] - lr["smile_delta"]),
                         (80, 0))
        self.assertEqual((face["brows"] + lr["brows_delta"], face["brows"] - lr["brows_delta"]),
                         (0, 60))
        self.assertEqual((lr["cheek_l"], lr["cheek_r"]), (50, 0))
        self.assertEqual(lr["upper_lip"], 40)
        self.assertEqual(lr["lower_lip"], -30)
        self.assertEqual(set(lr), set(rig_pose.GROUP_DETAILS["face_lr"]))
        validated = rig_pose.validate(pose)
        self.assertEqual(validated["face_lr"]["blink_delta"], 50)
        asym = fc.face_asymmetry(pose)
        self.assertEqual(asym["Blink"], (100, 0))
        self.assertEqual(asym["Smile"], (80, 0))
        self.assertEqual(asym["Cheek"], (50, 0))
        self.assertEqual(fc.face_asymmetry({"face": {"blink": 40}}), {})
        # Morphs off: no face_lr block.
        self.assertEqual(fc.arkit_to_rig_pose({"eyeBlinkLeft": 1.0}, drive_morphs=False)["face_lr"], {})

    def test_rdp_keeps_a_wink_that_symmetric_channels_miss(self):
        samples = []
        for i in range(31):
            wink = 50 if i == 15 else 0
            samples.append((i * 0.05, {"face": {"blink": wink},
                                       "face_lr": {"blink_delta": wink}}))
        reduced = fc.decimate_face_frames(samples, epsilon=2.0, min_dt=0.04)
        self.assertTrue(any(p["face_lr"]["blink_delta"] == 50 for _t, p in reduced))
        # A pure L-R swap (symmetric blink steady) still survives decimation.
        samples = [(i * 0.05, {"face": {"blink": 50},
                               "face_lr": {"blink_delta": 50 if i == 10 else -50 if i == 20 else 0}})
                   for i in range(31)]
        reduced = fc.decimate_face_frames(samples, epsilon=2.0, min_dt=0.04)
        deltas = {p["face_lr"]["blink_delta"] for _t, p in reduced}
        self.assertTrue({50, -50} <= deltas)

    def test_replace_range_keeps_body_keys_and_drops_stale_face_takes(self):
        body = {"controls": {"arm_l_raise": 40.0, "head_yaw": 5.0}, "face": {"smile": 10}}
        timeline = {}
        timeline, _ = anim_timeline.capture_pose(timeline, 9, 0.0, body)
        timeline, _ = anim_timeline.capture_pose(timeline, 9, 1.0, body)       # body key in span
        timeline, _ = anim_timeline.capture_pose(timeline, 9, 4.0, body)       # body key after
        timeline, _ = anim_timeline.capture_pose(timeline, 9, 0.6,
                                                 {"face": {"jaw": 90}})          # stale face take
        timeline, _ = anim_timeline.capture_pose(timeline, 3, 1.0,
                                                 {"face": {"jaw": 70}})          # another hero
        before = anim_timeline.validate(timeline)
        samples = []
        for i in range(41):
            t = 100.0 + i * 0.05
            jaw = int(80 * min(1.0, i / 20.0))
            samples.append((t, {"controls": {"head_yaw": 12.0, "head_pitch": 0.0},
                                "face": {"jaw": jaw, "smile": 0},
                                "face_lr": {"blink_delta": 40 if i >= 10 else 0}}))
        updated, written = fc.record_face_take_to_timeline(
            timeline, 9, samples, base_pose={}, start_time_s=0.5, epsilon=2.0)
        self.assertGreater(written, 1)
        self.assertEqual(anim_timeline.validate(timeline), before)  # input untouched
        mine = sorted((k for k in updated["poses"] if k["uid"] == 9), key=lambda k: k["time_s"])
        times = [k["time_s"] for k in mine]
        self.assertNotIn(0.6, times)                         # stale facial key dropped
        self.assertIn(0.0, times)
        self.assertIn(4.0, times)
        self.assertIn(1.0, times)
        kept = next(k for k in mine if k["time_s"] == 1.0)
        # Body layers stay; only head turn and face come from the take (sampled at 1.0 s).
        self.assertEqual(kept["pose"]["controls"]["arm_l_raise"], 40.0)
        self.assertEqual(kept["pose"]["controls"]["head_yaw"], 12.0)
        self.assertEqual(kept["pose"]["face"]["jaw"], 40)
        self.assertEqual(kept["pose"]["face_lr"]["blink_delta"], 40)
        self.assertNotIn("smile", kept["pose"]["face"])
        # Keys outside the span are untouched.
        self.assertEqual(next(k for k in mine if k["time_s"] == 4.0)["pose"],
                         rig_pose.validate(body))
        # Every new take key carries the evaluated body pose.
        for key in mine:
            if 0.5 <= key["time_s"] <= 2.5:
                self.assertEqual(key["pose"]["controls"]["arm_l_raise"], 40.0, key["time_s"])
        other = [k for k in updated["poses"] if k["uid"] == 3]
        self.assertEqual(len(other), 1)
        # Re-recording the same span replaces the take without stacking keys.
        again, written2 = fc.record_face_take_to_timeline(
            updated, 9, samples, base_pose={}, start_time_s=0.5, epsilon=2.0)
        self.assertEqual(len(again["poses"]), len(updated["poses"]))
        self.assertEqual(written2, written)

    def test_replace_range_off_keeps_old_keys(self):
        timeline, _ = anim_timeline.capture_pose({}, 9, 0.6, {"face": {"jaw": 90}})
        samples = [(i * 0.05, {"face": {"jaw": i * 4}}) for i in range(21)]
        updated, _written = fc.record_face_take_to_timeline(
            timeline, 9, samples, start_time_s=0.0, epsilon=2.0, replace_range=False)
        self.assertTrue(any(k["time_s"] == 0.6 for k in updated["poses"]))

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

    def test_countdown_sync_and_timeline_audio_button(self):
        import tkinter as tk
        import wave
        from dataclasses import dataclass, field
        from types import SimpleNamespace
        from dolly import face_capture_ui, gui_theme, object_model

        @dataclass
        class _Project:
            objects: list = field(default_factory=list)
            anim_timeline: dict | None = None
            anim_audio: dict | None = None

        try:
            root = tk.Tk()
        except tk.TclError:
            self.skipTest("Tk display unavailable")
        root.withdraw()
        errors: list[str] = []
        root.report_callback_exception = lambda *exc: errors.append(repr(exc[1]))
        tmp = tempfile.TemporaryDirectory()
        try:
            gui_theme.initialize(root)
            hero = object_model.PlacedObject(
                uid=11, name="Abrams", model="models/heroes_staging/atlas/atlas.vmdl_c",
            )
            transport: list[bool] = []
            fake_app = SimpleNamespace(
                root=root,
                project=_Project(objects=[hero]),
                _anim_playhead=1.5,
                _anim_set_playing=transport.append,
            )
            win = face_capture_ui.open_face_capture_window(fake_app)
            root.update()
            self.assertTrue(win._sync_anim_var.get())
            self.assertTrue(win._countdown_var.get())
            self.assertTrue(win._rec_opts.visible)

            # 3-2-1 countdown: Cancel during it, then cancel leaves no timer.
            win._port_var.set("0")
            win._toggle_record()
            self.assertIsNotNone(win._active_source)
            self.assertIsNotNone(win._countdown_job)
            self.assertEqual(str(win._rec_btn.cget("text")), "Cancel")
            self.assertEqual(win._pill._state_key, ("wait", "Starting in 3…"))
            win._poll()
            self.assertEqual(win._pill._state_key, ("wait", "Starting in 3…"))
            win._toggle_record()
            self.assertIsNone(win._countdown_job)
            self.assertFalse(win._recording)
            self.assertEqual(str(win._rec_btn.cget("text")), "Record to Anim Timeline")
            self.assertEqual(transport, [])

            # Countdown runs to zero, then records synced with Anim playback.
            win._toggle_record()
            for expected in ("Starting in 2…", "Starting in 1…"):
                win.win.after_cancel(win._countdown_job)
                win._countdown_tick()
                self.assertEqual(win._pill._state_key, ("wait", expected))
            win.win.after_cancel(win._countdown_job)
            win._countdown_tick()
            self.assertIsNone(win._countdown_job)
            self.assertTrue(win._recording)
            self.assertEqual(transport, [True])
            self.assertEqual(str(win._rec_btn.cget("text")), "Stop & Write Keys")
            rx = win._active_source
            for i in range(12):
                pkt = fc.encode_livelink_binary_packet(
                    {"jawOpen": 0.9 if 4 <= i <= 7 else 0.0,
                     "eyeBlinkLeft": 1.0 if i >= 6 else 0.0},
                    {}, subject="iPhone")
                self.assertTrue(rx.process_datagram(pkt, "test", now=win._record_t0 + i * 0.05))
            win._toggle_record()
            self.assertFalse(win._recording)
            self.assertEqual(transport, [True, False])
            poses = fake_app.project.anim_timeline["poses"]
            self.assertGreaterEqual(len(poses), 2)
            self.assertAlmostEqual(min(p["time_s"] for p in poses), 1.5, places=3)
            self.assertTrue(any(p["pose"].get("face_lr", {}).get("blink_delta", 0) > 0
                                for p in poses))

            # Countdown left running is cancelled cleanly on close.
            win._toggle_record()
            self.assertIsNotNone(win._countdown_job)
            win.close()
            self.assertIsNone(win._countdown_job)
            self.assertIsNone(fake_app._face_capture_window)

            # "Use timeline" stays disabled until the timeline has audio.
            win = face_capture_ui.open_face_capture_window(fake_app)
            win._set_source("audio")
            root.update()
            self.assertFalse(win._rec_opts.visible)
            self.assertIn("disabled", str(win._audio_timeline_btn.cget("state")))
            wav_path = Path(tmp.name) / "voice.wav"
            with wave.open(str(wav_path), "wb") as wav:
                wav.setnchannels(1)
                wav.setsampwidth(2)
                wav.setframerate(16000)
                wav.writeframes(b"".join(
                    struct.pack("<h", int(12000 * ((i // 40) % 2 * 2 - 1))) for i in range(16000)))
            fake_app.project.anim_audio = {"path": str(wav_path), "offset_s": 3.25}
            win._sync_running_controls()
            self.assertNotIn("disabled", str(win._audio_timeline_btn.cget("state")))
            win._use_timeline_audio()
            self.assertFalse(win._audio_at_playhead_var.get())
            self.assertAlmostEqual(win._audio_start_time(), 3.25)
            win._audio_thread.join(timeout=20)
            deadline = time.monotonic() + 5.0
            while win._audio_result is None and time.monotonic() < deadline:
                win._poll()
                root.update()
                time.sleep(0.01)
            self.assertIsNotNone(win._audio_result)
            self.assertEqual(win._audio_file_var.get(), "voice.wav")
            win.close()
            root.update()
            self.assertEqual(errors, [])
        finally:
            try:
                root.destroy()
            except tk.TclError:
                pass
            tmp.cleanup()
            fc.shutdown_all_receivers()


class FaceCaptureRegressionTests(unittest.TestCase):
    def test_brow_midpoint_reconstructs_left_and_right(self):
        pose = fc.arkit_to_rig_pose(
            {"browInnerUp": 0.5, "browOuterUpLeft": 0.9, "browOuterUpRight": 0.2},
            {},
            deadzone=0.0,
        )
        mid = pose["face"]["brows"]
        delta = pose["face_lr"]["brows_delta"]
        self.assertAlmostEqual(mid + delta, 90.0, delta=1.5)
        self.assertAlmostEqual(mid - delta, 50.0, delta=1.5)

    def test_replace_range_does_not_leak_base_pose_onto_evaluated_neutral_keys(self):
        from dolly import anim_timeline
        # Existing timeline has neutral body keys (no hands/bones).
        tl = anim_timeline.capture_pose({}, 7, 0.0, {})[0]
        tl = anim_timeline.capture_pose(tl, 7, 2.0, {})[0]
        stale_base = {"hands": {"l_grip": 80}}
        samples = [
            (0.0, {"face": {"jaw": 10}}),
            (0.5, {"face": {"jaw": 70}}),
            (1.0, {"face": {"jaw": 20}}),
        ]
        updated, written = fc.record_face_take_to_timeline(
            tl, 7, samples, base_pose=stale_base, start_time_s=0.0, epsilon=1.0, replace_range=True,
        )
        self.assertGreaterEqual(written, 2)
        for key in updated["poses"]:
            self.assertNotIn("hands", key["pose"])


class Head6DofAndWebcamTests(unittest.TestCase):
    def test_matrix_to_head_pose_extracts_rotation_and_xyz(self):
        from dolly import webcam_face as wf
        # Identity rotation + translation (8.5 cm, -3.0 cm, -52.0 cm)
        mat = [
            [1.0, 0.0, 0.0, 8.5],
            [0.0, 1.0, 0.0, -3.0],
            [0.0, 0.0, 1.0, -52.0],
            [0.0, 0.0, 0.0, 1.0],
        ]
        pose = wf.matrix_to_head_pose(mat)
        self.assertAlmostEqual(pose["headX"], 8.5, places=3)
        self.assertAlmostEqual(pose["headY"], -3.0, places=3)
        self.assertAlmostEqual(pose["headZ"], -52.0, places=3)
        self.assertAlmostEqual(pose["headRoll"], 0.0, places=3)

        # Backwards-compatible helper keeps only the 3 rotation keys.
        rot_only = wf.matrix_to_head_degrees(mat)
        self.assertEqual(set(rot_only), {"headPitch", "headYaw", "headRoll"})

    def test_osc_head_translate_and_xyz_modes(self):
        msgs = [
            ("/HRT", [10.0, -15.0, 18.0]),
            ("/HT", [10.0, 2.0, 14.0]),
        ]
        _bs, he = fc.parse_livelink_osc_messages(msgs)
        self.assertEqual(he["headRoll"], 18.0)
        self.assertEqual(he["headX"], 10.0)
        self.assertEqual(he["headY"], 2.0)
        self.assertEqual(he["headZ"], 14.0)

        # Default Option A ("lean"): maps headRoll + spine_bend + spine_lean, no root_pos.
        lean_pose = fc.arkit_to_rig_pose({}, he, head_xyz_mode="lean")
        self.assertAlmostEqual(lean_pose["controls"]["head_roll"], 18.0, places=1)
        self.assertGreater(lean_pose["controls"]["spine_bend"], 10.0)
        self.assertGreater(lean_pose["controls"]["spine_lean"], 8.0)
        self.assertNotIn("root_pos", lean_pose)

        # Option B ("root"): maps 6-DoF root_pos, leaves spine controls alone.
        root_pose = fc.arkit_to_rig_pose({}, he, head_xyz_mode="root")
        self.assertIn("root_pos", root_pose)
        self.assertGreater(root_pose["root_pos"][0], 3.0)  # forward
        self.assertNotIn("spine_bend", root_pose["controls"])
        self.assertNotIn("spine_lean", root_pose["controls"])

        # "both": maps both upper-body lean and root_pos.
        both_pose = fc.arkit_to_rig_pose({}, he, head_xyz_mode="both")
        self.assertIn("root_pos", both_pose)
        self.assertIn("spine_bend", both_pose["controls"])
        self.assertIn("spine_lean", both_pose["controls"])

        # Turning drive_head_xyz off suppresses spine lean and root_pos while keeping head_roll.
        no_xyz = fc.arkit_to_rig_pose({}, he, drive_head_xyz=False)
        self.assertAlmostEqual(no_xyz["controls"]["head_roll"], 18.0, places=1)
        self.assertNotIn("spine_bend", no_xyz["controls"])
        self.assertNotIn("root_pos", no_xyz)

    def test_webcam_auto_anchors_xyz_origin_and_encodes_ppm_preview(self):
        from dolly import rig_pose, webcam_face as wf
        cfg = fc.FaceCaptureConfig(drive_head=True, drive_head_xyz=True, head_xyz_mode="lean")
        tracker = wf.WebcamFaceTracker(cfg)

        # Frame 0 at resting camera distance -55cm must auto-anchor to ~0 delta (no backward snap!).
        tracker._ingest_frame({}, {"headPitch": 0.0, "headYaw": 0.0, "headRoll": 0.0,
                                   "headX": 2.0, "headY": -1.0, "headZ": -55.0}, 1.0)
        p0, _f0, _s0 = tracker.snapshot()
        self.assertEqual(p0["controls"].get("spine_bend", 0.0), 0.0)
        self.assertEqual(p0["controls"].get("spine_lean", 0.0), 0.0)

        # Leaning 15cm forward (-40cm) and 10cm sideways (+12cm) with 12deg roll drives lean + roll cleanly.
        for step in range(1, 10):
            tracker._ingest_frame(
                {"jawOpen": 0.3},
                {"headPitch": 5.0, "headYaw": -8.0, "headRoll": 12.0,
                 "headX": 12.0, "headY": -1.0, "headZ": -40.0},
                1.0 + step * 0.05,
            )
        p1, _f1, _s1 = tracker.snapshot()
        self.assertGreater(p1["controls"]["head_roll"], 5.0)
        self.assertGreater(p1["controls"]["spine_bend"], 8.0)
        self.assertGreater(p1["controls"]["spine_lean"], 5.0)
        self.assertEqual(rig_pose.validate(p1)["controls"]["head_roll"], p1["controls"]["head_roll"])

        # PPM preview helper produces valid P6 header + exact payload.
        ppm = wf.rgb_to_ppm(4, 2, b"\x10\x20\x30" * 8)
        self.assertTrue(ppm.startswith(b"P6\n4 2\n255\n"))
        self.assertEqual(len(ppm), len(b"P6\n4 2\n255\n") + 24)

    def test_record_6dof_take_to_timeline_preserves_roll_lean_and_root_pos(self):
        samples = [
            (0.0, {"controls": {"head_yaw": 0.0, "head_roll": 0.0, "spine_bend": 0.0, "spine_lean": 0.0},
                   "root_pos": [0.0, 0.0, 0.0], "face": {"jaw": 0}}),
            (0.5, {"controls": {"head_yaw": 12.0, "head_roll": 15.0, "spine_bend": 14.0, "spine_lean": 10.0},
                   "root_pos": [4.0, -3.0, 1.5], "face": {"jaw": 65}}),
            (1.0, {"controls": {"head_yaw": 0.0, "head_roll": 0.0, "spine_bend": 0.0, "spine_lean": 0.0},
                   "root_pos": [0.0, 0.0, 0.0], "face": {"jaw": 0}}),
        ]
        tl, written = fc.record_face_take_to_timeline({}, uid=5, samples=samples, epsilon=1.0)
        self.assertGreaterEqual(written, 3)
        mid = [k for k in tl["poses"] if abs(k["time_s"] - 0.5) < 0.05][0]
        self.assertAlmostEqual(mid["pose"]["controls"]["head_roll"], 15.0, places=1)
        self.assertAlmostEqual(mid["pose"]["controls"]["spine_bend"], 14.0, places=1)
        self.assertAlmostEqual(mid["pose"]["controls"]["spine_lean"], 10.0, places=1)
        self.assertEqual(mid["pose"]["root_pos"], [4.0, -3.0, 1.5])


if __name__ == "__main__":
    unittest.main()
