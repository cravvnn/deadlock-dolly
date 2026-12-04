"""Read-only stock Source 2 assets (dolly/source2_assets.py): the stock
archive reader, compiled resource blocks, the native KV3 export and model
muzzle sockets."""
import ctypes
import json
import tempfile
import unittest
from pathlib import Path

from dolly import source2_assets

from stage_asset_fixtures import json_decoder, kv3, resource, write_vpk

ROOT = Path(__file__).resolve().parents[1]
REAL_VPK = Path(r"B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk")


def attachment(name, bone="weapon_hand_R", offset=(0.0, 4.37, 19.7),
               rotation=(-0.5, -0.5, -0.5, 0.5), **fields):
    item = {"m_name": name, "m_nInfluences": 1, "m_influenceNames": [bone, ""],
            "m_influenceWeights": [1.0, 0.0], "m_bInfluenceRootTransform": [False, False],
            "m_vInfluenceOffsets": [list(offset), [0, 0, 0]],
            "m_vInfluenceRotations": [list(rotation), [0, 0, 0, 1]],
            "m_bIgnoreRotation": False}
    item.update(fields)
    return {"key": name, "value": item}


class ResourceTests(unittest.TestCase):
    def test_blocks_and_trailing_payload(self):
        payload = resource([("RED2", b"abc"), ("DATA", b""), ("CTRL", b"{}")], trailing=b"ID3xx")
        self.assertEqual([tag for tag, _o, _s in source2_assets.resource_blocks(payload)],
                         ["RED2", "DATA", "CTRL"])
        offset, size = source2_assets.resource_blocks(payload)[0][1:]
        self.assertEqual(payload[offset:offset + size], b"abc")
        self.assertEqual(source2_assets.trailing_payload(payload), b"ID3xx")

    def test_malformed_resources_are_refused(self):
        good = resource([("DATA", b"{}")])
        for bad in (b"", b"\0" * 8, good[:4] + b"\x0b\x00" + good[6:],
                    good[:12] + b"\xff\xff\x00\x00" + good[16:]):
            with self.subTest(bad=bad[:16]), self.assertRaises(ValueError):
                source2_assets.resource_blocks(bad)
        # A block that runs past the end is refused, not truncated.
        cut = resource([("DATA", b"0123456789")])[:-4]
        with self.assertRaises(ValueError):
            source2_assets.resource_blocks(cut)

    def test_kv3_block_uses_the_injected_decoder(self):
        payload = kv3("DATA", {"a": 1}, CTRL={"b": 2})
        self.assertEqual(source2_assets.kv3_block(payload, "DATA", 0, json_decoder), {"a": 1})
        self.assertEqual(source2_assets.kv3_block(payload, "CTRL", 0, json_decoder), {"b": 2})
        self.assertIsNone(source2_assets.kv3_block(payload, "MDAT", 0, json_decoder))

        def failing(*_args):
            raise ValueError("bad KV3")
        self.assertIsNone(source2_assets.kv3_block(payload, "DATA", 0, failing))
        with self.assertRaises(ValueError):
            source2_assets.kv3_block(payload, "DATAX", 0, json_decoder)


class ArchiveTests(unittest.TestCase):
    def test_reads_names_and_crc(self):
        with tempfile.TemporaryDirectory() as folder:
            files = {"sounds/weapons/haze/haze_weapon_fire_01.vsnd_c": b"one",
                     "sounds/weapons/haze/haze_reload.vsnd_c": b"two",
                     "models/heroes_staging/haze/haze.vmdl_c": b"model"}
            vpk = write_vpk(Path(folder) / "citadel" / "pak01_dir.vpk", files)
            archive = source2_assets.open_archive(vpk)
            self.assertIsNotNone(archive)
            self.assertTrue(archive.exists("Sounds/Weapons/Haze/haze_reload.vsnd_c"))
            self.assertEqual(archive.read("sounds\\weapons\\haze\\haze_reload.vsnd_c"), b"two")
            self.assertEqual(archive.names("sounds/weapons/haze/", ".vsnd_c"),
                             ["sounds/weapons/haze/haze_reload.vsnd_c",
                              "sounds/weapons/haze/haze_weapon_fire_01.vsnd_c"])
            self.assertIs(source2_assets.open_archive(vpk), archive)  # cached by fingerprint
            for bad in ("", "../x.vsnd_c", "/abs.vsnd_c", "missing.vsnd_c", None):
                with self.subTest(path=bad), self.assertRaises(ValueError):
                    archive.read(bad)
            with self.assertRaises(ValueError):
                archive.read("models/heroes_staging/haze/haze.vmdl_c", max_bytes=2)
            # A payload whose CRC does not match is refused.
            data = bytearray(vpk.read_bytes())
            data[-1] ^= 0xFF
            vpk.write_bytes(bytes(data))
            fresh = source2_assets.StockArchive.open(vpk)
            with self.assertRaises(ValueError):
                fresh.read("sounds/weapons/haze/haze_weapon_fire_01.vsnd_c")

    def test_only_the_stock_index_is_opened(self):
        with tempfile.TemporaryDirectory() as folder:
            mod = write_vpk(Path(folder) / "pak02_dir.vpk", {"a/b.vsnd_c": b"x"})
            self.assertIsNone(source2_assets.open_archive(mod))
            self.assertIsNone(source2_assets.open_archive(Path(folder) / "pak01_dir.vpk"))
            self.assertIsNone(source2_assets.open_archive(None))


class AttachmentTests(unittest.TestCase):
    def test_model_attachments_mirror_the_native_reader(self):
        root = {"m_attachments": [
            attachment("muzzle_flash_r"),
            attachment("two_bones", m_nInfluences=2),
            attachment("ignore_rot", m_bIgnoreRotation=True),
            attachment("half_weight", m_influenceWeights=[0.5, 0.5]),
            attachment("root_space", m_bInfluenceRootTransform=[True, False]),
            attachment("no_bone", bone=""),
            attachment("bad_quat", rotation=(0, 0, 0, 0)),
            {"m_name": "plain_object", "m_nInfluences": 1, "m_influenceNames": ["hand_L"],
             "m_influenceWeights": [1.0], "m_vInfluenceOffsets": [[1, 2, 3]],
             "m_vInfluenceRotations": [[0, 0, 0, 1.005]]},
        ]}
        found = source2_assets.model_attachments(root)
        self.assertEqual([item["name"] for item in found], ["muzzle_flash_r", "plain_object"])
        self.assertEqual(found[0]["bone"], "weapon_hand_R")
        self.assertEqual(found[0]["offset"], [0.0, 4.37, 19.7])
        self.assertEqual(found[1]["rotation"], [0.0, 0.0, 0.0, 1.0])  # normalized
        self.assertEqual(source2_assets.model_attachments(None), [])
        self.assertEqual(source2_assets.model_attachments({"m_attachments": "x"}), [])

    def test_muzzle_sockets_by_name_priority(self):
        def named(*names):
            return [{"name": name, "bone": "b"} for name in names]
        picked = source2_assets.muzzle_sockets(named("WeaponIK_L", "muzzle_fx", "Muzzle_Flash",
                                                     "muzzle_flash_l"))
        self.assertEqual(picked["muzzle"]["name"], "Muzzle_Flash")
        self.assertEqual(picked["muzzle_l"]["name"], "muzzle_flash_l")
        self.assertNotIn("muzzle_r", picked)
        dual = source2_assets.muzzle_sockets(named("muzzle_flash_l", "muzzle_flash_r"))
        self.assertEqual((dual["muzzle"]["name"], dual["muzzle_r"]["name"]),
                         ("muzzle_flash_r", "muzzle_flash_r"))
        self.assertEqual(source2_assets.muzzle_sockets(named("muzzle_static_fx"))["muzzle"]["name"],
                         "muzzle_static_fx")
        self.assertEqual(source2_assets.muzzle_sockets(named("eye_l", "hand_fx")), {})

    def test_read_model_attachments_falls_back_to_mdat(self):
        from stage_asset_fixtures import MemoryArchive
        sockets = {"m_attachments": [attachment("muzzle_flash")]}
        model = "models/heroes_staging/haze/haze.vmdl"
        mdat = kv3("DATA", {"m_attachments": []}, MDAT=sockets)
        archive = MemoryArchive({model + "_c": mdat})
        found = source2_assets.read_model_attachments(archive, model, json_decoder)
        self.assertEqual([item["name"] for item in found], ["muzzle_flash"])
        direct = MemoryArchive({model + "_c": kv3("DATA", sockets)})
        self.assertEqual(len(source2_assets.read_model_attachments(direct, model + "_c",
                                                                   json_decoder)), 1)
        self.assertEqual(source2_assets.read_model_attachments(MemoryArchive(), model,
                                                               json_decoder), [])


class NativeExportTests(unittest.TestCase):
    def test_the_native_kv3_export_is_declared_and_linked(self):
        header = (ROOT / "native" / "include" / "dolly_stage_fx_meta.hpp").read_text(
            encoding="utf-8")
        self.assertIn("dolly_resource_kv3_json", header)
        cmake = (ROOT / "native" / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("/INCLUDE:dolly_resource_kv3_json", cmake)

    def test_native_decoder_rejects_garbage(self):
        if source2_assets._native_decoder() is None:
            self.skipTest("DollyNative.dll is not built")
        self.assertIsNone(source2_assets.native_kv3(b"not a resource"))
        self.assertIsNone(source2_assets.native_kv3(resource([("DATA", b"\0" * 32)])))
        _library, function = source2_assets._native_decoder()
        buffer = (ctypes.c_uint8 * 4).from_buffer_copy(b"abcd")
        self.assertEqual(function(buffer, 4, b"DATA", 0, None, 0), -1)


class InstalledAssetTests(unittest.TestCase):
    """Checked against the installed stock archive when present (read-only)."""

    @classmethod
    def setUpClass(cls):
        if not REAL_VPK.is_file():
            raise unittest.SkipTest("stock pak01_dir.vpk is not installed on this machine")
        if source2_assets._native_decoder() is None:
            raise unittest.SkipTest("DollyNative.dll is not built")
        cls.archive = source2_assets.open_archive(REAL_VPK)

    def test_haze_authors_both_muzzles(self):
        found = source2_assets.read_model_attachments(
            self.archive, "models/heroes_staging/haze/haze.vmdl")
        sockets = source2_assets.muzzle_sockets(found)
        # muzzle_fx (the point the clip particle events name) is the main
        # muzzle; the dual pistols add muzzle_flash_l / _r on the weapon hands.
        self.assertEqual(sockets["muzzle"]["name"], "muzzle_fx")
        self.assertEqual((sockets["muzzle_l"]["bone"], sockets["muzzle_r"]["bone"]),
                         ("weapon_hand_L", "weapon_hand_R"))
        self.assertGreater(sockets["muzzle_r"]["offset"][2], 10.0)  # down the barrel

    def test_a_stock_sound_carries_an_audio_stream(self):
        names = self.archive.names("sounds/weapons/haze/", ".vsnd_c")
        self.assertTrue(names)
        payload = self.archive.read(names[0])
        self.assertGreater(len(source2_assets.trailing_payload(payload)), 64)
        header = source2_assets.kv3_block(payload, "CTRL")
        self.assertIsInstance(json.loads(json.dumps(header)), dict)
        self.assertIn("m_vSound", header)


if __name__ == "__main__":
    unittest.main()
