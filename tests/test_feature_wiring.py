"""Automated feature-wiring guard for Deadlock Dolly.

Prevents features added in multi-feature sprints or overnight plans from
landing as orphaned backend modules, UI stubs, or unwired C++ static libraries.
"""
from __future__ import annotations

import ast
from dataclasses import replace
from pathlib import Path
import re
from types import SimpleNamespace
import unittest

from dolly import (
    anim_timeline,
    camera_rigs,
    editor_actions,
    editor_dispatch,
    editor_wire,
    fog_volumes,
    object_library,
    object_picker,
    path as path_mod,
    ragdoll_settle,
    stage_constraints,
)

ROOT = Path(__file__).resolve().parents[1]
DOLLY_DIR = ROOT / "dolly"
NATIVE_SRC = ROOT / "native" / "src"
NATIVE_INC = ROOT / "native" / "include"


from core_helpers import FakeVar as _StubVar


class _StubController:
    def __init__(self):
        self.stage_session = {"map": "dl_midtown"}
        self._stage_map = "dl_midtown"
        self._recording = False
        self._samples = []
        self._actor_uid = 0
        self._start_s = 0.0
        self._hero_id = "abrams"

    def stage_hero_take_recorder(self):
        return SimpleNamespace(
            is_recording=self._recording,
            actor_uid=self._actor_uid,
            start_time_s=self._start_s,
            hero_id=self._hero_id,
        )

    def hero_take_recording_active(self):
        return self._recording

    def start_hero_take_recording(self, actor_uid, *, start_time_s=0.0, hero_id="",
                                  model_path="", actor_position=None, actor_angles=None,
                                  sample_hz=30.0, sampler=None, enter_play_hero=True,
                                  bake_mode="dense", capture_vfx=True):
        from dolly.hero_take_recorder import HeroTakeSample
        self._recording = True
        self._actor_uid = int(actor_uid)
        self._start_s = float(start_time_s)
        self._hero_id = hero_id or "abrams"
        self.last_take_options = {
            "model_path": model_path,
            "actor_position": actor_position,
            "actor_angles": actor_angles,
            "enter_play_hero": enter_play_hero,
            "bake_mode": bake_mode,
            "capture_vfx": capture_vfx,
        }
        self._samples = [
            HeroTakeSample(t=0.0, x=0.0, y=0.0, z=0.0, yaw=0.0, speed=0.0,
                           grounded=True, crouch=False, hero_id=self._hero_id),
            HeroTakeSample(t=1.0, x=180.0, y=0.0, z=0.0, yaw=0.0, speed=180.0,
                           grounded=True, crouch=False, hero_id=self._hero_id),
        ]
        return {"hero_take_recording": True}

    def stop_hero_take_recording(self, *, cancel=False):
        self._recording = False
        if cancel:
            self._samples = []
            return []
        return list(self._samples)

    def _native_bridge(self):
        return SimpleNamespace(status=lambda: {"applied_pose": [100.0, 200.0, 64.0, 0.0, 45.0, 0.0, 90.0]})


class _StubApp:
    def __init__(self, project=None):
        self.project = project or path_mod.Project()
        self.controller = _StubController()
        self.status_text = _StubVar()
        self._scene_selected = 0
        self._history_edit_group = None
        self._anim_playhead_s = 1.0
        self.busy = False
        self.camera_tree = None
        self.published = 0

    def _commit_project(self, candidate, select_time=None):
        self.project = candidate

    def _selection_index(self, _tree):
        return None

    def _mark_dirty(self):
        pass


class FeatureWiringTests(unittest.TestCase):
    def test_in_game_camera_rig_sends_apply_camera_rig_not_capture(self):
        src = (NATIVE_SRC / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        match = re.search(r"void draw_camera_rig\([^)]*\)\s*\{.*?\n\}", src, re.DOTALL)
        self.assertIsNotNone(match, "draw_camera_rig missing from dolly_rail_drawers.cpp")
        body = match.group(0)
        self.assertIn("EditorAction::ApplyCameraRig", body)
        self.assertNotIn("EditorAction::Capture", body)

        app = _StubApp()
        editor_dispatch.dispatch(
            app,
            {"action": "apply_camera_rig", "value": 0.0, "pose": [3.0, 1.0, 4.0, 220.0, 360.0, 32.0, 24.0]},
            None,
            publish=lambda: setattr(app, "published", app.published + 1),
        )
        self.assertGreaterEqual(len(app.project.keyframes), 24)
        self.assertEqual(len(app.project.camera_rigs), 1)
        self.assertEqual(app.project.camera_rigs[0].rig_type, "orbit")
        self.assertGreaterEqual(app.published, 1)

    def test_fog_volumes_wired_in_native_and_desktop_ui(self):
        rail = (NATIVE_SRC / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        scene_ui = (NATIVE_SRC / "dolly_sandbox_scene_ui.cpp").read_text(encoding="utf-8")
        gui_src = (DOLLY_DIR / "gui.py").read_text(encoding="utf-8")
        scene_page = (DOLLY_DIR / "ui" / "scene_page.py").read_text(encoding="utf-8")

        self.assertIn("kPlaceFogVolume", rail)
        self.assertIn("item->fog_volume()", rail)
        self.assertIn("draw_fog_volume_helper", scene_ui)
        self.assertIn("FOG_VOLUME_LABEL", scene_page)
        self.assertIn("place_fog_volume", gui_src)

        app = _StubApp()
        pub = lambda: setattr(app, "published", app.published + 1)
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_place_light", "value": 6.0, "pose": [10.0, 20.0, 30.0, 0.0, 0.0, 0.0, 1.0]},
            None,
            publish=pub,
        )
        self.assertEqual(len(app.project.objects), 1)
        self.assertTrue(app.project.objects[0].is_fog_volume)

        # Shape toggle (Box -> Sphere) + preset pill + height falloff update
        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_light_type", "value": 0.0, "pose": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertEqual(app.project.objects[0].light_type, "spot")

        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_softness", "value": 0.0, "pose": [0.4, 0.0, 0.6, 0.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertAlmostEqual(app.project.objects[0].softness, 0.4, places=3)
        self.assertAlmostEqual(app.project.objects[0].fog_height_falloff, 0.6, places=3)

        editor_dispatch.dispatch(
            app,
            {"action": "scene_sandbox_set_softness", "value": 0.0, "pose": [0.4, 0.0, -1.0, 0.0, 4.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertEqual(app.project.objects[0].light_type, "spot")  # neon_smoke is sphere

    def test_stage_constraints_wired_in_native_runtime_and_ui(self):
        runtime_src = (NATIVE_SRC / "dolly_scene_sandbox_runtime_win.cpp").read_text(encoding="utf-8")
        editor_win = (NATIVE_SRC / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        rail = (NATIVE_SRC / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")

        self.assertIn('#include "dolly_stage_constraints.hpp"', runtime_src)
        self.assertIn("stage_constraints::evaluate(", runtime_src)
        self.assertIn("stage_constraints::decode(", editor_win)
        self.assertIn("EditorAction::SceneStageConstraint", rail)

        proj = path_mod.Project()
        proj = object_picker.place_stock_prop(proj, "models/props/crate.vmdl_c", [0.0, 0.0, 0.0], name="Prop")
        proj = object_picker.place_stock_prop(proj, "models/heroes_staging/abrams/abrams.vmdl_c", [50.0, 0.0, 0.0], name="Abrams")
        app = _StubApp(proj)
        pub = lambda: setattr(app, "published", app.published + 1)

        # Add constraint (op=0)
        editor_dispatch.dispatch(
            app,
            {"action": "scene_stage_constraint", "value": 0.0, "pose": [0.0, 1.0, 0.0, 5.0, 1.0, 1.0, 0.0]},
            None,
            publish=pub,
        )
        cons = app.project.anim_timeline.get("constraints", [])
        self.assertEqual(len(cons), 1)
        cid = cons[0]["id"]

        # Set & key influence (op=2)
        editor_dispatch.dispatch(
            app,
            {"action": "scene_stage_constraint", "value": float(cid), "pose": [2.0, 0.5, 1.0, 1.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertEqual(len(app.project.anim_timeline["constraints"][0]["influence_keys"]), 1)

        # Toggle mute (op=3)
        editor_dispatch.dispatch(
            app,
            {"action": "scene_stage_constraint", "value": float(cid), "pose": [3.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertTrue(app.project.anim_timeline["constraints"][0]["muted"])

        # Prop handoff (op=1)
        editor_dispatch.dispatch(
            app,
            {"action": "scene_stage_constraint", "value": 0.0, "pose": [1.0, 1.0, 0.0, 4.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertGreaterEqual(len(app.project.anim_timeline["constraints"]), 2)

        # Bake to Move keys & remove constraints (op=5)
        editor_dispatch.dispatch(
            app,
            {"action": "scene_stage_constraint", "value": 0.0, "pose": [5.0, 1.0, 30.0, 0.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertEqual(app.project.anim_timeline.get("constraints", []), [])

    def test_hero_take_and_ragdoll_wired_in_ui_and_dispatch(self):
        rail = (NATIVE_SRC / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        gui_src = (DOLLY_DIR / "gui.py").read_text(encoding="utf-8")
        self.assertIn("EditorAction::SceneHeroTake", rail)
        self.assertIn("EditorAction::SceneRagdollSettle", rail)
        self.assertIn("_toggle_hero_take", gui_src)
        self.assertIn("_settle_hero_ragdoll", gui_src)

        proj = path_mod.Project()
        proj = object_picker.place_stock_prop(
            proj, "models/heroes_staging/abrams/abrams.vmdl_c", [0.0, 0.0, 12.0], name="Abrams",
        )
        app = _StubApp(proj)
        pub = lambda: setattr(app, "published", app.published + 1)

        # Start and stop-bake live hero take
        editor_dispatch.dispatch(
            app,
            {"action": "scene_hero_take", "value": 0.0, "pose": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertTrue(app.controller.hero_take_recording_active())
        editor_dispatch.dispatch(
            app,
            {"action": "scene_hero_take", "value": 0.0, "pose": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertFalse(app.controller.hero_take_recording_active())
        self.assertTrue(app.project.anim_timeline.get("moves"))

        # Ragdoll pose settle
        editor_dispatch.dispatch(
            app,
            {"action": "scene_ragdoll_settle", "value": 0.0, "pose": [1.0, 260.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            None,
            publish=pub,
        )
        self.assertTrue(app.project.anim_timeline.get("poses"))

    def test_public_editor_dispatch_feature_helpers_have_callers(self):
        dispatch_src = (DOLLY_DIR / "editor_dispatch.py").read_text(encoding="utf-8")
        other_sources = [
            p.read_text(encoding="utf-8", errors="ignore")
            for p in DOLLY_DIR.rglob("*.py")
            if p.name != "editor_dispatch.py"
        ]
        tree = ast.parse(dispatch_src)
        public_helpers = {
            node.name for node in tree.body
            if isinstance(node, ast.FunctionDef) and not node.name.startswith("_")
            and node.name not in (
                "dispatch", "collab_stage_edit", "remove_camera_rig",
                "anim_audio_load_samples",  # legacy compatibility alias
            )
        }
        # Every public feature helper in editor_dispatch.py must be referenced by
        # another function inside editor_dispatch.py (via dispatch) or another dolly/ module.
        from collections import Counter
        call_re = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(")
        counts = Counter(call_re.findall(dispatch_src))
        for src in other_sources:
            counts.update(call_re.findall(src))
        for name in sorted(public_helpers):
            self.assertGreater(
                counts[name] - 1, 0,
                f"editor_dispatch.{name}() has no callers in dolly/ — unwired feature!",
            )

    def test_every_native_feature_header_is_used_in_runtime(self):
        # Feature headers that belong to runtime subsystems must be included by
        # at least one non-self native runtime translation unit or runtime header.
        feature_headers = (
            "dolly_stage_constraints.hpp",
            "dolly_fog_volume.hpp",
            "dolly_replay_lift.hpp",
            "dolly_stage_fx.hpp",
            "dolly_wave2_wire.hpp",
        )
        runtime_files = list(NATIVE_SRC.glob("*.cpp")) + list(NATIVE_INC.glob("*.hpp"))
        for hdr in feature_headers:
            stem = Path(hdr).stem
            includers = [
                p.name for p in runtime_files
                if p.stem != stem and f'#include "{hdr}"' in p.read_text(encoding="utf-8", errors="ignore")
            ]
            self.assertTrue(
                includers,
                f"{hdr} is not included by any native runtime file (only self/tests) — unwired native feature!",
            )

    def test_wave2_features_wired_end_to_end(self):
        rail = (NATIVE_SRC / "dolly_rail_drawers.cpp").read_text(encoding="utf-8")
        panel = (NATIVE_SRC / "dolly_overlay_panel.cpp").read_text(encoding="utf-8")
        overlay = (NATIVE_SRC / "dolly_overlay_win.cpp").read_text(encoding="utf-8")
        reshade = (NATIVE_SRC / "dolly_reshade_win.cpp").read_text(encoding="utf-8")
        gui_src = (DOLLY_DIR / "gui.py").read_text(encoding="utf-8")
        main_src = (DOLLY_DIR / "__main__.py").read_text(encoding="utf-8")

        self.assertIn("EditorAction::SetWave2PostFx", rail)
        self.assertIn("EditorAction::SetWave2Camera", rail)
        self.assertIn("EditorAction::SetShaderCurve", rail)
        self.assertIn("EditorAction::SetCutAttach", rail)
        self.assertIn("EditorAction::ScenePoseLibraryV2", rail)
        self.assertIn("EditorAction::MoveSplineNode", panel)
        self.assertIn("render_viewfinder", overlay)
        self.assertIn("push_shader_curves", reshade)
        self.assertIn("import_mocap_to_stage", gui_src)
        self.assertIn("open_moment_finder", gui_src)
        self.assertIn("open_render_history", gui_src)
        self.assertIn("cli_render", main_src)

    def test_action_table_matches_last_action(self):
        names = editor_actions.ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.LAST_ACTION, 278)
        self.assertEqual(len(names), 279)
        self.assertEqual(names[256], "scene_pose_library_v2")
        self.assertEqual(names[247], "apply_camera_rig")
        self.assertEqual(names[248], "scene_stage_constraint")
        self.assertEqual(names[249], "scene_hero_take")
        self.assertEqual(names[250], "scene_ragdoll_settle")
        self.assertEqual(
            editor_wire.WAVE2_ACTIONS,
            (
                "set_wave2_post_fx",
                "set_wave2_camera",
                "move_spline_node",
                "set_shader_curve",
                "set_cut_attach",
                "scene_pose_library_v2",
            ),
        )


if __name__ == "__main__":
    unittest.main()
