"""Tests for L1-05 tokenized output path templates, categorized saves, and opt-in timing sidecars."""
from __future__ import annotations

from datetime import datetime
import json
from pathlib import Path
import tempfile
import unittest

from dolly import file_ops
from dolly import video_export
from dolly.path import Keyframe, Project


class OutputTemplateValidationTests(unittest.TestCase):
    def test_all_presets_validate_and_resolve_inside_base(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            ctx = {
                "demo": "match_98765432",
                "match": "98765432",
                "shot": "Mid Boss Teamfight",
                "hero": "Abrams Detective",
                "tick": 12480,
                "pass": "color",
                "res": "1920x1080",
                "fps": 60,
                "date": "20261211_201500",
            }
            for label, tpl in file_ops.OUTPUT_TEMPLATE_PRESETS:
                self.assertEqual(file_ops.validate_output_template(tpl), tpl, msg=label)
                resolved = file_ops.resolve_output_template(tpl, root, ctx, suffix=".mp4")
                resolved.resolve().relative_to(root.resolve())
                self.assertEqual(resolved.suffix, ".mp4")

    def test_auto_take_increments_past_existing_and_partial(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            ctx = {"shot": "opener", "date": "20261211"}
            tpl = "{shot}/{shot}_{date}_{take}"
            first = file_ops.resolve_output_template(tpl, root, ctx, suffix=".mp4")
            self.assertEqual(first.name, "opener_20261211_t01.mp4")

            first.parent.mkdir(parents=True, exist_ok=True)
            first.write_bytes(b"done")
            second = file_ops.resolve_output_template(tpl, root, ctx, suffix=".mp4")
            self.assertEqual(second.name, "opener_20261211_t02.mp4")

            partial = second.with_name("opener_20261211_t02.partial.mp4")
            partial.write_bytes(b"recording")
            third = file_ops.resolve_output_template(tpl, root, ctx, suffix=".mp4")
            self.assertEqual(third.name, "opener_20261211_t03.mp4")

    def test_rejects_traversal_unknown_tokens_and_reserved_names(self):
        bad_templates = [
            "",
            "   ",
            "../{shot}",
            "{shot}/../../escape",
            "/abs/{shot}",
            "C:/drive/{shot}",
            "{unknown}_{shot}",
            "{shot!r}",
            "{shot:10}",
            "CON/{shot}",
            "{shot}/NUL",
            "a/b/c/d/e",
            "bad<name>/{shot}",
            "ctrl\x01/{shot}",
            "{shot}.",
        ]
        for tpl in bad_templates:
            with self.assertRaises(ValueError, msg=f"Should reject {tpl!r}"):
                file_ops.validate_output_template(tpl)

    def test_sanitizes_reserved_and_traversal_token_values(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            out = file_ops.resolve_output_template(
                "{match}/{shot}_{hero}_{take}",
                root,
                {"match": "../../CON", "shot": "NUL", "hero": "LPT1.bad:name"},
                suffix=".mkv",
            )
            out.resolve().relative_to(root.resolve())
            parts = out.relative_to(root.resolve()).parts
            self.assertFalse(any(p.split(".")[0].upper() in {"CON", "NUL", "LPT1"} for p in parts))
            self.assertNotIn("..", str(out))

    def test_templated_video_path_infers_match_id_from_demo(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            now = datetime(2026, 12, 11, 20, 30, 0)
            out = video_export.templated_video_path(
                "{match}/{demo}_{shot}_{tick}_{fps}fps_{take}",
                root,
                shot_name="Final Push",
                demo_name="B:/replays/match_45678901.dem",
                tick=9800,
                fps=120,
                suffix=".mov",
                now=now,
            )
            self.assertEqual(out.parent.name, "45678901")
            self.assertEqual(out.name, "match_45678901_Final Push_9800_120fps_t01.mov")


class CategorizedSavesTests(unittest.TestCase):
    def test_categorized_save_dirs_and_filename_suggestions(self):
        with tempfile.TemporaryDirectory() as folder:
            base = Path(folder) / "DeadlockDolly"
            replay_dir = file_ops.categorized_save_dir("replay", base_root=base)
            stage_dir = file_ops.categorized_save_dir("stage", base_root=base)
            pack_dir = file_ops.categorized_save_dir("pack", base_root=base)
            self.assertTrue(replay_dir.is_dir())
            self.assertTrue(stage_dir.is_dir())
            self.assertTrue(pack_dir.is_dir())
            self.assertEqual(replay_dir.relative_to(base).parts, ("Shots", "Replay"))
            self.assertEqual(stage_dir.relative_to(base).parts, ("Shots", "Stage"))
            self.assertEqual(pack_dir.relative_to(base).parts, ("ShotPacks",))

            with self.assertRaises(ValueError):
                file_ops.categorized_save_dir("unknown", base_root=base)

            self.assertEqual(file_ops.suggest_shot_filename("Intro Shot"), "Intro Shot.dolly.json")
            self.assertEqual(file_ops.suggest_shot_filename("Intro.dolly.json"), "Intro.dolly.json")
            self.assertEqual(file_ops.suggest_shot_filename("CON"), "_CON.dolly.json")
            self.assertEqual(file_ops.suggest_shot_filename("Boss Scene", pack=True), "Boss Scene.dlypack")


class SidecarFinalizationAndFriendlyLoadTests(unittest.TestCase):
    def _sample_project(self) -> Project:
        return Project(
            name="Hideout Intro",
            keyframes=[Keyframe(0.0, 0, 0, 0, 0, 0, 90), Keyframe(2.0, 20, 0, 0, 0, 0, 90)],
        )

    def test_default_finalization_removes_bare_shot_json(self):
        with tempfile.TemporaryDirectory() as folder:
            take_dir = Path(folder) / "take_01"
            take_dir.mkdir()
            video = take_dir / "take_01.mp4"
            video.write_bytes(b"mp4")
            (take_dir / "shot.json").write_text(json.dumps({"format": "deadlock-dolly-shot", "version": 1}),
                                                encoding="utf-8")
            world_dir = take_dir / "world"
            world_dir.mkdir()
            (world_dir / "shot.json").write_text(json.dumps({"format": "deadlock-dolly-shot", "version": 1}),
                                                 encoding="utf-8")

            res = video_export.finalize_take_sidecar(
                video, folder=take_dir, keep_timing_sidecar=False, save_project_copy=False,
            )
            self.assertIsNone(res["timing_sidecar"])
            self.assertIsNone(res["project_copy"])
            self.assertFalse((take_dir / "shot.json").exists())
            self.assertFalse((world_dir / "shot.json").exists())
            self.assertFalse((take_dir / "metadata").exists())

    def test_opt_in_timing_sidecar_and_reloadable_project_copy(self):
        with tempfile.TemporaryDirectory() as folder:
            take_dir = Path(folder) / "take_02"
            take_dir.mkdir()
            video = take_dir / "take_02.mp4"
            video.write_bytes(b"mp4")
            (take_dir / "shot.json").write_text(json.dumps({"format": "deadlock-dolly-shot", "version": 1}),
                                                encoding="utf-8")
            proj = self._sample_project()

            res = video_export.finalize_take_sidecar(
                video, folder=take_dir, keep_timing_sidecar=True,
                project=proj, save_project_copy=True,
            )
            self.assertFalse((take_dir / "shot.json").exists())
            self.assertEqual(res["timing_sidecar"], take_dir / "metadata" / "take_02_timing.json")
            self.assertTrue(res["timing_sidecar"].is_file())
            self.assertEqual(res["project_copy"], take_dir / "project" / "take_02.dolly.json")
            self.assertTrue(res["project_copy"].is_file())

            reloaded, _ver = Project.load_versioned(res["project_copy"])
            self.assertEqual(reloaded.name, "Hideout Intro")
            self.assertEqual(len(reloaded.keyframes), 2)

    def test_opening_timing_sidecar_as_project_explains_difference(self):
        with tempfile.TemporaryDirectory() as folder:
            sidecar = Path(folder) / "shot.json"
            sidecar.write_text(json.dumps({"format": "deadlock-dolly-shot", "version": 1}), encoding="utf-8")
            with self.assertRaises(ValueError) as ctx:
                Project.load_versioned(sidecar)
            msg = str(ctx.exception)
            self.assertIn("NLE timing sidecar", msg)
            self.assertIn(".dolly.json", msg)


if __name__ == "__main__":
    unittest.main()
