"""Unit tests for the portable .dlypack shot bundler (dolly.shot_bundle)."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import stat
import tempfile
import unittest
from unittest.mock import patch
import wave
import zipfile

from dolly import anim_audio, pose_library, post_fx, shot_bundle, skybox, weather
from dolly.object_model import PlacedObject
from dolly.path import Keyframe, Project


def _minimal_cube(size: int = 2) -> bytes:
    lines = [f"LUT_3D_SIZE {size}"]
    for b in range(size):
        for g in range(size):
            for r in range(size):
                lines.append(f"{r / (size - 1):.4f} {g / (size - 1):.4f} {b / (size - 1):.4f}")
    return ("\n".join(lines) + "\n").encode("ascii")


def _minimal_wav(path: Path) -> None:
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(16000)
        wf.writeframes(b"\x00\x00" * 1600)


def _sample_project(tmp_path: Path, *, lut_dir: Path) -> tuple[Project, Path, Path]:
    tmp_path.mkdir(parents=True, exist_ok=True)
    lut_dir.mkdir(parents=True, exist_ok=True)
    lut_src = tmp_path / "source_grade.cube"
    lut_src.write_bytes(_minimal_cube())
    lut_name = post_fx.import_cube_file(lut_src, directory=lut_dir)

    audio_path = tmp_path / "voice_line.wav"
    _minimal_wav(audio_path)

    sky_path = tmp_path / "custom_dusk.png"
    sky_path.write_bytes(b"\x89PNG\r\n\x1a\n" + b"\x00" * 32)

    project = Project(
        name="Midtown Showdown",
        start_tick=12800,
        tick_rate=64.0,
        keyframes=[
            Keyframe(time=0.0, x=100.0, y=200.0, z=50.0, pitch=-5.0, yaw=90.0, roll=0.0),
            Keyframe(time=4.0, x=180.0, y=260.0, z=70.0, pitch=-8.0, yaw=110.0, roll=0.0),
        ],
        objects=[
            PlacedObject(
                library_id="spot_light",
                position=[120.0, 210.0, 140.0],
                angles=[45.0, 180.0, 0.0],
                kind="light",
                name="Key Spot",
                light_type="spot",
                cast_shadows=True,
                uid=1,
            ),
        ],
        post_fx=post_fx.PostFx(lut_enabled=True, lut_preset="custom", lut_file=lut_name),
        weather=weather.WeatherSettings(sky=skybox.SKY_CUSTOM, sky_path=str(sky_path)),
        anim_audio=anim_audio.validate({"path": str(audio_path), "name": "voice_line.wav",
                                        "duration_s": 0.1, "offset_s": 0.5}),
    )
    return project, audio_path, sky_path


def _write_raw_zip(path: Path, entries: list[tuple[str | zipfile.ZipInfo, bytes]]) -> None:
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name_or_info, data in entries:
            zf.writestr(name_or_info, data)


class ShotBundleTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp_path = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_pack_inspect_unpack_roundtrip_and_determinism(self):
        tmp_path = self.tmp_path
        src_luts = tmp_path / "src_luts"
        src_poses = tmp_path / "src_poses"
        pose_library.save_pose("Hero Glance", {"controls": {"head_yaw": 25.0}}, store_dir=src_poses)

        project, _audio, _sky = _sample_project(tmp_path / "src_assets", lut_dir=src_luts)
        prefab_file = tmp_path / "rig_setup.json"
        prefab_file.write_text(json.dumps({"name": "3-point", "lights": 3}), encoding="utf-8")

        pack_a = tmp_path / "out_a" / "showdown.dlypack"
        pack_b = tmp_path / "out_b" / "showdown.dlypack"

        res_a = shot_bundle.pack_shot(
            project, pack_a,
            replay_name=r"C:\Replays\match_34567890.dem",
            lut_dir=src_luts,
            include_user_poses=True,
            pose_store_dir=src_poses,
            prefabs=[prefab_file, ("extra_prefab", {"tag": "stage"})],
            strict_assets=True,
        )
        res_b = shot_bundle.pack_shot(
            project, pack_b,
            replay_name=r"C:\Replays\match_34567890.dem",
            lut_dir=src_luts,
            include_user_poses=True,
            pose_store_dir=src_poses,
            prefabs=[prefab_file, ("extra_prefab", {"tag": "stage"})],
            strict_assets=True,
        )

        # Byte-for-byte deterministic archives.
        self.assertEqual(pack_a.read_bytes(), pack_b.read_bytes())
        self.assertEqual(res_a.sha256, res_b.sha256)
        self.assertEqual(res_a.warnings, ())

        # Inspect without extracting.
        inspected = shot_bundle.inspect_pack(pack_a)
        self.assertEqual(inspected.manifest["format"], shot_bundle.MANIFEST_FORMAT)
        self.assertEqual(inspected.manifest["version"], shot_bundle.MANIFEST_VERSION)
        self.assertEqual(inspected.manifest["match_id"], "34567890")
        self.assertEqual(inspected.manifest["replay_name"], "match_34567890.dem")
        self.assertEqual(inspected.manifest["ticks"], {
            "start_tick": 12800, "end_tick": 13056, "tick_rate": 64.0, "duration_s": 4.0,
        })
        self.assertIn("assets/luts/source_grade.cube", inspected.members)
        self.assertIn("assets/audio/voice_line.wav", inspected.members)
        self.assertIn("assets/sky/custom_dusk.png", inspected.members)
        self.assertIn("assets/poses/poses.json", inspected.members)
        self.assertIn("assets/prefabs/rig_setup.json", inspected.members)
        self.assertIn("assets/prefabs/extra_prefab.json", inspected.members)

        # Bundled shot.json must not leak local machine paths.
        with zipfile.ZipFile(pack_a, "r") as zf:
            bundled_shot = zf.read("shot.json").decode("utf-8")
        self.assertNotIn(str(tmp_path), bundled_shot)
        self.assertIn("assets/audio/voice_line.wav", bundled_shot)
        self.assertIn("assets/sky/custom_dusk.png", bundled_shot)

        # Unpack into a fresh machine environment.
        dst_luts = tmp_path / "dst_luts"
        dst_poses = tmp_path / "dst_poses"
        extract_dir = tmp_path / "unpacked"
        unpacked = shot_bundle.unpack_shot(
            pack_a, extract_dir, lut_dir=dst_luts, pose_store_dir=dst_poses, import_poses=True,
        )

        self.assertEqual(unpacked.project.name, "Midtown Showdown")
        self.assertEqual(unpacked.project.start_tick, 12800)
        self.assertEqual(len(unpacked.project.objects), 1)
        self.assertEqual(unpacked.imported_lut, "source_grade.cube")
        self.assertTrue((dst_luts / "source_grade.cube").is_file())
        self.assertEqual(unpacked.project.post_fx.lut_file, "source_grade.cube")
        self.assertTrue(Path(unpacked.project.anim_audio["path"]).is_file())
        self.assertEqual(Path(unpacked.project.anim_audio["path"]).parent,
                         (extract_dir / "assets" / "audio").resolve())
        self.assertTrue(Path(unpacked.project.weather.sky_path).is_file())
        self.assertEqual(Path(unpacked.project.weather.sky_path).parent,
                         (extract_dir / "assets" / "sky").resolve())
        self.assertEqual(unpacked.imported_poses, 1)
        self.assertEqual(len(unpacked.prefabs), 2)
        self.assertTrue(unpacked.shot_path.is_file())

        # Re-unpacking into another dir deduplicates already-imported user poses.
        unpacked_again = shot_bundle.unpack_shot(
            pack_a, tmp_path / "unpacked_2", lut_dir=dst_luts, pose_store_dir=dst_poses, import_poses=True,
        )
        self.assertEqual(unpacked_again.imported_poses, 0)

    def test_stage_mode_pack_and_missing_asset_handling(self):
        tmp_path = self.tmp_path
        project = Project(
            name="Stage Lighting Test",
            post_fx=post_fx.PostFx(lut_enabled=True, lut_preset="custom", lut_file="missing.cube"),
            anim_audio=anim_audio.validate({"path": str(tmp_path / "gone.wav"), "name": "gone.wav"}),
        )
        dest = tmp_path / "stage.dlypack"
        empty_luts = tmp_path / "empty_luts"
        empty_luts.mkdir()

        with self.assertRaisesRegex(shot_bundle.ShotBundleError, "not found"):
            shot_bundle.pack_shot(project, dest, stage_map="dl_hideout", lut_dir=empty_luts, strict_assets=True)
        self.assertFalse(dest.exists())

        result = shot_bundle.pack_shot(project, dest, stage_map="dl_hideout", lut_dir=empty_luts, strict_assets=False)
        self.assertEqual(result.manifest["mode"], "stage")
        self.assertEqual(result.manifest["stage_map"], "dl_hideout")
        self.assertEqual(len(result.warnings), 2)
        with zipfile.ZipFile(dest, "r") as zf:
            bundled = json.loads(zf.read("shot.json").decode("utf-8"))
        # Missing local audio path must be cleared rather than leaking local paths.
        self.assertEqual(bundled["anim_audio"]["path"], "")

    def test_refuses_valve_game_assets(self):
        tmp_path = self.tmp_path
        fake_game = tmp_path / "Deadlock" / "game" / "citadel" / "sounds"
        fake_game.mkdir(parents=True)
        valve_wav = fake_game / "hero_vo.wav"
        _minimal_wav(valve_wav)

        project = Project(
            name="Illegal Valve Audio",
            anim_audio=anim_audio.validate({"path": str(valve_wav), "name": "hero_vo.wav"}),
        )
        with self.assertRaisesRegex(shot_bundle.ShotBundleError, "Valve/game"):
            shot_bundle.pack_shot(project, tmp_path / "bad.dlypack")

        vpk_prefab = tmp_path / "pak01_dir.vpk"
        vpk_prefab.write_bytes(b"VPK")
        with self.assertRaisesRegex(shot_bundle.ShotBundleError, "Valve/game"):
            shot_bundle.pack_shot(Project(name="Ok"), tmp_path / "bad2.dlypack", prefabs=[vpk_prefab])

    def test_member_allowlist_and_zip_slip_rejection(self):
        bad_names = [
            "../escape.json",
            "assets/luts/../../escape.cube",
            "/etc/passwd",
            "C:/evil.json",
            "assets\\audio\\back.wav",
            "assets/audio/CON.wav",
            "assets/audio/evil.vmdl_c",
            "assets/audio/run.exe",
            "assets/unknown/data.json",
            "assets/poses/other.json",
            "extra_root.txt",
        ]
        for bad_name in bad_names:
            with self.subTest(bad_name=bad_name):
                with self.assertRaises(shot_bundle.ShotBundleError):
                    shot_bundle.validate_member_name(bad_name)

    def test_unpack_rejects_tampered_sha256_and_unlisted_member(self):
        tmp_path = self.tmp_path
        pack = tmp_path / "valid.dlypack"
        shot_bundle.pack_shot(Project(name="Clean"), pack)

        # Tamper with shot.json byte after packing.
        tampered = tmp_path / "tampered.dlypack"
        with zipfile.ZipFile(pack, "r") as zin, zipfile.ZipFile(tampered, "w") as zout:
            for info in zin.infolist():
                data = zin.read(info.filename)
                if info.filename == "shot.json":
                    data = data.replace(b"Clean", b"Dirty")
                zout.writestr(info, data)

        with self.assertRaisesRegex(shot_bundle.ShotBundleError, "SHA-256 verification failed"):
            shot_bundle.unpack_shot(tampered, tmp_path / "out_tampered")

        # Add an extra unlisted member.
        unlisted = tmp_path / "unlisted.dlypack"
        with zipfile.ZipFile(pack, "r") as zin, zipfile.ZipFile(unlisted, "w") as zout:
            for info in zin.infolist():
                zout.writestr(info, zin.read(info.filename))
            zout.writestr("assets/prefabs/sneaky.json", b"{}")

        with self.assertRaisesRegex(shot_bundle.ShotBundleError, "SHA256SUMS mismatch"):
            shot_bundle.inspect_pack(unlisted)

    def test_unpack_rejects_symlink_encrypted_and_oversized_entries(self):
        tmp_path = self.tmp_path
        pack = tmp_path / "base.dlypack"
        shot_bundle.pack_shot(Project(name="Base"), pack)

        # Symlink entry inside ZIP.
        sym_pack = tmp_path / "symlink.dlypack"
        with zipfile.ZipFile(pack, "r") as zin:
            base_entries = {name: zin.read(name) for name in zin.namelist() if name != "SHA256SUMS"}
        sym_data = b"{}"
        base_entries["assets/prefabs/link.json"] = sym_data
        sums = "".join(f"{hashlib.sha256(base_entries[k]).hexdigest()}  {k}\n"
                       for k in sorted(base_entries)).encode("utf-8")
        entries: list[tuple[str | zipfile.ZipInfo, bytes]] = []
        for name, data in sorted(base_entries.items()):
            info = zipfile.ZipInfo(name)
            if name == "assets/prefabs/link.json":
                info.external_attr = (stat.S_IFLNK | 0o777) << 16
            entries.append((info, data))
        entries.append(("SHA256SUMS", sums))
        _write_raw_zip(sym_pack, entries)

        with self.assertRaisesRegex(shot_bundle.ShotBundleError, "Symlink"):
            shot_bundle.inspect_pack(sym_pack)

        # Zip-bomb / cap enforcement via patched small MAX_TOTAL_BYTES.
        with patch.object(shot_bundle, "MAX_TOTAL_BYTES", 256):
            with self.assertRaisesRegex(shot_bundle.ShotBundleError, "size"):
                shot_bundle.inspect_pack(pack)

    def test_unpack_rejects_corrupt_cube_lut_without_leaving_partial_files(self):
        tmp_path = self.tmp_path
        bad_lut = b"NOT A REAL CUBE FILE\n"
        proj = Project(name="Bad LUT", post_fx=post_fx.PostFx(lut_enabled=True, lut_preset="custom", lut_file="bad.cube"))
        shot_bytes = (json.dumps(proj.to_dict(), sort_keys=True) + "\n").encode("utf-8")
        manifest = {
            "format": shot_bundle.MANIFEST_FORMAT,
            "version": shot_bundle.MANIFEST_VERSION,
            "dolly_version": "0.8.22-beta",
            "project_name": "Bad LUT",
            "mode": "stage",
            "stage_map": "dl_hideout",
            "replay_name": None,
            "match_id": None,
            "ticks": {"start_tick": 0, "end_tick": 0, "tick_rate": 64.0, "duration_s": 0.0},
            "shot_sha256": hashlib.sha256(shot_bytes).hexdigest(),
            "assets": {"lut": {"member": "assets/luts/bad.cube", "basename": "bad.cube",
                               "sha256": hashlib.sha256(bad_lut).hexdigest()}},
            "warnings": [],
        }
        manifest_bytes = (json.dumps(manifest, sort_keys=True) + "\n").encode("utf-8")
        members = {
            "assets/luts/bad.cube": bad_lut,
            "manifest.json": manifest_bytes,
            "shot.json": shot_bytes,
        }
        sums = "".join(f"{hashlib.sha256(members[k]).hexdigest()}  {k}\n" for k in sorted(members)).encode("utf-8")
        pack = tmp_path / "bad_lut.dlypack"
        _write_raw_zip(pack, [*members.items(), ("SHA256SUMS", sums)])

        out_dir = tmp_path / "extract_fail"
        with self.assertRaisesRegex(shot_bundle.ShotBundleError, "failed validation"):
            shot_bundle.unpack_shot(pack, out_dir, lut_dir=tmp_path / "luts")
        self.assertFalse((out_dir / "shot.json").exists())
        self.assertFalse((out_dir / "assets" / "luts" / "bad.cube").exists())


if __name__ == "__main__":
    unittest.main()
