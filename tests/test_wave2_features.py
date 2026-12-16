"""Unit tests for Wave 2 wire blocks, evaluators, camera export metadata, and dispatch."""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest

from dolly import (
    camera_export,
    editor_dispatch,
    editor_wire,
    object_picker,
    path as path_mod,
    wave2_wire,
)


class _StubVar:
    def __init__(self, value=""):
        self._value = value

    def get(self):
        return self._value

    def set(self, value):
        self._value = value


class _StubBridge:
    def __init__(self):
        self.calls: list[tuple[str, object]] = []

    def configure_wave2_post_fx(self, cfg):
        self.calls.append(("post_fx", dict(cfg)))

    def configure_wave2_camera(self, cfg):
        self.calls.append(("camera", dict(cfg)))

    def configure_wave2_shader_curves(self, tracks):
        self.calls.append(("shader_curves", list(tracks)))

    def configure_wave2_cut_attach(self, slots):
        self.calls.append(("cut_attach", dict(slots)))


class _StubApp:
    def __init__(self, project=None):
        self.project = project or path_mod.Project()
        self.bridge = _StubBridge()
        self.controller = SimpleNamespace(_native_bridge=lambda: self.bridge)
        self.status_text = _StubVar()
        self._scene_selected = 0
        self._anim_playhead_s = 1.5
        self.published = 0

    def _commit_project(self, candidate, select_time=None):
        self.project = candidate

    def _mark_dirty(self):
        pass


class Wave2WireAndFeatureTests(unittest.TestCase):
    def test_zero_abi_shift_offsets_and_sizes(self):
        self.assertEqual(wave2_wire.POST_FX_EXT_OFFSET, 2296192)
        self.assertEqual(wave2_wire.CAMERA_EXT_OFFSET, 2296256)
        self.assertEqual(wave2_wire.SHADER_CURVES_OFFSET, 2296512)
        self.assertEqual(wave2_wire.CUT_ATTACH_OFFSET, 2297280)
        self.assertEqual(wave2_wire.POST_FX_EXT_STRUCT.size, 64)
        self.assertEqual(wave2_wire.CAMERA_EXT_BYTES, 256)
        self.assertEqual(wave2_wire.SHADER_CURVES_BYTES, 768)
        self.assertEqual(wave2_wire.CUT_ATTACH_BYTES, 464)
        self.assertLessEqual(
            wave2_wire.CUT_ATTACH_OFFSET + wave2_wire.CUT_ATTACH_BYTES,
            2297856,
        )

    def test_post_fx_ext_pack_unpack_roundtrip(self):
        cfg = {
            "god_rays": True,
            "focus_peaking": True,
            "zebras": True,
            "peaking_color": 2,
            "god_rays_intensity": 1.25,
            "god_rays_decay": 0.96,
            "focus_distance": 450.0,
            "zebra_threshold": 0.88,
        }
        raw = wave2_wire.pack_post_fx_ext(cfg, sequence=14)
        self.assertEqual(len(raw), 64)
        out = wave2_wire.unpack_post_fx_ext(raw)
        self.assertEqual(out["sequence"], 14)
        self.assertTrue(out["god_rays"])
        self.assertTrue(out["focus_peaking"])
        self.assertTrue(out["zebras"])
        self.assertEqual(out["peaking_color"], 2)
        self.assertAlmostEqual(out["god_rays_intensity"], 1.25, places=4)
        self.assertAlmostEqual(out["zebra_threshold"], 0.88, places=4)

    def test_camera_ext_pack_unpack_and_clamping(self):
        cfg = {
            "collision_guard": True,
            "clip_override": True,
            "spline_drag": True,
            "collision_cushion": 24.0,
            "floor_clearance": 16.0,
            "near_clip": 0.1,  # clamped to Source 2 minimum 1.0
            "far_clip": 16000.0,
            "modifiers": [
                {"kind": "spring_drag", "enabled": True, "weight": 0.5, "p0": 0.4},
                {"kind": "horizon_lock", "enabled": True, "weight": 0.9},
            ],
        }
        raw = wave2_wire.pack_camera_ext(cfg, sequence=8)
        self.assertEqual(len(raw), 256)
        out = wave2_wire.unpack_camera_ext(raw)
        self.assertTrue(out["collision_guard"])
        self.assertTrue(out["clip_override"])
        self.assertAlmostEqual(out["near_clip"], 1.0, places=4)
        self.assertEqual(len(out["modifiers"]), 2)
        self.assertEqual(out["modifiers"][0]["kind"], "spring_drag")

    def test_shader_curves_pack_unpack_and_evaluate(self):
        tracks = [
            {
                "uniform_name": "Exposure",
                "base_value": 0.5,
                "keys": [(0.0, 0.2), (2.0, 0.8)],
            }
        ]
        raw = wave2_wire.pack_shader_curves(tracks, sequence=4)
        self.assertEqual(len(raw), 768)
        out = wave2_wire.unpack_shader_curves(raw)
        self.assertEqual(len(out), 1)
        self.assertEqual(out[0]["uniform_name"], "Exposure")
        self.assertAlmostEqual(wave2_wire.evaluate_shader_curve_py(out[0], 1.0), 0.5, places=4)

    def test_cut_attach_pack_unpack_and_world_eval(self):
        slots = {
            1: {
                "enabled": True,
                "role_id": 2,
                "target_handle": 102,
                "point": 1,
                "lock_vertical_aim": False,
                "bone_key": 7,
                "offsets": (10.0, -40.0, 20.0, 5.0, 90.0, 0.0),
                "fov": 85.0,
            }
        }
        raw = wave2_wire.pack_cut_attach(slots, sequence=6)
        self.assertEqual(len(raw), 464)
        out = wave2_wire.unpack_cut_attach(raw)
        self.assertIn(1, out)
        self.assertTrue(out[1]["enabled"])
        self.assertEqual(out[1]["role_id"], 2)
        world_pose = wave2_wire.evaluate_cut_attach_world_pose(
            out[1], (100.0, 200.0, 64.0), (0.0, 90.0, 0.0), bone_z_offset=0.0
        )
        self.assertAlmostEqual(world_pose["z"], 84.0, places=3)
        self.assertAlmostEqual(world_pose["fov"], 85.0, places=3)

    def test_safe_math_sandbox_accepts_math_and_rejects_unsafe(self):
        val = wave2_wire.eval_safe_math_expression("sin(t * pi / 2) * 10 + 5", t=1.0)
        self.assertAlmostEqual(val, 15.0, places=4)
        for bad in (
            "__import__('os').system('echo hi')",
            "open('foo.txt')",
            "(1).__class__.__bases__",
            "lambda x: x",
            "t ** 100",
        ):
            with self.assertRaises(ValueError, msg=f"Should reject unsafe expression: {bad}"):
                wave2_wire.eval_safe_math_expression(bad, t=1.0)

    def test_collision_guard_and_modifiers(self):
        pos, changed = wave2_wire.apply_camera_collision_guard_py(
            (0.0, 0.0, 5.0),
            floor_z=0.0,
            hit_pos=(6.0, 0.0, 20.0),
            hit_normal=(-1.0, 0.0, 0.0),
            cushion=18.0,
            floor_clearance=14.0,
        )
        self.assertTrue(changed)
        self.assertGreaterEqual(pos[2], 14.0)
        self.assertLessEqual(pos[0], -12.0 + 1e-4)

        # Model/hero capsule collision guard keeps camera outside player & Stage model capsules.
        m_pos, m_hit = wave2_wire.apply_camera_model_collision_guard_py(
            (105.0, 200.0, 50.0),
            [{"x": 100.0, "y": 200.0, "z0": 0.0, "z1": 84.0, "radius": 22.0}],
            cushion=18.0,
        )
        self.assertTrue(m_hit)
        self.assertGreaterEqual(m_pos[0] - 100.0, 39.9)

        mod_cfg = {
            "modifiers": [
                {"kind": "horizon_lock", "enabled": True, "weight": 1.0},
                {"kind": "orbit_offset", "enabled": True, "weight": 1.0, "p0": 10.0, "p1": 90.0, "p2": 5.0},
            ]
        }
        mpos, mang = wave2_wire.apply_camera_modifiers_py(
            mod_cfg, 1.0, (0.0, 0.0, 50.0), (5.0, 10.0, 25.0)
        )
        self.assertAlmostEqual(mang[2], 0.0, places=4)
        self.assertAlmostEqual(mpos[1], 10.0, places=4)
        self.assertAlmostEqual(mpos[2], 55.0, places=4)

    def test_camera_export_track_json_includes_cut_attach(self):
        proj = path_mod.Project()
        proj.keyframes = [
            path_mod.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
            path_mod.Keyframe(1.0, 100.0, 0.0, 64.0, 0.0, 0.0, 0.0),
        ]
        proj.wave2_camera = {"modifiers": []}
        proj.cut_attach = {0: {"enabled": True, "role_id": 1, "point": 1}}
        with tempfile.TemporaryDirectory() as tmp:
            out_path = Path(tmp) / "shot.camera-track.json"
            payload = camera_export.export_camera_track_json(proj, out_path, 30.0)
            self.assertNotIn("time_domain", payload)
            self.assertIn("0", payload["cut_attach"])
            loaded = json.loads(out_path.read_text(encoding="utf-8"))
            self.assertEqual(loaded["cut_attach"]["0"]["role_id"], 1)

    def test_dispatch_all_six_wave2_actions(self):
        proj = path_mod.Project()
        proj.keyframes = [
            path_mod.Keyframe(0.0, 0.0, 0.0, 64.0, 0.0, 0.0, 0.0),
            path_mod.Keyframe(2.0, 100.0, 0.0, 64.0, 0.0, 0.0, 0.0),
        ]
        proj = object_picker.place_stock_prop(
            proj, "models/heroes_staging/abrams/abrams.vmdl_c", [0.0, 0.0, 12.0], name="Abrams"
        )
        app = _StubApp(proj)
        pub = lambda: setattr(app, "published", app.published + 1)

        # 251: SetWave2PostFx (op 0 = toggle God rays on) must return True so
        # editor_session.poll acknowledges the native event and never stalls the UI.
        self.assertIs(
            editor_dispatch.dispatch(
                app,
                {"action": "set_wave2_post_fx", "value": 0.0, "pose": [0.0, 1.0, 0, 0, 0, 0, 0]},
                app.bridge,
                publish=pub,
            ),
            True,
        )
        self.assertTrue(app._wave2_post_fx["god_rays"])

        # 252: SetWave2Camera (op 0 = toggle collision guard)
        self.assertIs(
            editor_dispatch.dispatch(
                app,
                {"action": "set_wave2_camera", "value": 0.0, "pose": [0.0, 1.0, 0, 0, 0, 0, 0]},
                app.bridge,
                publish=pub,
            ),
            True,
        )
        self.assertTrue(app._wave2_camera["collision_guard"])

        # 253: MoveSplineNode (move keyframe 0)
        self.assertIs(
            editor_dispatch.dispatch(
                app,
                {
                    "action": "move_spline_node",
                    "value": 0.0,
                    "pose": [42.0, 15.0, 88.0, 5.0, 30.0, 0.0, 90.0],
                },
                app.bridge,
                publish=pub,
            ),
            True,
        )
        self.assertAlmostEqual(app.project.keyframes[0].x, 42.0, places=3)
        self.assertAlmostEqual(app.project.keyframes[0].z, 88.0, places=3)

        # 254: SetShaderCurve (op 0 = pin preset 0 "Exposure")
        self.assertIs(
            editor_dispatch.dispatch(
                app,
                {"action": "set_shader_curve", "value": 0.0, "pose": [0.0, 0.0, 0.75, 0, 0, 0, 0]},
                app.bridge,
                publish=pub,
            ),
            True,
        )
        self.assertEqual(len(app._wave2_shader_curves), 1)
        self.assertEqual(app._wave2_shader_curves[0]["uniform_name"], "Exposure")

        # 255: SetCutAttach (bind camera 0 to role 1)
        self.assertIs(
            editor_dispatch.dispatch(
                app,
                {
                    "action": "set_cut_attach",
                    "value": 0.0,
                    "pose": [1.0, 1.0, 0.0, float(app.project.objects[0].uid), 0.0, 0.0, 0.0],
                },
                app.bridge,
                publish=pub,
            ),
            True,
        )
        self.assertIn(0, app._wave2_cut_attach)
        self.assertTrue(app._wave2_cut_attach[0]["enabled"])

        # 256: ScenePoseLibraryV2 (op 1 = save pose asset on posed actor in temp dir)
        from dataclasses import replace as dc_replace
        from unittest import mock
        from dolly import pose_library

        app.project.objects[0] = dc_replace(
            app.project.objects[0],
            rig_pose={"preset": "idle", "hands": {"curl_l": 50}},
        )
        with tempfile.TemporaryDirectory() as tmp:
            with mock.patch.object(
                pose_library, "default_store_dir", return_value=Path(tmp)
            ):
                editor_dispatch.dispatch(
                    app,
                    {"action": "scene_pose_library_v2", "value": 0.0, "pose": [1.0, 0.0, 1.0, 0, 0, 0, 0]},
                    app.bridge,
                    publish=pub,
                )
        self.assertGreaterEqual(len(app.bridge.calls), 4)
        self.assertEqual(editor_wire.LAST_ACTION, 257)

    def test_shader_curve_named_pin_and_single_key_ops(self):
        from dolly import editor_dispatch, wave2_wire

        class _Bridge:
            def __init__(self):
                self.curves = []

            def configure_wave2_shader_curves(self, curves):
                self.curves = list(curves)

        class _App:
            def __init__(self):
                self.bridge = _Bridge()
                self._wave2_shader_curves = []

        app = _App()
        pub = lambda: None

        # Pack arbitrary ReShade uniform name "ApertureFNumber" across pose[1..6] (5 bytes/double).
        name = b"ApertureFNumber"
        pose = [4.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
        for slot in range(6):
            chunk = 0
            for b in range(5):
                idx = slot * 5 + b
                if idx < len(name):
                    chunk |= name[idx] << (b * 8)
            pose[1 + slot] = float(chunk)

        # 1. Pin arbitrary named uniform with live value 2.80.
        editor_dispatch.dispatch(
            app, {"action": "set_shader_curve", "value": 2.80, "pose": pose}, app.bridge, publish=pub
        )
        self.assertEqual(len(app._wave2_shader_curves), 1)
        self.assertEqual(app._wave2_shader_curves[0]["uniform_name"], "ApertureFNumber")
        self.assertAlmostEqual(app._wave2_shader_curves[0]["base_value"], 2.80, places=2)
        self.assertEqual(app._wave2_shader_curves[0]["keys"], [])

        # 2. Adjust constant value (op 5) without dropping an unwanted keyframe.
        editor_dispatch.dispatch(
            app, {"action": "set_shader_curve", "value": 0.0, "pose": [5.0, 3.20, 0, 0, 0, 0, 0]}, app.bridge, publish=pub
        )
        self.assertAlmostEqual(app._wave2_shader_curves[0]["base_value"], 3.20, places=2)
        self.assertEqual(app._wave2_shader_curves[0]["keys"], [])

        # 3. Key at t = 0.0 s (2.80) and t = 4.0 s (5.60), then verify midpoint interpolation via pack/unpack.
        editor_dispatch.dispatch(
            app, {"action": "set_shader_curve", "value": 0.0, "pose": [1.0, 0.0, 2.80, 0, 0, 0, 0]}, app.bridge, publish=pub
        )
        editor_dispatch.dispatch(
            app, {"action": "set_shader_curve", "value": 0.0, "pose": [1.0, 4.0, 5.60, 0, 0, 0, 0]}, app.bridge, publish=pub
        )
        self.assertEqual(len(app._wave2_shader_curves[0]["keys"]), 2)
        raw = wave2_wire.pack_shader_curves(app._wave2_shader_curves, sequence=2)
        unpacked = wave2_wire.unpack_shader_curves(raw)
        self.assertEqual(unpacked[0]["uniform_name"], "ApertureFNumber")
        self.assertEqual(len(unpacked[0]["keys"]), 2)

        # 4. Delete ONLY the key at t = 4.0 s (op 3); t = 0.0 s key stays intact and uniform stays pinned.
        editor_dispatch.dispatch(
            app, {"action": "set_shader_curve", "value": 0.0, "pose": [3.0, 4.0, 0, 0, 0, 0, 0]}, app.bridge, publish=pub
        )
        self.assertEqual(len(app._wave2_shader_curves), 1)
        self.assertEqual(len(app._wave2_shader_curves[0]["keys"]), 1)
        self.assertAlmostEqual(app._wave2_shader_curves[0]["keys"][0][0], 0.0, places=2)

        # 5. Unpin uniform (op 2).
        editor_dispatch.dispatch(
            app, {"action": "set_shader_curve", "value": 0.0, "pose": [2.0, 0, 0, 0, 0, 0, 0]}, app.bridge, publish=pub
        )
        self.assertEqual(len(app._wave2_shader_curves), 0)

    def test_studio_tools_page_and_trimmed_file_menu(self):
        import tkinter as tk
        from dolly.ui import studio_tools_page

        # Verify File menu in gui.py was trimmed down to pure File I/O operations.
        gui_src = (Path(__file__).resolve().parents[1] / "dolly" / "gui.py").read_text(encoding="utf-8")
        m_start = gui_src.index("file_menu = self.file_menu")
        m_end = gui_src.index("self.edit_menu = tk.Menu", m_start)
        menu_block = gui_src[m_start:m_end]
        self.assertLessEqual(menu_block.count("file_menu.add_command("), 10)
        self.assertIn('("Tools", "tools", self.tools_tab)', gui_src)

        # Instantiate StudioToolsPage in a hidden Tk root and verify Kara layout & all 3 modes.
        root = tk.Tk()
        root.withdraw()
        root.geometry("1020x800")
        try:
            noop = lambda *_a, **_kw: None
            actions = studio_tools_page.ToolsActions(
                index_replay_folder=noop,
                search_moments=lambda q, h: [
                    {"demo_path": "match_101.dem", "hero": "Haze", "kind": "kill", "tick": 4200, "label": "Triple"},
                ],
                jump_to_moment=noop,
                freeze_replay_moment=noop,
                lift_replay_span=noop,
                import_mocap=noop,
                open_face_capture=noop,
                open_sound_browser=noop,
                browse_anim_audio=noop,
                toggle_hero_take=noop,
                settle_hero_ragdoll=noop,
                open_stage_collab=noop,
                load_render_history=lambda: [
                    {"output_path": "out/haze_edit.mp4", "fps": 60, "codec": "h264_nvenc", "width": 1920, "height": 1080},
                ],
                recall_render_take=noop,
                reveal_render_take=noop,
            )
            page = studio_tools_page.StudioToolsPage(root, actions)
            root.update_idletasks()
            page.page.layout_now()
            self.assertEqual(page.mode(), studio_tools_page.MODE_CATALOG)
            page.refresh_moments()
            page.refresh_history()
            self.assertEqual(len(page.moment_tree.get_children()), 1)
            self.assertEqual(len(page.history_tree.get_children()), 1)
            self.assertEqual(page.moment_tree.item("0", "values")[1], "Haze")
            self.assertIn("match_101.dem", page.moment_sel_demo.get())
            self.assertEqual(page.moment_sel_hero.get(), "Haze")
            self.assertEqual(page.history_tree.item("0", "values")[0], "haze_edit.mp4")

            # Verify non-blocking indexing status/cancel toggle without changing layout.
            page.set_indexing(True, "Indexing 1 / 4 · match_101.dem…")
            self.assertEqual(page.index_folder_button.cget("text"), "Cancel Index")
            self.assertIn("Indexing 1 / 4", page.moment_status.get())
            page.set_indexing(False, "Indexed: 4 new · 0 cached.")
            self.assertEqual(page.index_folder_button.cget("text"), "Index Folder…")

            # Natural two-column hugging: side cards stay compact instead of stretching to 450 px.
            page.page.layout_now()
            m_rect = page.moment_detail_card.rect
            self.assertIsNotNone(m_rect)
            self.assertLess(m_rect[3] - m_rect[1], 320)

            page.set_mode(studio_tools_page.MODE_STAGE)
            page.page.layout_now()
            self.assertEqual(page.mode(), studio_tools_page.MODE_STAGE)
            self.assertIsNone(page.stage_capture_card.info)
            self.assertIsNotNone(page.moment_card.info)
            side_widths = {b.winfo_reqwidth() for b in page.side_action_buttons}
            self.assertEqual(len(side_widths), 1)
            main_widths = {b.winfo_reqwidth() for b in page.stage_action_buttons}
            self.assertEqual(len(main_widths), 1)

            page.set_mode(studio_tools_page.MODE_HISTORY)
            page.page.layout_now()
            self.assertEqual(page.mode(), studio_tools_page.MODE_HISTORY)
            self.assertIn("haze_edit.mp4", page.history_sel_file.get())
            h_rect = page.history_detail_card.rect
            self.assertIsNotNone(h_rect)
            self.assertLess(h_rect[3] - h_rect[1], 320)
        finally:
            root.destroy()

    def test_replay_catalog_index_folder_cancel_parallel_and_fast_skip(self):
        import json, tempfile, threading
        from unittest.mock import patch
        from dolly import replay_catalog

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for idx in range(4):
                demo = root / f"match_{idx}.dem"
                demo.write_bytes(f"demo-{idx}".encode("ascii"))
                (root / f"match_{idx}.dem.dolly-events.json").write_text(json.dumps({
                    "match_id": str(9000 + idx),
                    "map_name": "dl_midtown",
                    "duration_s": 600.0,
                    "roster": [{"id": 1, "name": "Andrew", "hero": "Haze", "team": "amber"}],
                    "moments": [
                        {"kind": "kill_streak", "tick": 1000 + idx, "time_s": 16.0, "hero": "Haze", "description": "Triple kill"},
                    ],
                }), encoding="utf-8")

            # Deterministic cancellation on worker=1.
            cancel = threading.Event()
            seen = []

            def _progress(done, total, res):
                seen.append((done, total, res.status))
                if done >= 1:
                    cancel.set()

            with replay_catalog.ReplayCatalog(root / "catalog.db") as cat:
                summary = cat.index_folder(
                    root, use_indexer=False, progress_callback=_progress, cancel_event=cancel, max_workers=1
                )
                self.assertTrue(summary.cancelled)
                self.assertEqual(summary.indexed, 1)
                self.assertEqual(len(seen), 1)

                # Parallel completion indexes the remaining 3 demos concurrently.
                summary2 = cat.index_folder(root, use_indexer=False, max_workers=4)
                self.assertFalse(summary2.cancelled)
                self.assertEqual(summary2.indexed, 3)
                self.assertEqual(summary2.skipped, 1)

                # Fast-path re-index skips unchanged files without re-hashing them.
                with patch.object(replay_catalog, "compute_sha256", side_effect=AssertionError("should fast-skip")):
                    summary3 = cat.index_folder(root, use_indexer=False, max_workers=4)
                self.assertEqual(summary3.indexed, 0)
                self.assertEqual(summary3.skipped, 4)

                # Real MomentMatch fields match what gui._build_tools reads (description, hero, match_id).
                hits = cat.search_moments("Triple", limit=10)
                self.assertEqual(len(hits), 4)
                self.assertEqual(hits[0].description, "Triple kill")
                self.assertEqual(hits[0].hero, "Haze")

    def test_in_game_return_to_fast_stream_wire_and_dispatch(self):
        from dolly import lite_mode

        proj = path_mod.Project()
        proj.start_tick = 32581
        proj.tick_rate = 64.0
        raw = lite_mode.pack_replay_info(
            2, proj, 7, 0, 146926, classic_f9=True, can_return_fast=True
        )
        self.assertEqual(len(raw), 312)
        unpacked = lite_mode.REPLAY_INFO.unpack(raw)
        flags = unpacked[6]
        self.assertTrue(flags & lite_mode.LITE_FLAG_CLASSIC_F9)
        self.assertTrue(flags & lite_mode.LITE_FLAG_CAN_RETURN_FAST)

        # Dispatching return_to_fast_stream invokes controller.return_to_fast_stream cleanly.
        called = []

        class _Ctrl:
            def return_to_fast_stream(self):
                called.append(True)
                return {"active": True}

        app = _StubApp(proj)
        app.busy = False
        app.controller = _Ctrl()
        app._submit = lambda _label, fn, *_a, **_kw: fn()
        editor_dispatch.dispatch(
            app,
            {"action": "return_to_fast_stream", "value": 0.0},
            app.bridge,
            publish=lambda: None,
        )
        self.assertEqual(called, [True])

        # Verify Option C mutually exclusive prompt + header fallback + Camera -> Fly swap exist in C++.
        repo_root = Path(__file__).resolve().parents[1]
        transport_src = (repo_root / "native" / "src" / "dolly_rail_transport.cpp").read_text(encoding="utf-8")
        drawers_src = (repo_root / "native" / "src" / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        self.assertIn("ReturnToFastStream", transport_src)
        self.assertIn("fast_return_prompt_dismissed_", transport_src)
        self.assertIn("show_fast_return_header", transport_src)
        self.assertIn("ReturnToFastStream", drawers_src)


if __name__ == "__main__":
    unittest.main()
