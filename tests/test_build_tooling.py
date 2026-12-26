"""Release and build tooling checks; no compiler, game or network."""
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile
import contextlib
import io
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

import build_native
import build_ui_override
import check_game_update
import format_cpp
import release_files
import release_status
import stage_ci_release
import update_game


class NativeBuildResults(unittest.TestCase):
    def build(self, registered, env=None):
        calls = []
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'native').mkdir()
            (root / 'native/CMakeLists.txt').write_text(
                (ROOT / 'native/CMakeLists.txt').read_text(encoding='utf-8'), encoding='utf-8')

            def run(command, **kwargs):
                calls.append(command)
                if command[:2] == ['cmake', '--build']:
                    for relative in (build_native.DLL_RELATIVE, build_native.AUDIO_RELATIVE):
                        path = root / 'native' / relative
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_bytes(b'binary')
                if '--show-only=json-v1' in command:
                    tests = [{'name': name} for name in sorted(registered)]
                    return subprocess.CompletedProcess(command, 0, json.dumps({'tests': tests}), '')
                return subprocess.CompletedProcess(command, 0)

            with patch.object(build_native, 'check_generated'), \
                    patch.object(build_native, 'check_ui_generated'), \
                    patch.object(build_native, 'verify_native_dll', return_value={}), \
                    patch.object(build_native.subprocess, 'run', side_effect=run), \
                    patch.dict(os.environ, env or {}, clear=False):
                for name in ('DOLLY_SKIP_VIDEO_SMOKE', 'DOLLY_SKIP_DEPTH_SCENE_SMOKE',
                             'DOLLY_SKIP_PLAYER_MATTE_SMOKE', 'DOLLY_SKIP_PLAYER_VERTEX_GUARD_SMOKE'):
                    if name not in (env or {}):
                        os.environ.pop(name, None)
                info = build_native.build_native(root)
        return info, calls

    def declared(self):
        return build_native.declared_tests(
            (ROOT / 'native/CMakeLists.txt').read_text(encoding='utf-8'))

    def test_declared_tests_expand_layout_loop(self):
        declared = self.declared()
        self.assertIn('native_dx11_overlay_smoke', declared)
        self.assertIn('native_dx11_rail', declared)
        self.assertIn('native_dx11_rail_hook', declared)
        self.assertIn('native_video_late_fault_smoke', declared)
        self.assertFalse(any('$' in name for name in declared))
        synthetic = build_native.declared_tests(
            'foreach(item IN ITEMS alpha beta)\n'
            '    add_test(NAME synthetic_${item} COMMAND foo)\n'
            'endforeach()\n'
        )
        self.assertEqual(synthetic, {'synthetic_alpha', 'synthetic_beta'})

    def test_release_build_keeps_its_recorded_results(self):
        info, calls = self.build(self.declared(), {'DOLLY_SKIP_VIDEO_SMOKE': '1'})
        ctest = next(c for c in calls if c[0] == 'ctest' and '--output-on-failure' in c)
        self.assertIn('--no-tests=error', ctest)
        self.assertEqual(info['skipped_tests'], ['native_video_encoder_smoke'])
        self.assertFalse(info['native_video_encoder_tests_passed'])
        self.assertTrue(info['native_depth_scene_tests_passed'])
        self.assertFalse(info['full_suite_complete'])

    def test_unregistered_ci_video_tests_are_not_reported_as_passing(self):
        registered = {name for name in self.declared() if 'video' not in name
                      and name != 'native_camera_only_smoke'} | {'native_video_math_tests'}
        info, _ = self.build(registered)
        self.assertFalse(info['native_video_encoder_tests_passed'])
        self.assertTrue(info['native_video_math_tests_passed'])
        self.assertIn('native_video_encoder_smoke', info['skipped_tests'])
        self.assertIn('native_video_late_fault_smoke', info['skipped_tests'])
        self.assertFalse(info['full_suite_complete'])

    def test_complete_local_build_is_full_suite(self):
        info, _ = self.build(self.declared())
        self.assertEqual(info['skipped_tests'], [])
        self.assertTrue(info['full_suite_complete'])
        self.assertTrue(all(info[flag] for flag in build_native.RESULT_TESTS))

    def test_unknown_registered_test_refuses_the_build(self):
        with self.assertRaisesRegex(RuntimeError, 'Unrecognised'):
            build_native.test_results(self.declared(), self.declared() | {'native_new'}, [])

    def test_ensure_replay_helpers_builds_only_missing_unless_forced(self):
        calls = []
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            existing = root / 'native' / build_native.REPLAY_INDEX_RELATIVE
            existing.parent.mkdir(parents=True, exist_ok=True)
            existing.write_bytes(b'built')

            def run(command, **kwargs):
                calls.append(Path(command[1]).name)
                return subprocess.CompletedProcess(command, 0)

            with patch.object(build_native.subprocess, 'run', side_effect=run):
                built = build_native.ensure_replay_helpers(root)
                self.assertEqual(built, ['DollyReplayTracks.exe', 'DollyReplayServer.exe'])
                self.assertEqual(calls, ['build_replay_tracks.py', 'build_replay_server.py'])
                calls.clear()
                forced = build_native.ensure_replay_helpers(root, force=True)
                self.assertEqual(forced, ['DollyReplayIndex.exe', 'DollyReplayTracks.exe', 'DollyReplayServer.exe'])
                self.assertEqual(calls, ['build_replay_index.py', 'build_replay_tracks.py', 'build_replay_server.py'])


class ReleaseSet(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        base = Path(temp.name)
        self.root, self.bundle, self.dist = base / 'src', base / 'bundle', base / 'dist'
        for folder in (self.root, self.bundle, self.dist):
            folder.mkdir()
        (self.root / 'a.py').write_text('print(1)\n')
        (self.root / 'SOURCE_FILES.txt').write_text('a.py\n')
        (self.bundle / 'Dolly.exe').write_bytes(b'exe')

    def test_writes_both_zips_then_matching_sums(self):
        windows_zip, sources = release_files.release_set(self.bundle, self.root, self.dist, '1.0')
        lines = (self.dist / 'SHA256SUMS.txt').read_text().splitlines()
        self.assertEqual(lines, [f'{release_files.sha256(windows_zip)}  {windows_zip.name}',
                                 f'{release_files.sha256(sources)}  {sources.name}'])
        self.assertEqual(sorted(p.name for p in self.dist.iterdir()),
                         ['Deadlock_Dolly_1.0_Source.zip', 'Deadlock_Dolly_1.0_Windows_x64.zip',
                          'SHA256SUMS.txt'])

    def test_failed_source_zip_leaves_no_stale_sums_or_partial_files(self):
        (self.dist / 'SHA256SUMS.txt').write_text('old  Deadlock_Dolly_1.0_Source.zip\n')
        (self.dist / 'Deadlock_Dolly_1.0_Source.zip').write_bytes(b'old')
        with patch.object(release_files, 'source_files',
                          side_effect=[[self.root / 'a.py'], OSError('disk full')]):
            with self.assertRaises(OSError):
                release_files.release_set(self.bundle, self.root, self.dist, '1.0')
        names = sorted(p.name for p in self.dist.iterdir())
        self.assertNotIn('SHA256SUMS.txt', names)
        self.assertFalse(any(name.endswith('.partial') for name in names))

    def test_bad_source_list_is_refused_before_writing(self):
        (self.root / 'SOURCE_FILES.txt').write_text('missing.py\n')
        with self.assertRaises(ValueError):
            release_files.release_set(self.bundle, self.root, self.dist, '1.0')
        self.assertEqual(list(self.dist.iterdir()), [])

    def test_corrupt_zip_never_takes_the_final_name(self):
        output = self.dist / 'Deadlock_Dolly_1.0_Windows_x64.zip'
        with patch.object(release_files.zipfile.ZipFile, 'testzip', return_value='Dolly.exe'):
            with self.assertRaises(OSError):
                release_files.bundle_zip(self.bundle, output)
        self.assertEqual(list(self.dist.iterdir()), [])


class ReleaseStatus(unittest.TestCase):
    def status(self, published, local):
        calls = []

        def gh(args):
            calls.append(args)
            if args[0] == 'release':
                return [{'tagName': 'v' + published, 'name': published, 'createdAt': 'now'}]
            return {'assets': []}

        output = io.StringIO()
        with tempfile.TemporaryDirectory() as temp, \
                patch.object(release_status, '_slug', return_value='owner/repo'), \
                patch.object(release_status, '_gh_json', side_effect=gh), \
                patch.object(release_status, 'ROOT', Path(temp)), \
                contextlib.redirect_stdout(output):
            self.assertEqual(release_status.main(['--version', local]), 0)
        return output.getvalue(), calls

    def test_latest_release_excludes_drafts(self):
        _, calls = self.status('0.7.51-beta', '0.7.51-beta')
        self.assertIn('--exclude-drafts', calls[0])

    def test_versions_are_ordered_not_only_compared(self):
        self.assertIn('STATUS: LOCAL AHEAD', self.status('0.7.50-beta', '0.7.51-beta')[0])
        self.assertIn('STATUS: LOCAL BEHIND', self.status('0.7.51', '0.7.51-beta')[0])
        self.assertIn('STATUS: VERSION MATCH', self.status('0.7.51-beta', '0.7.51-beta')[0])


class StageCiRelease(unittest.TestCase):
    def artifact(self, folder, version='9.9.9-beta', built=None, source=None, sums_for=None):
        import zipfile
        windows, src = (folder / name for name in stage_ci_release.release_names(version))
        with zipfile.ZipFile(windows, 'w') as archive:
            archive.writestr('DeadlockDolly/_internal/native/build_info.json',
                             json.dumps({'version': built or version}))
        with zipfile.ZipFile(src, 'w') as archive:
            archive.writestr('dolly/__init__.py', f'__version__ = "{source or version}"\n')
        lines = [f'{release_files.sha256(path)}  {path.name}' for path in (windows, src)]
        if sums_for is not None:
            lines[0] = f'{"0" * 64}  {windows.name}'
        (folder / 'SHA256SUMS.txt').write_text('\r\n'.join(lines) + '\r\n', encoding='utf-8')
        return windows, src

    def test_matching_artifact_stages_both_zips_and_sums(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            windows, src = self.artifact(folder)
            files = stage_ci_release.verify_artifact(folder, '9.9.9-beta')
            self.assertEqual(files, [windows, src, folder / 'SHA256SUMS.txt'])

    def test_wrong_hash_or_version_is_refused(self):
        for kwargs in ({'sums_for': True}, {'built': '9.9.8-beta'}, {'source': '9.9.8-beta'}):
            with self.subTest(**kwargs), tempfile.TemporaryDirectory() as temp:
                folder = Path(temp)
                self.artifact(folder, **kwargs)
                with self.assertRaises(ValueError):
                    stage_ci_release.verify_artifact(folder, '9.9.9-beta')

    def test_missing_source_zip_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            _, src = self.artifact(folder)
            src.unlink()
            with self.assertRaises(ValueError):
                stage_ci_release.verify_artifact(folder, '9.9.9-beta')


class FormatCpp(unittest.TestCase):
    def test_generated_headers_are_not_reformatted(self):
        names = {path.name for path in format_cpp.owned_files(ROOT)}
        self.assertIn('dolly_path.hpp', names)
        self.assertFalse([name for name in names if name.endswith('_generated.hpp')])


class UpdateGamePaths(unittest.TestCase):
    def test_game_dir_from_root_game_win64_or_executable(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve() / 'Deadlock'
            game = root / 'game'
            for relative in ('bin/win64/deadlock.exe', 'citadel/gameinfo.gi',
                             'citadel/bin/win64/server.dll', 'citadel/steam.inf'):
                (game / relative).parent.mkdir(parents=True, exist_ok=True)
                (game / relative).write_text('ClientVersion=1\n')
            for selected in (root, game, game / 'bin/win64', game / 'bin/win64/deadlock.exe'):
                with self.subTest(selected=selected.name):
                    self.assertEqual(update_game.installed_game_dir(selected).resolve(), game)
            self.assertEqual(update_game.read_steam_inf(game), {'ClientVersion': '1'})


class GameUpdateCheck(unittest.TestCase):
    def run_check(self, published):
        report = type('Report', (), {'modules': []})()
        with tempfile.TemporaryDirectory() as temp,                 patch.object(check_game_update.compatibility, 'scan_game_modules', return_value=report),                 patch.object(check_game_update, 'published_definitions', return_value=published),                 contextlib.redirect_stdout(io.StringIO()) as out:
            game = Path(temp) / 'game'
            (game / 'citadel').mkdir(parents=True)
            return check_game_update.main(['--game-dir', str(game)]), out.getvalue()

    def test_invalid_definitions_feed_fails_the_check(self):
        code, text = self.run_check((None, 'bad feed'))
        self.assertEqual(code, 2)
        self.assertIn('SUMMARY: the published definitions feed is invalid: bad feed', text)

    def test_valid_feed_with_reviewed_modules_passes(self):
        code, text = self.run_check(check_game_update.published_definitions())
        self.assertEqual(code, 0, text)

    def test_stale_native_feature_pins_block_update_check(self):
        report = type('Report', (), {'modules': []})()
        with tempfile.TemporaryDirectory() as temp, \
                patch.object(check_game_update.compatibility, 'scan_game_modules', return_value=report), \
                patch.object(check_game_update, 'published_definitions',
                             return_value=check_game_update.published_definitions()), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            game = Path(temp) / 'game'
            (game / 'citadel').mkdir(parents=True)
            mesh = game / 'bin/win64/meshsystem.dll'
            mesh.parent.mkdir(parents=True)
            mesh.write_bytes(b'unreviewed-meshsystem')
            engine = game / 'bin/win64/engine2.dll'
            engine.write_bytes(b'unreviewed-engine2')
            code = check_game_update.main(['--game-dir', str(game)])
        text = out.getvalue()
        self.assertEqual(code, 1, text)
        self.assertIn('Scene Sandbox face morphs (kMeshSystemSha256s)', text)
        self.assertIn('Engine layout / movie audio (bridge_win.cpp)', text)
        self.assertIn('Replay stream (engine.replay_stream)', text)
        self.assertIn('SUMMARY: Dolly release required', text)


class UpdateGamePipeline(unittest.TestCase):
    def test_latest_run_is_newest_date_and_build_not_mtime(self):
        with tempfile.TemporaryDirectory() as temp:
            analysis = Path(temp)
            for index, name in enumerate(('update-20261118-6870', 'update-20261118-6864',
                                          'update-20261101-7000', 'update-notes')):
                (analysis / name).mkdir()
                os.utime(analysis / name, (1000 + index, 1000 + index))
            with patch.object(update_game, 'ANALYSIS', analysis):
                self.assertEqual(update_game.latest_run().name, 'update-20261118-6870')

    def test_confetti_refresh_reports_failure(self):
        import confetti_offsets
        with tempfile.TemporaryDirectory() as temp:
            game = Path(temp)
            self.assertIs(update_game.refresh_confetti_table(game), False)
            client = game / 'citadel/bin/win64/client.dll'
            client.parent.mkdir(parents=True)
            client.write_bytes(b'client')
            with patch.object(confetti_offsets, 'scan', side_effect=ValueError('no pattern')):
                self.assertIs(update_game.refresh_confetti_table(game), False)
            with patch.object(confetti_offsets, 'scan', return_value={}), \
                    patch.object(confetti_offsets, 'newest_row_matches', return_value=True):
                self.assertIs(update_game.refresh_confetti_table(game), True)


class UiOverrideCompile(unittest.TestCase):
    def test_stale_output_is_not_accepted_when_the_compiler_writes_nothing(self):
        with tempfile.TemporaryDirectory() as temp:
            sdk = Path(temp)
            (sdk / 'game/citadel').mkdir(parents=True)
            (sdk / 'game/citadel/gameinfo.gi').write_text('')
            output = sdk / 'game/citadel_addons' / build_ui_override.ADDON
            for name, suffix in build_ui_override.EXPECTED_SOURCES.items():
                stale = (output / name).with_suffix(suffix)
                stale.parent.mkdir(parents=True, exist_ok=True)
                stale.write_bytes(b'stale')
            with patch.object(build_ui_override.subprocess, 'run',
                              return_value=subprocess.CompletedProcess([], 0)):
                with self.assertRaisesRegex(SystemExit, 'produced no output'):
                    build_ui_override.compile_sources(sdk, sdk / 'resourcecompiler.exe')


class UiGenerated(unittest.TestCase):
    def test_checked_in_ui_headers_match_their_generator(self):
        import generate_ui_tokens
        src = ROOT / 'native/src'
        self.assertEqual((src / 'dolly_ui_tokens_generated.hpp').read_text(encoding='utf-8'),
                         generate_ui_tokens.render())
        self.assertEqual((src / 'dolly_rail_tokens_generated.hpp').read_text(encoding='utf-8'),
                         generate_ui_tokens.render_rail())
        build_native.check_ui_generated(ROOT)

    def test_native_build_refuses_a_stale_token_header(self):
        with tempfile.TemporaryDirectory() as temp:
            src = Path(temp) / 'native/src'
            src.mkdir(parents=True)
            (src / 'dolly_ui_tokens_generated.hpp').write_text('// stale\n', encoding='utf-8')
            with self.assertRaisesRegex(RuntimeError, 'out of date'):
                build_native.check_ui_generated(Path(temp))


@unittest.skipUnless(sys.platform == 'win32', 'Windows job objects')
class BuildDesktopJob(unittest.TestCase):
    def test_closing_the_job_ends_the_worker(self):
        import ctypes
        import build_desktop
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        job = build_desktop.kill_on_close_job(kernel)
        child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])
        try:
            self.assertTrue(kernel.AssignProcessToJobObject(job, int(child._handle)))
        finally:
            kernel.CloseHandle(job)
        try:
            child.wait(timeout=10)  # The 60 s sleeper ends only if the job killed it.
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()


class UpdaterSelfTest(unittest.TestCase):
    def run_self_test(self, stub_install):
        with tempfile.TemporaryDirectory() as temp:
            report = Path(temp) / 'updater-smoke.json'
            code = ('import sys; import dolly.update_worker as worker\n'
                    + ('worker.install = lambda *args, **kwargs: None\n' if stub_install else '')
                    + 'sys.exit(worker.self_test(sys.argv[1]))')
            # -O strips assert statements; the self-test must still check.
            result = subprocess.run([sys.executable, '-O', '-c', code, str(report)], cwd=ROOT)
            return result.returncode, json.loads(report.read_text(encoding='utf-8'))

    def test_self_test_passes_with_the_real_installer(self):
        code, report = self.run_self_test(False)
        self.assertEqual(code, 0)
        self.assertTrue(report['passed'])

    def test_self_test_fails_under_optimisation_when_install_does_nothing(self):
        code, report = self.run_self_test(True)
        self.assertEqual(code, 1)
        self.assertFalse(report['passed'])
        self.assertIn('did not stop the install', report['error'])


class TlaDiscovery(unittest.TestCase):
    def test_unlisted_configs_and_skipped_mutants_are_reported(self):
        import check_tla
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for relative in ('dolly/A.tla', 'dolly/A.cfg', 'native/src/B.tla', 'native/src/B.cfg',
                             'native/src/B-fast.cfg', 'native/vendor/C.tla', 'native/vendor/C.cfg',
                             'tools/tla/node_modules/D.tla', 'tools/tla/node_modules/D.cfg',
                             'native/assets/game.cfg', 'tools/BApi.tla'):
                (root / relative).parent.mkdir(parents=True, exist_ok=True)
                (root / relative).write_text('')
            (root / 'native/src/B.mutants.json').write_text('[{"name": "x"}, {"name": "y"}]')
            (root / 'tools').mkdir(exist_ok=True)
            rows = [{'kind': 'model', 'name': r'dolly\A.cfg'},
                    {'kind': 'model', 'name': r'native\src\B.cfg'},
                    {'kind': 'mutant', 'name': r'native\src\B.tla mutant "x"'}]
            self.assertEqual(check_tla.unchecked(rows, root),
                             ['native/src/B-fast.cfg', 'native/src/B.tla (2 mutants, 1 ran)'])
            rows += [{'kind': 'model', 'name': r'native\src\B-fast.cfg'},
                     {'kind': 'mutant', 'name': r'native\src\B.tla mutant "y"'}]
            self.assertEqual(check_tla.unchecked(rows, root), [])


class SoundProfileReview(unittest.TestCase):
    def test_recent_sound_profile_must_be_reviewed_in_the_manifest(self):
        import generate_compatibility
        import generate_sound_profile
        recent = json.loads(generate_sound_profile.RECENT_PROFILE.read_text(encoding='utf-8'))['sha256']
        real = generate_compatibility.read_json

        def unreviewed(path):
            data = real(path)
            if Path(path).name == 'manifest.json':
                module = data['modules']['bin/win64/soundsystem.dll']
                module['accepted'] = [h for h in module['accepted'] if h != recent]
            return data

        with patch.object(generate_compatibility, 'read_json', side_effect=unreviewed):
            with self.assertRaisesRegex(Exception, 'Sound profile hash is not reviewed'):
                generate_compatibility.generated_outputs(ROOT)


class SharedDigest(unittest.TestCase):
    def test_tools_share_one_streamed_sha256(self):
        import hashlib
        import fetch_ffmpeg
        self.assertIs(fetch_ffmpeg.sha256, release_files.sha256)
        self.assertIs(update_game.sha256, release_files.sha256)
        self.assertIs(release_status.sha256, release_files.sha256)
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'blob'
            path.write_bytes(b'x' * (3 * 1024 * 1024 + 7))
            self.assertEqual(release_files.sha256(path), hashlib.sha256(path.read_bytes()).hexdigest())


class BundleManifest(unittest.TestCase):
    def bundle(self, temp):
        from dolly.updater import write_manifest
        bundle = Path(temp) / 'bundle'
        (bundle / '_internal/logs').mkdir(parents=True)
        (bundle / 'Dolly.exe').write_bytes(b'exe')
        for name in ('_internal/DollyApp.exe', '_internal/native/bin/win64/DollyNative.dll',
                     '_internal/third_party/ffmpeg/bin/ffmpeg.exe'):
            (bundle / name).parent.mkdir(parents=True, exist_ok=True)
            (bundle / name).write_bytes(name.encode())
        return bundle, write_manifest

    def test_manifest_files_must_ship_in_the_zip(self):
        with tempfile.TemporaryDirectory() as temp:
            bundle, write_manifest = self.bundle(temp)
            # The manifest owns _internal/, but the ZIP drops runtime logs.
            (bundle / '_internal/logs/run.txt').write_text('private')
            write_manifest(bundle, '1.0.0')
            output = Path(temp) / 'dist/Deadlock_Dolly_1.0.0_Windows_x64.zip'
            with self.assertRaisesRegex(OSError, 'missing from the Windows archive'):
                release_files.bundle_zip(bundle, output)
            self.assertFalse(output.exists())

    def test_matching_manifest_zip_is_published(self):
        with tempfile.TemporaryDirectory() as temp:
            bundle, write_manifest = self.bundle(temp)
            write_manifest(bundle, '1.0.0')
            output = Path(temp) / 'dist/Deadlock_Dolly_1.0.0_Windows_x64.zip'
            self.assertEqual(release_files.bundle_zip(bundle, output), output)


class TwoStageSigningTests(unittest.TestCase):
    def test_stage_and_apply_signed_files_refreshes_native_hashes(self):
        import json
        import build_windows
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            bundle = root / 'bundle'
            for rel in build_windows.SIGNABLE_FILES:
                target = bundle / rel
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(b'unsigned:' + rel.encode())
            native_meta = bundle / '_internal' / 'native' / 'build_info.json'
            native_meta.parent.mkdir(parents=True, exist_ok=True)
            native_meta.write_text(json.dumps({
                'abi': 4,
                'sha256': 'old-dll',
                'game_audio_sha256': 'old-audio',
                'replay_index_sha256': 'old-index',
                'replay_tracks_sha256': 'old-tracks',
                'replay_server_sha256': 'old-server',
            }), encoding='utf-8')

            stage_dir = root / 'stage'
            meta_path = build_windows.stage_signable_files(bundle, stage_dir, {'version': '1.0.0'})
            meta = json.loads(meta_path.read_text(encoding='utf-8'))
            self.assertEqual(tuple(meta['signable_files']), build_windows.SIGNABLE_FILES)
            for rel in build_windows.SIGNABLE_FILES:
                self.assertTrue((stage_dir / 'sign-input' / rel).is_file())

            signed_dir = root / 'signed'
            for rel in build_windows.SIGNABLE_FILES:
                out = signed_dir / rel
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(b'signed:' + rel.encode())

            signed_hashes = build_windows.apply_signed_files(bundle, signed_dir, meta, require_signed=False)
            updated = json.loads(native_meta.read_text(encoding='utf-8'))
            self.assertEqual(updated['sha256'], signed_hashes['_internal/native/bin/win64/DollyNative.dll'])
            self.assertEqual(updated['game_audio_sha256'], signed_hashes['_internal/native/bin/win64/DollyGameAudio.exe'])
            self.assertEqual(updated['replay_index_sha256'], signed_hashes['_internal/native/bin/win64/DollyReplayIndex.exe'])
            self.assertEqual(updated['replay_tracks_sha256'], signed_hashes['_internal/native/bin/win64/DollyReplayTracks.exe'])
            self.assertEqual(updated['replay_server_sha256'], signed_hashes['_internal/native/bin/win64/DollyReplayServer.exe'])
            self.assertEqual((bundle / 'Dolly.exe').read_bytes(), b'signed:Dolly.exe')

            # Missing signed binary must fail closed.
            (signed_dir / 'Dolly.exe').unlink()
            with self.assertRaisesRegex(RuntimeError, 'Signed binary missing'):
                build_windows.apply_signed_files(bundle, signed_dir, meta, require_signed=False)


class BuildSpeedupTests(unittest.TestCase):
    def test_native_build_supports_ninja_sccache_and_parallel_ctest(self):
        helper = NativeBuildResults()
        declared = helper.declared()
        with tempfile.TemporaryDirectory() as shader_dir:
            _, calls = helper.build(declared, env={
                'DOLLY_CMAKE_GENERATOR': 'Ninja',
                'DOLLY_COMPILER_LAUNCHER': 'sccache',
                'DOLLY_BUILD_JOBS': '4',
                'DOLLY_TEST_JOBS': '4',
                'DOLLY_SHADER_CACHE_DIR': shader_dir,
            })
            configure, build_cmd, _, ctest_cmd = calls
            self.assertIn('-G', configure)
            self.assertEqual(configure[configure.index('-G') + 1], 'Ninja')
            self.assertIn('-DCMAKE_BUILD_TYPE=Release', configure)
            self.assertIn('-DCMAKE_C_COMPILER=cl', configure)
            self.assertIn('-DCMAKE_CXX_COMPILER=cl', configure)
            self.assertIn('-DCMAKE_C_COMPILER_LAUNCHER=sccache', configure)
            self.assertIn('-DCMAKE_CXX_COMPILER_LAUNCHER=sccache', configure)
            self.assertIn('-DCMAKE_POLICY_DEFAULT_CMP0141=NEW', configure)
            self.assertIn('-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded', configure)
            self.assertIn(f'-DDOLLY_WEATHER_SHADER_OBJ={shader_dir}', configure)
            self.assertNotIn('-A', configure)
            self.assertEqual(build_cmd[-2:], ['--parallel', '4'])
            self.assertNotIn('/nodeReuse:false', build_cmd)
            self.assertIn('--parallel', ctest_cmd)
            self.assertEqual(ctest_cmd[ctest_cmd.index('--parallel') + 1], '4')

    def test_verify_prebuilt_native_records_replay_hashes_and_rejects_untested_build(self):
        from dolly import __version__
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            native = root / 'native'
            for rel in (
                build_native.DLL_RELATIVE,
                build_native.AUDIO_RELATIVE,
                build_native.REPLAY_INDEX_RELATIVE,
                build_native.REPLAY_TRACKS_RELATIVE,
                build_native.REPLAY_SERVER_RELATIVE,
                Path('assets/confetti/pak01_dir.vpk'),
                Path('assets/ui/pak02_dir.vpk'),
                Path('replay_index/THIRD_PARTY_NOTICES.txt'),
                Path('replay_tracks/THIRD_PARTY_NOTICES.txt'),
                Path('replay_server/THIRD_PARTY_NOTICES.txt'),
            ):
                p = native / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b'data:' + rel.as_posix().encode())
            meta = {
                'abi': build_native.BRIDGE_ABI,
                'version': __version__,
                'sha256': release_files.sha256(native / build_native.DLL_RELATIVE),
                'game_audio_sha256': release_files.sha256(native / build_native.AUDIO_RELATIVE),
                **{flag: True for flag in build_native.RESULT_TESTS if flag != 'native_video_encoder_tests_passed'},
                'native_video_encoder_tests_passed': False,
            }
            (native / 'build_info.json').write_text(json.dumps(meta), encoding='utf-8')
            with patch.object(build_native, 'check_generated'), \
                    patch.object(build_native, 'check_ui_generated'), \
                    patch.object(build_native, 'verify_native_dll', return_value={}):
                info = build_native.verify_prebuilt_native(root)
                self.assertEqual(info['replay_index_sha256'], release_files.sha256(native / build_native.REPLAY_INDEX_RELATIVE))
                self.assertEqual(info['replay_tracks_sha256'], release_files.sha256(native / build_native.REPLAY_TRACKS_RELATIVE))
                self.assertEqual(info['replay_server_sha256'], release_files.sha256(native / build_native.REPLAY_SERVER_RELATIVE))
                # Missing required native test flag must fail closed.
                meta['native_overlay_tests_passed'] = False
                (native / 'build_info.json').write_text(json.dumps(meta), encoding='utf-8')
                with self.assertRaisesRegex(RuntimeError, 'native_overlay_tests_passed'):
                    build_native.verify_prebuilt_native(root)

    def test_tla_shard_targets_expand_directory_by_spec_file(self):
        import check_tla
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            dolly = root / 'dolly'
            dolly.mkdir()
            (dolly / 'Alpha.tla').write_text('---- MODULE Alpha ----\n====\n', encoding='utf-8')
            (dolly / 'Alpha.cfg').write_text('INIT Init\n', encoding='utf-8')
            (dolly / 'Alpha-extra.cfg').write_text('INIT Init\n', encoding='utf-8')
            (dolly / 'Helper.tla').write_text('---- MODULE Helper ----\n====\n', encoding='utf-8')
            (dolly / 'Beta.tla').write_text('---- MODULE Beta ----\n====\n', encoding='utf-8')
            (dolly / 'Beta.cfg').write_text('INIT Init\n', encoding='utf-8')
            (dolly / 'CollabRoom.tla').write_text('---- MODULE CollabRoom ----\n====\n', encoding='utf-8')
            (dolly / 'CollabRoom.cfg').write_text('INIT Init\n', encoding='utf-8')
            units = check_tla._shard_targets(root, [dolly])
            self.assertEqual([p.name for p in units], ['Alpha.tla', 'Beta.tla', 'CollabRoom.tla'])
            plan = check_tla._plan_shards(units, 4)
            self.assertEqual(plan[0][1], [str(dolly / 'CollabRoom.tla')])
            self.assertGreaterEqual(plan[0][0], 2)
            self.assertLessEqual(sum(w for w, _ in plan), 4)
            covered = [item for _, args in plan for item in args]
            self.assertEqual(sorted(covered), sorted(str(u) for u in units))

    def test_parallel_regression_runner_executes_all_modules(self):
        import build_windows
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            tests = root / 'tests'
            tests.mkdir()
            (tests / 'test_one.py').write_text(
                'import unittest\nclass T(unittest.TestCase):\n    def test_ok(self): self.assertTrue(True)\n',
                encoding='utf-8',
            )
            (tests / 'test_two.py').write_text(
                'import unittest\nclass T(unittest.TestCase):\n    def test_ok(self): self.assertEqual(1 + 1, 2)\n',
                encoding='utf-8',
            )
            (tests / 'test_tk_multi.py').write_text(
                'import tkinter\nimport unittest\n'
                'class A(unittest.TestCase):\n    def test_a(self): self.assertTrue(True)\n'
                'class B(unittest.TestCase):\n    def test_b(self): self.assertTrue(True)\n',
                encoding='utf-8',
            )
            shard1 = build_windows._test_targets(root, split_classes=True, shard_index=1, shard_total=2, min_split_bytes=0)
            shard2 = build_windows._test_targets(root, split_classes=True, shard_index=2, shard_total=2, min_split_bytes=0)
            self.assertFalse(set(shard1) & set(shard2))
            self.assertEqual(
                set(shard1) | set(shard2),
                {'tests.test_one', 'tests.test_two', 'tests.test_tk_multi.A', 'tests.test_tk_multi.B'},
            )
            self.assertEqual(build_windows.parse_shard('2/2'), (2, 2))
            with self.assertRaises(ValueError):
                build_windows.parse_shard('3/2')
            log_path = root / 'tests.log'
            with patch.dict(os.environ, {'DOLLY_TEST_JOBS': '2'}):
                build_windows.run_regression_tests(root, log_path)
            log_text = log_path.read_text(encoding='utf-8')
            self.assertIn('=== tests.test_one (exit 0) ===', log_text)
            self.assertIn('=== tests.test_two (exit 0) ===', log_text)
            self.assertIn('=== tests.test_tk_multi (exit 0) ===', log_text)


class ReleaseNotesFormatTests(unittest.TestCase):
    def test_bold_multiline_highlights_and_collapsible_details(self):
        import check_release_notes
        from dolly.release_notes import parse_release_notes

        body = (
            "### Deadlock Dolly v0.9.9-beta\n\n"
            "**0.9.9-beta**\n\n"
            "- **Consistent Spacebar playback across overlay tabs.**  \n"
            "  **Before:** Pressing Space in Anim could not pause again, and Replay ignored Space.  \n"
            "  **After:** Space now cleanly plays and pauses the active tab transport.\n\n"
            "- **Easier to read release notes.**  \n"
            "  **Before:** Title, Before, and After ran together in one paragraph.  \n"
            "  **After:** Each section breaks onto its own line with bold labels.\n\n"
            "#### Full technical details\n\n"
            "<details>\n"
            "<summary>Full technical changelog</summary>\n\n"
            "- **Should stay hidden from in-app cards.**  \n"
            "  **Before:** Technical item.  \n"
            "  **After:** Still only in expandable details.\n\n"
            "</details>\n"
        )
        entries = check_release_notes.validate_publish_body(body, "0.9.9-beta")
        self.assertEqual(len(entries), 2)
        self.assertEqual(entries[0]["title"], "Consistent Spacebar playback across overlay tabs.")
        self.assertIn("Replay ignored Space", entries[0]["before"])
        self.assertIn("active tab transport", entries[0]["after"])
        self.assertEqual(parse_release_notes(body, "v0.9.9-beta"), entries)

    def test_legacy_italic_highlights_and_duplicate_tag_rejection(self):
        from dolly.release_notes import parse_release_notes

        legacy = (
            "**0.9.8-beta**\n"
            "- **Legacy bullet.** *Before:* Old text. *After:* New text.\n"
        )
        entries = parse_release_notes(legacy, "0.9.8-beta")
        self.assertEqual(entries, [{
            "title": "Legacy bullet.",
            "before": "Old text.",
            "after": "New text.",
        }])
        malformed = (
            "**0.9.9-beta**\n"
            "- **Bad bullet.** **Before:** One **Before:** two. **After:** Three.\n"
        )
        self.assertEqual(parse_release_notes(malformed, "0.9.9-beta"), [])


if __name__ == '__main__':
    unittest.main()
