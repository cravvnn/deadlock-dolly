"""Tests for Dolly's shared TLS certificate trust store helper."""
from __future__ import annotations

import hashlib
import os
import ssl
import unittest
from unittest.mock import patch

from dolly import collab_ws, definitions, seasonal_map, source2viewer, tls, updater, webcam_face


class TlsContextTests(unittest.TestCase):
    def test_embedded_fallback_root_fingerprints(self):
        expected = {
            tls.ISRG_ROOT_X2_PEM: "69729b8e15a86efc177a57afb7171dfc64add28c2fca8cf1507e34453ccb1470",
            tls.SECTIGO_ROOT_E46_PEM: "c90f26f0fb1b4018b22227519b5ca2b53e2ca5b3be5cf18efe1bef47380c5383",
            tls.SECTIGO_ROOT_R46_PEM: "7bb647a62aeeac88bf257aa522d01ffea395e0ab45c73f93f65654ec38f25a06",
            tls.GTS_ROOT_R1_PEM: "d947432abde7b7fa90fc2e6b59101b1280e0e1c7e4e40fa3c6887fff57a7f4cf",
        }
        for pem, digest in expected.items():
            der = ssl.PEM_cert_to_DER_cert(pem)
            self.assertEqual(hashlib.sha256(der).hexdigest(), digest)

    def test_default_ssl_context_is_strict_and_loads_roots(self):
        ctx = tls.default_ssl_context()
        self.assertEqual(ctx.verify_mode, ssl.CERT_REQUIRED)
        self.assertTrue(ctx.check_hostname)
        self.assertGreaterEqual(ctx.minimum_version, ssl.TLSVersion.TLSv1_2)
        if hasattr(ssl, "VERIFY_X509_TRUSTED_FIRST"):
            self.assertTrue(ctx.verify_flags & ssl.VERIFY_X509_TRUSTED_FIRST)
        self.assertGreater(ctx.cert_store_stats()["x509_ca"], 0)

    def test_fallback_roots_loaded_when_certifi_unavailable(self):
        with patch.object(tls, "_certifi_cafile", return_value=None):
            ctx = tls.default_ssl_context()
        self.assertEqual(ctx.verify_mode, ssl.CERT_REQUIRED)
        self.assertTrue(ctx.check_hostname)
        self.assertGreaterEqual(ctx.cert_store_stats()["x509_ca"], 4)

    def test_broken_ssl_cert_file_env_still_builds_strict_context(self):
        with patch.dict(os.environ, {"SSL_CERT_FILE": "Z:\\nonexistent\\broken-ca.pem"}):
            ctx = tls.default_ssl_context()
        self.assertEqual(ctx.verify_mode, ssl.CERT_REQUIRED)
        self.assertTrue(ctx.check_hostname)
        self.assertGreater(ctx.cert_store_stats()["x509_ca"], 0)

    def test_https_callers_use_shared_tls_context(self):
        sentinel = tls.default_ssl_context()
        self.assertIs(collab_ws._default_ssl_context, tls.default_ssl_context)
        with patch.object(tls, "default_ssl_context", return_value=sentinel):
            self.assertIs(tls.https_handler()._context, sentinel)

        with patch.object(updater, "build_https_opener") as mock_opener:
            updater.open_url(updater.LATEST_URL)
            mock_opener.assert_called_once_with(updater.ReleaseRedirect)

        with patch.object(definitions, "build_https_opener") as mock_def_opener:
            mock_resp = mock_def_opener.return_value.open.return_value.__enter__.return_value
            mock_resp.read.return_value = b"{}"
            mock_resp.headers = {}
            self.assertEqual(definitions.fetch(), b"{}")
            mock_def_opener.assert_called_once_with(definitions._RawRedirect)

        self.assertIs(seasonal_map.default_ssl_context, tls.default_ssl_context)
        self.assertIs(source2viewer.default_ssl_context, tls.default_ssl_context)
        self.assertIs(webcam_face.default_ssl_context, tls.default_ssl_context)


if __name__ == "__main__":
    unittest.main()
