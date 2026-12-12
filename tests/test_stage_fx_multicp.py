"""Tests for L3-13 multi-CP particle animation sets (DLYFX002, CP0-CP3)."""
from __future__ import annotations

import math
import mmap
import pathlib
import unittest

from dolly import native_bridge, object_wire, stage_fx

ROOT = pathlib.Path(__file__).resolve().parent.parent
PROTOCOL_HEADER = ROOT / "native" / "include" / "dolly_protocol.hpp"
STAGE_FX_HEADER = ROOT / "native" / "include" / "dolly_stage_fx.hpp"
EDITOR_HEADER = ROOT / "native" / "include" / "dolly_editor.hpp"


class MultiCpLayoutParityTests(unittest.TestCase):
    def test_dlyfx002_appended_after_fx_filter_without_shifting_offsets(self):
        # Every existing offset inside SCENE_FX_FILTER_MAPPING_BYTES stays invariant.
        self.assertEqual(object_wire.SCENE_SANDBOX_OFFSET, 2158592)
        self.assertEqual(object_wire.SCENE_RIG_OFFSET, 2191360)
        self.assertEqual(object_wire.SCENE_ANIM_OFFSET, 2203648)
        self.assertEqual(object_wire.SCENE_ANIM_WAVE_OFFSET, 2269184)
        self.assertEqual(object_wire.SCENE_COLLAB_OFFSET, 2277376)
        self.assertEqual(object_wire.SCENE_FX_FILTER_OFFSET, 2281472)
        self.assertEqual(object_wire.SCENE_DEMO_WORKSPACE_OFFSET, 2294784)
        self.assertEqual(object_wire.SCENE_FX_FILTER_MAPPING_BYTES, 2297856)
        self.assertEqual(stage_fx.FX_OFFSET, 2203648 + 57344)

        # DLYFX002 appends a 16 KiB extension page starting at 2,297,856.
        self.assertEqual(object_wire.SCENE_FX_CP_OFFSET, 2297856)
        self.assertEqual(object_wire.SCENE_FX_CP_PAGE_BYTES, 16384)
        self.assertEqual(object_wire.SCENE_FX_CP_MAPPING_BYTES, 2314240)
        self.assertEqual(stage_fx.CP_OFFSET, object_wire.SCENE_FX_CP_OFFSET)
        self.assertEqual(stage_fx.CP_PAGE_BYTES, object_wire.SCENE_FX_CP_PAGE_BYTES)
        self.assertEqual(stage_fx.CP_BLOCK_BYTES, 12320)
        self.assertLessEqual(stage_fx.CP_BLOCK_BYTES, stage_fx.CP_PAGE_BYTES)
        self.assertEqual(native_bridge.MAPPING_BYTES, object_wire.SCENE_CONSTRAINTS_MAPPING_BYTES)

    def test_python_and_cpp_struct_sizes_and_offsets_match(self):
        self.assertEqual(stage_fx.CP_HEADER.size, 32)
        self.assertEqual(stage_fx.CP_TRACK.size, 32)
        self.assertEqual(stage_fx.CP_KEY.size, 16)
        self.assertEqual(stage_fx.CP_BLOCK_BYTES, 32 + 128 * 32 + 512 * 16)

        protocol = PROTOCOL_HEADER.read_text(encoding="utf-8")
        self.assertIn("kEditorStageFxCpOffset == 2297856", protocol)
        self.assertIn("kEditorStageFxCpPageBytes = 16384", protocol)
        self.assertIn("kEditorStageConstraintsOffset == 2314240", protocol)
        self.assertIn("kMappingBytes == 2330624", protocol)

        fx_hdr = STAGE_FX_HEADER.read_text(encoding="utf-8")
        self.assertIn("sizeof(CpWireHeader) == 32", fx_hdr)
        self.assertIn("sizeof(CpWireTrack) == 32", fx_hdr)
        self.assertIn("sizeof(CpWireKey) == 16", fx_hdr)
        self.assertIn("sizeof(CpWireBlock) == 12320", fx_hdr)
        self.assertIn("offsetof(CpWireBlock, sequence) == 8", fx_hdr)

        ed_hdr = EDITOR_HEADER.read_text(encoding="utf-8")
        self.assertIn("sizeof(EditorStageFxCpConfig) == 12320", ed_hdr)


class MultiCpModelAndEvalTests(unittest.TestCase):
    def test_dlyfx001_backward_compatibility(self):
        cues, idx = stage_fx.add_cue(
            [], "particles/abilities/dynamo/dynamo_singularity.vpcf",
            start_s=1.0, duration_s=3.0, cp1_radius=250.0,
        )
        self.assertEqual(idx, 0)
        self.assertNotIn("cp_tracks", cues[0])
        self.assertEqual(cues[0]["cp1_radius"], 250.0)
        raw_v1 = stage_fx.pack(2, cues)
        parsed_v1 = stage_fx.unpack(raw_v1)
        self.assertEqual(parsed_v1["cues"][0]["cp1_radius"], 250.0)
        self.assertNotIn("cp_tracks", parsed_v1["cues"][0])
        # DLYFX002 packs cleanly with 0 tracks for legacy cues.
        raw_v2 = stage_fx.pack_cp(2, cues)
        parsed_v2 = stage_fx.unpack_cp(raw_v2)
        self.assertEqual(parsed_v2, {"sequence": 2, "tracks": {}})

    def test_validate_and_normalize_cp_tracks_tuple_and_dict_keys(self):
        cues = stage_fx.validate([{
            "id": 1,
            "path": "particles/abilities/bebop/bebop_beam.vpcf",
            "cp_tracks": {
                2: {"interp": "cubic", "keys": [(1.0, 10, 20, 30), (0.0, 0, 0, 0)]},
                "0": {"target_uid": 7, "target_anchor": "chest"},
                "3": {"interp": "linear", "target_uid": 0, "keys": []},  # empty -> omitted
            },
        }])
        tracks = cues[0]["cp_tracks"]
        self.assertEqual(list(tracks.keys()), ["0", "2"])
        self.assertEqual(tracks["0"]["target_uid"], 7)
        self.assertEqual(tracks["0"]["target_anchor"], "chest")
        self.assertEqual(tracks["2"]["interp"], "cubic")
        # Keys sorted ascending by t.
        self.assertEqual([k["t"] for k in tracks["2"]["keys"]], [0.0, 1.0])
        self.assertEqual(tracks["2"]["keys"][1]["value"], [10.0, 20.0, 30.0])

    def test_linear_and_cubic_interpolation(self):
        lin_track = stage_fx.validate_cp_track({
            "interp": "linear",
            "keys": [(0.0, 0.0, 10.0, 20.0), (2.0, 100.0, 50.0, -20.0)],
        })
        self.assertEqual(stage_fx.evaluate_cp_track(lin_track, -0.5), [0.0, 10.0, 20.0])
        self.assertEqual(stage_fx.evaluate_cp_track(lin_track, 1.0), [50.0, 30.0, 0.0])
        self.assertEqual(stage_fx.evaluate_cp_track(lin_track, 3.0), [100.0, 50.0, -20.0])
        self.assertIsNone(stage_fx.evaluate_cp_track(lin_track, math.nan))

        cub_track = stage_fx.validate_cp_track({
            "interp": "cubic",
            "keys": [(0.0, 0.0, 0.0, 0.0), (1.0, 10.0, 0.0, 0.0), (2.0, 0.0, 0.0, 0.0)],
        })
        self.assertEqual(stage_fx.evaluate_cp_track(cub_track, 0.0), [0.0, 0.0, 0.0])
        self.assertEqual(stage_fx.evaluate_cp_track(cub_track, 1.0), [10.0, 0.0, 0.0])
        self.assertEqual(stage_fx.evaluate_cp_track(cub_track, 2.0), [0.0, 0.0, 0.0])
        mid = stage_fx.evaluate_cp_track(cub_track, 0.5)
        self.assertGreater(mid[0], 4.0)
        self.assertLess(mid[0], 7.0)

    def test_editing_helpers_prune_and_retime(self):
        cues, idx = stage_fx.add_cue([], "particles/abilities/bebop/bebop_beam.vpcf", duration_s=4.0)
        cues = stage_fx.set_cp_key(cues, idx, 1, 0.0, (0, 0, 0))
        cues = stage_fx.set_cp_key(cues, idx, 1, 2.0, (100, 0, 0), interp="cubic")
        cues = stage_fx.set_cp_track(cues, idx, 2, target_uid=55, target_anchor="head")
        self.assertEqual(len(cues[0]["cp_tracks"]["1"]["keys"]), 2)
        self.assertEqual(cues[0]["cp_tracks"]["2"]["target_uid"], 55)

        # Retime scales CP key timestamps alongside cue start/duration.
        retimed = stage_fx.retime(cues, 0.5)
        self.assertEqual([k["t"] for k in retimed[0]["cp_tracks"]["1"]["keys"]], [0.0, 1.0])

        # Prune clears missing target_uid (dropping empty target-only track).
        pruned = stage_fx.prune(cues, uids={10}, characters={10})
        self.assertNotIn("2", pruned[0]["cp_tracks"])
        # Prune resets non-character body anchor back to origin.
        pruned_prop = stage_fx.prune(cues, uids={55}, characters=set())
        self.assertEqual(pruned_prop[0]["cp_tracks"]["2"]["target_anchor"], "origin")

        # Delete key and clear track.
        cues = stage_fx.delete_cp_key(cues, idx, 1, 2.0)
        self.assertEqual(len(cues[0]["cp_tracks"]["1"]["keys"]), 1)
        cues = stage_fx.clear_cp_track(cues, idx, 1)
        cues = stage_fx.clear_cp_track(cues, idx, 2)
        self.assertNotIn("cp_tracks", cues[0])

    def test_pack_cp_unpack_cp_roundtrip_and_rejection(self):
        cues, idx = stage_fx.add_cue([], "particles/abilities/bebop/bebop_beam.vpcf", duration_s=4.0)
        cues = stage_fx.set_cp_key(cues, idx, 0, 0.0, (1.5, 2.5, 3.5))
        cues = stage_fx.set_cp_key(cues, idx, 1, 0.5, (10.0, 20.0, 30.0), interp="cubic")
        cues = stage_fx.set_cp_key(cues, idx, 1, 1.5, (40.0, 50.0, 60.0), interp="cubic")
        cues = stage_fx.set_cp_track(cues, idx, 3, target_uid=99, target_anchor="hand_r")

        blob = stage_fx.pack_cp(8, cues)
        self.assertEqual(len(blob), stage_fx.CP_BLOCK_BYTES)
        parsed = stage_fx.unpack_cp(blob)
        self.assertEqual(parsed["sequence"], 8)
        self.assertEqual(set(parsed["tracks"].keys()), {(1, 0), (1, 1), (1, 3)})
        self.assertEqual(parsed["tracks"][(1, 1)]["interp"], "cubic")
        self.assertEqual(parsed["tracks"][(1, 3)]["target_uid"], 99)
        self.assertEqual(parsed["tracks"][(1, 3)]["target_anchor"], "hand_r")

        # Zeroed buffer returns None.
        self.assertIsNone(stage_fx.unpack_cp(bytes(stage_fx.CP_BLOCK_BYTES)))
        # Odd sequence rejected.
        bad = bytearray(blob)
        stage_fx.CP_HEADER.pack_into(bad, 0, stage_fx.CP_MAGIC, 9, stage_fx.CP_ABI, 0, 3, 3, 0)
        with self.assertRaises(ValueError):
            stage_fx.unpack_cp(bytes(bad))

    def test_valid_action_cp_ops(self):
        self.assertTrue(stage_fx.valid_action(1, 0, [6, 2, 1.25, 10, -20, 30, 1]))
        self.assertFalse(stage_fx.valid_action(1, 0, [6, 4, 1.25, 10, -20, 30, 0]))
        self.assertTrue(stage_fx.valid_action(1, 0, [7, 1, 0, 1, 42, 2, 0]))
        self.assertFalse(stage_fx.valid_action(1, 0, [7, 1, 0, 0, 0, 2, 0]))
        self.assertTrue(stage_fx.valid_action(1, 0, [7, 1, 1, 1.25, 0, 0, 0]))
        self.assertTrue(stage_fx.valid_action(1, 0, [7, 3, 2, 0, 0, 0, 0]))

    def test_native_bridge_publishes_dlyfx002_seqlocked(self):
        memory = mmap.mmap(-1, native_bridge.MAPPING_BYTES)
        bridge = native_bridge.NativeBridge.create(
            mapping_factory=lambda _n, _s: memory, start_heartbeat=False,
        )
        try:
            cues, idx = stage_fx.add_cue([], "particles/abilities/bebop/bebop_beam.vpcf")
            cues = stage_fx.set_cp_key(cues, idx, 1, 0.0, (10, 20, 30))
            cues = stage_fx.set_cp_key(cues, idx, 1, 1.0, (50, 60, 70))
            bridge.configure_stage_fx(cues)
            raw_v1 = memory[stage_fx.FX_OFFSET:stage_fx.FX_OFFSET + stage_fx.BLOCK_BYTES]
            raw_v2 = memory[stage_fx.CP_OFFSET:stage_fx.CP_OFFSET + stage_fx.CP_BLOCK_BYTES]
            self.assertEqual(len(stage_fx.unpack(raw_v1)["cues"]), 1)
            cp_parsed = stage_fx.unpack_cp(raw_v2)
            self.assertIsNotNone(cp_parsed)
            self.assertEqual(len(cp_parsed["tracks"][(1, 1)]["keys"]), 2)
        finally:
            bridge.close()
            memory.close()


if __name__ == "__main__":
    unittest.main()
