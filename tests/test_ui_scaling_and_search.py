"""Regression tests for desktop prop search, favorite toggle, UI scaling, and
God Rays / Wave 2 native event acknowledgement."""
from __future__ import annotations

import ast
import tempfile
import tkinter as tk
import unittest
from pathlib import Path

from dolly import editor_dispatch, editor_session, settings as settings_mod
from dolly.ui import kit_page, scale as ui_scale_mod
from dolly.ui.scene_page import SCENE_COLUMNS, Control, SceneActions, ScenePage, SceneState
from dolly.ui.window_chrome import WindowChrome


class PropSearchAndFavoriteTests(unittest.TestCase):
    def test_scene_search_var_is_shared_and_triggers_catalog_refresh(self):
        root = tk.Tk()
        root.withdraw()
        try:
            shared_search = tk.StringVar(root, "")
            calls: list[str] = []
            dummy_ctrl = Control("x", "X", 0.0, 1.0, "{:.1f}", "")
            state = SceneState(
                preset=tk.StringVar(root, "Off"),
                values={"x": tk.DoubleVar(root, 0.0)},
                include_in_effects=tk.BooleanVar(root, True),
                hero_wakes=tk.BooleanVar(root, True),
                lens_rain=tk.BooleanVar(root, False),
                hero_tracks=tk.BooleanVar(root, True),
                quality=tk.StringVar(root, "High"),
                quality_labels=("Low", "High"),
                preset_labels=("Off",),
                controls={
                    "Weather": (dummy_ctrl,),
                    "Precipitation": (dummy_ctrl,),
                    "Wind": (dummy_ctrl,),
                    "Ground and Haze": (dummy_ctrl,),
                    "Lens": (dummy_ctrl,),
                },
                mode=tk.StringVar(root, "objects"),
                category=tk.StringVar(root, "All"),
                category_labels=("All", "Props"),
                catalog_status=tk.StringVar(root, ""),
                object_count=tk.StringVar(root, "0 / 64"),
                object_vars={"search": shared_search},
            )
            page = ScenePage(
                root,
                state,
                SceneActions(
                    weather_changed=lambda: None,
                    catalog_changed=lambda: calls.append(shared_search.get()),
                ),
            )
            self.assertIs(page._search_var, shared_search)
            page.catalog_search.insert(0, "plate")
            self.assertEqual(shared_search.get(), "plate")
            self.assertIn("plate", calls)
        finally:
            root.destroy()

    def test_toggle_favorite_does_not_have_unbound_local_row(self):
        from types import SimpleNamespace
        from unittest.mock import patch
        from dolly import vpk_models, vpk_thumbnails
        from dolly.gui import DollyApp

        chosen = SimpleNamespace(id="stock:crate", model="models/props/crate.vmdl_c",
                                 name="Crate", category="Props")
        refreshed = []
        pushed = []
        status = []
        fake_catalog = SimpleNamespace(vpk=Path("pak01_dir.vpk"))
        app = SimpleNamespace(
            _ensure_vpk_catalog=lambda: fake_catalog,
            scene_view=SimpleNamespace(selected_catalog=lambda: chosen),
            _refresh_scene_catalog=lambda select=None: refreshed.append(select),
            _push_scene_sandbox=lambda: pushed.append(True),
            status_text=SimpleNamespace(set=lambda msg: status.append(msg)),
            _guard=lambda _label, fn: fn(),
        )
        with patch.object(vpk_models, "default_cache_dir", return_value=Path(".")), \
                patch.object(vpk_models, "toggle_favorite", return_value=True), \
                patch.object(vpk_models, "apply_user_favorites", return_value=fake_catalog), \
                patch.object(vpk_thumbnails, "shared_queue", return_value=SimpleNamespace(submit=lambda *a: None)):
            # Both explicit row=None (resolved via scene_view) and explicit row must succeed.
            DollyApp._scene_toggle_favorite(app)
            DollyApp._scene_toggle_favorite(app, row=chosen)
        self.assertEqual(refreshed, ["stock:crate", "stock:crate"])
        self.assertEqual(len(pushed), 2)
        self.assertIn("now a favorite", status[-1])


class DesktopUiScalingTests(unittest.TestCase):
    def test_column_layout_keeps_default_figma_width_and_expands_on_wide_windows(self):
        # Default 1200x810 window (content = 930 design px): exact 613 + 20 + 297.
        two, main, side_x, block = kit_page.column_layout(SCENE_COLUMNS, 930, 1.0)
        self.assertTrue(two)
        self.assertEqual((main, side_x, block), (613, 633, 930))

        # Maximized 1920x1080 / 3440x1440: expands across full content width,
        # growing main dynamically while capping side at +160 design px.
        two_w, main_w, side_x_w, block_w = kit_page.column_layout(SCENE_COLUMNS, 1800, 1.0)
        self.assertTrue(two_w)
        self.assertEqual(block_w, 1800)
        self.assertGreater(main_w, 1200)
        self.assertLessEqual(block_w - side_x_w, SCENE_COLUMNS.side + 160)

        # Narrow Windows half-screen snap: cleanly collapses to single column (no occlusion).
        two_n, main_n, _side_n, block_n = kit_page.column_layout(SCENE_COLUMNS, 700, 1.0)
        self.assertFalse(two_n)
        self.assertEqual(block_n, 613)
        self.assertEqual(main_n, 613)

    def test_ui_scale_preference_round_trips_in_library_state(self):
        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp) / "library.json"
            self.assertEqual(settings_mod.load_ui_scale(lib), "auto")
            for choice in ("0.85", "1.0", "1.25", "1.5", "1.75", "2.0", "auto"):
                settings_mod.save_ui_scale(choice, lib)
                self.assertEqual(settings_mod.load_ui_scale(lib), choice)
            with self.assertRaises(ValueError):
                settings_mod.save_ui_scale("3.5", lib)

    def test_window_chrome_stores_minimum_size_floor(self):
        root = tk.Tk()
        root.withdraw()
        try:
            chrome = WindowChrome(root)
            chrome.set_min_size(920, 640)
            self.assertEqual(chrome._min_size, (920, 640))
            chrome.set_min_size(100, 100)
            self.assertEqual(chrome._min_size, (320, 240))
        finally:
            root.destroy()

    def test_apply_ui_scale_sets_toplevel_scale_factor(self):
        root = tk.Tk()
        root.withdraw()
        try:
            applied = ui_scale_mod.apply_ui_scale(root, "1.25")
            self.assertAlmostEqual(applied, 1.25, places=3)
            self.assertAlmostEqual(ui_scale_mod.ui_scale(root), 1.25, places=3)
        finally:
            root.destroy()


class EditorDispatchReturnContractTests(unittest.TestCase):
    def test_dispatch_has_no_bare_returns_that_stall_native_event_ack(self):
        src = Path(__file__).resolve().parents[1].joinpath("dolly", "editor_dispatch.py").read_text(encoding="utf-8")
        tree = ast.parse(src)
        for node in tree.body:
            if isinstance(node, ast.FunctionDef) and node.name in ("dispatch", "_dispatch"):
                def walk(n):
                    for ch in ast.iter_child_nodes(n):
                        if isinstance(ch, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                            continue
                        if isinstance(ch, ast.Return):
                            self.assertIsNotNone(
                                ch.value,
                                f"{node.name} line {ch.lineno} has a bare return (returns None, stalling event ack)",
                            )
                        walk(ch)
                walk(node)

    def test_god_rays_event_is_acknowledged_and_subsequent_events_run(self):
        acked: list[int] = []
        w2_published: list[dict] = []

        class _FakeBridge:
            def editor_status(self):
                return {
                    "enabled": True,
                    "dropped_events": 0,
                    "events": [
                        {
                            "sequence": 10,
                            "action": "set_wave2_post_fx",
                            "value": 0.0,
                            "pose": [0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0],
                        },
                        {
                            "sequence": 11,
                            "action": "set_wave2_post_fx",
                            "value": 1.0,
                            "pose": [1.0, 1.2, 0.96, 0.5, 0.0, 0.0, 0.0],
                        },
                    ],
                }

            def configure_wave2_post_fx(self, cfg):
                w2_published.append(dict(cfg))

            def acknowledge_editor_event(self, seq):
                acked.append(seq)

        class _FakeApp:
            closed = False
            _editor_closed = False
            busy = False
            native_editor_active = True
            _attach_roster_at = 1e18

            def __init__(self):
                self.bridge = _FakeBridge()
                self._wave2_post_fx = None
                self.status_text = type("S", (), {"set": lambda _s, _v: None})()
                self.controller = type(
                    "C", (), {"native_bridge": self.bridge, "status": lambda _s: {"connected": True}}
                )()

            def _error(self, _title, exc):
                raise exc

        app = _FakeApp()
        orig_bridge = editor_session._bridge
        orig_cfg = editor_session.configure
        try:
            editor_session._bridge = lambda _a: app.bridge
            editor_session.configure = lambda _a: None
            editor_session.poll(app)
        finally:
            editor_session._bridge = orig_bridge
            editor_session.configure = orig_cfg

        self.assertEqual(acked, [10, 11])
        self.assertTrue(app._wave2_post_fx["god_rays"])
        self.assertAlmostEqual(app._wave2_post_fx["god_rays_intensity"], 1.2, places=3)
        self.assertEqual(len(w2_published), 2)


if __name__ == "__main__":
    unittest.main()
