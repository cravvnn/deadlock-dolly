"""Unit tests for Match-ID replay fetching (dolly.replay_fetch)."""
from __future__ import annotations

import bz2
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import MagicMock
import urllib.request

from dolly import replay_fetch


class _MockHTTPServer:
    """In-process local HTTP server for deterministic replay_fetch tests."""

    def __init__(self, routes: dict[str, tuple[int, dict[str, str], bytes]]):
        self.routes = routes
        self.requests: list[tuple[str, dict[str, str]]] = []
        self.chunk_delay = 0.0
        self.chunk_size = 65536
        outer = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):  # noqa: N802
                headers = {k.lower(): v for k, v in self.headers.items()}
                outer.requests.append((self.path, headers))
                route = outer.routes.get(self.path)
                if route is None:
                    self.send_response(404)
                    self.end_headers()
                    return
                status, resp_headers, body = route
                self.send_response(status)
                for key, value in resp_headers.items():
                    self.send_header(key, value)
                if "Content-Length" not in resp_headers:
                    self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                if outer.chunk_delay > 0 or outer.chunk_size < len(body):
                    offset = 0
                    while offset < len(body):
                        chunk = body[offset : offset + outer.chunk_size]
                        try:
                            self.wfile.write(chunk)
                            self.wfile.flush()
                        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                            return
                        offset += len(chunk)
                        if outer.chunk_delay > 0:
                            time.sleep(outer.chunk_delay)
                else:
                    self.wfile.write(body)

            def log_message(self, _format, *_args):
                return

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    @property
    def base_url(self) -> str:
        return f"http://127.0.0.1:{self.port}"

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_exc):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2.0)


def _make_readonly_safe_rmtree(tmp_dir: Path) -> None:
    for item in tmp_dir.rglob("*"):
        try:
            os.chmod(item, stat.S_IWRITE | stat.S_IREAD)
        except OSError:
            pass


class MatchIdParsingTests(unittest.TestCase):
    def test_valid_match_ids(self):
        self.assertEqual(replay_fetch.parse_match_id(51541762), 51541762)
        self.assertEqual(replay_fetch.parse_match_id("51541762"), 51541762)
        self.assertEqual(replay_fetch.parse_match_id("  #51541762  "), 51541762)
        self.assertEqual(replay_fetch.parse_match_id("match_51541762"), 51541762)

    def test_invalid_match_ids(self):
        for bad in ("", "   ", "abc", "-5", "0", 0, -1, True, False, "12.34", "51541762.dem"):
            with self.subTest(bad=bad):
                with self.assertRaises(replay_fetch.InvalidMatchIdError):
                    replay_fetch.parse_match_id(bad)  # type: ignore[arg-type]


class LocalReplayLookupTests(unittest.TestCase):
    def test_local_hit_skips_resolvers_and_avoids_prefix_collision(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            replays_dir = root / "game" / "citadel" / "replays"
            replays_dir.mkdir(parents=True)

            # Prefix collision that must NOT match 51541762.
            (replays_dir / "515417620.dem").write_bytes(b"wrong-match")
            # Matching suffixed file and exact file.
            suffixed = replays_dir / "51541762_999.dem"
            suffixed.write_bytes(b"suffixed-demo")
            exact = replays_dir / "51541762.dem"
            exact.write_bytes(b"exact-demo-payload")

            resolver = MagicMock()
            resolver.name = "mock"
            result = replay_fetch.fetch_match_replay(
                51541762,
                game_path=root / "game" / "bin" / "win64" / "deadlock.exe",
                resolvers=(resolver,),
            )

            self.assertTrue(result.from_cache)
            self.assertEqual(result.source, "local")
            self.assertEqual(result.path, exact.resolve())
            self.assertEqual(exact.read_bytes(), b"exact-demo-payload")
            resolver.resolve.assert_not_called()

    def test_local_hit_matches_suffixed_replay_when_exact_absent(self):
        with tempfile.TemporaryDirectory() as tmp:
            replays_dir = Path(tmp)
            suffixed = replays_dir / "51541762_1410656679.dem"
            suffixed.write_bytes(b"demo-bytes")

            found = replay_fetch.find_local_replay(
                51541762,
                search_dirs=(replays_dir,),
                include_cache=False,
            )
            self.assertEqual(found, suffixed.resolve())


class SaltResolverChainTests(unittest.TestCase):
    def test_gc_resolver_has_priority_over_api_fallback(self):
        gc_resolver = MagicMock()
        gc_resolver.name = "steam_gc"
        gc_resolver.resolve.return_value = replay_fetch.MatchSaltResult(
            match_id=51541762,
            cluster_id=400,
            replay_salt=1410656679,
            metadata_salt=123456,
            source="steam_gc",
        )
        api_resolver = MagicMock()
        api_resolver.name = "deadlock_api"

        salt = replay_fetch.resolve_match_salts(51541762, resolvers=(gc_resolver, api_resolver))
        self.assertEqual(salt.source, "steam_gc")
        self.assertEqual(salt.cluster_id, 400)
        self.assertEqual(salt.replay_salt, 1410656679)
        self.assertEqual(
            salt.resolved_demo_url,
            "http://replay400.valve.net/1422450/51541762_1410656679.dem.bz2",
        )
        api_resolver.resolve.assert_not_called()

    def test_gc_resolver_falls_back_when_unconfigured(self):
        gc_resolver = replay_fetch.SteamGCHelperSaltResolver(helper_path=None)
        old_env = os.environ.pop(replay_fetch.GC_HELPER_ENV, None)
        try:
            api_resolver = MagicMock()
            api_resolver.name = "deadlock_api"
            api_resolver.resolve.return_value = replay_fetch.MatchSaltResult(
                match_id=51541762,
                cluster_id=401,
                replay_salt=777888,
                source="deadlock_api",
            )
            salt = replay_fetch.resolve_match_salts(51541762, resolvers=(gc_resolver, api_resolver))
            self.assertEqual(salt.source, "deadlock_api")
            self.assertEqual(salt.cluster_id, 401)
            api_resolver.resolve.assert_called_once()
        finally:
            if old_env is not None:
                os.environ[replay_fetch.GC_HELPER_ENV] = old_env

    def test_gc_helper_subprocess_parses_get_match_metadata_response(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            py_script = root / "mock_gc.py"
            py_script.write_text(
                "import json, sys\n"
                "print(json.dumps({\n"
                "    'result': 1,\n"
                "    'replay_group_id': 405,\n"
                "    'replay_salt': 998877,\n"
                "    'metadata_salt': 112233,\n"
                "    'replay_valid_through': 4000000000,\n"
                "}))\n",
                encoding="utf-8",
            )
            if os.name == "nt":
                helper = root / "mock_gc.cmd"
                helper.write_text(f'@echo off\n"{sys.executable}" "{py_script}" %*\n', encoding="utf-8")
            else:
                helper = py_script
                os.chmod(helper, 0o755)

            resolver = replay_fetch.SteamGCHelperSaltResolver(helper_path=helper, now_fn=lambda: 1700000000.0)
            result = resolver.resolve(51541762)
            self.assertIsNotNone(result)
            assert result is not None
            self.assertEqual(result.source, "steam_gc")
            self.assertEqual(result.cluster_id, 405)
            self.assertEqual(result.replay_salt, 998877)
            self.assertEqual(result.metadata_salt, 112233)
            self.assertEqual(
                result.resolved_demo_url,
                "http://replay405.valve.net/1422450/51541762_998877.dem.bz2",
            )

    def test_gc_helper_reports_expired_and_in_flight(self):
        resolver = replay_fetch.SteamGCHelperSaltResolver(now_fn=lambda: 2000000000.0)
        with self.assertRaises(replay_fetch.ReplayExpiredError):
            resolver._parse_payload(51541762, {"result": replay_fetch.GC_RESULT_INVALID_MATCH})
        with self.assertRaises(replay_fetch.ReplayExpiredError):
            resolver._parse_payload(
                51541762,
                {
                    "result": replay_fetch.GC_RESULT_SUCCESS,
                    "replay_group_id": 400,
                    "replay_salt": 123,
                    "replay_valid_through": 1999999000,
                },
            )
        with self.assertRaises(replay_fetch.ReplayUnavailableError):
            resolver._parse_payload(51541762, {"result": replay_fetch.GC_RESULT_MATCH_IN_FLIGHT})

    def test_gc_helper_uses_parser_memory_limit_and_handles_oom_exit(self):
        from unittest.mock import patch
        from dolly.process_job import PARSER_MEMORY_LIMIT_BYTES

        with tempfile.TemporaryDirectory() as tmp:
            helper = Path(tmp) / "fake_gc.exe"
            helper.write_bytes(b"stub")

            fake_proc = MagicMock()
            fake_proc.poll.return_value = 0xC0000017
            fake_proc.returncode = 0xC0000017
            fake_proc.communicate.return_value = ("", "")

            job_kwargs = {}

            class _FakeJob:
                def __init__(self, proc, **kwargs):
                    job_kwargs.update(kwargs)

                def __enter__(self):
                    return self

                def __exit__(self, *_exc):
                    return False

                def peak_memory_bytes(self):
                    return PARSER_MEMORY_LIMIT_BYTES

                def terminate(self, _code=1):
                    pass

            resolver = replay_fetch.SteamGCHelperSaltResolver(helper_path=helper)
            with patch.object(replay_fetch.subprocess, "Popen", return_value=fake_proc), \
                    patch.object(replay_fetch, "ProcessJob", _FakeJob), \
                    self.assertLogs("dolly", level="WARNING") as logs:
                result = resolver.resolve(51541762)
            self.assertIsNone(result)
            self.assertEqual(job_kwargs.get("memory_limit_bytes"), PARSER_MEMORY_LIMIT_BYTES)
            self.assertTrue(any("2 GB memory limit" in msg for msg in logs.output))

    def test_zstd_helper_uses_go_env_and_surfaces_oom_error(self):
        import io
        from unittest.mock import patch
        from dolly import replay_stream
        from dolly.process_job import PARSER_MEMORY_LIMIT_BYTES

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_exe = root / "DollyReplayServer.exe"
            fake_exe.write_bytes(b"stub")
            archive = root / "in.dem.bz2"
            archive.write_bytes(replay_fetch.ZSTD_MAGIC + b"\x00" * 16)
            dest = root / "out.dem.tmp"

            fake_proc = MagicMock()
            fake_proc.stdout = io.BytesIO(b"")
            fake_proc.stderr = io.BytesIO(b"")
            fake_proc.wait.return_value = 0xC0000017
            fake_proc.poll.return_value = 0xC0000017

            popen_kwargs = {}
            job_kwargs = {}

            def fake_popen(_cmd, **kwargs):
                popen_kwargs.update(kwargs)
                return fake_proc

            class _FakeJob:
                def __init__(self, proc, **kwargs):
                    job_kwargs.update(kwargs)

                def __enter__(self):
                    return self

                def __exit__(self, *_exc):
                    return False

                def peak_memory_bytes(self):
                    return PARSER_MEMORY_LIMIT_BYTES

                def terminate(self, _code=1):
                    pass

            with patch.object(replay_stream, "helper_path", return_value=fake_exe), \
                    patch.object(replay_fetch.subprocess, "Popen", side_effect=fake_popen), \
                    patch.object(replay_fetch, "ProcessJob", _FakeJob):
                with self.assertRaises(replay_fetch.CorruptReplayError) as ctx:
                    replay_fetch._decompress_zstd_via_replay_server(archive, dest)
            self.assertIn("2 GB memory limit", str(ctx.exception))
            self.assertEqual(job_kwargs.get("memory_limit_bytes"), PARSER_MEMORY_LIMIT_BYTES)
            self.assertEqual((popen_kwargs.get("env") or {}).get("GOMEMLIMIT"), "1700MiB")


class DeadlockAPISaltResolverTests(unittest.TestCase):
    def test_api_resolves_replay_salt_and_sends_user_agent(self):
        payload = json.dumps({
            "match_id": 51541762,
            "cluster_id": 400,
            "metadata_salt": 111111,
            "replay_salt": 222222,
        }).encode("utf-8")
        with _MockHTTPServer({"/v1/matches/51541762/salts": (200, {"Content-Type": "application/json"}, payload)}) as srv:
            resolver = replay_fetch.DeadlockAPISaltResolver(
                endpoint_template=f"{srv.base_url}/v1/matches/{{match_id}}/salts",
                opener=urllib.request.build_opener(),
            )
            result = resolver.resolve(51541762)
            self.assertIsNotNone(result)
            assert result is not None
            self.assertEqual(result.cluster_id, 400)
            self.assertEqual(result.replay_salt, 222222)
            self.assertEqual(result.metadata_salt, 111111)
            self.assertEqual(
                result.resolved_demo_url,
                "http://replay400.valve.net/1422450/51541762_222222.dem.bz2",
            )
            self.assertEqual(len(srv.requests), 1)
            self.assertTrue(srv.requests[0][1].get("user-agent", "").startswith("DeadlockDolly/"))

    def test_api_distinguishes_metadata_salt_only_from_replay_salt(self):
        payload = json.dumps({
            "match_id": 51541762,
            "cluster_id": 400,
            "metadata_salt": 111111,
            "replay_salt": None,
        }).encode("utf-8")
        with _MockHTTPServer({"/v1/matches/51541762/salts": (200, {"Content-Type": "application/json"}, payload)}) as srv:
            resolver = replay_fetch.DeadlockAPISaltResolver(
                endpoint_template=f"{srv.base_url}/v1/matches/{{match_id}}/salts",
                opener=urllib.request.build_opener(),
            )
            with self.assertRaises(replay_fetch.ReplayUnavailableError) as ctx:
                resolver.resolve(51541762)
            self.assertIn("metadata_salt", str(ctx.exception))
            self.assertIn("replay_salt", str(ctx.exception))

    def test_api_accepts_direct_demo_url(self):
        payload = json.dumps({
            "match_id": 51541762,
            "demo_url": "http://replay402.valve.net/1422450/51541762_999.dem.bz2",
        }).encode("utf-8")
        with _MockHTTPServer({"/v1/matches/51541762/salts": (200, {"Content-Type": "application/json"}, payload)}) as srv:
            resolver = replay_fetch.DeadlockAPISaltResolver(
                endpoint_template=f"{srv.base_url}/v1/matches/{{match_id}}/salts",
                opener=urllib.request.build_opener(),
            )
            result = resolver.resolve(51541762)
            self.assertIsNotNone(result)
            assert result is not None
            self.assertEqual(result.resolved_demo_url, "http://replay402.valve.net/1422450/51541762_999.dem.bz2")

    def test_api_404_raises_replay_expired_with_guidance(self):
        with _MockHTTPServer({}) as srv:
            resolver = replay_fetch.DeadlockAPISaltResolver(
                endpoint_template=f"{srv.base_url}/v1/matches/{{match_id}}/salts",
                opener=urllib.request.build_opener(),
            )
            with self.assertRaises(replay_fetch.ReplayExpiredError) as ctx:
                resolver.resolve(51541762)
            self.assertEqual(ctx.exception.status_code, 404)
            self.assertIn("citadel/replays", str(ctx.exception))


class DownloadAndExtractTests(unittest.TestCase):
    def test_bz2_download_sha256_verify_and_readonly_publish(self):
        demo_bytes = b"PBDEMS2\x00" + (b"deadlock-replay-frame-" * 500)
        archive_bytes = bz2.compress(demo_bytes)
        expected_sha = hashlib.sha256(archive_bytes).hexdigest()
        expected_demo_sha = hashlib.sha256(demo_bytes).hexdigest()

        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "replays"
            try:
                with _MockHTTPServer({"/1422450/51541762_222.dem.bz2": (200, {}, archive_bytes)}) as srv:
                    progress_events: list[tuple[int, int | None]] = []
                    result = replay_fetch.download_and_extract_replay(
                        51541762,
                        f"{srv.base_url}/1422450/51541762_222.dem.bz2",
                        dest,
                        expected_sha256=expected_sha,
                        source="deadlock_api",
                        opener=urllib.request.build_opener(),
                        progress_callback=lambda dl, tot: progress_events.append((dl, tot)),
                    )

                self.assertFalse(result.from_cache)
                self.assertEqual(result.source, "deadlock_api")
                self.assertEqual(result.compression, "bz2")
                self.assertEqual(result.archive_sha256, expected_sha)
                self.assertEqual(result.demo_sha256, expected_demo_sha)
                self.assertEqual(result.demo_bytes, len(demo_bytes))
                self.assertTrue(result.path.is_file())
                self.assertEqual(result.path.read_bytes(), demo_bytes)
                self.assertGreater(len(progress_events), 0)

                # Published .dem must be read-only and leave zero temp files.
                mode = stat.S_IMODE(result.path.stat().st_mode)
                self.assertEqual(mode & stat.S_IWRITE, 0)
                self.assertEqual(sorted(p.name for p in dest.iterdir()), ["51541762.dem"])
            finally:
                _make_readonly_safe_rmtree(Path(tmp))

    @unittest.skipUnless(
        (Path(__file__).resolve().parents[1] / "native/bin/win64/DollyReplayServer.exe").is_file(),
        "DollyReplayServer.exe not built (tools/build_replay_server.py)",
    )
    def test_zstd_archive_supported_without_python_314(self):
        # Build a valid RFC 8878 zstd single-segment raw-block frame so this
        # test runs on Python 3.12 with Dolly's bundled DollyReplayServer.exe.
        demo_bytes = b"PBDEMS2\x00" + (b"zstd-replay-payload-" * 200)
        assert len(demo_bytes) < (1 << 16)
        block_hdr = ((len(demo_bytes) << 3) | 1).to_bytes(3, "little")
        archive_bytes = (
            replay_fetch.ZSTD_MAGIC
            + bytes([0xA0])  # Single_Segment=1, Frame_Content_Size_Flag=2 (4-byte FCS)
            + len(demo_bytes).to_bytes(4, "little")
            + block_hdr
            + demo_bytes
        )
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "replays"
            try:
                with _MockHTTPServer({"/1422450/999000_1.dem.bz2": (200, {}, archive_bytes)}) as srv:
                    result = replay_fetch.download_and_extract_replay(
                        999000,
                        f"{srv.base_url}/1422450/999000_1.dem.bz2",
                        dest,
                        opener=urllib.request.build_opener(),
                    )
                self.assertEqual(result.compression, "zstd")
                self.assertEqual(result.demo_bytes, len(demo_bytes))
                self.assertEqual(result.path.read_bytes(), demo_bytes)
            finally:
                _make_readonly_safe_rmtree(Path(tmp))

    def test_truncated_zstd_archive_rejected_and_cleaned(self):
        demo_bytes = b"PBDEMS2\x00" + (b"zstd-truncated-" * 200)
        block_hdr = ((len(demo_bytes) << 3) | 1).to_bytes(3, "little")
        truncated = (
            replay_fetch.ZSTD_MAGIC
            + bytes([0xA0])
            + len(demo_bytes).to_bytes(4, "little")
            + block_hdr
            + demo_bytes[:100]
        )
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "replays"
            with _MockHTTPServer({"/1422450/999001_1.dem.bz2": (200, {}, truncated)}) as srv:
                with self.assertRaises(replay_fetch.CorruptReplayError):
                    replay_fetch.download_and_extract_replay(
                        999001,
                        f"{srv.base_url}/1422450/999001_1.dem.bz2",
                        dest,
                        opener=urllib.request.build_opener(),
                    )
            self.assertEqual(list(dest.iterdir()), [])

    def test_cdn_404_raises_replay_expired_and_cleans_temps(self):
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "replays"
            with _MockHTTPServer({}) as srv:
                with self.assertRaises(replay_fetch.ReplayExpiredError) as ctx:
                    replay_fetch.download_and_extract_replay(
                        51541762,
                        f"{srv.base_url}/1422450/51541762_expired.dem.bz2",
                        dest,
                        opener=urllib.request.build_opener(),
                    )
            self.assertEqual(ctx.exception.status_code, 404)
            self.assertIn("citadel/replays", str(ctx.exception))
            self.assertEqual(list(dest.iterdir()), [])

    def test_sha256_mismatch_rejects_and_cleans_temps(self):
        archive_bytes = bz2.compress(b"PBDEMS2\x00valid-payload")
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "replays"
            with _MockHTTPServer({"/demo.dem.bz2": (200, {}, archive_bytes)}) as srv:
                with self.assertRaises(replay_fetch.CorruptReplayError) as ctx:
                    replay_fetch.download_and_extract_replay(
                        51541762,
                        f"{srv.base_url}/demo.dem.bz2",
                        dest,
                        expected_sha256="0" * 64,
                        opener=urllib.request.build_opener(),
                    )
            self.assertIn("SHA-256 mismatch", str(ctx.exception))
            self.assertEqual(list(dest.iterdir()), [])

    def test_corrupt_bz2_and_garbage_archives_rejected_and_cleaned(self):
        truncated_bz2 = bz2.compress(b"PBDEMS2\x00" + b"x" * 4096)[:20]
        for label, payload in (("truncated_bz2", truncated_bz2), ("garbage", b"NOT_A_VALID_ARCHIVE")):
            with self.subTest(case=label):
                with tempfile.TemporaryDirectory() as tmp:
                    dest = Path(tmp) / "replays"
                    with _MockHTTPServer({"/bad.dem.bz2": (200, {}, payload)}) as srv:
                        with self.assertRaises(replay_fetch.CorruptReplayError):
                            replay_fetch.download_and_extract_replay(
                                51541762,
                                f"{srv.base_url}/bad.dem.bz2",
                                dest,
                                opener=urllib.request.build_opener(),
                            )
                    self.assertEqual(list(dest.iterdir()), [])

    def test_cancellation_mid_download_cleans_all_temp_files(self):
        demo_bytes = b"PBDEMS2\x00" + (b"chunk-data-" * 20000)
        archive_bytes = bz2.compress(demo_bytes)
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "replays"
            with _MockHTTPServer({"/slow.dem.bz2": (200, {}, archive_bytes)}) as srv:
                srv.chunk_size = 512
                srv.chunk_delay = 0.01
                seen_chunks = 0

                def cancel_after_first_chunk() -> bool:
                    return seen_chunks >= 1

                def on_progress(_dl: int, _tot: int | None) -> None:
                    nonlocal seen_chunks
                    seen_chunks += 1

                with self.assertRaises(replay_fetch.ReplayFetchCancelledError):
                    replay_fetch.download_and_extract_replay(
                        51541762,
                        f"{srv.base_url}/slow.dem.bz2",
                        dest,
                        opener=urllib.request.build_opener(),
                        cancel_check=cancel_after_first_chunk,
                        progress_callback=on_progress,
                    )
            self.assertEqual(list(dest.iterdir()), [])

    def test_end_to_end_fetch_via_api_fallback_and_cdn(self):
        demo_bytes = b"PBDEMS2\x00end-to-end-replay-content"
        archive_bytes = bz2.compress(demo_bytes)
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "replays"
            try:
                with _MockHTTPServer({}) as srv:
                    salts_json = json.dumps({
                        "match_id": 77712345,
                        "demo_url": f"{srv.base_url}/1422450/77712345_555.dem.bz2",
                        "sha256": hashlib.sha256(archive_bytes).hexdigest(),
                    }).encode("utf-8")
                    srv.routes["/v1/matches/77712345/salts"] = (200, {"Content-Type": "application/json"}, salts_json)
                    srv.routes["/1422450/77712345_555.dem.bz2"] = (200, {}, archive_bytes)

                    opener = urllib.request.build_opener()
                    resolvers = (
                        replay_fetch.SteamGCHelperSaltResolver(helper_path=Path(tmp) / "missing_helper.exe"),
                        replay_fetch.DeadlockAPISaltResolver(
                            endpoint_template=f"{srv.base_url}/v1/matches/{{match_id}}/salts",
                            opener=opener,
                        ),
                    )
                    result = replay_fetch.fetch_match_replay(
                        77712345,
                        destination_dir=dest,
                        resolvers=resolvers,
                        opener=opener,
                    )
                self.assertEqual(result.match_id, 77712345)
                self.assertEqual(result.source, "deadlock_api")
                self.assertFalse(result.from_cache)
                self.assertEqual(result.path.read_bytes(), demo_bytes)
            finally:
                _make_readonly_safe_rmtree(Path(tmp))


if __name__ == "__main__":
    unittest.main()
