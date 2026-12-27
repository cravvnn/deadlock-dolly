"""Refused-worker recovery, failed-write preservation and honest take audits."""
import ctypes
import io
import json
import os
from pathlib import Path
import socket
import stat
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from dolly import console, export_audit, file_ops
import test_core_native as native_cases

_Thread = threading.Thread
_Event = threading.Event


class StartupAuditBoundaries(unittest.TestCase):
    def test_console_refused_reader_retires_socket_and_allows_real_reader_retry(self):
        for constructor in (False, True):
            with self.subTest(constructor=constructor):
                client = console.ConsoleClient(protocol='netcon')
                sock, peer = socket.socketpair()
                reader = _Thread(target=lambda: None)
                error = RuntimeError('reader refused')
                try:
                    with patch.object(console.socket, 'create_connection', return_value=sock), \
                            patch.object(socket.socket, 'setsockopt', return_value=None), \
                            patch.object(console.threading, 'Thread', side_effect=error if constructor else None,
                                         return_value=reader), \
                            patch.object(reader, 'start', side_effect=error):
                        with self.assertRaises(RuntimeError) as caught:
                            client.connect()
                    self.assertIs(caught.exception, error)
                    self.assertFalse(client.is_connected)
                    self.assertIsNone(client._reader)
                    self.assertEqual(sock.fileno(), -1)
                    client.close()
                    retry, other = socket.socketpair()
                    try:
                        with patch.object(console.socket, 'create_connection', return_value=retry), \
                                patch.object(socket.socket, 'setsockopt', return_value=None):
                            client.connect()
                        accepted = client._reader
                        self.assertTrue(client.is_connected)
                        client.close()
                        self.assertFalse(accepted.is_alive())
                        self.assertEqual(retry.fileno(), -1)
                    finally:
                        other.close()
                finally:
                    # Also permit a failing baseline/mutation to release owned fixtures.
                    if client._reader is reader:
                        client._reader = None
                    client.close()
                    sock.close()
                    peer.close()

    def test_playback_start_refusal_preserves_error_cleanup_and_retry(self):
        for mode in ('native', 'console', 'pov'):
            with self.subTest(mode=mode):
                case = native_cases.NativeWorkflows()
                case.setUp()
                try:
                    if mode == 'console':
                        case.session.native = None
                    if mode == 'pov':
                        case.controller._pov_active = True
                        case.controller._prepare_native_shot_replay = lambda: None
                        case.controller._wait_for_recorder_ready = lambda: None
                        prepare = case.bridge.prepare
                        case.bridge.prepare = lambda *args, **kwargs: prepare(*args)
                    with patch.object(threading, 'Event', _Event):
                        never_started = _Thread(target=lambda: None)
                    error = RuntimeError('playback refused')
                    case.worker.start.side_effect = error
                    case.worker.join.side_effect = never_started.join
                    play = (lambda: case.controller.play_pov(case.project)) if mode == 'pov' else (
                        lambda: case.controller.play(case.project, frozen=True))
                    with self.assertRaises(RuntimeError) as caught:
                        play()
                    self.assertIs(caught.exception, error)
                    self.assertIsNone(case.controller._thread)
                    if mode == 'pov':
                        self.assertIn('native.release', case.bridge.events)
                        self.assertFalse(case.controller._pov_active)
                    case.controller._halt(native_action='release')
                    case.worker.start.side_effect = None
                    case.worker.join.side_effect = None
                    if mode == 'pov':
                        case.controller._pov_active = True
                    play()
                    self.assertIs(case.controller._thread, case.worker)
                    case.controller._halt(native_action='release')
                    self.assertIsNone(case.controller._thread)
                finally:
                    case.controller._thread = None
                    case.doCleanups()

    @patch('dolly.file_ops.time.sleep', new=lambda *_: None)
    def test_failed_config_replace_keeps_bytes_mode_and_primary_error(self):
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory)/'owned.cfg'
            target.write_bytes(b'previous settings')
            if os.name == 'nt':
                from ctypes import wintypes as w
                api = ctypes.WinDLL('kernel32', use_last_error=True)
                api.CreateFileW.argtypes = [w.LPCWSTR, w.DWORD, w.DWORD, ctypes.c_void_p,
                                           w.DWORD, w.DWORD, w.HANDLE]
                api.CreateFileW.restype = w.HANDLE
                api.CloseHandle.argtypes = [w.HANDLE]
                api.CloseHandle.restype = w.BOOL
                os.chmod(target, stat.S_IREAD)
                handle = api.CreateFileW(str(target), 0x80000000, 3, None, 3, 0, None)
                self.assertNotEqual(handle, ctypes.c_void_p(-1).value)
                try:
                    with self.assertRaises(PermissionError):
                        file_ops._atomic_write(target, b'replacement', stat.S_IREAD)
                    self.assertEqual(target.read_bytes(), b'previous settings')
                    self.assertFalse(target.stat().st_mode & stat.S_IWRITE)
                finally:
                    api.CloseHandle(handle)
                    os.chmod(target, stat.S_IREAD | stat.S_IWRITE)
                os.chmod(target, stat.S_IREAD)
                try:
                    file_ops._atomic_write(target, b'replacement', stat.S_IREAD)
                    self.assertEqual(target.read_bytes(), b'replacement')
                    self.assertFalse(target.stat().st_mode & stat.S_IWRITE)
                    readonly = stat.S_IMODE(target.stat().st_mode)
                    chmod = os.chmod
                    primary = PermissionError('replacement refused')
                    def denied_restore(path, mode):
                        if Path(path) == target and mode == readonly:
                            raise OSError('mode restoration refused')
                        return chmod(path, mode)
                    with patch.object(os, 'replace', side_effect=primary), \
                            patch.object(os, 'chmod', side_effect=denied_restore):
                        with self.assertRaises(PermissionError) as caught:
                            file_ops._atomic_write(target, b'another', stat.S_IREAD)
                    self.assertIs(caught.exception, primary)
                    self.assertEqual(target.read_bytes(), b'replacement')
                finally:
                    os.chmod(target, stat.S_IREAD | stat.S_IWRITE)
            else:
                with patch.object(os, 'replace', side_effect=PermissionError('refused')):
                    with self.assertRaises(PermissionError):
                        file_ops._atomic_write(target, b'replacement')
                self.assertEqual(target.read_bytes(), b'previous settings')

    def test_publish_new_never_replaces_an_existing_name(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            stage, target = folder/'stage.tmp', folder/'published.txt'
            stage.write_bytes(b'first')
            file_ops.publish_new(stage, target)
            stage.unlink(missing_ok=True)  # POSIX keeps a second link for the caller.
            self.assertEqual(target.read_bytes(), b'first')
            stage.write_bytes(b'second')
            with self.assertRaises(FileExistsError):
                file_ops.publish_new(stage, target)
            self.assertEqual(target.read_bytes(), b'first')
            self.assertEqual(stage.read_bytes(), b'second')

    def test_decoded_audit_reports_invalid_color_counts_and_keeps_valid_take(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            (folder/'color.mov').write_bytes(b'inert fixture; no decoder invoked')
            (folder/'shot.json').write_text(json.dumps(dict(
                format=export_audit.SIDECAR_FORMAT, version=1, fixed_step=True,
                frames_written=1, first_frame=0, last_frame=0, video_file='color.mov')),
                encoding='utf-8')
            for count in (0, -1, True, None, 'invalid', 1):
                with self.subTest(count=count):
                    (folder/'decoded-audit.json').write_text(json.dumps(dict(streams=dict(
                        color=dict(decoded_frames=count), depth=dict(decoded_frames=1)))), encoding='utf-8')
                    result = export_audit.audit_take(folder)
                    self.assertEqual(result['ok'], type(count) is int and count > 0)
                    if not result['ok']:
                        self.assertTrue(any('color' in finding for finding in result['findings']))

    def test_audit_json_contains_recursion_and_enforces_actual_read_budget(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            target = folder/'shot.json'
            raw = b'[' * 12000 + b'0' + b']' * 12000
            target.write_bytes(raw)
            result = export_audit.audit_take(folder)
            self.assertFalse(result['ok'])
            self.assertTrue(any('unreadable' in finding for finding in result['findings']))
            self.assertEqual(target.read_bytes(), raw)
            target.write_bytes(b'{}')
            opened = Path.open
            reads = []
            class GrowingStream(io.BytesIO):
                def read(self, count=-1):
                    reads.append(count)
                    return b' ' * count if count > 0 else b' ' * (export_audit.MAX_SHOT_SIDECAR_BYTES + 32)
            def growing(path, *args, **kwargs):
                if path == target:
                    if args and args[0] == 'rb':
                        return GrowingStream()
                    return io.StringIO('{}')
                return opened(path, *args, **kwargs)
            with patch.object(Path, 'open', growing):
                self.assertIsNone(export_audit._load(target))
            self.assertEqual(reads, [export_audit.MAX_SHOT_SIDECAR_BYTES + 1])

    def test_audit_accepts_long_take_shot_json_over_1mib_and_rejects_over_40mib(self):
        from dolly import movie_audio, player_layer

        self.assertEqual(export_audit.MAX_SHOT_SIDECAR_BYTES, 40 * 1024 * 1024)
        self.assertEqual(movie_audio.MAX_SHOT_SIDECAR_BYTES, export_audit.MAX_SHOT_SIDECAR_BYTES)
        self.assertEqual(player_layer.MAX_SHOT_SIDECAR_BYTES, export_audit.MAX_SHOT_SIDECAR_BYTES)

        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            (folder / 'color.mp4').write_bytes(b'inert fixture; no decoder invoked')
            # Simulate a long fixed-step take whose shot.json exceeds the old 1 MiB cap.
            frames = 30000
            rows = [[1, i * 735, (i + 1) * 735, i, 44100] for i in range(frames)]
            sidecar = folder / 'shot.json'
            payload = json.dumps(dict(
                format=export_audit.SIDECAR_FORMAT,
                version=export_audit.SIDECAR_VERSION,
                fixed_step=True,
                fps=60,
                frames_written=frames,
                first_frame=0,
                last_frame=frames - 1,
                video_file='color.mp4',
                movie_audio=dict(version=1, complete=True, frames=rows),
            )).encode('utf-8')
            self.assertGreater(len(payload), 1024 * 1024)
            self.assertLess(len(payload), export_audit.MAX_SHOT_SIDECAR_BYTES)
            sidecar.write_bytes(payload)

            report = export_audit.audit_take(folder)
            self.assertTrue(report['ok'], report)
            self.assertEqual(report['findings'], [])
            self.assertEqual(report['takes']['color']['frames_written'], frames)

            # A shot.json larger than the 40 MiB ceiling must still be rejected cleanly.
            real_stat = Path.stat
            def oversized_stat(path, *args, **kwargs):
                st = real_stat(path, *args, **kwargs)
                if path == sidecar:
                    return SimpleNamespace(st_size=export_audit.MAX_SHOT_SIDECAR_BYTES + 1, st_mode=st.st_mode)
                return st
            with patch.object(Path, 'stat', oversized_stat):
                rejected = export_audit.audit_take(folder)
            self.assertFalse(rejected['ok'])
            self.assertIn('color: missing or unreadable shot.json', rejected['findings'])

    def test_ui_override_pack_collapses_client_status_banners(self):
        from dolly import launcher, panorama_assets

        pack = launcher._verified_ui_override_pack()
        css = panorama_assets.read_vpk_entry(
            pack, 'panorama/styles/citadel_client_status.vcss_c'
        )
        for selector in (
            b'#DefaultStatus .GameLogoIcon',
            b'#VersionStatus',
            b'#ConnectionStatus',
            b'#HideoutConnectionStatus',
            b'#MatchInProgressStatus',
            b'#MatchmakingStatus',
            b'#WaitingForPlayersStatus',
            b'#WaitingForMapStatus',
        ):
            self.assertIn(selector, css)
        self.assertIn(b'visibility:collapse', css.replace(b' ', b''))

    def test_ui_override_pack_collapses_panorama_prewarm_notice(self):
        from dolly import launcher, panorama_assets

        pack = launcher._verified_ui_override_pack()
        css = panorama_assets.read_vpk_entry(
            pack, 'panorama/styles/citadel_prewarm_assets_status.vcss_c'
        )
        compact = css.replace(b' ', b'').replace(b'\t', b'').replace(b'\r', b'').replace(b'\n', b'')
        self.assertIn(b'CitadelPrewarmAssetsStatus.StatusNotification.Prewarming{visibility:collapse', compact)
        self.assertNotIn(b'CitadelPrewarmAssetsStatus.StatusNotification.Prewarming{visibility:visible', compact)

    def test_controller_publishes_shader_loading_on_startup_stages(self):
        from dolly.controller import Controller

        published = []
        controller = Controller()
        bridge = SimpleNamespace(
            configure_shader_loading=lambda loading, stage=False: published.append((bool(loading), bool(stage)))
        )
        controller._native_bridge = lambda: bridge

        for stage in ('waiting_console', 'waiting_hideout', 'initializing_unlocker', 'waiting_preload_intro'):
            controller._message('stage', startup_stage=stage)
        self.assertEqual(published, [(False, False)] * 4)

        published.clear()
        for stage in ('preloading', 'preload_ready', 'loading_replay', 'waiting_replay_camera',
                      'checking_camera', 'entering_editor'):
            controller._message('stage', startup_stage=stage)
        self.assertEqual(published, [(True, False)] * 6)

        published.clear()
        for stage in ('editing_ready', 'failed', 'preload_unavailable', 'cancelled', 'game_closed'):
            controller._message('stage', startup_stage=stage)
        self.assertEqual(published, [(False, False)] * 5)

        published.clear()
        controller._stage_map = 'dl_midtown'
        for stage in ('preloading', 'loading_stage', 'entering_editor'):
            controller._message('stage', startup_stage=stage)
        controller._message('ready', startup_stage='editing_ready')
        self.assertEqual(published, [(True, True), (True, True), (True, True), (False, True)])


class ConsoleSocketRetirement(unittest.TestCase):
    def connected(self, on_send=None):
        class Sending(socket.socket):
            def sendall(self, data, *args):
                if on_send is not None:
                    on_send()
                    raise OSError('send refused')
                return super().sendall(data, *args)
        raw, peer = socket.socketpair()
        sock = Sending(raw.family, raw.type, raw.proto, fileno=raw.detach())
        self.addCleanup(peer.close)
        self.addCleanup(sock.close)
        client = console.ConsoleClient(protocol='netcon')
        self.addCleanup(client.close)
        with patch.object(console.socket, 'create_connection', return_value=sock), \
                patch.object(socket.socket, 'setsockopt', return_value=None):
            client.connect()
        peer.sendall(b'before failure\n')
        for _ in range(100):
            if 'before failure' in client.recent_output():
                break
            _Event().wait(0.01)
        return client, sock, peer

    def assertRetired(self, client, sock, reason):
        reader = client._reader
        reader.join(0.5)
        self.assertFalse(reader.is_alive())
        self.assertFalse(client.is_connected)
        self.assertIsNone(client._socket)
        self.assertEqual(sock.fileno(), -1)
        self.assertIn(reason, client._failure)
        self.assertIn('before failure', client.recent_output())

    def test_send_failure_retires_the_socket_and_stops_the_reader(self):
        client, sock, _ = self.connected(on_send=lambda: None)
        with self.assertRaisesRegex(console.ConsoleError, 'send failed'):
            client.send('status')
        self.assertRetired(client, sock, 'send failed')

    def test_read_failure_retires_the_socket(self):
        client, sock, peer = self.connected()
        peer.close()
        client._reader.join(0.5)
        self.assertRetired(client, sock, 'Game closed the console connection')

    def test_send_failure_after_close_reports_the_close(self):
        holder = {}
        client, sock, _ = self.connected(on_send=lambda: holder['client'].close())
        holder['client'] = client
        reader = client._reader
        with self.assertRaisesRegex(console.ConsoleError, 'Console connection closed'):
            client.send('status')
        reader.join(0.5)
        self.assertFalse(reader.is_alive())
        self.assertEqual(sock.fileno(), -1)
