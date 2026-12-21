"""Tests for L1-01 Cross-Demo Event Indexer & Moment Finder."""
from __future__ import annotations

import json
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from dolly import replay_catalog as rc


class ReplayCatalogTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.replays = self.root / "replays"
        self.replays.mkdir()
        self.db_path = self.root / rc.CATALOG_FILENAME

    def _make_demo(self, name: str, payload: bytes, events: dict | None = None, *, short_sidecar: bool = False) -> Path:
        demo = self.replays / name
        demo.write_bytes(payload)
        if events is not None:
            sidecar = demo.with_suffix(".dolly-events.json") if short_sidecar else demo.with_name(demo.name + ".dolly-events.json")
            sidecar.write_text(json.dumps(events, indent=2), encoding="utf-8")
        return demo

    def test_schema_creation_wal_mode_versioning_and_cascade(self):
        """Opening ReplayCatalog creates WAL-mode SQLite tables, version metadata, and rejects newer schemas."""
        with rc.ReplayCatalog(self.db_path) as cat:
            stats = cat.stats()
            self.assertEqual(stats.schema_version, rc.SCHEMA_VERSION)
            self.assertEqual(stats.journal_mode, "wal")
            self.assertEqual(stats.demo_count, 0)
            self.assertEqual(stats.moment_count, 0)

            demo = self._make_demo(
                "10001.dem",
                b"PBDEMS2-demo-one",
                events={
                    "match_id": "10001",
                    "map_name": "street_test",
                    "duration_s": 1420.0,
                    "roster": [{"id": 1, "name": "Alice", "hero": "Abrams", "team": "amber"}],
                    "moments": [
                        {"kind": "ultimate", "tick": 6400, "time_s": 100.0, "hero": "Abrams", "description": "Seismic impact"},
                    ],
                },
            )
            res = cat.index_demo(demo, use_indexer=False)
            self.assertEqual(res.status, "indexed")
            self.assertEqual(cat.stats().moment_count, 1)
            self.assertEqual(cat.stats().roster_count, 1)

            # Removing the demo cascades to roster and moments.
            self.assertTrue(cat.remove_demo(res.sha256))
            self.assertEqual(cat.stats().demo_count, 0)
            self.assertEqual(cat.stats().moment_count, 0)
            self.assertEqual(cat.stats().roster_count, 0)

        # Simulate a newer schema version and confirm CatalogSchemaError is raised.
        conn = sqlite3.connect(str(self.db_path))
        try:
            conn.execute("PRAGMA user_version = 99;")
            conn.commit()
        finally:
            conn.close()
        with self.assertRaises(rc.CatalogSchemaError):
            rc.ReplayCatalog(self.db_path)

    def test_sha256_deduplication_and_force_reindex(self):
        """Identical replay content skips re-indexing by SHA-256 unless force=True."""
        demo_a = self._make_demo(
            "match_20001.dem",
            b"PBDEMS2-shared-content-bytes",
            events={
                "match_id": "20001",
                "map_name": "street_test",
                "duration_s": 900.0,
                "roster": [{"id": 1, "name": "Bob", "hero": "Dynamo", "team": "sapphire"}],
                "moments": [
                    {"kind": "ultimate", "tick": 12800, "time_s": 200.0, "hero": "Dynamo", "description": "4-man Singularity"},
                ],
            },
        )
        # Exact copy of demo_a under a different filename (no sidecar).
        demo_copy = self._make_demo("match_20001_copy.dem", b"PBDEMS2-shared-content-bytes")

        with rc.ReplayCatalog(self.db_path) as cat:
            first = cat.index_demo(demo_a, use_indexer=False)
            self.assertEqual(first.status, "indexed")
            self.assertEqual(first.event_source, "cache")
            self.assertEqual(first.moment_count, 1)

            # Re-indexing same file skips work without calling _extract_demo_payload.
            with patch.object(rc, "_extract_demo_payload", side_effect=AssertionError("should not re-extract")):
                second = cat.index_demo(demo_a, use_indexer=False)
                dup = cat.index_demo(demo_copy, use_indexer=False)
            self.assertEqual(second.status, "skipped")
            self.assertEqual(dup.status, "skipped")
            self.assertEqual(dup.sha256, first.sha256)
            self.assertEqual(cat.stats().demo_count, 1)

            # Updating sidecar + force=True re-indexes in place without duplicating demos.
            sidecar = demo_a.with_name(demo_a.name + ".dolly-events.json")
            sidecar.write_text(json.dumps({
                "match_id": "20001",
                "map_name": "street_test",
                "duration_s": 910.0,
                "roster": [{"id": 1, "name": "Bob", "hero": "Dynamo", "team": "sapphire"}],
                "moments": [
                    {"kind": "ultimate", "tick": 12800, "time_s": 200.0, "hero": "Dynamo", "description": "4-man Singularity"},
                    {"kind": "objective", "tick": 25600, "time_s": 400.0, "hero": "Dynamo", "description": "Rejuvenator steal"},
                ],
            }), encoding="utf-8")
            forced = cat.index_demo(demo_a, force=True, use_indexer=False)
            self.assertEqual(forced.status, "indexed")
            self.assertEqual(forced.moment_count, 2)
            self.assertEqual(cat.stats().demo_count, 1)
            self.assertEqual(cat.stats().moment_count, 2)

    def test_batch_folder_indexing_with_cache_indexer_and_metadata_fallback(self):
        """index_folder handles rich sidecars, ABI-v1 indexer output, metadata fallback, and stub exclusion."""
        # Demo 1: rich .dolly-events.json cache
        self._make_demo(
            "30001.dem",
            b"PBDEMS2-rich-cache",
            events={
                "match_id": "30001",
                "map_name": "street_test",
                "duration_s": 1800.0,
                "roster": [
                    {"id": 1, "name": "P1", "hero": "Seven", "team": "amber"},
                    {"id": 2, "name": "P2", "hero": "Haze", "team": "sapphire"},
                ],
                "moments": [
                    {"kind": "objective", "tick": 64000, "time_s": 1000.0, "hero": "Seven", "description": "Mid Boss secured"},
                    {"kind": "ultimate", "tick": 70400, "time_s": 1100.0, "hero": "Haze", "description": "Bullet Dance wipe"},
                ],
            },
        )
        # Demo 2: ABI-v1 kill index via short .dolly-events.json sidecar (synthesizes kill_streak + teamfight)
        self._make_demo(
            "30002.dem",
            b"PBDEMS2-abi-v1-kills",
            short_sidecar=True,
            events={
                "abi": 1,
                "total_ticks": 64000,
                "map_name": "dl_midtown",
                "players": [
                    {"id": 0, "name": "World"},
                    {"id": 1, "name": "Abrams"},
                    {"id": 2, "name": "Vindicta"},
                    {"id": 3, "name": "Wraith"},
                    {"id": 4, "name": "Infernus"},
                ],
                "kills": [
                    {"tick": 6400, "killer": 1, "victim": 2},
                    {"tick": 6600, "killer": 1, "victim": 3},
                    {"tick": 6800, "killer": 1, "victim": 4},
                    {"tick": 7000, "killer": 2, "victim": 1},
                ],
            },
        )
        # Demo 3: synthetic mock demo with no sidecar -> graceful metadata-only fallback
        self._make_demo("998877.dem", b"MOCK-SYNTHETIC-DEMO-BYTES")
        # Stream stub must be skipped
        self._make_demo("dolly_stream_temp.dem", b"STUB")

        progress_calls: list[tuple[int, int, str]] = []
        with rc.ReplayCatalog(self.db_path) as cat:
            summary = cat.index_folder(
                self.replays,
                use_indexer=False,
                progress_callback=lambda done, total, res: progress_calls.append((done, total, res.status)),
            )
            self.assertEqual(summary.indexed, 3)
            self.assertEqual(summary.skipped, 0)
            self.assertEqual(summary.failed, 0)
            self.assertEqual(len(progress_calls), 3)

            # Second pass skips all 3 demos via SHA-256 deduplication.
            second = cat.index_folder(self.replays, use_indexer=False)
            self.assertEqual(second.indexed, 0)
            self.assertEqual(second.skipped, 3)
            self.assertEqual(second.failed, 0)

            # Check metadata-only fallback demo stored inferred match_id.
            fallback_sha = rc.compute_sha256(self.replays / "998877.dem")
            fallback_rec = cat.get_demo(fallback_sha)
            self.assertIsNotNone(fallback_rec)
            assert fallback_rec is not None
            self.assertEqual(fallback_rec.match_id, "998877")
            self.assertEqual(fallback_rec.event_source, "metadata")
            self.assertEqual(fallback_rec.moment_count, 0)

            # Check ABI-v1 synthesized moments (1 kill_streak + 1 teamfight).
            abi_moments = cat.search_moments(map_name="dl_midtown")
            kinds = {m.kind for m in abi_moments}
            self.assertEqual(kinds, {"kill_streak", "teamfight"})

            stats = cat.stats()
            self.assertEqual(stats.demo_count, 3)
            self.assertEqual(stats.moment_count, 4)
            self.assertEqual(stats.maps, {"dl_midtown": 1, "street_test": 1})

    def test_native_indexer_subprocess_and_graceful_failure_fallback(self):
        """DollyReplayIndex.exe output is parsed when present, and failures fall back to metadata."""
        demo = self._make_demo("55555.dem", b"PBDEMS2-indexed-by-exe")
        fake_exe = self.root / "DollyReplayIndex.exe"
        fake_exe.write_bytes(b"stub-exe")

        abi_payload = json.dumps({
            "abi": 1,
            "total_ticks": 32000,
            "players": [{"id": 1, "name": "Lash"}, {"id": 2, "name": "Kelvin"}],
            "kills": [
                {"tick": 3200, "killer": 1, "victim": 2},
                {"tick": 3400, "killer": 1, "victim": 2},
            ],
        }).encode("utf-8")

        ok_proc = subprocess.CompletedProcess(args=[str(fake_exe), str(demo)], returncode=0, stdout=abi_payload, stderr=b"")
        with rc.ReplayCatalog(self.db_path) as cat:
            with patch.object(rc.subprocess, "run", return_value=ok_proc):
                res = cat.index_demo(demo, use_indexer=True, indexer_path=fake_exe)
            self.assertEqual(res.status, "indexed")
            self.assertEqual(res.event_source, "indexer")
            self.assertEqual(res.moment_count, 1)

            # If indexer exits non-zero on a mock demo, fallback cleanly to metadata-only.
            demo2 = self._make_demo("66666.dem", b"PBDEMS2-corrupt-for-exe")
            fail_proc = subprocess.CompletedProcess(args=[str(fake_exe), str(demo2)], returncode=1, stdout=b"", stderr=b"unsupported")
            with patch.object(rc.subprocess, "run", return_value=fail_proc):
                res2 = cat.index_demo(demo2, use_indexer=True, indexer_path=fake_exe)
            self.assertEqual(res2.status, "indexed")
            self.assertEqual(res2.event_source, "metadata")
            self.assertEqual(res2.moment_count, 0)

    def test_search_moments_by_hero_kind_map_and_text_query(self):
        """search_moments filters cleanly by hero, kind, map_name, free-text query, and limit."""
        self._make_demo(
            "40001.dem",
            b"PBDEMS2-search-1",
            events={
                "match_id": "40001",
                "map_name": "street_test",
                "duration_s": 1600.0,
                "roster": [
                    {"id": 1, "name": "Alice", "hero": "Abrams", "team": "amber"},
                    {"id": 2, "name": "Bob", "hero": "Dynamo", "team": "amber"},
                ],
                "moments": [
                    {"kind": "kill_streak", "tick": 10000, "time_s": 156.25, "hero": "Abrams", "description": "Triple kill near yellow walker", "score": 3.0},
                    {"kind": "ultimate", "tick": 20000, "time_s": 312.5, "hero": "Dynamo", "description": "Singularity in mid boss pit", "score": 5.0},
                    {"kind": "objective", "tick": 20500, "time_s": 320.3, "hero": "Abrams", "description": "Mid boss rejuvenator secured", "score": 4.0},
                ],
            },
        )
        self._make_demo(
            "40002.dem",
            b"PBDEMS2-search-2",
            events={
                "match_id": "40002",
                "map_name": "dl_midtown",
                "duration_s": 1200.0,
                "roster": [{"id": 1, "name": "Cara", "hero": "Abrams", "team": "sapphire"}],
                "moments": [
                    {"kind": "teamfight", "tick": 30000, "time_s": 468.75, "hero": "Abrams", "description": "5v5 base patron defense", "score": 6.0},
                ],
            },
        )

        with rc.ReplayCatalog(self.db_path) as cat:
            cat.index_folder(self.replays, use_indexer=False)

            # Filter by hero (case-insensitive)
            abrams = cat.search_moments(hero="abrams")
            self.assertEqual(len(abrams), 3)
            self.assertEqual([m.kind for m in abrams], ["teamfight", "objective", "kill_streak"])

            # Filter by kind
            ults = cat.search_moments(kind="ultimate")
            self.assertEqual(len(ults), 1)
            self.assertEqual(ults[0].hero, "Dynamo")

            # Filter by map_name
            midtown = cat.search_moments(map_name="dl_midtown")
            self.assertEqual(len(midtown), 1)
            self.assertEqual(midtown[0].match_id, "40002")

            # Multi-token free-text query
            mid_boss = cat.search_moments("mid boss")
            self.assertEqual(len(mid_boss), 2)
            abrams_mid = cat.search_moments("mid boss", hero="Abrams")
            self.assertEqual(len(abrams_mid), 1)
            self.assertEqual(abrams_mid[0].kind, "objective")

            # Underscore in map name query is escaped literally
            street_hits = cat.search_moments("street_test")
            self.assertEqual(len(street_hits), 3)

            # Limit caps result count cleanly
            limited = cat.search_moments(limit=2)
            self.assertEqual(len(limited), 2)

            # list_demos filters by hero and map_name
            self.assertEqual(len(cat.list_demos(hero="Dynamo")), 1)
            self.assertEqual(len(cat.list_demos(hero="Abrams")), 2)
            self.assertEqual(len(cat.list_demos(map_name="dl_midtown")), 1)

    def test_failed_demo_tombstone_and_helper_pool_env(self):
        """B13: failed native indexer runs record helper_sha256 tombstones and route through HelperPool."""
        from dolly import process_job as pj

        self.assertEqual(rc.SCHEMA_VERSION, 2)
        self.assertEqual(pj.helper_env("go", {})["GOMEMLIMIT"], "1700MiB")
        self.assertEqual(pj.helper_env("go", {})["GOGC"], "75")
        self.assertEqual(pj.helper_env("dotnet", {})["DOTNET_GCHeapHardLimit"], "0x60000000")
        self.assertTrue(pj.is_memory_limit_exit(0xC0000017))
        self.assertTrue(pj.is_memory_limit_exit(1, peak_bytes=1950 * 1024 * 1024, limit_bytes=2000 * 1024 * 1024))
        self.assertFalse(pj.is_memory_limit_exit(0, peak_bytes=2000 * 1024 * 1024, limit_bytes=2000 * 1024 * 1024))

        demo = self._make_demo("77777.dem", b"PBDEMS2-poison-demo")
        fake_exe = self.root / "DollyReplayIndex.exe"
        fake_exe.write_bytes(b"indexer-v1")
        calls = []

        def failing_run(cmd, **kwargs):
            calls.append((cmd, kwargs.get("env", {}).get("DOTNET_GCHeapHardLimit")))
            return subprocess.CompletedProcess(args=cmd, returncode=1, stdout=b"", stderr=b"boom")

        with rc.ReplayCatalog(self.db_path) as cat:
            with patch.object(rc.subprocess, "run", side_effect=failing_run):
                res1 = cat.index_demo(demo, use_indexer=True, indexer_path=fake_exe)
                self.assertEqual(res1.event_source, "metadata")
                self.assertEqual(len(calls), 1)
                self.assertEqual(calls[0][1], "0x60000000")

                # Re-running after removing demo row skips broken helper thanks to tombstone.
                cat.remove_demo(res1.sha256)
                res2 = cat.index_demo(demo, use_indexer=True, indexer_path=fake_exe)
                self.assertEqual(res2.event_source, "metadata")
                self.assertEqual(len(calls), 1)

                # Clearing tombstones (Retry) or updating helper binary invalidates the tombstone.
                self.assertEqual(cat.clear_failed_demos(demo), 1)
                cat.remove_demo(res2.sha256)
                cat.index_demo(demo, use_indexer=True, indexer_path=fake_exe)
                self.assertEqual(len(calls), 2)

                fake_exe.write_bytes(b"indexer-v2-fixed")
                cat.remove_demo(res2.sha256)
                cat.index_demo(demo, use_indexer=True, indexer_path=fake_exe)
                self.assertEqual(len(calls), 3)


if __name__ == "__main__":
    unittest.main()
