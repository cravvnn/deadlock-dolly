"""Stock VPK model catalog: filtering, categories, search, cache and native index."""
from __future__ import annotations

import binascii
import json
import os
from pathlib import Path, PurePosixPath
import struct
import tempfile
import unittest
from unittest.mock import patch

from dolly import vpk_models

MODELS = (
    "models/props_street/citi_crate_01.vmdl_c",
    "models/props_street/barrel_01.vmdl_c",
    "models/props_gameplay/gold_crate.vmdl_c",
    "models/props_vehicles/car_01.vmdl_c",
    "models/foliage/fir_tree_01.vmdl_c",
    "models/architecture/campus_01/campus_01_bench_01.vmdl_c",
    "models/heroes_staging/abrams/abrams.vmdl_c",
    "models/props_vehicles/truck_01.vmdl_c",
)
JUNK = (
    "models/error.vmdl_c",
    "models/props_street/skybox_cube.vmdl_c",
    "models/dev/dev_grid.vmdl_c",
    "particles/smoke.vmdl_c",
    "models/abilities/bat.vmdl_c",
    "models/abilities/armor_suppressor.vmdl_c",
    "models/effects/steam_blob_01.vmdl_c",
    "models/particle/blend/artist_brush.vmdl_c",
    "models/particle/dev_ring_normals_fx_model.vmdl_c",
    "models/npc/trooper_gibs/trooper_humanoid_gibs.vmdl_c",
    "models/street/gutter_128_collision.vmdl_c",
    "models/ui/ping_markers/ping_marker_01.vmdl_c",
    "models/heroes_wip/artist/pickscreen/artist_pickscreen_papers_a.vmdl_c",
    "models/props_street/test_door_01.vmdl_c",
    "models/hideout/hideout_ranked_badge_placeholder.vmdl_c",
    "models/props_street/nodraw_proxy.vmdl_c",
)
REAL_VPK = Path(r"B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk")


def write_stock_vpk(path: Path, models=MODELS + JUNK) -> Path:
    """A valid v1 VPK with only a directory tree and empty payloads."""
    path.parent.mkdir(parents=True, exist_ok=True)
    groups = {}
    for model in models:
        pure = PurePosixPath(model)
        extension = pure.suffix[1:]
        name = pure.name[:-(len(extension) + 1)]
        directory = str(pure.parent).replace("\\", "/")
        groups.setdefault(extension, {}).setdefault(directory, []).append(name)
    tree = bytearray()
    entries = []
    payload = bytearray()
    for extension in sorted(groups):
        tree += extension.encode() + b"\0"
        for directory in sorted(groups[extension]):
            tree += (directory or " ").encode() + b"\0"
            for name in sorted(groups[extension][directory]):
                tree += name.encode() + b"\0"
                body = f"payload:{directory}/{name}".encode()
                crc = binascii.crc32(body) & 0xFFFFFFFF
                tree += struct.pack("<IHHIIH", crc, 0, 0x7FFF, len(payload), len(body), 0xFFFF)
                payload += body
            tree += b"\0"          # end this directory's names
        tree += b"\0"              # end this extension's directories
    tree += b"\0"                  # end the extension list
    path.write_bytes(struct.pack("<III", 0x55AA1234, 1, len(tree)) + tree + payload)
    return path


class CatalogScanTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.vpk = write_stock_vpk(self.root / "citadel" / "pak01_dir.vpk")
        self.cache = self.root / "cache"
        vpk_models.clear_entry_cache()

    def tearDown(self):
        vpk_models.clear_entry_cache()
        self.temp.cleanup()

    def test_scan_excludes_junk_and_categorizes_every_family(self):
        catalog = vpk_models.scan(self.vpk)
        models = [row.model for row in catalog.rows]
        self.assertEqual(len(models), len(MODELS))
        for junk in JUNK:
            self.assertNotIn(junk, models)
        for junk in JUNK:
            self.assertFalse(vpk_models.is_placeable(junk), junk)
        categories = {row.model: row.category for row in catalog.rows}
        self.assertEqual(categories[MODELS[0]], "Street")
        self.assertEqual(categories[MODELS[2]], "Props")
        self.assertEqual(categories[MODELS[3]], "Vehicles")
        self.assertEqual(categories[MODELS[4]], "Foliage")
        self.assertEqual(categories[MODELS[5]], "Architecture")
        self.assertEqual(categories[MODELS[6]], "Characters")
        self.assertEqual([row.id for row in catalog.rows], list(range(len(MODELS))))
        self.assertEqual(catalog.fingerprint, vpk_models.vpk_fingerprint(self.vpk))

    def test_curated_favorites_are_listed_first_in_a_stable_order(self):
        catalog = vpk_models.scan(self.vpk)
        favorites = [row.model for row in catalog.rows if row.favorite]
        self.assertEqual(favorites, [model for model in vpk_models.FAVORITES if model in MODELS])
        self.assertEqual([row.id for row in catalog.rows], list(range(len(catalog.rows))))
        rest = [row.model.casefold() for row in catalog.rows if not row.favorite]
        self.assertEqual(rest, sorted(rest))

    def test_favorites_are_real_stock_paths_and_marked(self):
        self.assertTrue(vpk_models.FAVORITES)
        for path in vpk_models.FAVORITES:
            self.assertTrue(vpk_models.is_placeable(path), path)
        catalog = vpk_models.scan(self.vpk)
        favorites = {row.model for row in catalog.favorites()}
        self.assertIn(MODELS[0], favorites)
        self.assertEqual(len(favorites), 6)

    def test_display_names_are_clean_and_duplicates_are_qualified(self):
        self.assertEqual(vpk_models.display_name("models/props_street/ac_tall.vmdl_c"),
                         "AC Tall")
        self.assertEqual(vpk_models.display_name("models/props_street/citi_crate_01.vmdl_c"),
                         "Citi Crate 01")
        duplicated = self.root / "dupe" / "pak01_dir.vpk"
        write_stock_vpk(duplicated, (
            "models/props_street/barrel_01.vmdl_c",
            "models/props_city/barrel_01.vmdl_c",
        ))
        names = [row.name for row in vpk_models.scan(duplicated).rows]
        self.assertEqual(len(set(names)), 2)
        self.assertTrue(all("Barrel 01" in name for name in names))
        self.assertTrue(any("Street" in name for name in names))

    def test_search_is_case_insensitive_and_requires_every_token(self):
        catalog = vpk_models.scan(self.vpk)
        self.assertEqual([row.model for row in vpk_models.search(catalog, "STREET CRATE")],
                         [MODELS[0]])
        self.assertEqual(len(vpk_models.search(catalog, "", "Props")), 1)
        self.assertEqual(len(vpk_models.search(catalog, "", "Favorites")), 6)
        self.assertEqual(vpk_models.search(catalog, "no such model"), [])
        self.assertEqual([row.model for row in vpk_models.search(catalog, "car", limit=1)],
                         [MODELS[3]])
        with self.assertRaises(ValueError):
            vpk_models.search(catalog, "", "Not a category")

    def test_resolve_vpk_accepts_install_and_inner_folders(self):
        install = self.root
        self.assertEqual(vpk_models.resolve_vpk(install), self.vpk)
        self.assertEqual(vpk_models.resolve_vpk(self.vpk), self.vpk)
        self.assertEqual(vpk_models.resolve_vpk(self.vpk.parent), self.vpk)
        executable = self.root / "game" / "bin" / "win64" / "deadlock.exe"
        executable.parent.mkdir(parents=True)
        executable.write_bytes(b"")
        self.assertEqual(vpk_models.resolve_vpk(executable), self.vpk)
        with tempfile.TemporaryDirectory() as empty:
            self.assertIsNone(vpk_models.resolve_vpk(Path(empty) / "missing"))
        custom = self.root / "custom_dir.vpk"
        write_stock_vpk(custom, MODELS[:1])
        self.assertIsNone(vpk_models.resolve_vpk(custom))
        with self.assertRaises(ValueError):
            vpk_models.scan(custom)

    def test_read_vpk_entry_reads_crc_checked_payload_and_caches_the_tree(self):
        model = MODELS[0]
        with patch.object(vpk_models.panorama_assets, "_read_vpk_tree",
                          wraps=vpk_models.panorama_assets._read_vpk_tree) as tree:
            first = vpk_models.read_vpk_entry(self.vpk, model)
            second = vpk_models.read_vpk_entry(self.vpk, model.upper())
            tree.assert_called_once()
        self.assertEqual(first, b"payload:models/props_street/citi_crate_01")
        self.assertEqual(second, first)
        with self.assertRaises(ValueError):
            vpk_models.read_vpk_entry(self.vpk, "models/props_street/missing.vmdl_c")
        for bad in ("../evil.vmdl_c", "models/../evil.vmdl_c",
                    "C:/evil.vmdl_c", "models/props_street/barrel_01.txt"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                vpk_models.read_vpk_entry(self.vpk, bad)
        with self.vpk.open("ab") as stream:
            stream.write(b"changed")
        with patch.object(vpk_models.panorama_assets, "_read_vpk_tree",
                          wraps=vpk_models.panorama_assets._read_vpk_tree) as tree:
            self.assertEqual(vpk_models.read_vpk_entry(self.vpk, model), first)
            tree.assert_called_once()

    def test_cache_round_trip_and_native_index_layout(self):
        catalog = vpk_models.scan(self.vpk)
        vpk_models.write_cache(catalog, self.cache)
        cached = vpk_models.read_cache(self.cache, catalog.fingerprint)
        self.assertIsNotNone(cached)
        self.assertEqual(cached.rows, catalog.rows)
        parsed = vpk_models.read_index(self.cache)
        self.assertIsNotNone(parsed)
        header, rows = parsed
        self.assertEqual(header[0], vpk_models.INDEX_HEADER_MAGIC)
        self.assertEqual(header[1], str(vpk_models.CACHE_FORMAT))
        self.assertEqual(int(header[2]), catalog.size)
        self.assertEqual(int(header[3]), catalog.mtime_ns)
        self.assertEqual(int(header[4]), len(catalog.rows))
        self.assertEqual(header[5], str(self.vpk))
        self.assertEqual(rows, list(catalog.rows))
        raw = (self.cache / vpk_models.INDEX_NAME).read_text(encoding="utf-8")
        lines = raw.splitlines()
        self.assertEqual(len(lines), len(catalog.rows) + 1)
        for line in lines:
            self.assertEqual(len(line.split("\t")), 6)
        document = json.loads((self.cache / vpk_models.JSON_NAME).read_text(encoding="utf-8"))
        self.assertEqual(document["format"], vpk_models.CACHE_FORMAT)
        self.assertEqual(document["count"], len(catalog.rows))

    def test_cache_invalidates_when_size_or_mtime_changes(self):
        catalog = vpk_models.scan(self.vpk)
        vpk_models.write_cache(catalog, self.cache)
        with patch.object(vpk_models, "scan", wraps=vpk_models.scan) as scan:
            self.assertEqual(len(vpk_models.load_catalog(self.vpk, cache_dir=self.cache).rows),
                             len(catalog.rows))
            scan.assert_not_called()
            with self.vpk.open("ab") as stream:
                stream.write(b"changed")
            rebuilt = vpk_models.load_catalog(self.vpk, cache_dir=self.cache)
            self.assertEqual(scan.call_count, 1)
            self.assertNotEqual(rebuilt.size, catalog.size)
            self.assertIsNone(vpk_models.read_cache(self.cache, catalog.fingerprint))
            header, _rows = vpk_models.read_index(self.cache)
            self.assertEqual(int(header[2]), rebuilt.size)

    def test_stale_mtime_alone_invalidates_the_cache(self):
        catalog = vpk_models.scan(self.vpk)
        vpk_models.write_cache(catalog, self.cache)
        stat = self.vpk.stat()
        os.utime(self.vpk, ns=(stat.st_atime_ns, stat.st_mtime_ns + 1_000_000_000))
        self.assertIsNone(vpk_models.read_cache(self.cache, vpk_models.vpk_fingerprint(self.vpk)))
        rebuilt = vpk_models.load_catalog(self.vpk, cache_dir=self.cache)
        self.assertNotEqual(rebuilt.mtime_ns, catalog.mtime_ns)

    def test_corrupt_or_foreign_cache_is_rebuilt(self):
        catalog = vpk_models.scan(self.vpk)
        vpk_models.write_cache(catalog, self.cache)
        (self.cache / vpk_models.JSON_NAME).write_text("{not json", encoding="utf-8")
        self.assertIsNone(vpk_models.read_cache(self.cache, catalog.fingerprint))
        self.assertIsNotNone(vpk_models.read_index(self.cache))
        (self.cache / vpk_models.INDEX_NAME).write_text("garbage\n", encoding="utf-8")
        self.assertIsNone(vpk_models.read_index(self.cache))
        rebuilt = vpk_models.load_catalog(self.vpk, cache_dir=self.cache)
        self.assertEqual(len(rebuilt.rows), len(catalog.rows))
        document = json.loads((self.cache / vpk_models.JSON_NAME).read_text(encoding="utf-8"))
        document["models"][0]["model"] = "custom/evil.vmdl_c"
        (self.cache / vpk_models.JSON_NAME).write_text(json.dumps(document), encoding="utf-8")
        self.assertIsNone(vpk_models.read_cache(self.cache, rebuilt.fingerprint))

    def test_load_catalog_needs_a_resolvable_install(self):
        with tempfile.TemporaryDirectory() as empty:
            with self.assertRaises(ValueError):
                vpk_models.load_catalog(Path(empty) / "missing", cache_dir=self.cache)


class RealStockCatalogTests(unittest.TestCase):
    """The filters are checked against the installed stock archive when present."""

    @classmethod
    def setUpClass(cls):
        if not REAL_VPK.is_file():
            raise unittest.SkipTest("stock pak01_dir.vpk is not installed on this machine")
        vpk_models.clear_entry_cache()
        cls.catalog = vpk_models.scan(REAL_VPK)

    @classmethod
    def tearDownClass(cls):
        vpk_models.clear_entry_cache()

    def test_real_catalog_drops_clutter_and_keeps_every_curated_favorite(self):
        from dolly import panorama_assets
        entries = panorama_assets.list_vpk_entries(
            REAL_VPK, suffixes=(".vmdl_c",), max_entries=200_000)
        total = len([entry for entry in entries if entry.casefold().endswith(".vmdl_c")])
        self.assertGreater(total, 5_000)
        self.assertLess(len(self.catalog.rows), total)
        self.assertGreater(len(self.catalog.rows), 5_000)
        models = {row.model for row in self.catalog.rows}
        for junk in (
            "models/abilities/armor_suppressor.vmdl_c",
            "models/abilities/bat.vmdl_c",
            "models/particle/artist_lantern_brush_model.vmdl_c",
            "models/effects/steam_blob_01.vmdl_c",
            "models/npc/trooper_gibs/trooper_humanoid_gibs.vmdl_c",
            "models/street/gutter_128_collision.vmdl_c",
            "models/hideout/hideout_ranked_badge_placeholder.vmdl_c",
            "models/foliage/ivy_wall_01/test_prop_foliage_wall_01.vmdl_c",
        ):
            self.assertNotIn(junk, models, junk)
        for kept in (
            "models/props_street/citi_crate_01.vmdl_c",
            "models/props_street/ac_tall.vmdl_c",
            "models/props_vehicles/car_01.vmdl_c",
            "models/props_vehicles/bus_front_01.vmdl_c",
            "models/architecture/arch_gov/chair_bank_01.vmdl_c",
            "models/foliage/fir_tree_01.vmdl_c",
            "models/heroes_staging/archer/archer.vmdl_c",
            "models/heroes_wip/artist/artist.vmdl_c",
        ):
            self.assertIn(kept, models, kept)
        self.assertTrue(all(favorite in models for favorite in vpk_models.FAVORITES))
        favorites = [row.model for row in self.catalog.rows if row.favorite]
        self.assertEqual(favorites, list(vpk_models.FAVORITES))
        for row in self.catalog.favorites():
            self.assertTrue(vpk_models.is_placeable(row.model))
        # Every real vehicle and every hero body model that the filter keeps.
        self.assertTrue(any(model.startswith("models/props_vehicles/") for model in models))
        self.assertIn("models/heroes_wip/artist/artist.vmdl_c", models)

    def test_real_catalog_top_rows_are_curated_and_the_rest_is_sorted(self):
        rows = self.catalog.rows
        self.assertEqual([row.model for row in rows[:len(vpk_models.FAVORITES)]],
                         list(vpk_models.FAVORITES))
        rest = [row.model.casefold() for row in rows[len(vpk_models.FAVORITES):]]
        self.assertEqual(rest, sorted(rest))
        self.assertEqual([row.id for row in rows], list(range(len(rows))))


class UserFavoriteTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.vpk = write_stock_vpk(self.root / "citadel" / "pak01_dir.vpk")
        self.cache = self.root / "cache"
        vpk_models.clear_entry_cache()
        self.catalog = vpk_models.load_catalog(self.vpk, cache_dir=self.cache)

    def tearDown(self):
        vpk_models.clear_entry_cache()
        self.temp.cleanup()

    def favorites(self):
        return [row.model for row in vpk_models.load_catalog(
            self.vpk, cache_dir=self.cache).favorites()]

    def test_toggle_round_trip_rewrites_the_index_and_preserves_row_ids(self):
        hero = MODELS[6]
        before_rows = vpk_models.read_index(self.cache)[1]
        self.assertNotIn(hero, self.favorites())
        self.assertTrue(vpk_models.toggle_favorite(hero, self.cache))
        self.assertIn(hero, self.favorites())
        added, removed = vpk_models.read_user_favorites(self.cache)
        self.assertEqual(added, frozenset({hero}))
        self.assertFalse(removed)
        header, rows = vpk_models.read_index(self.cache)
        self.assertEqual(header[1], str(vpk_models.CACHE_FORMAT))
        self.assertEqual([row.id for row in rows], [row.id for row in before_rows])
        self.assertEqual([row.model for row in rows], [row.model for row in before_rows])
        self.assertTrue(next(row for row in rows if row.model == hero).favorite)
        self.assertEqual((self.cache / vpk_models.USER_FAVORITES_NAME).is_file(), True)
        document = json.loads((self.cache / vpk_models.JSON_NAME).read_text(encoding="utf-8"))
        self.assertEqual(document["format"], vpk_models.CACHE_FORMAT)
        self.assertTrue(next(row for row in document["models"]
                             if row["model"] == hero)["favorite"])

        self.assertFalse(vpk_models.toggle_favorite(hero, self.cache))
        self.assertNotIn(hero, self.favorites())
        _, rows = vpk_models.read_index(self.cache)
        self.assertFalse(next(row for row in rows if row.model == hero).favorite)

    def test_removing_a_curated_favorite_is_persistent(self):
        crate = MODELS[0]
        self.assertIn(crate, self.favorites())
        self.assertFalse(vpk_models.toggle_favorite(crate, self.cache))
        added, removed = vpk_models.read_user_favorites(self.cache)
        self.assertIn(crate, removed)
        self.assertNotIn(crate, self.favorites())
        self.assertTrue(vpk_models.toggle_favorite(crate, self.cache))
        added, removed = vpk_models.read_user_favorites(self.cache)
        self.assertFalse(removed)
        self.assertIn(crate, self.favorites())

    def test_overrides_are_bounded_validated_and_corruption_safe(self):
        (self.cache / vpk_models.USER_FAVORITES_NAME).write_text("{not json", encoding="utf-8")
        self.assertEqual(vpk_models.read_user_favorites(self.cache), (frozenset(), frozenset()))
        self.assertTrue(vpk_models.toggle_favorite(MODELS[6], self.cache))
        added, removed = vpk_models.read_user_favorites(self.cache)
        self.assertEqual(added, frozenset({MODELS[6]}))

        document = {"format": vpk_models.USER_FAVORITES_FORMAT,
                    "added": ["custom/evil.vmdl_c", "../escape.vmdl_c", 7, None,
                              "models/missing/not_in_catalog.vmdl_c"],
                    "removed": "not a list"}
        (self.cache / vpk_models.USER_FAVORITES_NAME).write_text(
            json.dumps(document), encoding="utf-8")
        added, removed = vpk_models.read_user_favorites(self.cache)
        self.assertEqual(added, frozenset({"models/missing/not_in_catalog.vmdl_c"}))
        self.assertEqual(removed, frozenset())
        # An override outside the catalog never invents a row.
        catalog = vpk_models.apply_user_favorites(vpk_models.read_cache(self.cache), self.cache)
        self.assertEqual(len(catalog.rows), len(self.catalog.rows))
        self.assertNotIn("models/missing/not_in_catalog.vmdl_c",
                         {row.model for row in catalog.rows})

        many = [f"models/props_street/generated_{index:05d}.vmdl_c"
                for index in range(vpk_models.MAX_USER_FAVORITES + 40)]
        vpk_models.write_user_favorites(many, many, self.cache)
        added, removed = vpk_models.read_user_favorites(self.cache)
        self.assertEqual(len(added), vpk_models.MAX_USER_FAVORITES)
        self.assertEqual(len(removed), vpk_models.MAX_USER_FAVORITES)

    def test_toggle_needs_a_cache_and_a_real_catalog_row(self):
        with tempfile.TemporaryDirectory() as empty:
            with self.assertRaises(ValueError):
                vpk_models.toggle_favorite(MODELS[0], Path(empty))
        with self.assertRaises(ValueError):
            vpk_models.toggle_favorite("custom/evil.vmdl_c", self.cache)
        with self.assertRaises(ValueError):
            vpk_models.toggle_favorite("models/missing/not_in_catalog.vmdl_c", self.cache)

    def test_stale_format_one_cache_is_rebuilt(self):
        document = json.loads((self.cache / vpk_models.JSON_NAME).read_text(encoding="utf-8"))
        document["format"] = 1
        (self.cache / vpk_models.JSON_NAME).write_text(json.dumps(document), encoding="utf-8")
        self.assertIsNone(vpk_models.read_cache(self.cache))
        (self.cache / vpk_models.INDEX_NAME).write_text(
            "DLYVMIDX\t1\t0\t0\t0\tpak01_dir.vpk\n", encoding="utf-8")
        self.assertIsNone(vpk_models.read_index(self.cache))
        rebuilt = vpk_models.load_catalog(self.vpk, cache_dir=self.cache)
        self.assertEqual(len(rebuilt.rows), len(self.catalog.rows))
        self.assertEqual((self.cache / vpk_models.INDEX_NAME).read_text(
            encoding="utf-8").split("\t")[1], str(vpk_models.CACHE_FORMAT))


class DefaultCacheTests(unittest.TestCase):
    def test_cache_lives_under_localappdata(self):
        with patch.dict(os.environ, {"LOCALAPPDATA": r"C:\Users\Test\AppData\Local"}):
            self.assertEqual(vpk_models.default_cache_dir(),
                             Path(r"C:\Users\Test\AppData\Local") / "DeadlockDolly"
                             / "cache" / "scene_sandbox")


class StockShadowCoexistenceTests(unittest.TestCase):
    def test_shadow_path_helpers_and_pack_round_trip(self):
        orig = "models/heroes_wip/familiar/familiar_wip.vmdl_c"
        shadow = vpk_models.dolly_stock_shadow_path(orig)
        self.assertEqual(shadow, "models/dolly_stock/heroes_wip/familiar/familiar_wip.vmdl_c")
        self.assertTrue(vpk_models.is_dolly_stock_shadow_path(shadow))
        self.assertFalse(vpk_models.is_dolly_stock_shadow_path(orig))
        self.assertEqual(vpk_models.canonical_model_path(shadow), orig)
        self.assertTrue(vpk_models.is_placeable(shadow))
        self.assertEqual(vpk_models.category_for(shadow), "Characters")
        self.assertEqual(vpk_models.classify_character(shadow), "Heroes")
        from dolly import object_model, rig_pose
        self.assertTrue(object_model.is_character_model(shadow))
        self.assertEqual(rig_pose.model_key(shadow), rig_pose.model_key(orig))
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            citadel = root / "citadel"
            stock_payload = b"STOCK-FAMILIAR-BYTES-1234567890"
            mod_payload = b"MODDED-CHROME-HEARTS-9876543210"
            citadel.mkdir(parents=True, exist_ok=True)
            vpk = citadel / "pak01_dir.vpk"
            vpk.write_bytes(vpk_models._pack_vpk_v2({orig: stock_payload}))
            mod_dir = citadel / "addons_rem_chrome_hearts"
            mod_dir.mkdir(parents=True, exist_ok=True)
            (mod_dir / "pak01_dir.vpk").write_bytes(vpk_models._pack_vpk_v2({orig: mod_payload}))
            (citadel / "gameinfo.gi").write_text(
                'GameInfo {\n FileSystem {\n  SearchPaths {\n'
                '   Game citadel/addons_rem_chrome_hearts\n'
                '   Game citadel\n'
                '  }\n }\n}\n',
                encoding="utf-8",
            )
            vpk_models.clear_entry_cache()
            try:
                self.assertEqual(vpk_models.read_vpk_entry(vpk, orig), mod_payload)
                self.assertEqual(vpk_models.read_vpk_entry(vpk, shadow), stock_payload)
                cat = vpk_models.scan(vpk)
                models = {row.model: row for row in cat.rows}
                self.assertIn(orig, models)
                self.assertIn(shadow, models)
                self.assertEqual(models[orig].mod_pack, "rem_chrome_hearts")
                self.assertEqual(models[shadow].mod_pack, "")
                self.assertTrue(models[shadow].name.endswith("(Stock)"))
                pak03 = root / "pak03_dir.vpk"
                count = vpk_models.build_stock_shadow_vpk(vpk, pak03)
                self.assertEqual(count, 1)
                self.assertTrue(pak03.is_file())
                from dolly import panorama_assets
                packed = list(panorama_assets.list_vpk_entries(pak03, suffixes=(".vmdl_c",)))
                self.assertEqual(packed, [shadow])
            finally:
                vpk_models.clear_entry_cache()


if __name__ == "__main__":
    unittest.main()
